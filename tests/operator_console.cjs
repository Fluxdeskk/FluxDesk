// No browser or network. Drive the operator console with synthetic provider
// responses and a small in-memory model of the elements in operator.html.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const {runInNewContext} = require("node:vm");
const script = fs.readFileSync(path.join(__dirname, "../team/operator.js"), "utf8");
const page = fs.readFileSync(path.join(__dirname, "../team/operator.html"), "utf8");
assert.ok(!/<script>|<style|style=|\son[a-z]+=/i.test(page), "The page keeps scripts and styles in files for its CSP.");
class Element {
    constructor(tag, text = "") { this.tag = tag; this.textContent = text; this.children = []; this.value = ""; }
    append(...children) { this.children.push(...children); }
    replaceChildren(...children) { this.children = children; }
    setAttribute(key, value) { this[key] = value; }
    reset() { ids.key.value = ids.otp.value = ""; }
}
const ids = Object.fromEntries(Array.from(page.matchAll(/id="([^"]+)"/g), m => [m[1], new Element(m[1])]));
const nav = new Element("nav"), table = new Element("table");
const document = {
    getElementById: id => ids[id], createElement: type => new Element(type),
    querySelector: key => ({nav, table})[key], querySelectorAll: key => key === "nav button" ? nav.children : []
};
const requests = [];
let inspection = null, minutes = 15, failure = null;
const tenants = () => [
    {slug:"alpha", title:"<b>Alpha</b>", origin:"https://alpha.desk.test", suspended:false, seats:10, devices:20, concurrency:5,
     seatsUsed:3, devicesEnrolled:2, approvals30d:7, activeShares:1, openRequests:2, lastActivity:1000},
    {slug:"beta", title:"Beta", origin:"https://beta.desk.test", suspended:true, seats:5, devices:5, concurrency:5,
     seatsUsed:1, devicesEnrolled:0, approvals30d:0, activeShares:0, openRequests:0, lastActivity:0},
    {slug:"gamma", title:"Gamma", origin:"https://gamma.desk.test", suspended:false, seats:5, devices:5, concurrency:5,
     seatsUsed:0, devicesEnrolled:0, approvals30d:0, activeShares:0, openRequests:0, lastActivity:0, unavailable:true}];
const answers = {
    login: () => ({session:"token"}),
    tenants: () => ({title:"Hosting", operator:"Ops", inspectMinutes:minutes, inspection, tenants:tenants()}),
    events: () => ({events:[{id:1, at:1000, actor:"Ops", action:"tenant created", detail:"alpha · Alpha"}]}),
    "tenant-inspect": body => (inspection = {slug:body.slug, until:5000}),
    "tenant-inspect-end": () => { inspection = null; return {}; },
    "tenant-support": () => ({slug:"alpha", until:5000, items:[{id:7, opened:1000, requester:"Owner", subject:"Printer jam",
        assigned:null, priority:"High", due:2000, overdue:true, responded:false}]}),
    "tenant-devices": () => ({slug:"alpha", until:5000, items:[{id:3, name:"Laptop", owner:"Owner", platform:"macOS", arch:"arm64",
        version:"1.0.0", seen:1000, recent:false}]})
};
const fetch = async (url, options) => {
    assert.equal(options.redirect, "error");
    assert.equal(options.credentials, "omit");
    assert.ok(url.startsWith("/provider/v1/"));
    const method = url.slice(13), body = JSON.parse(options.body);
    assert.equal(options.headers.Authorization, "Bearer " + (method === "login" ? "key" : "token"));
    requests.push([method, body]);
    if (failure) return {ok:false, status:failure, json:async () => ({error:"Provider session expired. Sign in again."})};
    return {ok:true, status:200, json:async () => (answers[method] || (() => ({})))(body)};
};
let answer = "Ticket 42", confirmed = true;
runInNewContext(script, {document, fetch, AbortSignal, window:{isSecureContext:true, addEventListener() {}},
                         confirm:() => confirmed, prompt:() => answer});
const flush = () => new Promise(resolve => setImmediate(resolve));
const last = method => requests.filter(([m]) => m === method).at(-1)?.[1];
const cell = (row, col) => table.children[row].children[col];
const tab = label => nav.children.find(t => t.textContent === label);
const shown = () => nav.children.map(t => t.textContent);
(async () => {
    ids.key.value = "key";
    ids.login.onsubmit({preventDefault() {}});
    await flush();
    assert.equal(ids.dashboard.hidden, false);
    assert.equal(ids.entry.hidden, true);
    assert.equal(ids.key.value, "");
    assert.equal(ids.title.textContent, "Hosting");
    assert.equal(ids.actor.textContent, "Ops · operator");
    assert.deepEqual(shown(), ["Workspaces", "Audit"]);
    assert.equal(table.children.length, 4);
    assert.equal(cell(1, 0).textContent, "<b>Alpha</b> · alpha");
    assert.deepEqual([1, 2, 3].map(r => cell(r, 2).textContent), ["Active", "Suspended", "Unavailable"]);
    assert.deepEqual([cell(1, 3).textContent, cell(1, 5).textContent, cell(1, 7).textContent], ["3 / 10", "1 / 5", 2]);
    assert.deepEqual(ids.counts.children.map(c => c.children[1].textContent), [3, 1, 4, 2]);
    assert.deepEqual([1, 2, 3].map(r => cell(r, 9).children.map(b => b.textContent)),
        [["Suspend", "Limits", "Inspect"], ["Resume", "Limits", "Inspect"], ["Suspend", "Limits"]]);
    // Suspension asks first. A refusal sends nothing.
    confirmed = false;
    await cell(1, 9).children[0].onclick();
    assert.equal(last("tenant-suspend"), undefined);
    confirmed = true;
    await cell(1, 9).children[0].onclick();
    assert.deepEqual(last("tenant-suspend"), {slug:"alpha", suspended:true});
    await cell(2, 9).children[0].onclick();
    assert.deepEqual(last("tenant-suspend"), {slug:"beta", suspended:false});
    // Limits open an editor with the current values and send numbers.
    await cell(1, 9).children[1].onclick();
    assert.equal(ids.limits.hidden, false);
    assert.equal(ids.editing.textContent, "Limits for <b>Alpha</b>");
    assert.deepEqual([ids.seats.value, ids.devices.value, ids.concurrency.value], [10, 20, 5]);
    ids.seats.value = "12";
    ids.edit.onsubmit({preventDefault() {}});
    await flush();
    assert.deepEqual(last("tenant-limits"), {slug:"alpha", seats:12, devices:20, concurrency:5});
    assert.equal(ids.limits.hidden, true);
    await cell(2, 9).children[1].onclick();
    ids.cancel.onclick();
    assert.equal(ids.limits.hidden, true);
    // An inspection needs a reason and adds read-only views of one workspace.
    answer = null;
    await cell(1, 9).children[2].onclick();
    assert.equal(last("tenant-inspect"), undefined);
    answer = "   ";
    await cell(1, 9).children[2].onclick();
    assert.equal(ids.notice.textContent, "A reason is required.");
    answer = " Ticket 42 ";
    await cell(1, 9).children[2].onclick();
    assert.deepEqual(last("tenant-inspect"), {slug:"alpha", reason:"Ticket 42"});
    assert.deepEqual(shown(), ["Workspaces", "Audit", "Support queue", "Devices"]);
    assert.equal(ids.section.textContent, "Support queue");
    assert.equal(ids.inspection.hidden, false);
    assert.match(ids.inspecting.textContent, /^Inspecting alpha until /);
    assert.deepEqual(last("tenant-support"), {slug:"alpha"});
    assert.deepEqual([cell(1, 1).textContent, cell(1, 2).textContent, cell(1, 3).textContent], ["Owner", "Printer jam", "Unassigned"]);
    assert.match(cell(1, 5).textContent, /^Overdue · /);
    assert.equal(tab("Support queue")["aria-pressed"], "true");
    await tab("Devices").onclick();
    assert.deepEqual(last("tenant-devices"), {slug:"alpha"});
    assert.deepEqual([cell(1, 0).textContent, cell(1, 1).textContent, cell(1, 2).textContent], ["Laptop", "Owner", "macOS · arm64"]);
    assert.match(cell(1, 4).textContent, /^Stale · /);
    ids.search.value = "nothing";
    ids.search.oninput();
    assert.equal(table.children.length, 1);
    assert.equal(ids.empty.hidden, false);
    await ids.end.onclick();
    assert.deepEqual(last("tenant-inspect-end"), {slug:"alpha"});
    assert.deepEqual(shown(), ["Workspaces", "Audit"]);
    assert.equal(ids.section.textContent, "Workspaces");
    assert.equal(ids.inspection.hidden, true);
    assert.equal(ids.search.value, "");
    // An expired inspection drops its views on the next refresh.
    inspection = {slug:"alpha", until:5000};
    await ids.refresh.onclick();
    await tab("Devices").onclick();
    inspection = null;
    await ids.refresh.onclick();
    assert.equal(ids.section.textContent, "Workspaces");
    await tab("Audit").onclick();
    assert.deepEqual([cell(1, 1).textContent, cell(1, 2).textContent], ["Ops", "tenant created"]);
    // Inspection stays hidden when the provider turned it off.
    minutes = 0;
    await tab("Workspaces").onclick();
    assert.deepEqual(cell(1, 9).children.map(b => b.textContent), ["Suspend", "Limits"]);
    // An expired operator session returns to sign-in.
    failure = 401;
    await ids.refresh.onclick();
    assert.equal(ids.entry.hidden, false);
    assert.equal(ids.dashboard.hidden, true);
    assert.equal(table.children.length, 0);
    assert.match(ids.notice.textContent, /expired/);
    failure = null;
    ids.key.value = "key";
    ids.login.onsubmit({preventDefault() {}});
    await flush();
    await ids.logout.onclick();
    assert.equal(requests.at(-1)[0], "logout");
    assert.equal(ids.dashboard.hidden, true);
    assert.deepEqual(shown(), ["Workspaces", "Audit"]);
    console.log("Operator console: tenants, suspension, limits, inspection views, audit, expiry and sign-out passed");
})().catch(error => { console.error(error); process.exitCode = 1; });
