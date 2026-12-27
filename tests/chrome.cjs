// Real headless Chrome against the reference workspace on loopback: the browser guest page
// with a host whose frames, sound, file checks and input checks come from FluxDesk's own
// code in FluxBrowserCheck, the console's recording player, and every page under team/,
// each watched for console errors, uncaught exceptions and CSP violations. Chrome gets a fresh
// temporary profile and opens only http://127.0.0.1. Its input reaches recorders, never the
// desktop. Exits 77 when neither Chrome nor Chromium is installed.
"use strict";
const assert = require("node:assert/strict");
const {execFileSync, spawn} = require("node:child_process");
const {createHash} = require("node:crypto");
const fs = require("node:fs");
const http = require("node:http");
const {tmpdir} = require("node:os");
const {basename, join} = require("node:path");
const {once} = require("node:events");
const {find, Browser, pause} = require("./devtools.cjs");

const [python, tool] = process.argv.slice(2);
const chrome = find();
if (!chrome) {
    console.log("Chrome or Chromium is not installed. Set CHROME_PATH to run the real browser checks.");
    process.exit(77);
}
if (!python || !tool) {
    console.error("Usage: node chrome.cjs PYTHON FluxBrowserCheck");
    process.exit(2);
}
const CLIPBOARD = 2, FILES = 4, CONTROL = 32, SOUND = 64;
const SHIFT = 8, META = 4;
const DAMAGED = "This recording is damaged or in a form the player does not support. Download it instead.";
const team = join(__dirname, "../team");
const root = fs.mkdtempSync(join(tmpdir(), "flux-chrome-"));
const clean = Object.fromEntries(Object.entries(process.env).filter(([name]) => !name.startsWith("FLUX_")));
// Synchronous helpers block the event loop, including the suite watchdog.
const helperLimits = {timeout: 30000, killSignal: "SIGKILL"};
const children = [];
const notes = new Set();
let browser, shop;

const sha256 = data => createHash("sha256").update(data).digest("hex");
async function until(check, what, timeout = 15000) {
    const end = Date.now() + timeout;
    for (;;) {
        if (await check()) return;
        if (Date.now() > end) throw Error("Timed out waiting for " + what);
        await pause(40);
    }
}
function native(args, input) {
    return execFileSync(tool, args, {...helperLimits, input, encoding: "utf8", stdio: "pipe", env: {...clean, QT_QPA_PLATFORM: "offscreen"}}).trim();
}
async function serve(script, args, env) {
    const child = spawn(python, ["-B", join(team, script), ...args], {env: {...clean, ...env}, stdio: ["ignore", "pipe", "inherit"]});
    children.push(child);
    let output = "";
    const address = await new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(Error(script + " did not start")), 20000);
        child.stdout.on("data", data => {
            output += data;
            const found = / at (127\.0\.0\.1:\d+)/.exec(output);
            if (found) { clearTimeout(timer); resolve(found[1]); }
        });
        child.once("exit", code => { clearTimeout(timer); reject(Error(script + " exited with " + code)); });
    });
    return "http://" + address;
}
async function workspace(name, env) {
    const args = ["--db", join(root, name + ".sqlite")];
    const owner = execFileSync(python, ["-B", join(team, "service.py"), ...args, "--init", "Browser checks"],
                               {...helperLimits, env: {...clean, ...env}, encoding: "utf8"}).trim();
    return {owner, origin: await serve("service.py", [...args, "--port", "0"], env)};
}
async function request(url, token, body = {}) {
    const response = await fetch(url, {method: "POST", body: JSON.stringify(body),
        headers: {"Content-Type": "application/json", Authorization: "Bearer " + token}});
    return {status: response.status, data: await response.json()};
}
async function post(origin, token, method, body = {}, status = 200) {
    const answer = await request(origin + "/v1/" + method, token, body);
    assert.equal(answer.status, status, method + " answered " + JSON.stringify(answer.data));
    return answer.data;
}
const text = (page, id) => page.evaluate(id => document.getElementById(id).textContent, id);
const near = (actual, expected, tolerance = 14) => actual.every((v, i) => Math.abs(v - expected[i]) <= tolerance);
function healthy(page, what) {
    for (const note of page.notes) notes.add(what + ": " + note);
    assert.deepEqual(page.problems, [], what + " reported problems");
}
// The state of the next download Chrome ends, saved where Browser.setDownloadBehavior said.
function downloaded(timeout = 15000) {
    return new Promise((resolve, reject) => {
        const timer = setTimeout(() => { off(); reject(Error("Timed out waiting for a download")); }, timeout);
        const off = browser.on("Browser.downloadProgress", progress => {
            if (progress.state === "inProgress") return;
            clearTimeout(timer);
            off();
            resolve(progress.state);
        });
    });
}
// The page's own Web Audio graph as DevTools sees it: every state of its contexts and the buffers it plays.
async function listen(page) {
    const sound = {states: new Set(), sources: 0};
    page.on("WebAudio.contextCreated", ({context}) => sound.states.add(context.contextState));
    page.on("WebAudio.contextChanged", ({context}) => sound.states.add(context.contextState));
    page.on("WebAudio.audioNodeCreated", ({node}) => { if (node.nodeType.startsWith("AudioBufferSource")) sound.sources++; });
    await page.send("WebAudio.enable");
    return sound;
}

