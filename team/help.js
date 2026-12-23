"use strict";
const $ = id => document.getElementById(id);
const embedded = new URLSearchParams(location.search).get("embed") === "1";
let ticket, token, pending, busy = false;

function element(type, text) {
    const node = document.createElement(type);
    if (text !== undefined) node.textContent = text;
    return node;
}
function show(id) {
    for (const section of ["request","confirm","ticket"]) $(section).hidden = section !== id;
}
function when(stamp) { return new Date(stamp * 1000).toLocaleString(); }
async function call(path, body) {
    const response = await fetch("/public/v1/" + path, {
        method: body ? "POST" : "GET", credentials: "omit", cache: "no-store", redirect: "error",
        headers: body ? {"Content-Type": "application/json"} : {}, body: body ? JSON.stringify(body) : undefined,
        signal: AbortSignal.timeout(15000)
    });
    const data = await response.json().catch(() => ({}));
    if (!response.ok) throw Error(data.error || "Support is unavailable. Try again later.");
    return data;
}
async function task(work) {
    if (busy) return;
    busy = true;
    $("notice").textContent = "";
    document.querySelectorAll("button").forEach(b => b.disabled = true);
    try { await work(); }
    catch (error) { $("notice").textContent = error.message; }
    finally {
        busy = false;
        document.querySelectorAll("button").forEach(b => b.disabled = false);
    }
}
function zeros(bytes) {
    let bits = 0;
    for (const value of bytes) {
        if (value) return bits + Math.clz32(value) - 24;
        bits += 8;
    }
    return bits;
}
// Find a nonce whose SHA-256 with the server's challenge starts with enough zero bits.
async function solve(challenge, bits) {
    const encoder = new TextEncoder();
    for (let base = 0; base < 1 << 26; base += 512) {
        const work = [];
        for (let i = 0; i < 512; i++) work.push(crypto.subtle.digest("SHA-256", encoder.encode(challenge + ":" + (base + i))));
        const hashes = await Promise.all(work);
        for (let i = 0; i < hashes.length; i++) if (zeros(new Uint8Array(hashes[i])) >= bits) return String(base + i);
    }
    throw Error("Could not prepare the request. Try again.");
}
async function load() {
    const data = await call("thread", {ticket, token});
    $("number").textContent = "REQUEST #" + data.ticket;
    $("topic").textContent = data.subject;
    const visits = data.bookings.length ? " · Appointments: " + data.bookings.map(when).join(", ") : "";
    $("state").textContent = (data.closed ? "Resolved" : "Open") + " · " + data.priority + " priority · Opened " +
        when(data.opened) + visits;
    $("link").value = location.origin + location.pathname + "#ticket=" + data.ticket + "&token=" + token;
    const list = $("thread");
    list.replaceChildren();
    for (const reply of data.replies) {
        const item = element("li");
        if (!reply.staff) item.className = "mine";
        item.append(element("small", reply.name + " · " + when(reply.stamp)), element("p", reply.message));
        list.append(item);
    }
    if (!data.replies.length) list.append(element("li", "No replies yet."));
    list.scrollTop = list.scrollHeight;
    $("reply").hidden = data.closed;
    $("rate").hidden = !data.closed || data.rated;
    show("ticket");
}
function open(id, bearer) {
    ticket = id;
    token = bearer;
    return load();
}

if (embedded) {
    document.documentElement.classList.add("embed");
    $("close").hidden = false;
    $("close").onclick = () => window.parent.postMessage("fluxdesk:close", "*");
}
const saved = /^ticket=([1-9][0-9]{0,9})&token=([\w-]{43})$/.exec(location.hash.slice(1));
history.replaceState(null, "", location.pathname + location.search);
if (saved) task(() => open(Number(saved[1]), saved[2]));

$("ask").onsubmit = event => {
    event.preventDefault();
    task(async () => {
        if (!window.isSecureContext || !crypto.subtle) throw Error("Open this page at the team's HTTPS address.");
        $("notice").textContent = "Preparing your request…";
        const puzzle = await call("challenge");
        const nonce = await solve(puzzle.challenge, puzzle.bits);
        const result = await call("request", {
            name: $("name").value, email: $("email").value, subject: $("subject").value, message: $("message").value,
            priority: $("priority").value, website: $("website").value, challenge: puzzle.challenge, nonce
        });
        $("ask").reset();
        $("notice").textContent = "";
        if (result.pending) {
            pending = result.pending;
            token = result.token;
            show("confirm");
            $("code").focus();
        } else {
            await open(result.ticket, result.token);
        }
    });
};
$("verify").onsubmit = event => {
    event.preventDefault();
    task(async () => {
        const result = await call("confirm", {pending, token, code: $("code").value});
        $("verify").reset();
        await open(result.ticket, token);
    });
};
$("reply").onsubmit = event => {
    event.preventDefault();
    task(async () => {
        await call("reply", {ticket, token, message: $("answer").value});
        $("answer").value = "";
        await load();
    });
};
$("rate").onsubmit = event => {
    event.preventDefault();
    task(async () => {
        await call("survey", {ticket, token, rating: Number($("rating").value), comment: $("comment").value});
        await load();
    });
};
$("refresh").onclick = () => task(load);
$("copy").onclick = () => task(async () => {
    await navigator.clipboard.writeText($("link").value);
    $("notice").textContent = "Link copied. Keep it private.";
});
