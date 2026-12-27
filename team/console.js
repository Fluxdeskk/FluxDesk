"use strict";
const $ = id => document.getElementById(id);
const portal = window.location?.pathname === "/support";
const views = portal ? ["Support","Closed","Sign-ins"] : ["Sessions", "Members", "Devices", "Sign-ins", "Support", "Closed", "Policy", "Usage", "Audit"];
let bearer = "", active = views[0], part = "", busy = false, current, features = {};
let opened;
if (portal) {
    $("brand").textContent = "Support";
    $("scope").textContent = "TEAM SUPPORT";
    $("intro").textContent = "Ask for help, check appointments and follow up on your requests.";
    $("key").placeholder = "Private workspace key";
    $("switch").textContent = "Sign in with your own workspace identity.";
}

function element(type, text) {
    const node = document.createElement(type);
    if (text !== undefined) node.textContent = text;
    return node;
}
async function api(method, body = {}, token = bearer, wait = 8000) {
    const response = await fetch("/v1/" + method, {
        method: "POST", credentials: "omit", redirect: "error", cache: "no-store",
        headers: {Authorization: "Bearer " + token, "Content-Type": "application/json"},
        body: JSON.stringify(body), signal: AbortSignal.timeout(wait)
    });
    const data = await response.json();
    if (!response.ok) {
        if (response.status === 401) reset();
        throw Error(data.error || "Workspace unavailable.");
    }
    return data;
}
async function task(callback) {
    if (busy) return;
    busy = true;
    $("notice").textContent = "";
    document.querySelectorAll("button").forEach(b => b.disabled = true);
    try { await callback(); }
    catch (error) { $("notice").textContent = error.message; }
    finally {
        busy = false;
        document.querySelectorAll("button").forEach(b => b.disabled = false);
    }
}
function reset() {
    dismiss();
    $("subject").value = "";
    bearer = "";
    current = undefined;
    features = {};
    active = views[0];
    part = "";
    $("entry").hidden = false;
    $("dashboard").hidden = $("account").hidden = true;
    $("search").value = $("query").value = $("held").value = "";
    $("login").reset();
    document.querySelector("table").replaceChildren();
    for (const id of ["counts","title","actor","department","caption","parts"]) $(id).replaceChildren();
    $("department").hidden = $("parts").hidden = $("lookup").hidden = true;
    if (typeof FluxPlayer !== "undefined") FluxPlayer.close();
    tabs(views);
}
function dismiss() {
    opened = undefined;
    $("thread").hidden = true;
    $("message").value = "";
    $("messages").replaceChildren();
    $("topic").textContent = "";
    $("summary").hidden = true;
    $("digest").textContent = "";
}
async function conversation(record, me) {
    const data = await api("conversation", {id:record.id});
    opened = {record,me,data};
    $("thread").hidden = false;
    $("topic").textContent = "#" + record.id + " · " + record.subject;
    $("post").hidden = !!record.closed;
    $("survey").hidden = !(record.closed && !record.rating && record.author===me);
    $("summarize").hidden = !features.assistant?.model;
    $("summary").hidden = true;
    $("digest").textContent = "";
    showReplies(false);
}
function showReplies(short) {
    const {data} = opened;
    opened.short=short;
    $("highlights").hidden=!data.highlights || data.replies.length<=4;
    $("highlights").textContent=short?"Show all replies":"Show highlights";
    const list = $("messages");
    list.replaceChildren();
    if (short) list.append(element("small","Selected excerpts. Read the full conversation before acting."));
    for (const reply of short?data.highlights:data.replies) {
        list.append(element("small",when(reply.stamp)+" · "+reply.name),element("p",reply.message));
    }
    if (!data.replies.length) list.append(element("p","No replies yet."));
    list.scrollTop = list.scrollHeight;
}
function discuss(record, me) {
    const b = element("button","Conversation");
    b.onclick = () => task(async () => { dismiss(); await conversation(record, me); });
    return b;
}
function when(stamp) { return stamp ? new Date(stamp * 1000).toLocaleString() : "—"; }
// Confirms first, or asks for the text a call requires (a reason or a note). Cancel aborts either way.
function action(label, method, body, input) {
    const button = element("button", label);
    button.onclick = () => task(async () => {
        const data = typeof body === "object" ? {...body} : {id: body};
        if (input) {
            const text = prompt(input[1]);
            if (text === null) return;
            if (!text.trim()) throw Error(input[1] + " is required.");
            data[input[0]] = text.trim();
        } else if (!confirm(label + "?")) return;
        await api(method, data);
        await refresh();
    });
    return button;
}
// Download links work once. Open the tab during the click, which pop-up blockers allow, then request the link.
function download(item) {
    const button = element("button", "Download");
    button.onclick = () => {
        if (busy) return;
        const tab = window.open("", "_blank");
        if (tab) tab.opener = null;
        return task(async () => {
            if (!tab) throw Error("Allow pop-ups for this console to download recordings.");
            try {
                const {url} = await api("archive-link", {id:item.id});
                const target = new URL(url, window.location.href);
                if (target.origin !== window.location.origin) throw Error("The workspace returned an unexpected download address.");
                tab.location.replace(target.href);
            } catch (error) { tab.close(); throw error; }
        });
    };
    return button;
}
// The service changes the password in the directory and keeps the new one in the vault, never here.
// The directory can take longer to answer than other calls.
function rotate(entry) {
    const button = element("button", "Change in directory");
    button.onclick = () => task(async () => {
        if (!confirm("Change the password of " + entry.name + " in " + entry.account.directory + "?")) return;
        await api("vault-rotate-target", {id:entry.id}, bearer, 60000);
        await refresh();
    });
    return button;
}
// Recordings of every kind play in this page with player.js. It spends one download link and checks the archived digest.
const playable = item => typeof FluxPlayer !== "undefined" && FluxPlayer.playable(item.kind);
function play(item) {
    const button = element("button", "Play");
    button.onclick = () => task(async () => {
        const {url} = await api("archive-link", {id:item.id});
        const target = new URL(url, window.location.href);
        if (target.origin !== window.location.origin) throw Error("The workspace returned an unexpected download address.");
        await FluxPlayer.open(item, target.href, $("notice"));
    });
    return button;
}
function diagnose(device, builtins) {
    const pick = element("select");
    pick.setAttribute("aria-label", "Diagnostic for " + device.name);
    for (const job of builtins) {
        const option = element("option", job.title);
        option.value = job.id;
        pick.append(option);
    }
    const run = element("button", "Run");
    run.onclick = () => task(async () => {
        const job = builtins.find(j => j.id === pick.value);
        if (!job || !confirm("Run " + job.title + " on " + device.name + "?")) return;
        await api("jobs-run", {job:job.id, devices:[device.device]});
        await refresh("Jobs", "", "Runs");
    });
    return [pick, run];
}
const list = items => items?.length ? items.join(", ") : "—";
const calendar = (key, name) => key === "*" ? "Team calendar" : name(Number(key));
const required = flag => flag ? "Required" : "Optional";
// A workflow run shows how many of its steps finished and which failed.
const outcome = x => [x.error, x.steps && x.steps.filter(s => s.status === "done").length + " of " + x.steps.length + " steps done" +
    (x.steps.some(s => s.status === "failed") ? " · failed: " + x.steps.filter(s => s.status === "failed").map(s => s.job).join(", ") : "")]
    .filter(Boolean).join(" · ") || (x.exit === null || x.exit === undefined ? "—" : "Exit " + x.exit);