// The host's side of a browser share as BrowserShare runs it: one request at a time and a poll
// about every 100 ms, which keeps the share alive and collects input, uploads and listening.
function host(origin, session, id) {
    const seen = {state: "", code: "", allow: 0, input: [], incoming: [], listen: "", outgoing: null, failure: null};
    let chain = Promise.resolve(), polling = true;
    function act(method, body = {}, status = 200) {
        const result = chain.then(() => post(origin, session, method, {id, ...body}, status));
        chain = result.then(r => {
            if (status !== 200) return;
            Object.assign(seen, {state: r.state, code: r.code, allow: r.allow});
            if (r.input) seen.input.push(...r.input);
            if (r.incoming) seen.incoming.push(r.incoming);
            if ("listen" in r) seen.listen = r.listen;
            if ("outgoing" in r) seen.outgoing = r.outgoing;
        }, () => {});
        return result;
    }
    const loop = (async () => {
        while (polling) {
            await act("web-poll").catch(error => { seen.failure ??= error; polling = false; });
            await pause(100);
        }
    })();
    const wait = (check, what, timeout) => until(() => {
        if (seen.failure) throw seen.failure;
        return check();
    }, what, timeout);
    return {seen, act, wait, async stop() { polling = false; await loop; }};
}

// The size of a canvas and colors at its pixels, read from a copy so that the page's own canvas
// stays as the page uses it.
const pixels = (page, id, points) => page.evaluate((id, points) => {
    const canvas = document.getElementById(id), copy = document.createElement("canvas");
    [copy.width, copy.height] = [canvas.width, canvas.height];
    const context = copy.getContext("2d", {willReadFrequently: true});
    context.drawImage(canvas, 0, 0);
    return [[canvas.width, canvas.height], ...points.map(([x, y]) => Array.from(context.getImageData(x, y, 1, 1).data.slice(0, 3)))];
}, id, points);
// FluxBrowserCheck --screen: four quarters whose colors turn with each frame, under the watermark.
const QUARTERS = [[214, 40, 40], [30, 170, 70], [30, 80, 220], [240, 200, 30]];
async function screen(page, number) {
    const [size, ...found] = await pixels(page, "display", [[160, 90], [480, 90], [160, 270], [480, 270], [8, 352]]);
    assert.deepEqual(size, [640, 360]);
    for (let q = 0; q < 4; q++) assert.ok(near(found[q], QUARTERS[(q + number + 3) % 4]), `frame ${number} quarter ${q}: ${found[q]}`);
    const under = QUARTERS[(2 + number + 3) % 4].map(v => v * 85 / 255);
    assert.ok(near(found[4], under, 20), `frame ${number} watermark: ${found[4]}`);
}
const KEYS = {
    KeyA: {code: "KeyA", name: "a", keyCode: 65, text: "a"}, Digit5: {code: "Digit5", name: "5", keyCode: 53, text: "5"},
    Numpad5: {code: "Numpad5", name: "5", keyCode: 101, text: "5", location: 3},
    ArrowLeft: {code: "ArrowLeft", name: "ArrowLeft", keyCode: 37}, Enter: {code: "Enter", name: "Enter", keyCode: 13, text: "\r"},
    IntlRo: {code: "IntlRo", name: "\\", keyCode: 193}, KeyK: {code: "KeyK", name: "k", keyCode: 75, text: "k"},
    MetaLeft: {code: "MetaLeft", name: "Meta", keyCode: 91, location: 1},
    ShiftLeft: {code: "ShiftLeft", name: "Shift", keyCode: 16, location: 1}};
// The Qt keys of the host's table. IntlRo has none and must not arrive.
const QT = {KeyA: 65, Digit5: 53, Numpad5: 0x20000035, ArrowLeft: 0x01000012, Enter: 0x01000004, KeyK: 75, KeyV: 86,
            ShiftLeft: 0x01000020, ControlLeft: 0x01000021, MetaLeft: 0x01000022};

