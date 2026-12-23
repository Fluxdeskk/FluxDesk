"""Delivery of support cases to operator-selected ITSM and PSA services.

Ticket events queue ordered steps. The background task delivers them per
ticket outside the workspace lock, retries with backoff and records where
each case lives in the other system. With polling enabled, a case resolved
there closes here too.
"""
import base64
import hashlib
import hmac
import html
import json
import re
import time
from http.client import HTTPException
from urllib.error import HTTPError
from urllib.parse import urlencode
from urllib.request import Request

if __package__:
    from .identity import Error, https, opened, require
    from .operations import TARGETS, integer
    from . import intake
else:
    from identity import Error, https, opened, require
    from operations import TARGETS, integer
    import intake

KINDS = ("servicenow", "jira", "zendesk", "freshservice", "connectwise", "autotask", "halopsa", "webhook")
# Professional services automation tools and the path of their REST APIs below the configured origin.
PSA = {"connectwise": "/v4_6_release/apis/3.0", "autotask": "/ATServicesRest/V1.0", "halopsa": "/api"}
DEFAULT_PRIORITIES = {
    "servicenow": {"Urgent": "1/1", "High": "1/2", "Normal": "2/2", "Low": "3/3"},  # urgency/impact
    "zendesk": {"Urgent": "urgent", "High": "high", "Normal": "normal", "Low": "low"},
    "freshservice": {"Urgent": 4, "High": 3, "Normal": 2, "Low": 1},
}
EXTERNAL = {"servicenow": r"[0-9a-f]{32}", "jira": r"[A-Z][A-Z0-9_]{0,31}-[1-9][0-9]{0,9}|[1-9][0-9]{0,17}",
            "zendesk": r"[1-9][0-9]{0,17}", "freshservice": r"[1-9][0-9]{0,17}", **dict.fromkeys(PSA, r"[1-9][0-9]{0,17}")}
ID = re.compile(r"[1-9][0-9]{0,9}")
VISIBLE = re.compile(r"[\x21-\x7e]{1,8192}")  # Header values and tokens: printable ASCII without spaces.
SCOPES = re.compile(r"[\x21\x23-\x5b\x5d-\x7e]+(?: [\x21\x23-\x5b\x5d-\x7e]+)*")


class Delivery(Exception):
    pass


def identifier(value):
    """A positive 32-bit record ID given in the settings, or None for a name."""
    return int(value) if ID.fullmatch(value) and int(value) < 2 ** 31 else None


def equal(value, number):
    """Whether a reply holds this number, and not a string or a boolean."""
    return type(value) is int and value == number


def setup(db):
    db.executescript("""
        CREATE TABLE IF NOT EXISTS itsm_outbox(id INTEGER PRIMARY KEY, ticket INTEGER, step TEXT, data TEXT,
            created INTEGER, attempts INTEGER DEFAULT 0, next_try INTEGER DEFAULT 0, error TEXT);
        CREATE INDEX IF NOT EXISTS itsm_by_ticket ON itsm_outbox(ticket,id);
        CREATE TABLE IF NOT EXISTS itsm_links(ticket INTEGER PRIMARY KEY, kind TEXT, external TEXT, key TEXT,
            url TEXT, created INTEGER, checked INTEGER DEFAULT 0, closed INTEGER DEFAULT 0);
        CREATE TABLE IF NOT EXISTS itsm_records(kind TEXT, origin TEXT, external TEXT, ticket INTEGER,
            PRIMARY KEY(kind, origin, external));
    """)


def transport(method, url, headers, body):
    """HTTPS request without redirects. Returns the status and up to 1 MiB."""
    request = Request(url, body, headers, method=method)
    try:
        with opened(request, 15, 20) as response:
            return response.status, response.read(1048577)
    except HTTPError as exc:
        return exc.code, b""
    except HTTPException as exc:  # A garbled status line or a cut chunk must fail one step, not the whole run.
        raise Delivery("Invalid response") from exc


def too_deep(content, limit=64):
    """Whether JSON nests deeper than any ticket system answers. Python 3.12 and older stop
    at their recursion limit, newer releases parse any depth, so the limit is explicit."""
    depth, quoted, escaped = 0, False, False
    for byte in content.encode() if isinstance(content, str) else content:
        if quoted:
            if escaped:
                escaped = False
            elif byte == 0x5C:
                escaped = True
            elif byte == 0x22:
                quoted = False
        elif byte == 0x22:
            quoted = True
        elif byte in (0x5B, 0x7B):
            depth += 1
            if depth > limit:
                return True
        elif byte in (0x5D, 0x7D):
            depth -= 1
    return False