const source = j => j.builtin ? "Built-in" : (j.type === "package" ? "Package · " + j.manager + " " + j.action + " " + j.package :
    j.type === "workflow" ? "Workflow · " + j.steps.length + " steps · " + (j.onFailure === "continue" ? "continues after a failure" : "stops at a failure") :
    "Script") + (j.approval ? " · needs approval" : "");
// Optional sections. Each appears when the directory lists its feature and at least one view suits the caller.
// Every loader returns [headers, rows, caption]; `wide` means the owner or an administrator without a department.
const extras = [
    {name:"Vault", feature:"vault", parts:[
        {name:"Entries", load: async c => {
            const {entries} = await api("vault-list");
            return [["Credential","Kind","Account","Target","State","Rules","Actions"], entries.map(e => [e.name, e.kind, e.username || "—", e.target || "—",
                [e.rotating && "Changing the password in the directory", e.pending && "Rotation awaiting confirmation", e.due && "Rotation due",
                 e.holders?.length ? "Checked out by " + e.holders.map(h => c.name(h.member) + " until " + when(h.until)).join(", ") :
                 e.checkouts ? "Checked out" : "Available"].filter(Boolean).join(" · "),
                [e.approval && "Approval", e.exclusive && "Exclusive", e.minutes + " min", e.rotateDays && "Rotate every " + e.rotateDays + " days",
                 e.account && "Directory " + e.account.directory].filter(Boolean).join(" · "),
                e.account && !e.pending && !e.rotating ? [rotate(e)] : "—"]),
                "Secrets never appear in this console. Check credentials out in the desktop app."];
        }},
        {name:"Approvals", load: async c => {
            const {approvals} = await api("vault-list");
            return [["Requested","Member","Credential","Reason","Ticket","Actions"], approvals.map(a => [when(a.requested), c.name(a.member), a.name, a.reason,
                a.ticket ? "#" + a.ticket : "—", a.member === c.me ? "Your request" :
                    [action("Approve","vault-approve",{request:a.id,approve:true}), action("Deny","vault-approve",{request:a.id,approve:false})]]),
                "Requests expire after 24 hours. Approved members check out within 15 minutes in the desktop app."];
        }},
        {name:"History", load: async c => {
            const history = await api("vault-history");
            const rows = [...history.checkouts.map(x => [x.requested, [when(x.requested), x.name || "#" + x.entry, c.name(x.member), x.state, x.reason,
                    x.approver ? "Decided by " + c.name(x.approver) : "—"]]),
                ...history.rotations.map(x => [x.at, [when(x.at), x.name || "#" + x.entry, c.name(x.actor), "Rotated to version " + x.version + " · " + x.method, "—",
                    x.confirmed ? "Confirmed by " + c.name(x.confirmer) : "Awaiting confirmation"]])];
            return [["When","Credential","Member","Event","Reason","Details"], rows.sort((a, b) => b[0] - a[0]).map(r => r[1]),
                "Latest 200 checkouts and rotations, newest first."];
        }}
    ]},
    {name:"Archive", feature:"archive", parts:[
        {name:"Recordings", search:"Search names, notes, peers or owners", held:true, load: async c => {
            const body = {}, query = $("query").value.trim();
            if (query) body.query = query;
            if ($("held").value) body.held = $("held").value === "1";
            const {items} = await api("archive-search", body);
            return [["Recorded","Owner","Recording","Kind","Size","Legal hold","Actions"], items.map(i => [when(i.recorded), i.ownerName || c.name(i.owner), i.name,
                i.kind + (i.automatic ? " · automatic" : ""), (i.size / 1048576).toFixed(1) + " MiB", i.held ? "Held · " + i.holdReason : "—", [download(i),
                    ...(!c.wide ? [] : i.held ? [action("Release hold","archive-hold",{id:i.id,held:false},["reason","Reason for releasing the legal hold"])] :
                        [action("Hold","archive-hold",{id:i.id,held:true},["reason","Reason for the legal hold"])]),
                    ...(i.held ? [] : [action("Delete recording","archive-delete",i.id)]), ...(playable(i) ? [play(i)] : [])]]),
                "Up to 100 recordings, newest first. Download links open in a new tab, work once and expire after five minutes. Play uses one link too."];
        }},
        {name:"Collection", show: c => c.wide && Array.isArray(c.features.archive.collection), load: async c => [
            ["Group","Since","Turned on by","Action"], [["Add a group", "—", "—", [action("Collect a group","archive-collect",{collect:true},
                ["group","Group whose desktops upload every finished recording"])]],
                ...c.features.archive.collection.map(g => [g.group, when(g.since), c.name(g.actor),
                    [action("Stop collecting","archive-collect",{group:g.group,collect:false})]])],
            "Desktops of members in these groups and the groups below them upload each finished recording and tell the person recording."]}
    ]},
    {name:"Fleet", feature:"fleet", parts:[
        {name:"Devices", load: async c => {
            const result = await api("fleet-devices");
            return [["Device","Owner","System","Version","Compliance","Open alerts","Check-in"], result.devices.map(x => [x.name, c.name(x.owner), x.platform + " · " + x.arch,
                x.version, (x.compliance.ok ? "Compliant" : "Issues: " + x.compliance.issues.join("; ")) + (x.compliance.pending ? " · Rechecking software" : ""), x.alerts,
                (x.recent ? "Recent" : "Stale · " + when(x.seen)) + (x.reported ? "" : " · No report yet")]),
                result.requireCompliant ? "Devices must be compliant before they connect." : "Compliance is reported but not enforced."];
        }},
        {name:"Alerts", load: async c => {
            const {alerts} = await api("fleet-alerts");
            return [["Opened","Device","Owner","Alert","Details","Action"], alerts.map(a => [when(a.opened), a.deviceName, c.name(a.owner), a.kind + (a.key ? " · " + a.key : ""),
                a.detail, [action("Resolve","fleet-resolve",{id:a.id},["note","Resolution note"])]]),
                "Open alerts, newest first. A resolved alert stays closed until its condition clears."];
        }},
        {name:"Policy", load: async () => {
            const {policy:p, requireCompliant, vpnNetworks} = await api("fleet-policy");
            return [["Rule","Value"], [["Minimum versions", list(Object.entries(p.minimumVersions || {}).map(v => v.join(" ")))],
                ["Firewall", required(p.requireFirewall)], ["Disk encryption", required(p.requireEncryption)], ["Screen lock", required(p.requireScreenLock)],
                ["Antivirus", required(p.requireAntivirus)], ["Maximum update age", p.maxUpdateAgeDays ? p.maxUpdateAgeDays + " days" : "Off"],
                ["Maximum pending updates", p.maxPending >= 0 ? p.maxPending : "Off"], ["Blocked software", list(p.blockedSoftware)],
                ["Required software", list(p.requiredSoftware)], ["VPN networks", list([...(p.vpnNetworks || []), ...(vpnNetworks || [])])],
                ["Stale after", p.staleMinutes + " min"], ["Compliance before connecting", requireCompliant ? "Required" : "Not enforced"]],
                "Read-only view of the fleet policy."];
        }},
        {name:"Software", search:"Search installed software by name", load: async c => {
            const headers = ["Device","Owner","Program","Version","Publisher"], query = $("query").value.trim();
            if (!query) return [headers, [], "Search the software installed on devices you oversee."];
            const result = await api("fleet-software", {query});
            return [headers, result.software.map(s => [s.deviceName, c.name(s.owner), s.name, s.version, s.publisher || "—"]),
                result.truncated ? "Showing the first 500 matches. Refine the search." : "Software installed on devices you oversee."];
        }},
        {name:"Vulnerabilities", show: c => c.features.vulns, load: async c => {
            const {findings, truncated} = await api("vuln-findings");
            return [["Device","Owner","Program","Version","Advisory","Severity","Fixed in","Action"], findings.map(f => [f.deviceName, c.name(f.owner), f.product,
                f.version, f.catalog ? f.summary : [f.advisory, ...f.aliases, f.summary].filter(Boolean).join(" · "), f.severity, f.fixed || "—",
                f.patch && c.features.jobs ? [action("Queue fix","patch-run",{id:f.patch,devices:[f.device]})] : []]),
                (truncated ? "Showing the first 1,000 findings. " : "") + "Matched with self-reported versions about every 30 seconds. Fixes run only where the owner allows maintenance."];
        }},
        {name:"Patches", show: c => c.features.vulns, load: async () => {
            const {catalog, jobs} = await api("patch-catalog");
            return [["Patch","Software","Minimum","Platforms","Severity","Fix","Devices below","Action"], catalog.map(e => [e.id, e.software, e.minimum,
                list(e.platforms), e.severity, e.fix || "—", e.devices, e.fix && jobs && e.devices ? [action("Queue fix","patch-run",{id:e.id})] : []]),
                "Workspace administrators replace the catalogue with patch-catalog. Fixes come from the signed job library."];
        }},
        {name:"Feeds", show: c => c.wide && c.features.vulns, load: async () => {
            const s = await api("vuln-status");
            return [["Feed","Kind","Advisories","Skipped","Updated","Next check","State","Action"], [["All feeds", "—", "—", "—", "—", "—",
                s.pending + " devices waiting to be matched", [action("Check feeds now","vuln-refresh",{})]],
                ...s.sources.map(x => [x.source, x.kind, x.advisories, x.skipped, when(x.fetched), x.kind === "url" ? when(x.next) : "When the file changes",
                    x.error ? x.error + (x.failures > 1 ? " · " + x.failures + " failures in a row" : "") : "OK", "—"])],
                "Alerts open for " + s.threshold + " severity and above" + (s.alerts ? "." : " once fleet alerts are on.") + " Unknown severity counts as high."];
        }}
    ]},
    {name:"Settings profiles", feature:"rollout", parts:[
        {name:"Profiles", load: async () => {
            const {profiles} = await api("rollout-profiles");
            return [["Profile","Version","Groups","Devices","Locked settings","Updated"], profiles.map(p => [p.name, p.version.slice(0, 12), list(p.groups),
                p.devices.length, list(p.settings?.locked), when(p.updated)]), "Read only. Profiles apply managed settings to their groups and devices."];
        }},
        {name:"Status", load: async c => {
            const {devices} = await api("rollout-status");
            return [["Device","Owner","Profile","State","Errors","Reported"], devices.map(x => [x.name, c.name(x.owner), x.profile || "None",
                !x.profile ? "—" : x.ok === false ? "Failed" : x.current ? "Current" : x.applied ? "Outdated" : "Not applied yet", list(x.errors), when(x.at)]),
                "Devices you oversee and the profile version each one last applied."];
        }}
    ]},
    {name:"Jobs", feature:"jobs", parts:[
        {name:"Devices", load: async c => {
            const [result, catalog] = await Promise.all([api("jobs-devices"), api("jobs-catalog")]);
            const builtins = catalog.jobs.filter(j => j.builtin);
            return [["Device","Owner","Platform","Consent","Enrolled","Check-in","Diagnostic"], result.devices.map(x => [x.name, c.name(x.owner), x.platform, x.consent,
                when(x.enrolled), when(x.seen), builtins.length ? diagnose(x, builtins) : "—"]),
                "Devices whose owners allow background jobs. Built-in diagnostics only read system information."];
        }},
        {name:"Runs", load: async c => {
            const {runs} = await api("jobs-runs");
            return [["Created","Device","Owner","Job","State","Result","Actions"], runs.map(x => [when(x.created), x.deviceName, c.name(x.owner), x.job, x.state,
                outcome(x), [
                    ...(x.state === "approval" && x.creator !== c.me ? [action("Approve","jobs-approve",{run:x.id})] : []),
                    ...(["approval","queued"].includes(x.state) ? [action("Cancel run","jobs-cancel",{run:x.id})] : [])]]),
                "Latest 500 runs, newest first. Another administrator approves the jobs you create."];
        }},
        {name:"Catalog", load: async () => {
            const catalog = await api("jobs-catalog");
            return [["Job","Identifier","Kind","Platforms","Timeout","Type"], catalog.jobs.map(j => [j.title, j.id, j.kind, list(j.platforms), j.timeout + " s",
                source(j)]), (catalog.approval ? "Maintenance jobs need approval. " : "") +
                (catalog.library?.errors?.length ? "Library errors: " + catalog.library.errors.join("; ") : "")];
        }}
    ]},
    {name:"Calendar", feature:"calsync", parts:[
        {name:"Status", show: c => c.wide || c.features.calsync.calendar, load: async c => {
            const {calendars} = await api("calsync-status");
            return [["Calendar","Last sync","Next sync","Events","Pending","Conflicts","State"], calendars.map(s => [calendar(s.calendar, c.name),
                s.synced ? when(s.synced) : "Never", s.next ? when(s.next) : "As soon as possible", s.events, s.pending, s.conflicts,
                s.error ? s.error + (s.failures > 1 ? " · " + s.failures + " failures in a row" : "") : "OK"]), "Calendars sync about every 30 seconds."];
        }},
        {name:"Conflicts", load: async c => {
            const {conflicts} = await api("calsync-conflicts");
            return [["Found","Ticket","Calendar","Workspace time","Calendar time","Reason","Actions"], conflicts.map(x => [when(x.at), "#" + x.ticket,
                calendar(x.calendar, c.name), when(x.stamp), x.proposed ? when(x.proposed) : "—", x.message, [
                    action("Keep workspace","calsync-resolve",{id:x.id,keep:"workspace"}),
                    ...(x.applicable ? [action("Keep calendar","calsync-resolve",{id:x.id,keep:"calendar"})] : [])]]),
                "The kept version replaces the other copy on the next sync."];
        }}
    ]},
    {name:"Integrations", parts:[
        {name:"Email", show: c => c.wide && c.features.mailer, load: async () => {
            const m = await api("mail-status");
            return [["Setting","Value"], m.configured ? [["Server", m.host + ":" + m.port + " · " + m.security], ["Sender", m.sender],
                ["Outgoing queue", m.queue + " waiting · " + m.failing + " failing"], ["Since restart", m.sent + " sent · " + m.received + " received"],
                ["Last error", m.lastError || "None"], ["Email intake", m.intake ? (m.dmarc ? "On · DMARC required" : "On") : "Off"],
                ["Custom templates", list(m.templates)], ["Links in email", m.links ? "On" : "Off"]] : [["Email","Not configured"]],
                "Messages are dropped after eight failed attempts."];
        }},
        {name:"ITSM", show: c => c.wide && c.features.itsm, load: async () => {
            const s = await api("itsm-status");
            if (!s.configured) return [["Setting","Value"], [["ITSM","Not configured"]], ""];
            return [["Ticket","Record","State","Address","Action"], [
                ["All tickets", s.kind + (s.url ? " · " + s.url : ""), s.queue + " waiting · " + s.failing + " failing" + (s.lastError ? " · Last error: " + s.lastError : ""),
                    "—", [action("Retry all","itsm-retry",{})]],
                ...s.links.map(l => ["#" + l.ticket, l.key, l.closed ? "Closed" : "Open", l.url || "—", [action("Retry","itsm-retry",{ticket:l.ticket})]])],
                "Retries go out on the next background run, about every 30 seconds. Shows the 100 newest linked tickets."];
        }},
        {name:"Domains", show: c => c.wide && c.features.directory, load: async () => {
            const {domains} = await api("domain-list");
            return [["Domain","State","Added","Checked"], domains.map(x => [x.name, x.verified ? "Verified" : "Not verified", when(x.added),
                x.checked ? when(x.checked) : "Never"]), "Domains are verified with a DNS TXT record."];
        }}
    ]}
];
function tabs(names) {
    const nav = document.querySelector("nav");
    if (nav.children.length === names.length && names.every((name, i) => nav.children[i].textContent === name)) return;
    nav.replaceChildren(...names.map(name => {
        const tab = element("button", name);
        tab.onclick = () => task(() => refresh(name, ""));
        return tab;
    }));
}
function draw() {
    const [headers, records, note] = current;
    const query = $("search").value.trim().toLowerCase();
    const byState = active === "Sessions" && ["approved","waiting"].includes(query);
    const terms = query.split(/\s+/);
    const table = document.querySelector("table");
    const top = element("tr");
    for (const text of headers) top.append(element("th", text));
    table.replaceChildren(top);
    let count = 0;
    for (const values of records) {
        if (byState) {
            if (values[2] !== query) continue;
        } else if (query) {
            const text = values.filter(v => !Array.isArray(v)).join(" ").toLowerCase();
            if (!terms.every(term => text.includes(term))) continue;
        }
        const row = element("tr");
        for (const value of values) {
            const cell = element("td");
            if (Array.isArray(value)) cell.append(...value);
            else cell.textContent = value;
            row.append(cell);
        }
        table.append(row);
        count++;
    }
    $("caption").textContent = note;
    $("empty").textContent = query ? "No matches. Try another term or clear the filter." : "No records in this section yet.";
    $("empty").hidden = count > 0;
}
async function refresh(section = active, filter, view) {
    const d = await api("directory");
    const members = new Map(d.members.map(m => [m.id,m]));
    const me = members.get(d.me);
    if (!portal && !["admin","owner"].includes(me.role)) {
        try { await api("logout"); } finally { reset(); }
        throw Error("This console requires an administrator or owner key.");
    }
    const name = id => members.get(id)?.name || (id ? "#" + id : "Unassigned");
    const policy = d.policy;
    features = d.features || {};
    const context = {name, me:d.me, wide:!d.department, features};
    const shown = portal ? [] : extras.filter(s => (!s.feature || features[s.feature]) && s.parts.some(p => !p.show || p.show(context)));
    if (!views.includes(section) && !shown.some(s => s.name === section)) section = views[0];
    // Requests from the public intake have no member as author (0). Intake supplies their name and address.
    const cases = section === "Support" ? d.requests : section === "Closed" ? d.closed || [] : [];
    const tickets = cases.filter(r => r.author === 0).map(r => r.id).slice(0, 100);
    const outside = !features.intake || !tickets.length ? {} :
        (await api("intake-requesters", {tickets}).catch(error => { if (!bearer) throw error; return {}; })).requesters || {};
    const requester = r => r.author !== 0 ? name(r.author) :
        outside[r.id] ? outside[r.id].name + " · " + outside[r.id].email : "External requester";
    let next;
    if (section === "Sign-ins") {
        const result=await api("logins");
        next=[["Account","Signed in","Expires","Session","Action"],
            (result.logins||[]).filter(s=>!portal || s.member===d.me).map(s=>[
                name(s.member),when(s.started),when(s.expires),s.current?"This browser":(s.computer?"Computer for unattended support · ":"")+s.id.slice(-6),
                s.current?"—":[action("Sign out","terminate",s.id)]]),
            "Signing out a session withdraws its screen shares and invitations. A computer that is signed out no longer answers for unattended support until its person signs in there again. Shows up to 1,000 recent sign-ins."];
    }
    if (section === "Sessions") next = [
        ["Host","Recipient","State","Expires","Action"],
        d.sessions.map(s => [name(s.host), s.viewer ? name(s.viewer) : "Browser guest", s.state, when(s.until), [action("End session","end",s.id)]]),
        "Ending a session withdraws its authorization. Refresh to check changes."
    ];
    if (section === "Members") next = [
        ["Name","Group","Role","Authenticator","Last check-in","Expires"],
        d.members.map(m => [m.name,m.team,(m.profile||m.role)+(m.scim?" · SCIM":""),m.mfa?"Enabled":"Off",when(m.seen),when(m.expires)]),
        "Use Members in the desktop app to issue, edit, rotate or revoke keys."
    ];
    if (section === "Devices") {
        const result = await api("devices");
        next = [["Device","Owner","System","Version","Threads","Screens","Check-in","Health","Action"],
            (result.devices || []).map(r => [r.name,name(r.owner),r.platform+" · "+r.arch,r.version,r.cores,r.screens,
                r.recent?"Recent":"Stale · "+when(r.seen),r.health?
                    (r.health.lowSpace?"Low disk space · ":"")+r.health.freeMiB+" / "+r.health.totalMiB+" MiB free · "+
                    r.health.edition+" · Qt "+r.health.qt+" · Kernel "+r.health.kernel+" · "+when(r.health.at):"—",
                [action("Remove listing","forget",r.id)]]),
            "Self-reported devices. Recent indicates a check-in within 150 seconds. Device limit "+(result.quota||1000)+"."];
    }
    const mine = r => !portal || r.author === d.me;
    if (section === "Support") next = [
        ["Opened","Requester","Topic","Assigned","Actions","Priority","Reply target","Booking"],
        d.requests.filter(mine).map(r => [when(r.at),requester(r),r.subject,name(r.assigned),[
            ...(portal || members.has(r.assigned)?[]:[action("Assign to me","take",r.id)]),
            discuss(r,d.me),action("Close request","close",r.id)
        ],r.priority,r.responded?"Responded":(r.overdue?"Overdue · ":"")+when(r.due),when(r.appointment)+(r.bookings?.length>1?" · "+r.bookings.length+" booked":"")]),
        "Latest 100 open requests. Appointment times are local. Refresh to check for changes."
    ];
    if (section === "Closed") next = [
        ["Resolved","Requester","Topic","Assigned","Rating","Action"],
        (d.closed||[]).filter(mine).map(r=>[when(r.resolved),requester(r),r.subject,name(r.assigned),
            r.rating ? r.rating+" / 5" : "—",[discuss(r,d.me)]]),
        "Latest 100 closed requests. Requesters can leave one rating per case."
    ];
    if (section === "Policy") {
        const flags = ["Chat","Clipboard text and images","Files and PDF printing","Whiteboard and live marks","Recording","Control","Audio","Microphones","Camera assistance"];
        next = [["Rule","Value"], [
            ["Allowed tools",flags.filter((_,i) => policy.allow & (1 << i)).join(", ") || "View only"],
            ["Watermark",policy.watermark?"Required":"Optional"], ["Connection",policy.lan?"Same network only":"Automatic"],
            ["Hours (UTC)",policy.start + ":00 – " + policy.end + ":00"], ["Maximum displays",policy.displays],
            ["Session length",policy.duration + " min"], ["Idle timeout",policy.idle ? policy.idle + " min" : "Off"],
            ["Fresh code to connect",d.stepUp?"Required":"Off"], ["Seats",members.size+" / "+(d.seats||1000)],
            ["Concurrent shares",d.sessions.length+" / "+(d.concurrency||1000)]
        ], "Workspace owners can update this policy in the desktop app."];
    }
    if (section === "Usage") {
        const usage = await api("usage",{days:30});
        next = [["Host","Approvals","Viewers","Seconds","With control","Peak displays"],
            usage.rows.map(r => [r.name,r.approvals,r.viewers,r.seconds,r.control,r.screens]),
            "Last 30 days. Time estimates run from approval through the last authorization check."];
    }
    if (section === "Audit") {
        const audit = await api("audit");
        next = [["When","Actor","Event","Details"],audit.events.map(e => [when(e.at),e.actor,e.action,e.detail]),
            "Latest 500 events. Times are local to this browser."];
    }
    const extra = shown.find(s => s.name === section);
    const parts = extra ? extra.parts.filter(p => !p.show || p.show(context)) : [];
    const chosen = parts.find(p => p.name === (view ?? (section === active ? part : ""))) || parts[0];
    if (section !== active || (chosen?.name || "") !== part) $("query").value = $("held").value = "";
    if (chosen) next = await chosen.load(context);
    if (filter !== undefined || section !== active) $("search").value = filter || "";
    active = section;
    part = chosen?.name || "";
    dismiss();
    $("newcase").hidden = !portal || section !== "Support" || d.supportEnabled===false;
    $("counts").hidden = portal;
    current = next;
    $("entry").hidden = true;
    $("account").hidden = $("dashboard").hidden = false;
    $("title").textContent = d.title;
    $("actor").textContent = me.name + " · " + me.role;
    $("department").textContent = d.department ? "Department: " + d.department : "";
    $("department").hidden = !d.department;
    $("section").textContent = active;
    $("search").placeholder = "Filter "+active.toLowerCase();
    $("counts").replaceChildren();
    if (!portal) for (const [label,count,target,filter=""] of [
        ["Members",members.size,"Members"],
        ["Invitations",d.sessions.filter(s=>s.state==="waiting").length,"Sessions","waiting"],
        ["Approved",d.sessions.filter(s=>s.state==="approved").length,"Sessions","approved"],
        ["Open requests",d.requests.length,"Support"]
    ]) {
        const block = element("button");
        block.setAttribute("aria-label",label+" "+count+". Open "+target);
        block.onclick = () => task(() => refresh(target,filter));
        block.append(element("span",label),element("strong",count));
        $("counts").append(block);
    }
    tabs([...views, ...shown.map(s => s.name)]);
    $("parts").replaceChildren(...(parts.length > 1 ? parts.map(p => {
        const tab = element("button", p.name);
        tab.setAttribute("aria-pressed", String(p === chosen));
        tab.onclick = () => task(() => refresh(section, "", p.name));
        return tab;
    }) : []));
    $("parts").hidden = parts.length < 2;
    $("lookup").hidden = !chosen?.search;
    $("query").placeholder = chosen?.search || "";
    $("held").hidden = !chosen?.held;
    document.querySelectorAll("nav button").forEach(b => b.setAttribute("aria-pressed",String(b.textContent===section)));
    draw();
}
tabs(views);
$("login").onsubmit = event => {
    event.preventDefault();
    task(async () => {
        const key = $("key").value, code = $("otp").value;
        $("login").reset();
        if (!window.isSecureContext) throw Error("Use the team’s HTTPS address.");
        try {
            bearer = (await api("login",{code},key)).session;
            await refresh();
        } catch (error) { reset(); throw error; }
    });
};
$("back").onclick = dismiss;
$("lookup").onsubmit = event => {
    event.preventDefault();
    task(() => refresh());
};
// The summary is shown to this reader only, marked as generated text, and never posted. Model calls can take a minute.
$("summarize").onclick = () => task(async () => {
    const record = opened?.record;
    if (!record) return;
    const result = await api("assistant-summary", {id:record.id}, bearer, 70000);
    if (opened?.record !== record) return;
    $("generated").textContent = "Generated summary" + (result.model ? " · " + result.model : "") + " · not posted";
    $("digest").textContent = result.summary || "The assistant returned no text.";
    $("summary").hidden = false;
});
$("highlights").onclick = () => { if (opened) showReplies(!opened.short); };
$("submitcase").onsubmit = event => {
    event.preventDefault();
    task(async () => {
        await api("request",{subject:$("subject").value,priority:$("priority").value});
        $("subject").value = "";
        await refresh("Support");
    });
};
$("post").onsubmit = event => {
    event.preventDefault();
    task(async () => {
        const {record,me} = opened;
        await api("reply",{id:record.id,message:$("message").value});
        $("message").value = "";
        await conversation(record,me);
    });
};
$("survey").onsubmit = event => {
    event.preventDefault();
    task(async () => {
        await api("survey",{id:opened.record.id,rating:Number($("rating").value)});
        await refresh("Closed");
    });
};
$("search").oninput = () => { if (current) draw(); };
$("refresh").onclick = () => task(() => refresh());
$("logout").onclick = () => task(async () => {
    const token = bearer;
    reset();
    await api("logout",{},token);
});
window.addEventListener("pagehide", reset);