async function guest(ws, received, downloads) {
    const session = (await post(ws.origin, ws.owner, "login")).session;
    const {policy} = await post(ws.origin, session, "directory");
    await post(ws.origin, session, "policy", {...policy, allow: policy.allow | CLIPBOARD | FILES | CONTROL | SOUND});
    const {id, token} = await post(ws.origin, session, "web-create");
    // The link as the dialog builds it. FluxBrowserCheck seals with this key.
    const key = Buffer.alloc(32, "z").toString("base64url");
    const {seen, act, wait, stop} = host(ws.origin, session, id);
    const page = await browser.page();
    const sound = await listen(page);
    try {
        await page.open(ws.origin + "/watch#" + id + "." + token + "." + key);
        // The fragment leaves the address bar at once and never reaches the server.
        assert.equal(await page.evaluate(() => location.href), ws.origin + "/watch");
        await page.until(() => !document.getElementById("join").disabled, "the page to accept the link");
        await page.click("#join");
        const code = await page.until(() => /^\d{6}$/.test(document.getElementById("code").textContent) &&
                                            document.getElementById("code").textContent, "the approval code");
        await wait(() => seen.state === "claimed", "the claim");
        // The host compares the code the guest reads out. Another code approves nothing.
        assert.equal(seen.code, code);
        await act("web-approve", {code: String((Number(code) + 1) % 1000000).padStart(6, "0")}, 403);
        await act("web-approve", {code});

        // Pictures: sealed by the host's own code, opened with Web Crypto and drawn on the canvas.
        const frames = [1, 2].map(n => native(["--screen", id, String(n)]));
        for (const [index, frame] of frames.entries()) {
            await act("web-frame", {seq: index + 1, frame});
            await page.until(n => seq === n, "frame " + (index + 1), 15000, index + 1);
            await screen(page, index + 1);
        }
        assert.deepEqual(await page.evaluate(() => [document.getElementById("pair").hidden, document.getElementById("mode").textContent]),
                         [true, "View only"]);

        await act("web-allow", {control: true, sound: true, files: true});
        await page.until(() => document.getElementById("mode").textContent === "Control · Sound · Files allowed" &&
            document.getElementById("display").classList.contains("control") && !document.getElementById("sound").hidden &&
            !document.getElementById("send").hidden, "the grants");

        // Control: real pointer, wheel and key events, checked by the host's GuestInput.
        const box = await page.evaluate(() => {
            const canvas = document.getElementById("display"), r = canvas.getBoundingClientRect();
            return {left: r.left, top: r.top, width: r.width, height: r.height, w: canvas.width, h: canvas.height, mac};
        });
        const point = (fx, fy) => [Math.round(box.left + fx * box.width), Math.round(box.top + fy * box.height)];
        const place = ([cx, cy], clamp) => {
            const scale = Math.min(box.width / box.w, box.height / box.h), w = box.w * scale, h = box.h * scale;
            let x = (cx - box.left - (box.width - w) / 2) / w, y = (cy - box.top - (box.height - h) / 2) / h;
            if (clamp) { x = Math.min(1, Math.max(0, x)); y = Math.min(1, Math.max(0, y)); }
            return [Math.round(x * 65535), Math.round(y * 65535)];
        };
        const [a, b, c, d, e] = [point(0.25, 0.25), point(0.5, 0.5), point(0.75, 0.4), point(0.2, 0.7), point(0.6, 0.3)];
        const outside = [Math.round(box.left + box.width + 60), c[1]];
        const left = {button: "left", buttons: 1, clickCount: 1}, right = {button: "right", buttons: 2, clickCount: 1};
        await page.mouse("mouseMoved", ...a);
        await page.mouse("mouseMoved", ...b);
        await page.mouse("mousePressed", ...b, left);
        await page.mouse("mouseMoved", ...c, {button: "left", buttons: 1});
        // Pointer capture keeps a drag beyond the picture, at its edge.
        await page.mouse("mouseMoved", ...outside, {button: "left", buttons: 1});
        await page.mouse("mouseReleased", ...outside, {...left, buttons: 0});
        await page.mouse("mouseMoved", ...d);
        await page.mouse("mousePressed", ...d, right);
        await page.mouse("mouseReleased", ...d, {...right, buttons: 0});
        await page.mouse("mouseMoved", ...e);
        await page.send("Input.dispatchMouseEvent", {type: "mouseWheel", x: e[0], y: e[1], deltaX: 0, deltaY: -100});
        for (const name of ["KeyA", "Digit5", "Numpad5", "ArrowLeft", "Enter", "IntlRo"]) {
            await page.key("keyDown", KEYS[name]);
            await page.key("keyUp", KEYS[name]);
        }
        // Command and a letter. A Mac guest sends Command as Control and lets go of the letter with Command.
        await page.key("keyDown", KEYS.MetaLeft, META);
        await page.key("keyDown", KEYS.KeyK, META);
        await page.key("keyUp", KEYS.MetaLeft);
        await page.key("keyUp", KEYS.KeyK);
        await page.key("keyDown", KEYS.ShiftLeft, SHIFT);
        // A click beside the picture takes the focus away, which lets go of every key.
        await page.click("#mode");
        const line = (kind, [x, y], code) => [kind, x, y, code].filter(v => v !== undefined).join(" ");
        const press = name => "keydown " + QT[name], release = name => "keyup " + QT[name];
        const command = box.mac ? "ControlLeft" : "MetaLeft";
        const expected = [line("move", place(b)), line("down", place(b), 1), line("move", place(outside, true)),
            line("up", place(outside, true), 1), line("move", place(d)), line("down", place(d), 2), line("up", place(d), 2),
            line("move", place(e)), line("wheel", place(e), 120),
            ...["KeyA", "Digit5", "Numpad5", "ArrowLeft", "Enter"].flatMap(name => [press(name), release(name)]),
            press(command), press("KeyK"), ...(box.mac ? [release("KeyK"), release(command)] : [release(command), release("KeyK")]),
            press("ShiftLeft"), "release"];
        let lines = [], used = -1;
        await wait(() => {
            if (seen.input.length !== used) {
                used = seen.input.length;
                lines = used ? native(["--input", id], JSON.stringify(seen.input)).split(/\r?\n/) : [];
            }
            return lines.at(-1) === "release";
        }, "the input at the host");
        // Moves in a row may be merged on the way. Only the last one matters.
        assert.deepEqual(lines.filter((l, i) => !(l.startsWith("move ") && lines[i + 1]?.startsWith("move "))), expected);
        assert.throws(() => native(["--input", id], JSON.stringify([...seen.input, seen.input[0]])), /Command failed/,
                      "the host skips a replayed batch");

        // Copied text, with events and a clipboard of the test's own. Nothing here may read or change the computer's.
        await page.evaluate(() => {
            globalThis.board = {text: "", allowed: true};
            navigator.clipboard.writeText = async text => {
                if (!board.allowed) throw Error("Not allowed");
                board.text = text;
            };
            document.execCommand = name => {
                const area = document.activeElement;
                if (name !== "copy" || area.tagName !== "TEXTAREA") return false;
                board.text = area.value.slice(area.selectionStart, area.selectionEnd);
                return true;
            };
            globalThis.combine = (letter, text) => {
                const canvas = document.getElementById("display");
                const init = {code: "Key" + letter, key: letter.toLowerCase(), keyCode: letter.charCodeAt(0), ctrlKey: !mac, metaKey: mac,
                              bubbles: true, cancelable: true};
                canvas.focus();
                if (canvas.dispatchEvent(new KeyboardEvent("keydown", init)) && text !== undefined) {
                    const clipboardData = new DataTransfer();
                    clipboardData.setData("text/plain", text);
                    document.body.dispatchEvent(new ClipboardEvent("paste", {clipboardData, bubbles: true, cancelable: true}));
                }
                canvas.dispatchEvent(new KeyboardEvent("keyup", init));
                return document.activeElement === canvas;
            };
        });
        const typed = async expected => {
            const from = lines.length;
            let next = [];
            await wait(() => {
                if (seen.input.length !== used) {
                    used = seen.input.length;
                    next = native(["--input", id], JSON.stringify(seen.input)).split(/\r?\n/).slice(from);
                }
                return next.length >= expected.length;
            }, "the paste at the host");
            assert.deepEqual(next, expected);
            lines.push(...next);
        };
        const V = [press("KeyV"), release("KeyV")];
        await act("web-clip", {seq: 1, data: native(["--clip", id, "1", "0"], "")});
        await page.until(() => clips, "the host to take part");
        await page.evaluate(() => combine("V", "Grüße 👋\r\nfrom the guest"));
        await typed(["paste 1 Grüße 👋\\nfrom the guest", ...V]);
        await act("web-clip", {seq: 2, data: native(["--clip", id, "2", "1"], "copied\nthere ü")});
        await page.until(() => board.text === "copied\nthere ü" && known === board.text, "the copied text");
        await page.evaluate(() => combine("V", "copied\nthere ü"));
        await typed(V);
        await page.evaluate(() => { board.allowed = false; });
        await act("web-clip", {seq: 3, data: native(["--clip", id, "3", "1"], "with the next key")});
        await page.until(() => waiting === "with the next key", "the text to wait");
        assert.ok(await page.evaluate(() => combine("K")));
        await page.until(() => board.text === "with the next key" && !document.querySelector("textarea") &&
                         document.activeElement.id === "display", "the copy in a key press");
        await typed([press("KeyK"), release("KeyK")]);

        // Sound starts with a click. Every buffer the page schedules is recorded on its way to Web Audio.
        await page.evaluate(() => {
            globalThis.scheduled = [];
            const next = schedule;
            schedule = buffer => {
                const samples = buffer.getChannelData(0);
                scheduled.push({rate: buffer.sampleRate, channels: buffer.numberOfChannels, length: buffer.length, first: samples[0],
                                power: Math.sqrt(samples.reduce((sum, v) => sum + v * v, 0) / samples.length)});
                globalThis.speaker = audio;
                return next(buffer);
            };
        });
        await page.click("#sound");
        await page.until(() => document.getElementById("sound").textContent === "Mute", "sound to start");
        const codec = await page.evaluate(() => codec);
        await wait(() => seen.listen === codec, "the host to see a listener");
        await act("web-sound", {seq: 1, data: native(["--sound", id, "1"])});
        await page.until(() => scheduled.length === 1, "decoded PCM");
        const [pcm] = await page.evaluate(() => scheduled);
        assert.deepEqual([pcm.rate, pcm.channels, pcm.length, Math.round(pcm.first * 32768)], [16000, 1, 3200, -993]);
        let opus = "";
        try { opus = native(["--opus", id, "2"]); } catch (error) { if (error.status !== 3) throw error; }
        if (codec === "opus" && opus) {
            await act("web-sound", {seq: 2, data: opus});
            await page.until(() => scheduled.length === 21, "20 Opus packets through WebCodecs", 10000);
            const decoded = (await page.evaluate(() => scheduled)).slice(1);
            assert.ok(decoded.every(s => s.rate === 48000 && s.channels === 2 && s.length === 480), JSON.stringify(decoded[0]));
            const power = decoded.slice(2).reduce((sum, s) => sum + s.power, 0) / (decoded.length - 2);
            assert.ok(power > 0.01 && power < 0.03, "Opus tone power " + power);
            notes.add("sound: Opus through WebCodecs AudioDecoder and 16 kHz PCM");
        } else notes.add(`sound: 16 kHz PCM. Opus was not exercised (${codec === "opus" ? "no encoder in this edition" : "no AudioDecoder"})`);
        // A shared machine can take a while to give the browser a sound device.
        await page.evaluate(() => { globalThis.began = speaker.currentTime; });
        await page.until(() => speaker.currentTime > began + 0.1, "the audio clock to run");
        assert.ok(sound.states.has("running") && sound.sources === (opus && codec === "opus" ? 21 : 1),
                  "the page's Web Audio graph: " + [...sound.states] + " " + sound.sources);
        await act("web-allow", {control: true, sound: false, files: true});
        await page.until(() => document.getElementById("sound").hidden && audio === undefined && speaker.state === "closed",
                         "sound to stop");
        await act("web-sound", {seq: 3, data: native(["--sound", id, "3"])}, 403);

        // Host to guest: offered, accepted with a click, checked against its SHA-256 and downloaded.
        await browser.send("Browser.setDownloadBehavior", {behavior: "allow", downloadPath: downloads, eventsEnabled: true});
        const offer = JSON.parse(native(["--offer", id, "1"]));
        await act("web-offer", {file: 1, size: offer.size, meta: offer.meta});
        await page.until(() => !document.getElementById("receive").hidden, "the file offer");
        assert.equal(await text(page, "transfer"), "The host offers Report ü.txt · 146 KB");
        await page.click("#receive");
        await wait(() => seen.outgoing?.file === 1 && seen.outgoing.state === "accepted", "the guest to accept");
        for (const [index, data] of offer.chunks.entries()) await act("web-chunk", {file: 1, index, data});
        await page.until(() => !document.getElementById("save").hidden, "the checked file");
        assert.equal(await text(page, "transfer"), "Received Report ü.txt. It matches its checksum.");
        const saved = downloaded();
        await page.click("#save");
        assert.equal(await saved, "completed");
        const [download] = fs.readdirSync(downloads);
        const bytes = fs.readFileSync(join(downloads, download));
        assert.equal(download.normalize("NFC"), "Report ü.txt");
        assert.equal(sha256(bytes), offer.sha256);
        assert.ok(bytes.length === 150001 && bytes.every((v, i) => v === ((i * 31 + 7) & 255)), "downloaded bytes");
        await wait(() => seen.outgoing?.state === "done", "the host to see the delivery");

        // Guest to host: chosen in the file dialog, accepted by the host, checked and saved with its code.
        const content = Buffer.from(Array.from({length: 300000}, (_, i) => (i * 13 + 5) & 255));
        const outbox = join(root, "outbox");
        fs.mkdirSync(outbox);
        fs.writeFileSync(join(outbox, "Field notes ü.txt"), content);
        await page.send("Page.setInterceptFileChooserDialog", {enabled: true});
        const chooser = page.waitFor("Page.fileChooserOpened");
        await page.click("#send");
        await page.send("DOM.setFileInputFiles", {files: [join(outbox, "Field notes ü.txt")], backendNodeId: (await chooser).backendNodeId});
        await wait(() => seen.incoming.some(i => i.file === 1 && i.state === "offered"), "the upload offer");
        const proposal = seen.incoming.find(i => i.file === 1 && i.state === "offered");
        assert.equal(proposal.size, content.length);
        assert.equal(await text(page, "transfer"), "Waiting for the host to accept Field notes ü.txt");
        await act("web-accept", {file: 1, accept: true});
        // Five parts through a queue of four: the page waits for room as the host takes them.
        await wait(() => seen.incoming.some(i => i.file === 1 && i.state === "done"), "the upload", 20000);
        const chunks = seen.incoming.filter(i => i.file === 1).flatMap(i => i.chunks ?? []);
        assert.deepEqual(chunks.map(chunk => chunk.index), [0, 1, 2, 3, 4]);
        const path = native(["--save", id, received], JSON.stringify({file: 1, size: proposal.size, meta: proposal.meta, chunks}));
        assert.equal(basename(path).normalize("NFC"), "Field notes ü.txt");
        assert.deepEqual(fs.readFileSync(path), content);
        // Named only after the checksum matched. No partial file stays behind.
        assert.deepEqual(fs.readdirSync(received).map(name => name.normalize("NFC")), ["Field notes ü.txt"]);
        await page.until(() => document.getElementById("transfer").textContent === "The host received Field notes ü.txt.",
                         "the page to see the delivery");

        // Taking files back during a download discards it on the page. The server refuses the rest.
        const second = JSON.parse(native(["--offer", id, "2"]));
        await act("web-offer", {file: 2, size: second.size, meta: second.meta});
        await page.until(() => !document.getElementById("receive").hidden, "the second offer");
        await page.click("#receive");
        await wait(() => seen.outgoing?.file === 2 && seen.outgoing.state === "accepted", "the second acceptance");
        await act("web-chunk", {file: 2, index: 0, data: second.chunks[0]});
        await page.until(() => document.getElementById("transfer").textContent === "Receiving Report ü.txt · 43%", "part of the file");
        await act("web-allow", {control: true, sound: false, files: false});
        await page.until(() => document.getElementById("transfer").textContent === "The host turned off file sharing." &&
            document.getElementById("send").hidden && document.getElementById("mode").textContent === "Control allowed", "files to stop");
        await act("web-chunk", {file: 2, index: 1, data: second.chunks[1]}, 403);
        assert.equal(await page.evaluate(() => document.getElementById("save").hidden), false, "the checked file stays ready to save");

        // Without control, pointer and keys send nothing.
        await act("web-allow", {control: false, sound: false, files: false});
        await page.until(() => document.getElementById("mode").textContent === "View only" &&
            !document.getElementById("display").classList.contains("control"), "control to stop");
        const sent = page.requests.filter(r => r.includes("/v1/web-input")).length, batches = seen.input.length;
        await page.mouse("mouseMoved", ...b);
        await page.mouse("mousePressed", ...b, left);
        await page.mouse("mouseReleased", ...b, {...left, buttons: 0});
        await page.evaluate(() => document.getElementById("display").focus());
        await page.key("keyDown", KEYS.KeyA);
        await page.key("keyUp", KEYS.KeyA);
        await pause(500);
        assert.equal(page.requests.filter(r => r.includes("/v1/web-input")).length, sent);
        assert.equal(seen.input.length, batches);

        // A frame the server replays under the next number does not open. The page leaves the share.
        await stop();
        await act("web-frame", {seq: 3, frame: frames[1]});
        await page.until(() => document.getElementById("heading").textContent === "Viewing ended", "the view to close");
        assert.deepEqual(await page.evaluate(() => [document.getElementById("display").width, document.getElementById("status").textContent,
            document.getElementById("transfer").textContent, document.getElementById("save").hidden]),
            [0, "The host stopped sharing or the connection was interrupted. Request a fresh link.",
             "Viewing ended. The received file is still ready to save.", false]);
        await until(async () => (await request(ws.origin + "/v1/web-poll", session, {id})).status === 410, "the share to end");
        assert.ok(!page.requests.some(r => r.includes(key) || r.includes(token)), "the key and token stay out of addresses");
        healthy(page, "browser guest");
    } finally {
        await stop();
        await page.close();
    }
}