def basic(user, secret):
    return "Basic " + base64.b64encode(f"{user}:{secret}".encode()).decode()


def paragraphs(value):
    """Atlassian document format with one paragraph per line."""
    lines = [line for line in value.split("\n") if line.strip()] or ["(no text)"]
    return {"type": "doc", "version": 1, "content": [
        {"type": "paragraph", "content": [{"type": "text", "text": line}]} for line in lines]}


def describe(data):
    value = f'FluxDesk request #{data["ticket"]} from {data["author"]}. Priority: {data["priority"]}.'
    return value + ("\n\n" + data["message"] if data.get("message") else "")


class Adapter:
    def __init__(self, config):
        spec = json.loads(config["FLUX_ITSM"])
        require(isinstance(spec, dict) and spec.get("kind") in KINDS, "Set FLUX_ITSM kind to " + ", ".join(KINDS) + ".")
        self.kind = spec["kind"]
        self.url = spec.get("url", "")
        if self.kind == "webhook":
            require(isinstance(self.url, str) and https(self.url), "Set an HTTPS webhook URL without a query.")
        else:
            self.url = self.url.rstrip("/") if isinstance(self.url, str) else ""
            require(https(self.url, True), "Set the service's HTTPS origin in FLUX_ITSM url.")
        name = spec.get("secretEnv", "")
        require(isinstance(name, str) and re.fullmatch(r"[A-Z][A-Z0-9_]{2,63}", name) and config.get(name),
                "Name the environment variable holding the ITSM credential in secretEnv.")
        self.secret = config[name]
        require(self.kind != "webhook" or len(self.secret) >= 32, "Use a 32+ character webhook signing secret.")
        self.user = spec.get("user", "")
        self.project, self.issue = spec.get("project", ""), str(spec.get("issueType", "Task"))
        self.transition, self.group = str(spec.get("transition", "")), str(spec.get("group", ""))
        self.requester, self.public = spec.get("requester", ""), spec.get("public", False) is True
        self.close_code = spec.get("closeCode", "Solved (Permanently)")
        self.poll = spec.get("poll", False) is True and self.kind != "webhook"
        for value in (self.user, self.project, self.issue, self.transition, self.group, self.close_code):
            require(isinstance(value, str) and len(value) <= 128 and value.isprintable(), "Check the FLUX_ITSM fields.")
        require(self.kind != "jira" or (self.user and re.fullmatch(r"[A-Z][A-Z0-9_]{0,31}", self.project)),
                "Jira needs user and a project key.")
        require(self.kind != "zendesk" or not self.group or self.group.isdigit(), "Use a numeric Zendesk group.")
        require(not self.transition or self.transition.isdigit(), "Use a numeric Jira transition.")
        if self.kind == "freshservice":
            require(self.requester, "Freshservice needs a requester email for new tickets.")
            self.requester = intake.email_address(self.requester)
        self.priorities = dict(DEFAULT_PRIORITIES.get(self.kind, {}))
        custom = spec.get("priorities", {})
        require(isinstance(custom, dict) and set(custom) <= set(TARGETS) and all(
            isinstance(v, (str, int)) and not isinstance(v, bool) and len(str(v)) <= 32 for v in custom.values()),
            "Map FluxDesk priorities to service values.")
        self.priorities.update(custom)
        require(self.kind != "freshservice" or all(type(v) is int and 1 <= v <= 4 for v in self.priorities.values()),
                "Freshservice priorities are numbers from 1 to 4.")
        self.transport = transport
        self.error, self.token, self.origin = "", None, self.url
        self.api = self.url + PSA.get(self.kind, "")
        if self.kind in PSA:
            self.psa(spec)

    def psa(self, spec):
        """Settings of the PSA adapters. Statuses, note types and priorities are picklists that differ
        between accounts, so the operator gives their numeric values."""
        get = spec.get
        self.company, self.client_id, self.code = str(get("company", "")), get("clientId", ""), get("integrationCode", "")
        self.tenant, self.scope, self.outcome = get("tenant", ""), get("scope", "all"), get("outcome", "")
        self.auth = get("auth", self.url + "/auth")
        self.new_status, self.close_status, self.note_type, self.publish, self.ticket_type, self.due = (
            get("status"), get("closeStatus"), get("noteType"), get("publish"), get("ticketType"), get("dueHours", 24))
        for value in (self.company, self.client_id, self.code, self.tenant, self.scope, self.outcome, self.auth):
            require(isinstance(value, str) and len(value) <= 256 and value.isprintable(), "Check the FLUX_ITSM fields.")
        require(all(v is None or type(v) is int and 0 < v < 2 ** 31 for v in
                    (self.new_status, self.close_status, self.note_type, self.publish, self.ticket_type))
                and type(self.due) is int and 0 <= self.due <= 8760,
                "Give PSA statuses, note types and ticket types as numbers, and dueHours from 0 to 8760.")
        require(all(type(v) is int and 0 < v < 2 ** 31 for v in self.priorities.values()),
                "Map priorities to PSA priority IDs.")
        self.company_id, self.group_id, self.auth = identifier(self.company), identifier(self.group), self.auth.rstrip("/")
        if self.kind == "connectwise":
            require(re.fullmatch(r"[\w.-]{1,64}\+[\w.-]{1,128}", self.user, re.ASCII) and VISIBLE.fullmatch(self.client_id)
                    and self.company, "ConnectWise needs user as company+publicKey, a clientId and a company.")
        elif self.kind == "autotask":
            require(all(VISIBLE.fullmatch(v) for v in (self.user, self.code, self.secret)) and self.company_id
                    and (not self.group or self.group_id) and None not in (self.new_status, self.note_type, self.publish)
                    and set(self.priorities) == set(TARGETS), "Autotask needs user, integrationCode, a secret without "
                    "spaces, numeric company and queue, status, noteType, publish and all four priorities.")
        else:
            require(self.user and https(self.auth) and re.fullmatch(r"[\w.-]{0,64}", self.tenant, re.ASCII)
                    and SCOPES.fullmatch(self.scope) and (not self.company or self.company_id),
                    "HaloPSA needs user as the client ID, an HTTPS auth URL, valid scopes and a numeric company.")
        require(not self.poll or self.kind == "connectwise" or self.close_status, "Polling needs closeStatus.")
        # One API host serves many accounts, so a ticket number names a record only within the credential's account.
        account = {"connectwise": self.user.partition("+")[0], "autotask": self.user, "halopsa": self.tenant}[self.kind]
        self.origin = f"{self.url}#{account}" if account else self.url

    def headers(self, body):
        headers = {"Accept": "application/json", "Content-Type": "application/json", "User-Agent": "FluxDesk-Teams"}
        if self.kind == "webhook":
            now = str(int(time.time()))
            signature = hmac.new(self.secret.encode(), now.encode() + b"." + body, "sha256").hexdigest()
            headers.update({"X-Flux-Time": now, "X-Flux-Signature": "sha256=" + signature})
        elif self.kind == "freshservice":
            headers["Authorization"] = basic(self.secret, "X")
        elif self.kind == "autotask":
            headers.update({"ApiIntegrationCode": self.code, "UserName": self.user, "Secret": self.secret})
        elif self.kind == "halopsa":
            headers["Authorization"] = "Bearer " + self.access()
        elif self.kind == "zendesk" and self.user:
            headers["Authorization"] = basic(self.user + "/token", self.secret)
        elif self.user:
            headers["Authorization"] = basic(self.user, self.secret)
        else:
            headers["Authorization"] = "Bearer " + self.secret
        if self.kind == "connectwise":
            headers["clientId"] = self.client_id
        return headers

    def access(self):
        """A HaloPSA token from the client credentials grant, kept in memory until shortly before it expires."""
        if self.token and time.monotonic() < self.token[1]:
            return self.token[0]
        form = urlencode(dict(grant_type="client_credentials", client_id=self.user, client_secret=self.secret,
                              scope=self.scope)).encode()
        status, content = self.transport(
            "POST", self.auth + "/token" + ("?" + urlencode({"tenant": self.tenant}) if self.tenant else ""),
            {"Accept": "application/json", "Content-Type": "application/x-www-form-urlencoded",
             "User-Agent": "FluxDesk-Teams"}, form)
        if status != 200:
            raise Delivery(f"Token HTTP {status}")
        try:
            result = json.loads(content) if len(content) <= 65536 and not too_deep(content) else None
        except (ValueError, RecursionError):
            result = None
        token, life = (result.get("access_token"), result.get("expires_in", 300)) if isinstance(result, dict) else (0, 0)
        if not (isinstance(token, str) and VISIBLE.fullmatch(token) and type(life) is int and life > 0
                and str(result.get("token_type", "Bearer")).lower() == "bearer"):
            raise Delivery("Invalid token response")
        self.token = (token, time.monotonic() + min(life, 86400) * 0.9)
        return token

    def call(self, method, url, payload=None):
        body = json.dumps(payload).encode() if payload is not None else None
        status, content = self.transport(method, url, self.headers(body or b""), body)
        if status == 401 and self.kind == "halopsa":
            self.token = None  # Revoked or expired early. Try once more with a new token.
            status, content = self.transport(method, url, self.headers(body or b""), body)
        if not 200 <= status < 300:
            raise Delivery(f"HTTP {status}")
        if len(content) > 1048576:
            raise Delivery("Response too large")
        if not content:
            return {}
        if too_deep(content):
            raise Delivery("Invalid response")
        try:
            result = json.loads(content)
        except (ValueError, RecursionError) as exc:
            raise Delivery("Invalid response") from exc
        return result if isinstance(result, dict) else {}

    @staticmethod
    def record(value):
        """Link fields for a PSA ticket created just now. Its ID must be a positive integer."""
        if type(value) is not int or not 0 < value < 2 ** 63:
            raise Delivery("Missing ticket")
        return dict(external=str(value), key=str(value), url="")

    @staticmethod
    def same(record, link):
        """The ticket in a reply must be the one asked for."""
        if not isinstance(record, dict) or type(record.get("id")) is not int or str(record["id"]) != link["external"]:
            raise Delivery("Unexpected ticket")
        return record

    def perform(self, step, data, link):
        """Deliver one step. Returns the new link for a created record."""
        if self.kind == "webhook":
            self.call("POST", self.url, {"workspace": data.get("workspace", ""), "event": step,
                                         "ticket": data["ticket"], "data": data})
            return dict(external="", key=f'#{data["ticket"]}', url="") if step == "create" else None
        if step == "create":
            return getattr(self, "create_" + self.kind)(data)
        require(link and link["external"], "Not linked.", 409)
        if step == "close":
            getattr(self, "close_" + self.kind)(link)
        else:
            text = (f'{data["author"]}: {data["text"]}' if step == "comment" else data["text"])[:4000]
            getattr(self, "note_" + self.kind)(link, text)
        return None

    def create_servicenow(self, data):
        urgency, impact = str(self.priorities.get(data["priority"], "2/2")).partition("/")[::2]
        record = dict(short_description=data["subject"], description=describe(data), urgency=urgency,
                      impact=impact or urgency)
        if self.group:
            record["assignment_group"] = self.group
        result = self.call("POST", self.url + "/api/now/table/incident", record).get("result", {})
        sys_id = str(result.get("sys_id", ""))
        if not re.fullmatch(EXTERNAL["servicenow"], sys_id):
            raise Delivery("Missing incident")
        return dict(external=sys_id, key=str(result.get("number", sys_id))[:64],
                    url=f"{self.url}/incident.do?sys_id={sys_id}")

    def note_servicenow(self, link, text):
        field = "comments" if self.public else "work_notes"
        self.call("PATCH", f'{self.url}/api/now/table/incident/{link["external"]}', {field: text})

    def close_servicenow(self, link):
        self.call("PATCH", f'{self.url}/api/now/table/incident/{link["external"]}',
                  {"state": "6", "close_code": self.close_code, "close_notes": "Closed in FluxDesk."})

    def resolved_servicenow(self, link):
        result = self.call("GET", f'{self.url}/api/now/table/incident/{link["external"]}?sysparm_fields=state')
        return str(result.get("result", {}).get("state", "")) in ("6", "7", "8")

    def create_jira(self, data):
        fields = {"project": {"key": self.project},
                  "issuetype": {"id": self.issue} if self.issue.isdigit() else {"name": self.issue},
                  "summary": data["subject"], "description": paragraphs(describe(data))}
        if data["priority"] in self.priorities:
            fields["priority"] = {"name": str(self.priorities[data["priority"]])}
        result = self.call("POST", self.url + "/rest/api/3/issue", {"fields": fields})
        key = str(result.get("key", ""))
        if not re.fullmatch(EXTERNAL["jira"], key):
            raise Delivery("Missing issue")
        return dict(external=key, key=key, url=f"{self.url}/browse/{key}")

    def note_jira(self, link, text):
        comment = {"body": paragraphs(text)}
        if not self.public:
            comment["properties"] = [{"key": "sd.public.comment", "value": {"internal": True}}]
        self.call("POST", f'{self.url}/rest/api/3/issue/{link["external"]}/comment', comment)

    def close_jira(self, link):
        if self.transition:
            self.call("POST", f'{self.url}/rest/api/3/issue/{link["external"]}/transitions',
                      {"transition": {"id": self.transition}})
        else:
            self.note_jira(link, "Closed in FluxDesk.")

    def resolved_jira(self, link):
        result = self.call("GET", f'{self.url}/rest/api/3/issue/{link["external"]}?fields=status')
        status = result.get("fields", {}).get("status", {})
        return status.get("statusCategory", {}).get("key") == "done"

    def create_zendesk(self, data):
        ticket = {"subject": data["subject"], "comment": {"body": describe(data), "public": self.public},
                  "external_id": f'fluxdesk-{data["ticket"]}'}
        if data["priority"] in self.priorities:
            ticket["priority"] = str(self.priorities[data["priority"]])
        if self.group:
            ticket["group_id"] = int(self.group)
        result = self.call("POST", self.url + "/api/v2/tickets.json", {"ticket": ticket}).get("ticket", {})
        number = str(result.get("id", ""))
        if not re.fullmatch(EXTERNAL["zendesk"], number):
            raise Delivery("Missing ticket")
        return dict(external=number, key=number, url=f"{self.url}/agent/tickets/{number}")

    def note_zendesk(self, link, text):
        self.call("PUT", f'{self.url}/api/v2/tickets/{link["external"]}.json',
                  {"ticket": {"comment": {"body": text, "public": self.public}}})

    def close_zendesk(self, link):
        self.call("PUT", f'{self.url}/api/v2/tickets/{link["external"]}.json',
                  {"ticket": {"status": "solved", "comment": {"body": "Closed in FluxDesk.", "public": False}}})

    def resolved_zendesk(self, link):
        result = self.call("GET", f'{self.url}/api/v2/tickets/{link["external"]}.json')
        return result.get("ticket", {}).get("status") in ("solved", "closed")

    def create_freshservice(self, data):
        ticket = {"subject": data["subject"], "description": html.escape(describe(data)).replace("\n", "<br>"),
                  "email": self.requester, "priority": int(self.priorities.get(data["priority"], 2)),
                  "status": 2, "source": 2}
        result = self.call("POST", self.url + "/api/v2/tickets", ticket).get("ticket", {})
        number = str(result.get("id", ""))
        if not re.fullmatch(EXTERNAL["freshservice"], number):
            raise Delivery("Missing ticket")
        return dict(external=number, key=number, url=f"{self.url}/a/tickets/{number}")

    def note_freshservice(self, link, text):
        self.call("POST", f'{self.url}/api/v2/tickets/{link["external"]}/notes',
                  {"body": html.escape(text).replace("\n", "<br>"), "private": not self.public})

    def close_freshservice(self, link):
        self.call("PUT", f'{self.url}/api/v2/tickets/{link["external"]}', {"status": 4})

    def resolved_freshservice(self, link):
        result = self.call("GET", f'{self.url}/api/v2/tickets/{link["external"]}')
        return result.get("ticket", {}).get("status") in (4, 5)

    def create_connectwise(self, data):
        ticket = {"summary": data["subject"], "initialDescription": describe(data),
                  "company": {"id": self.company_id} if self.company_id else {"identifier": self.company}}
        if self.group:
            ticket["board"] = {"id": self.group_id} if self.group_id else {"name": self.group}
        if data["priority"] in self.priorities:
            ticket["priority"] = {"id": self.priorities[data["priority"]]}
        return self.record(self.call("POST", self.api + "/service/tickets", ticket).get("id"))

    def note_connectwise(self, link, text):
        # Discussion notes reach the customer. Internal analysis notes do not.
        self.call("POST", f'{self.api}/service/tickets/{link["external"]}/notes',
                  {"text": text, "detailDescriptionFlag": self.public, "internalAnalysisFlag": not self.public})

    def close_connectwise(self, link):
        if self.close_status:
            self.call("PATCH", f'{self.api}/service/tickets/{link["external"]}',
                      [{"op": "replace", "path": "status", "value": {"id": self.close_status}}])
        else:
            self.note_connectwise(link, "Closed in FluxDesk.")

    def resolved_connectwise(self, link):
        ticket = self.call("GET", f'{self.api}/service/tickets/{link["external"]}?fields=id,closedFlag')
        return self.same(ticket, link).get("closedFlag") is True

    def create_autotask(self, data):
        ticket = {"companyID": self.company_id, "title": data["subject"], "description": describe(data)[:8000],
                  "status": self.new_status, "priority": self.priorities.get(data["priority"], self.priorities["Normal"])}
        if self.group:
            ticket["queueID"] = self.group_id
        if self.due:  # Required unless the ticket category sets a due date and time.
            ticket["dueDateTime"] = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(time.time() + self.due * 3600))
        return self.record(self.call("POST", self.api + "/Tickets", ticket).get("itemId"))

    def note_autotask(self, link, text):
        ticket = int(link["external"])
        self.call("POST", f"{self.api}/Tickets/{ticket}/Notes", {"ticketID": ticket, "title": "FluxDesk",
                  "description": text, "noteType": self.note_type, "publish": self.publish})

    def close_autotask(self, link):
        if self.close_status:
            self.call("PATCH", self.api + "/Tickets", {"id": int(link["external"]), "status": self.close_status})
        else:
            self.note_autotask(link, "Closed in FluxDesk.")

    def resolved_autotask(self, link):
        ticket = self.same(self.call("GET", f'{self.api}/Tickets/{link["external"]}').get("item"), link)
        return equal(ticket.get("status"), self.close_status)

    def create_halopsa(self, data):
        ticket = {"summary": data["subject"], "details": describe(data)}
        if self.company_id:
            ticket["client_id"] = self.company_id
        if self.group:
            ticket.update({"team_id": self.group_id} if self.group_id else {"team": self.group})
        if self.ticket_type:
            ticket["tickettype_id"] = self.ticket_type
        if data["priority"] in self.priorities:
            ticket["priority_id"] = self.priorities[data["priority"]]
        # The API takes a list and answers with the first ticket.
        return self.record(self.call("POST", self.api + "/Tickets", [ticket]).get("id"))

    def note_halopsa(self, link, text):
        action = {"ticket_id": int(link["external"]), "note": text, "hiddenfromuser": not self.public}
        if self.outcome:
            action["outcome"] = self.outcome
        self.call("POST", self.api + "/Actions", [action])

    def close_halopsa(self, link):
        if self.close_status:
            self.call("POST", self.api + "/Tickets", [{"id": int(link["external"]), "status_id": self.close_status}])
        else:
            self.note_halopsa(link, "Closed in FluxDesk.")

    def resolved_halopsa(self, link):
        ticket = self.same(self.call("GET", f'{self.api}/Tickets/{link["external"]}'), link)
        return equal(ticket.get("status_id"), self.close_status)

    def resolved(self, link):
        return getattr(self, "resolved_" + self.kind)(link)

    def address(self, external):
        """Link fields for a record an administrator connects by hand."""
        if self.kind in PSA:
            return dict(external=external, key=external, url="")
        if self.kind == "servicenow":
            return dict(external=external, key=external, url=f"{self.url}/incident.do?sys_id={external}")
        if self.kind == "jira":
            return dict(external=external, key=external, url=f"{self.url}/browse/{external}")
        path = "/agent/tickets/" if self.kind == "zendesk" else "/a/tickets/"
        return dict(external=external, key=external, url=self.url + path + external)


