"use strict";
// Provider operators manage hosted workspaces here. An inspection adds one workspace's
// support queue and devices, read-only, until it ends or expires.
const $ = id => document.getElementById(id);
const base = ["Workspaces", "Audit"], inspection = ["Support queue", "Devices"];
let bearer = "", active = base[0], busy = false, current, editing = "", inspected = null;

function element(type, text) {
    const node = document.createElement(type);
    if (text !== undefined) node.textContent = text;
    return node;
}
async function api(method, body = {}, token = bearer) {
    const response = await fetch("/provider/v1/" + method, {
        method: "POST", credentials: "omit", redirect: "error", cache: "no-store",
        headers: {Authorization: "Bearer " + token, "Content-Type": "application/json"},
        body: JSON.stringify(body), signal: AbortSignal.timeout(8000)
    });
    const data = await response.json();
    if (!response.ok) {
        if (response.status === 401) reset();
        throw Error(data.error || "Provider unavailable.");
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
    bearer = "";
    current = undefined;
    active = base[0];
    editing = "";
    inspected = null;
    $("entry").hidden = false;
    $("dashboard").hidden = $("account").hidden = $("limits").hidden = $("inspection").hidden = true;
    $("search").value = "";
    $("login").reset();
    document.querySelector("table").replaceChildren();
    for (const id of ["counts","title","actor","caption","editing","inspecting"]) $(id).replaceChildren();
    tabs(base);
}
function when(stamp) { return stamp ? new Date(stamp * 1000).toLocaleString() : "—"; }
function command(label, run) {
    const button = element("button", label);
    button.onclick = () => task(run);
    return button;
}
const state = t => t.unavailable ? "Unavailable" : t.suspended ? "Suspended" : "Active";
function actions(t, minutes) {
    return [
        command(t.suspended ? "Resume" : "Suspend", async () => {
            if (!confirm(t.suspended ? "Resume " + t.title + "?" : "Suspend " + t.title + "? This ends its shares and sign-ins.")) return;
            await api("tenant-suspend", {slug:t.slug, suspended:!t.suspended});
            await refresh();
        }),
        command("Limits", async () => {
            editing = t.slug;
            $("editing").textContent = "Limits for " + t.title;
            $("seats").value = t.seats;
            $("devices").value = t.devices;
            $("concurrency").value = t.concurrency;
            $("limits").hidden = false;
        }),
        ...(minutes && !t.unavailable ? [command("Inspect", async () => {
            const reason = prompt("Why do you need to see the support queue and devices of " + t.title + "? Its administrators can read this in their audit log.");
            if (reason === null) return;
            if (!reason.trim()) throw Error("A reason is required.");
            await api("tenant-inspect", {slug:t.slug, reason:reason.trim()});
            await refresh("Support queue");
        })] : [])
    ];
}
function tabs(names) {
    const nav = document.querySelector("nav");
    if (nav.children.length === names.length && names.every((name, i) => nav.children[i].textContent === name)) return;
    nav.replaceChildren(...names.map(name => {
        const tab = element("button", name);
        tab.onclick = () => task(() => refresh(name));
        return tab;
    }));
}
function draw() {
    const [headers, records, note] = current;
    const terms = $("search").value.trim().toLowerCase().split(/\s+/);
    const table = document.querySelector("table");
    const top = element("tr");
    for (const text of headers) top.append(element("th", text));
    table.replaceChildren(top);
    let count = 0;
    for (const values of records) {
        const text = values.filter(v => !Array.isArray(v)).join(" ").toLowerCase();
        if (!terms.every(term => text.includes(term))) continue;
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
    $("empty").textContent = $("search").value.trim() ? "No matches. Try another term or clear the filter." : "No records in this section yet.";
    $("empty").hidden = count > 0;
}
async function refresh(section = active) {
    const data = await api("tenants");
    const open = inspected = data.inspection;
    const sections = [...base, ...(open ? inspection : [])];
    if (!sections.includes(section)) section = base[0];
    let next;
    if (section === "Workspaces") next = [
        ["Workspace","Address","Status","Members","Devices","Shares","Approvals (30 days)","Open requests","Last activity","Actions"],
        data.tenants.map(t => [t.title + " · " + t.slug, t.origin, state(t), t.seatsUsed + " / " + t.seats, t.devicesEnrolled + " / " + t.devices,
            t.activeShares + " / " + t.concurrency, t.approvals30d, t.openRequests, when(t.lastActivity), actions(t, data.inspectMinutes)]),
        "Counts come from each workspace's database. Shares count only workspaces opened since the provider started."
    ];
    if (section === "Audit") {
        const {events} = await api("events");
        next = [["When","Operator","Event","Details"], events.map(e => [when(e.at), e.actor, e.action, e.detail]),
            "Latest 500 provider events. Times are local to this browser."];
    }
    if (section === "Support queue") {
        const {items} = await api("tenant-support", {slug:open.slug});
        next = [["Opened","Requester","Topic","Assigned","Priority","Reply target"], items.map(r => [when(r.opened), r.requester, r.subject,
            r.assigned || "Unassigned", r.priority, r.responded ? "Responded" : (r.overdue ? "Overdue · " : "") + when(r.due)]),
            "Latest 100 open requests. Conversations and the addresses of public requesters stay private."];
    }
    if (section === "Devices") {
        const {items} = await api("tenant-devices", {slug:open.slug});
        next = [["Device","Owner","System","Version","Check-in"], items.map(d => [d.name, d.owner || "—", d.platform + " · " + d.arch, d.version,
            d.recent ? "Recent" : "Stale · " + when(d.seen)]), "Enrolled devices, latest check-in first."];
    }
    if (section !== active) $("search").value = "";
    active = section;
    current = next;
    $("entry").hidden = true;
    $("account").hidden = $("dashboard").hidden = false;
    $("title").textContent = data.title;
    $("actor").textContent = data.operator + " · operator";
    $("inspection").hidden = !open;
    $("inspecting").textContent = open ? "Inspecting " + open.slug + " until " + when(open.until) : "";
    $("section").textContent = active;
    $("search").placeholder = "Filter " + active.toLowerCase();
    $("counts").replaceChildren();
    for (const [label, value] of [["Workspaces", data.tenants.length], ["Suspended", data.tenants.filter(t => t.suspended).length],
        ["Members", data.tenants.reduce((sum, t) => sum + t.seatsUsed, 0)], ["Open requests", data.tenants.reduce((sum, t) => sum + t.openRequests, 0)]]) {
        const block = element("div");
        block.append(element("span", label), element("strong", value));
        $("counts").append(block);
    }
    tabs(sections);
    document.querySelectorAll("nav button").forEach(b => b.setAttribute("aria-pressed", String(b.textContent === active)));
    draw();
}
tabs(base);
$("login").onsubmit = event => {
    event.preventDefault();
    task(async () => {
        const key = $("key").value, code = $("otp").value;
        $("login").reset();
        if (!window.isSecureContext) throw Error("Use the provider's HTTPS address.");
        try {
            bearer = (await api("login", {code}, key)).session;
            await refresh();
        } catch (error) { reset(); throw error; }
    });
};
$("edit").onsubmit = event => {
    event.preventDefault();
    task(async () => {
        await api("tenant-limits", {slug:editing, seats:Number($("seats").value), devices:Number($("devices").value),
            concurrency:Number($("concurrency").value)});
        $("limits").hidden = true;
        await refresh();
    });
};
$("cancel").onclick = () => { $("limits").hidden = true; };
$("end").onclick = () => task(async () => {
    if (inspected) await api("tenant-inspect-end", {slug:inspected.slug});
    await refresh("Workspaces");
});
$("search").oninput = () => { if (current) draw(); };
$("refresh").onclick = () => task(() => refresh());
$("logout").onclick = () => task(async () => {
    const token = bearer;
    reset();
    await api("logout", {}, token);
});
window.addEventListener("pagehide", reset);