// Closing the tab ends the share at once: the page leaves with a request that outlives it.
async function closing(ws) {
    const session = (await post(ws.origin, ws.owner, "login")).session;
    const {id, token} = await post(ws.origin, session, "web-create");
    const page = await browser.page();
    try {
        await page.open(ws.origin + "/watch#" + id + "." + token + "." + Buffer.alloc(32, "z").toString("base64url"));
        await page.until(() => !document.getElementById("join").disabled, "the second link");
        await page.click("#join");
        const code = await page.until(() => /^\d{6}$/.test(document.getElementById("code").textContent) &&
                                            document.getElementById("code").textContent, "the second approval code");
        await post(ws.origin, session, "web-approve", {id, code});
        await post(ws.origin, session, "web-frame", {id, seq: 1, frame: native(["--screen", id, "1"])});
        await page.until(() => seq === 1, "the second picture");
        healthy(page, "second guest");
    } finally {
        await page.close();
    }
    // Well before the 16 seconds after which the server would drop a silent guest.
    await until(async () => (await request(ws.origin + "/v1/web-poll", session, {id})).status === 410, "the closed tab to end the share", 5000);
}

// FluxBrowserCheck --movie: ten pictures of these colors over a tone, one second in all.
const PICTURE = k => [20 + k * 24, 230 - k * 22, 90];
async function player(ws, archive) {
    const session = (await post(ws.origin, ws.owner, "login")).session;
    native(["--movie", join(root, "recording.avi")]);
    const movie = fs.readFileSync(join(root, "recording.avi"));
    // The same as this edition records it: MP4, and WebM with FFmpeg.
    const films = ["mp4", "webm"].filter(kind => {
        try { native(["--movie", join(root, "film." + kind)]); } catch (error) { if (error.status !== 77) throw error; }
        return fs.existsSync(join(root, "film." + kind));
    });
    async function upload(name, bytes, kind = "avi") {
        const {id} = await post(ws.origin, session, "archive-begin", {name, size: bytes.length, sha256: sha256(bytes), kind,
                                                                      recorded: Math.floor(Date.now() / 1000)});
        await post(ws.origin, session, "archive-chunk", {id, offset: 0, data: bytes.toString("base64")});
        await post(ws.origin, session, "archive-finish", {id});
    }
    await upload("Browser check", movie);
    // Another codec in the stream header. The digest matches, the player must still refuse it.
    const damaged = Buffer.from(movie);
    damaged.write("H264", movie.indexOf("strf") + 24, "latin1");
    await upload("Damaged check", damaged);
    for (const kind of films) await upload("Film " + kind, fs.readFileSync(join(root, "film." + kind)), kind);

    const page = await browser.page();
    const sound = await listen(page);
    const picture = async () => (await pixels(page, "screen", [[160, 90]]))[1];
    try {
        await page.open(ws.origin + "/");
        await page.type("#key", ws.owner);
        await page.click("#login button");
        await page.until(() => !document.getElementById("dashboard").hidden, "the console to sign in");
        await page.click("nav button", "Archive");
        await page.until(() => document.getElementById("section").textContent === "Archive" &&
                         document.querySelectorAll("table tr").length > 2, "the archive");
        await page.click("table button", "Play", "Browser check");
        await page.until(() => !document.getElementById("player").hidden && document.getElementById("playing").textContent === "Browser check",
                         "the player");
        await until(async () => near(await picture(), PICTURE(0)), "the first picture");
        assert.deepEqual(await page.evaluate(() => ["notice", "clock", "playnote"].map(id => document.getElementById(id).textContent)
            .concat([document.getElementById("screen").width, document.getElementById("position").max])),
            ["", "0:00 / 0:01", "Plays in this browser only. Nothing is saved.", 320, "1"]);
        // The player spent its one-use link.
        const links = page.requests.filter(r => r.includes("/archive/download?token="));
        assert.equal(links.length, 1);
        assert.equal((await fetch(links[0].split(" ")[1])).status, 410);
        await page.click("#playback");
        await page.until(() => document.getElementById("playback").textContent === "Pause", "playback to start");
        await page.until(() => document.getElementById("playback").textContent === "Play", "the end of the recording", 10000);
        await until(async () => near(await picture(), PICTURE(9)), "the last picture");
        assert.equal(await text(page, "clock"), "0:01 / 0:01");
        assert.ok(sound.states.has("running") && sound.sources >= 1, "recorded sound played: " + [...sound.states] + " " + sound.sources);
        // Download opens a tab during the click, which pop-up blockers allow, and sends it to another one-use link.
        const recordings = join(root, "recordings");
        fs.mkdirSync(recordings);
        await browser.send("Browser.setDownloadBehavior", {behavior: "allow", downloadPath: recordings, eventsEnabled: true});
        await browser.send("Target.setDiscoverTargets", {discover: true});
        const tabs = [];
        const forget = browser.on("Target.targetCreated", ({targetInfo}) => { if (targetInfo.type === "page") tabs.push(targetInfo.targetId); });
        const fetched = downloaded();
        await page.click("table button", "Download", "Browser check");
        assert.equal(await fetched, "completed");
        forget();
        assert.equal(tabs.length, 1, "one tab for the download");
        await browser.send("Target.closeTarget", {targetId: tabs[0]}).catch(() => {});
        assert.deepEqual(fs.readdirSync(recordings), ["Browser check.avi"]);
        assert.ok(fs.readFileSync(join(recordings, "Browser check.avi")).equals(movie), "downloaded recording");

        // The browser's own player shows the videos, from memory.
        const video = () => page.evaluate(() => {
            const film = document.getElementById("film"), canvas = document.createElement("canvas");
            canvas.width = 320; canvas.height = 180;
            canvas.getContext("2d").drawImage(film, 0, 0, 320, 180);
            return [film.videoWidth, film.duration, film.src.slice(0, 5), ...canvas.getContext("2d").getImageData(160, 90, 1, 1).data.slice(0, 3)];
        });
        for (const kind of films) {
            await page.click("table button", "Play", "Film " + kind);
            await page.until(name => !document.getElementById("player").hidden && document.getElementById("playing").textContent === name,
                             "the " + kind + " player", 15000, "Film " + kind);
            const close = (shown, wanted) => shown.every((v, i) => Math.abs(v - wanted[i]) < 24);  // Video is not exact.
            let seen = null;
            await until(async () => close((seen = await video()).slice(3), PICTURE(0)), "the first picture of the " + kind).catch(async error => {
                const state = await page.evaluate(() => {
                    const film = document.getElementById("film");
                    return [film.readyState, film.error && film.error.message, film.videoWidth, film.videoHeight];
                });
                throw Error(`${error.message}. It shows ${JSON.stringify(seen)} instead of ${JSON.stringify(PICTURE(0))}, state ${JSON.stringify(state)}`);
            });
            const [width, length, source] = await video();
            assert.deepEqual([width, Math.abs(length - 1) < 0.1, source], [1280, true, "blob:"], kind);
            await page.click("#playback");
            await page.until(() => document.getElementById("playback").textContent === "Pause", "the " + kind + " to start");
            await page.until(() => document.getElementById("playback").textContent === "Play", "the end of the " + kind, 10000);
            await until(async () => close((await video()).slice(3), PICTURE(9)), "the last picture of the " + kind);
            await page.click("#eject");
        }
        await page.click("table button", "Play", "Damaged check");
        await page.until(id => document.getElementById("notice").textContent === id && document.getElementById("player").hidden,
                         "the damaged recording to be refused", 15000, DAMAGED);
        // A stored copy that changed since it was archived fails the SHA-256 check.
        const stored = fs.readdirSync(archive, {recursive: true}).map(name => join(archive, name))
            .filter(name => name.endsWith(".avi") && fs.readFileSync(name).equals(movie));
        assert.equal(stored.length, 1);
        const changed = Buffer.from(movie);
        changed[movie.indexOf("00dc") + 40] ^= 0x5a;
        fs.writeFileSync(stored[0], changed);
        await page.click("table button", "Play", "Browser check");
        await page.until(() => /does not match its archived SHA-256 digest/.test(document.getElementById("notice").textContent) &&
                         document.getElementById("player").hidden, "the changed recording to be refused");
        healthy(page, "console player");
    } finally {
        await page.close();
    }
}