def configure(ws, config):
    ws.itsm = Adapter(config) if config.get("FLUX_ITSM") else None


def name(ws, db, uid, ticket):
    if uid:
        row = db.execute("SELECT name FROM members WHERE id=?", (uid,)).fetchone()
        return row[0] if row else f"#{uid}"
    who = intake.requester(db, ticket)
    return who["name"] if who else "FluxDesk"


def enqueue(ws, ticket, step, data):
    ws.db.execute("INSERT INTO itsm_outbox(ticket,step,data,created) VALUES (?,?,?,?)",
                  (ticket, step, json.dumps(data), int(ws.clock())))


def event(ws, kind, data):
    adapter = getattr(ws, "itsm", None)
    if not adapter or kind != "ticket":
        return
    db, rid, action = ws.db, data["id"], data["action"]
    row = db.execute("""SELECT r.*,COALESCE(c.priority,'Normal') AS priority,COALESCE(c.rating,0) AS rating
        FROM requests r LEFT JOIN case_info c ON c.id=r.id WHERE r.id=?""", (rid,)).fetchone()
    if not row:
        return
    link = db.execute("SELECT closed FROM itsm_links WHERE ticket=?", (rid,)).fetchone()
    if action == "close" and link and link["closed"]:
        return  # Closed by the other system. Do not send it back.
    if not link and not db.execute("SELECT 1 FROM itsm_outbox WHERE ticket=? AND step='create'", (rid,)).fetchone():
        title = db.execute("SELECT title FROM settings WHERE id=1").fetchone()
        enqueue(ws, rid, "create", dict(ticket=rid, subject=row["subject"], priority=row["priority"],
                                        author=name(ws, db, row["author"], rid), workspace=title[0] if title else "",
                                        message=data.get("message", "") if action == "request" else ""))
    actor = name(ws, db, data.get("actor", 0), rid)
    if action == "reply":
        enqueue(ws, rid, "comment", dict(ticket=rid, author=actor, text=data.get("message", "")))
    elif action in ("take", "assign"):
        enqueue(ws, rid, "note", dict(ticket=rid, text=f'Assigned to {name(ws, db, row["assigned"], rid)} in FluxDesk.'))
    elif action == "schedule":
        times = [time.strftime("%Y-%m-%d %H:%M", time.gmtime(t)) for t, in
                 db.execute("SELECT stamp FROM bookings WHERE ticket=? ORDER BY stamp", (rid,))]
        enqueue(ws, rid, "note", dict(ticket=rid, text="FluxDesk appointments in UTC: " + ", ".join(times)
                                      if times else "FluxDesk appointments cleared."))
    elif action == "survey" and row["rating"]:
        enqueue(ws, rid, "note", dict(ticket=rid, text=f'Requester rating in FluxDesk: {row["rating"]}/5.'))
    elif action == "close":
        enqueue(ws, rid, "close", dict(ticket=rid))