async function visit(url, what, check, interact) {
    const page = await browser.page();
    try {
        await page.open(url);
        await page.idle();
        assert.ok(await page.evaluate(check), what + " did not render as expected");
        if (interact) await interact(page);
        await page.idle();
        healthy(page, what);
    } finally {
        await page.close();
    }
}
async function pages(ws) {
    const logo = join(root, "logo.svg");
    fs.writeFileSync(logo, '<svg xmlns="http://www.w3.org/2000/svg" width="120" height="30" viewBox="0 0 120 30">' +
                           '<rect width="120" height="30" fill="#1556d9"/></svg>');
    const brand = await workspace("brand", {FLUX_BRAND_NAME: "Northwind Help", FLUX_BRAND_ACCENT: "#1556d9", FLUX_BRAND_LOGO: logo,
                                            FLUX_PUBLIC_SUPPORT: "1", FLUX_BROWSER_GUESTS: "1"});
    const providerRoot = join(root, "provider");
    const operator = execFileSync(python, ["-B", join(team, "provider.py"), "--root", providerRoot, "--init", "Hosting"],
                                  {...helperLimits, env: clean, encoding: "utf8"}).trim();
    const provider = await serve("provider.py", ["--root", providerRoot, "--serve", "--port", "0"], {FLUX_PROVIDER_DOMAIN: "127.0.0.1"});
    const operatorSession = (await request(provider + "/provider/v1/login", operator)).data.session;
    assert.equal((await request(provider + "/provider/v1/tenant-create", operatorSession, {slug: "alpha", title: "Alpha", owner: "Owner"})).status, 200);
    // A shop on another origin embeds the help widget. The workspace lists only https://shop.example.
    shop = http.createServer((incoming, response) => {
        if (incoming.url !== "/") { response.writeHead(204); return response.end(); }
        response.writeHead(200, {"Content-Type": "text/html; charset=utf-8"});
        response.end(`<!doctype html><html lang="en"><head><meta charset="utf-8"><title>Example shop</title></head><body>` +
                     `<h1>Example shop</h1><script src="${ws.origin}/widget.js" data-label="Need help?"></script></body></html>`);
    }).listen(0, "127.0.0.1");
    await once(shop, "listening");

    const branded = () => document.querySelector("img.logo.brand")?.naturalWidth > 0 && !document.querySelector("svg.logo") &&
        getComputedStyle(document.documentElement).getPropertyValue("--accent").trim() === "#1556d9";
    const checks = [
        [ws.origin + "/", "console", () => !document.getElementById("entry").hidden && document.querySelectorAll("nav button").length === 9,
         async page => {
             // The theme chosen here stays in this browser.
             const before = await page.evaluate(() => document.documentElement.dataset.theme);
             await page.click("#theme");
             const after = await page.evaluate(() => document.documentElement.dataset.theme);
             assert.ok(["dark", "light"].includes(after) && after !== before, "theme " + before + " to " + after);
             await page.open(ws.origin + "/");
             assert.deepEqual(await page.evaluate(() => [document.documentElement.dataset.theme, localStorage.getItem("fluxdesk.appearance")]),
                              [after, after]);
         }],
        [ws.origin + "/support", "support portal", () => document.getElementById("brand").textContent === "Support"],
        [ws.origin + "/watch", "guest page without a link", () => document.getElementById("heading").textContent === "Viewing ended"],
        [ws.origin + "/help", "help form", () => !document.getElementById("request").hidden && document.getElementById("close").hidden,
         async page => {
             // The form solves its proof of work with Web Crypto and opens the new request.
             for (const [field, value] of [["#name", "Robin Example"], ["#email", "robin@example.com"], ["#subject", "Printer offline"],
                                           ["#message", "The office printer stopped answering."]]) await page.type(field, value);
             await page.click("#send");
             await page.until(() => !document.getElementById("ticket").hidden && document.getElementById("number").textContent === "REQUEST #1",
                              "the new request", 30000);
         }],
        [ws.origin + "/help?embed=1", "embedded help form", () => !document.getElementById("close").hidden &&
            document.documentElement.classList.contains("embed")],
        [provider + "/", "operator console", () => !document.getElementById("entry").hidden, async page => {
            await page.type("#key", operator);
            await page.click("#login button");
            await page.until(() => !document.getElementById("dashboard").hidden && document.querySelector("table")?.textContent.includes("alpha"),
                             "the operator dashboard");
        }],
        [brand.origin + "/", "branded console", branded,
         async page => assert.equal(await page.evaluate(() => document.title), "Northwind Help · Team console")],
        [brand.origin + "/support", "branded support portal", branded],
        [brand.origin + "/watch", "branded guest page", branded],
        [brand.origin + "/help", "branded help form", branded],
        [brand.origin + "/brand-logo", "brand logo", () => document.documentElement.localName === "svg"],
    ];
    for (const [url, what, check, interact] of checks) await visit(url, what, check, interact);

    // The widget opens the form in a sandboxed frame. This origin is not allowed, so the browser refuses to frame it.
    const page = await browser.page();
    try {
        await page.open("http://127.0.0.1:" + shop.address().port + "/");
        await page.idle();
        await page.click("button", "Need help?");
        await page.until(origin => document.querySelector("iframe")?.src === origin + "/help?embed=1" &&
                         document.querySelector("iframe").getAttribute("sandbox") === "allow-scripts allow-same-origin allow-forms" &&
                         document.querySelector("button").getAttribute("aria-expanded") === "true", "the help frame", 15000, ws.origin);
        await until(() => page.problems.some(p => p.includes("frame-ancestors")), "the browser to refuse the frame");
        await page.key("keyDown", {code: "Escape", name: "Escape", keyCode: 27});
        await page.key("keyUp", {code: "Escape", name: "Escape", keyCode: 27});
        await page.until(() => !document.querySelector("iframe") && document.querySelector("button").getAttribute("aria-expanded") === "false",
                         "the frame to close");
        page.problems = page.problems.filter(p => !/frame-ancestors https:\/\/shop\.example/.test(p));
        healthy(page, "help widget");
    } finally {
        await page.close();
    }
    return checks.length + 1;
}