def deliver(ws):
    """Send due steps in order per ticket. A failed step holds back later ones."""
    adapter, db = ws.itsm, ws.db
    with ws.lock, db:
        now = int(ws.clock())
        heads = [r[0] for r in db.execute("""SELECT ticket FROM itsm_outbox WHERE id IN
            (SELECT MIN(id) FROM itsm_outbox GROUP BY ticket) AND next_try<=? ORDER BY id LIMIT 20""", (now,))]
        work = {}
        for ticket in heads:
            work[ticket] = [dict(r) for r in db.execute("SELECT * FROM itsm_outbox WHERE ticket=? ORDER BY id LIMIT 10",
                                                        (ticket,))]
            db.executemany("UPDATE itsm_outbox SET next_try=? WHERE id=?", [(now + 300, r["id"]) for r in work[ticket]])
        links = {t: dict(r) for t in heads for r in db.execute("SELECT * FROM itsm_links WHERE ticket=?", (t,))}
    outcomes = []
    for ticket, items in work.items():
        link = links.get(ticket)
        for item in items:
            try:
                created = adapter.perform(item["step"], json.loads(item["data"]), link)
                if created is not None:
                    link = dict(created, ticket=ticket)
                outcomes.append((item, None, created))
            except (Delivery, Error, OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
                message = str(exc) if isinstance(exc, (Delivery, Error)) else type(exc).__name__
                outcomes.append((item, message[:120], None))
                adapter.error = message[:120]
                break
    with ws.lock, db:
        # An administrator may have linked a ticket while the lock was released. That link stays,
        # and each result applies only to the record its step went to.
        used = {ticket: link["external"] for ticket, link in links.items()}
        for item, error, created in outcomes:
            if error is None:
                db.execute("DELETE FROM itsm_outbox WHERE id=?", (item["id"],))
                if created is not None:
                    used[item["ticket"]] = created["external"]
                    if created["external"]:  # The only records that may be linked by hand.
                        db.execute("INSERT OR IGNORE INTO itsm_records(kind,origin,external,ticket) VALUES (?,?,?,?)",
                                   (adapter.kind, adapter.origin, created["external"], item["ticket"]))
                    db.execute("""INSERT OR IGNORE INTO itsm_links(ticket,kind,external,key,url,created)
                        VALUES (?,?,?,?,?,?)""", (item["ticket"], adapter.kind, created["external"],
                                                  created["key"], created["url"], now))
                if item["step"] == "close":
                    db.execute("UPDATE itsm_links SET closed=1 WHERE ticket=? AND external=?",
                               (item["ticket"], used.get(item["ticket"])))
            else:
                backoff = min(3600, 30 * 2 ** min(item["attempts"], 7))
                db.execute("UPDATE itsm_outbox SET attempts=attempts+1,next_try=?,error=? WHERE id=?",
                           (now + backoff, error, item["id"]))
        # Steps after a failure wait for it, not for the claim.
        for ticket in work:
            db.execute("UPDATE itsm_outbox SET next_try=0 WHERE ticket=? AND attempts=0 AND id>"
                       "(SELECT MIN(id) FROM itsm_outbox WHERE ticket=?)", (ticket, ticket))
    return outcomes


def poll(ws):
    adapter, db = ws.itsm, ws.db
    if not adapter.poll:
        return []
    with ws.lock, db:
        now = int(ws.clock())
        links = [dict(r) for r in db.execute("""SELECT l.* FROM itsm_links l JOIN requests r ON r.id=l.ticket
            WHERE l.closed=0 AND r.closed=0 AND l.external!='' AND l.checked<=? ORDER BY l.checked LIMIT 20""",
            (now - 300,))]
        db.executemany("UPDATE itsm_links SET checked=? WHERE ticket=?", [(now, l["ticket"]) for l in links])
    resolved = []
    for link in links:
        try:
            if adapter.resolved(link):
                resolved.append(link)
        except (Delivery, OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
            adapter.error = (str(exc) if isinstance(exc, Delivery) else type(exc).__name__)[:120]
    with ws.lock, db:
        for link in resolved:
            row = db.execute("SELECT * FROM requests WHERE id=?", (link["ticket"],)).fetchone()
            if not row or row["closed"]:
                continue
            db.execute("UPDATE itsm_links SET closed=1 WHERE ticket=?", (link["ticket"],))
            db.execute("UPDATE requests SET closed=1 WHERE id=?", (link["ticket"],))
            db.execute("INSERT OR IGNORE INTO case_info(id,priority,appointment) VALUES (?,'Normal',0)", (link["ticket"],))
            db.execute("UPDATE case_info SET resolved=? WHERE id=?", (now, link["ticket"]))
            ws.log(0, "closed in ITSM", f'{link["ticket"]} · {link["key"]}')
            ws.emit("ticket", action="close", id=link["ticket"], actor=0, author=row["author"],
                    assigned=row["assigned"], channel="itsm")
    return [link["ticket"] for link in resolved]


def tick(ws):
    if getattr(ws, "itsm", None) is None:
        return
    deliver(ws)
    poll(ws)


def enabled(ctx):
    adapter = getattr(ctx.ws, "itsm", None)
    require(adapter, "No ITSM service is configured.", 404)
    return adapter


def status(ctx):
    ctx.require_admin(workspace=True)
    adapter = getattr(ctx.ws, "itsm", None)
    if not adapter:
        return {"configured": False}
    queued, failing = ctx.db.execute("SELECT COUNT(*),SUM(attempts>0) FROM itsm_outbox").fetchone()
    recent = [dict(r) for r in ctx.db.execute("""SELECT ticket,key,url,closed FROM itsm_links
        ORDER BY created DESC LIMIT 100""")]
    return dict(configured=True, kind=adapter.kind, url=adapter.url if adapter.kind != "webhook" else "",
                poll=adapter.poll, queue=queued, failing=failing or 0, lastError=adapter.error, links=recent)


def connect(ctx):
    adapter = enabled(ctx)
    # Linked records get comments and closure with the integration's credential. Limit that to
    # records it created for this workspace, so no administrator reaches others through it.
    ctx.require_admin(workspace=True)
    require(adapter.kind != "webhook", "A webhook has no records to link.", 409)
    rid = integer(ctx.body.get("ticket"))
    row = ctx.db.execute("SELECT * FROM requests WHERE id=?", (rid,)).fetchone()
    require(row, "Ticket not found.", 404)
    external = ctx.body.get("external")
    require(isinstance(external, str) and re.fullmatch(EXTERNAL[adapter.kind], external),
            "Enter the record identifier from the service.", 400)
    require(ctx.db.execute("SELECT 1 FROM itsm_records WHERE kind=? AND origin=? AND external=?",
                           (adapter.kind, adapter.origin, external)).fetchone(),
            "Only records that FluxDesk created for this workspace can be linked.", 403)
    fields = adapter.address(external)
    ctx.db.execute("""INSERT OR REPLACE INTO itsm_links(ticket,kind,external,key,url,created,closed)
        VALUES (?,?,?,?,?,?,?)""", (rid, adapter.kind, fields["external"], fields["key"], fields["url"], ctx.now,
                                    1 if row["closed"] else 0))
    ctx.db.execute("DELETE FROM itsm_outbox WHERE ticket=? AND step='create'", (rid,))
    ctx.log("ITSM linked", f'{rid} · {fields["key"]}')
    return {"ticket": rid, "key": fields["key"], "url": fields["url"]}


def retry(ctx):
    enabled(ctx)
    ctx.require_admin(workspace=True)
    if "ticket" in ctx.body:
        rid = integer(ctx.body["ticket"])
        count = ctx.db.execute("UPDATE itsm_outbox SET next_try=0 WHERE ticket=?", (rid,)).rowcount
    else:
        count = ctx.db.execute("UPDATE itsm_outbox SET next_try=0").rowcount
    ctx.log("ITSM retry", str(count))
    return {"queued": count}


def directory(ctx):
    adapter = getattr(ctx.ws, "itsm", None)
    return {"kind": adapter.kind} if adapter and ctx.admin else None


ACTIONS = {"itsm-status": status, "itsm-link": connect, "itsm-retry": retry}