async function main() {
    const started = Date.now();
    const archive = join(root, "archive"), received = join(root, "received"), downloads = join(root, "downloads");
    for (const folder of [archive, received, downloads]) fs.mkdirSync(folder);
    console.log("Starting browser workspace");
    const ws = await workspace("main", {FLUX_BROWSER_GUESTS: "1", FLUX_ARCHIVE_DIR: archive, FLUX_PUBLIC_SUPPORT: "1",
                                        FLUX_PUBLIC_WORK: "12", FLUX_WIDGET_ORIGINS: "https://shop.example"});
    console.log("Launching headless browser");
    browser = await Browser.launch(chrome);
    const {product} = await browser.send("Browser.getVersion");
    const times = [];
    for (const [name, run] of [["guest", async () => { await guest(ws, received, downloads); await closing(ws); }],
                               ["player", () => player(ws, archive)],
                               ["pages", () => pages(ws)]]) {
        const begun = Date.now();
        console.log(product, "starting", name);
        const result = await run();
        times.push(name + " " + ((Date.now() - begun) / 1000).toFixed(1) + " s" + (typeof result === "number" ? ` (${result} pages)` : ""));
    }
    for (const note of notes) console.log(note);
    console.log(`${product}: browser guest pairing, frames, input, sound, files both ways, revocation and replay, ` +
                `the recording player and every page passed in ${((Date.now() - started) / 1000).toFixed(1)} s · ${times.join(" · ")}`);
}
async function cleanup() {
    await browser?.close().catch(error => console.error(error));
    shop?.close();
    for (const child of children) {
        if (child.exitCode !== null || child.signalCode !== null) continue;
        const exited = once(child, "exit");
        child.kill();
        await exited;
    }
    fs.rmSync(root, {recursive: true, force: true, maxRetries: 10, retryDelay: 100});
}
const watchdog = setTimeout(() => {
    console.error("The real browser checks took longer than three minutes.");
    cleanup().finally(() => process.exit(1));
}, 180000);
for (const signal of ["SIGINT", "SIGTERM"]) process.on(signal, () => cleanup().finally(() => process.exit(1)));
main().catch(error => {
    console.error(error);
    process.exitCode = 1;
}).finally(async () => {
    await cleanup();
    clearTimeout(watchdog);
});
