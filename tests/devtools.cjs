// Headless Chrome for tests/chrome.cjs: a fresh temporary profile, no window, no
// background traffic, and the DevTools protocol over Node's built-in WebSocket.
// Every page records uncaught exceptions, console errors and CSP violations.
"use strict";
const {spawn} = require("node:child_process");
const {existsSync, mkdtempSync, rmSync} = require("node:fs");
const {tmpdir} = require("node:os");
const {delimiter, join} = require("node:path");
const {once} = require("node:events");

const pause = ms => new Promise(resolve => setTimeout(resolve, ms));
function find() {
    if (process.env.CHROME_PATH) return existsSync(process.env.CHROME_PATH) ? process.env.CHROME_PATH : null;
    const home = process.env.HOME || "";
    const candidates = process.platform === "darwin" ?
        ["Google Chrome", "Google Chrome for Testing", "Chromium"].flatMap(name =>
            ["/Applications", join(home, "Applications")].map(root => join(root, name + ".app", "Contents", "MacOS", name))) :
        process.platform === "win32" ?
        [process.env.PROGRAMFILES, process.env["PROGRAMFILES(X86)"], process.env.LOCALAPPDATA].filter(Boolean)
            .map(root => join(root, "Google", "Chrome", "Application", "chrome.exe")) :
        (process.env.PATH || "").split(delimiter).filter(Boolean).flatMap(dir =>
            ["google-chrome-stable", "google-chrome", "chromium", "chromium-browser"].map(name => join(dir, name)));
    return candidates.find(path => existsSync(path)) ?? null;
}
// No window, first-run screens or background services. Names resolve to nothing, so every
// connection stays on loopback. A mock keychain keeps the account's keychain out, timers keep
// their pace in pages without focus, and the speakers stay silent.
const FLAGS = ["--headless=new", "--no-first-run", "--no-default-browser-check", "--disable-background-networking",
    "--disable-component-update", "--disable-sync", "--disable-domain-reliability", "--metrics-recording-only",
    "--disable-features=Translate,OptimizationHints,MediaRouter", "--disable-component-extensions-with-background-pages",
    "--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1", "--no-proxy-server", "--use-mock-keychain",
    "--password-store=basic", "--disable-extensions", "--disable-default-apps", "--no-pings", "--disable-breakpad",
    "--disable-client-side-phishing-detection", "--disable-background-timer-throttling", "--disable-renderer-backgrounding",
    "--disable-backgrounding-occluded-windows", "--mute-audio", "--window-size=1280,800", "--remote-debugging-port=0"];

class Browser {
    constructor(child, profile) {
        this.child = child;
        this.profile = profile;
        this.next = 0;
        this.calls = new Map();
        this.listeners = new Map();
    }
    static async launch(executable) {
        const profile = mkdtempSync(join(tmpdir(), "flux-chrome-profile-"));
        // Chrome refuses to start as root with its sandbox, which is how many CI containers run.
        const root = process.getuid?.() === 0 ? ["--no-sandbox"] : [];
        const child = spawn(executable, [...FLAGS, ...root, "--user-data-dir=" + profile, "about:blank"],
                            {stdio: ["ignore", "ignore", "pipe"]});
        const browser = new Browser(child, profile);
        try {
            let output = "", read;
            const address = await new Promise((resolve, reject) => {
                const timer = setTimeout(() => reject(Error("Chrome did not start: " + output.slice(-500))), 30000);
                child.stderr.on("data", read = data => {
                    output += data;
                    const found = /DevTools listening on (ws:\/\/\S+)/.exec(output);
                    if (found) { clearTimeout(timer); resolve(found[1]); }
                });
                child.once("exit", code => { clearTimeout(timer); reject(Error("Chrome exited with " + code + ": " + output.slice(-500))); });
            });
            child.stderr.off("data", read).resume();
            if (!address.startsWith("ws://127.0.0.1:")) throw Error("DevTools must listen on loopback: " + address);
            browser.socket = new WebSocket(address);
            await new Promise((resolve, reject) => {
                browser.socket.onopen = resolve;
                browser.socket.onerror = () => reject(Error("Cannot reach DevTools at " + address));
            });
            browser.socket.onmessage = event => browser.receive(JSON.parse(event.data));
            browser.socket.onclose = () => {
                for (const call of browser.calls.values()) call.reject(Error("DevTools closed during " + call.method));
                browser.calls.clear();
            };
            return browser;
        } catch (error) {
            await browser.close();
            throw error;
        }
    }
    receive(message) {
        if (message.id !== undefined) {
            const call = this.calls.get(message.id);
            if (!call) return;
            this.calls.delete(message.id);
            clearTimeout(call.timer);
            if (message.error) call.reject(Error(call.method + ": " + message.error.message));
            else call.resolve(message.result);
            return;
        }
        for (const handler of this.listeners.get((message.sessionId || "") + " " + message.method) ?? [])
            handler(message.params);
    }
    send(method, params = {}, sessionId = undefined, timeout = 30000) {
        const id = ++this.next;
        return new Promise((resolve, reject) => {
            const timer = setTimeout(() => {
                this.calls.delete(id);
                reject(Error("DevTools timed out in " + method));
            }, timeout);
            this.calls.set(id, {resolve, reject, method, timer});
            this.socket.send(JSON.stringify({id, method, params, ...(sessionId ? {sessionId} : {})}));
        });
    }
    on(method, handler, sessionId = "") {
        const key = sessionId + " " + method;
        if (!this.listeners.has(key)) this.listeners.set(key, new Set());
        this.listeners.get(key).add(handler);
        return () => this.listeners.get(key).delete(handler);
    }
    async page() {
        const {targetId} = await this.send("Target.createTarget", {url: "about:blank"});
        const {sessionId} = await this.send("Target.attachToTarget", {targetId, flatten: true});
        const page = new Page(this, targetId, sessionId);
        await page.prepare();
        return page;
    }
    async close() {
        if (this.socket?.readyState === WebSocket.OPEN) {
            await this.send("Browser.close", {}, undefined, 5000).catch(() => {});
        }
        this.socket?.close();
        if (this.child.exitCode === null && this.child.signalCode === null) {
            const exited = once(this.child, "exit");
            const timer = setTimeout(() => this.child.kill("SIGKILL"), 5000);
            await exited;
            clearTimeout(timer);
        }
        // Its crash reporter can stay for minutes and hold the other end, for which this program would wait.
        this.child.stderr.destroy();
        // Chrome may still finish writing its profile for a moment.
        rmSync(this.profile, {recursive: true, force: true, maxRetries: 10, retryDelay: 200});
    }
}

// Reported to the test through a DevTools binding, before any script of the page runs.
const WATCH = `document.addEventListener("securitypolicyviolation", e => globalThis.fluxdeskViolation?.(JSON.stringify({
    directive: e.effectiveDirective, blocked: e.blockedURI, source: e.sourceFile, line: e.lineNumber,
    sample: e.sample, disposition: e.disposition})), true);`;
class Page {
    constructor(browser, targetId, sessionId) {
        Object.assign(this, {browser, targetId, sessionId});
        this.problems = [];
        this.notes = [];
    }
    send(method, params = {}, timeout = 30000) { return this.browser.send(method, params, this.sessionId, timeout); }
    on(method, handler) { return this.browser.on(method, handler, this.sessionId); }
    waitFor(method, test = () => true, timeout = 15000) {
        return new Promise((resolve, reject) => {
            const timer = setTimeout(() => { off(); reject(Error("Timed out waiting for " + method)); }, timeout);
            const off = this.on(method, params => {
                if (!test(params)) return;
                clearTimeout(timer);
                off();
                resolve(params);
            });
        });
    }
    async prepare() {
        const where = (url, line) => url ? " at " + url + (line === undefined ? "" : ":" + (line + 1)) : "";
        this.on("Runtime.exceptionThrown", ({exceptionDetails: d}) => this.problems.push(
            "Uncaught " + (d.exception?.description || d.text) + where(d.url, d.lineNumber)));
        this.on("Runtime.consoleAPICalled", ({type, args}) => {
            const text = args.map(a => a.value ?? a.description ?? a.type).join(" ");
            if (type === "error" || type === "assert") this.problems.push("console." + type + ": " + text);
            else if (type === "warning") this.notes.push("console.warn: " + text);
        });
        this.on("Log.entryAdded", ({entry}) => {
            const text = entry.source + " " + entry.level + ": " + entry.text + where(entry.url);
            if (entry.level === "error") this.problems.push(text);
            else if (entry.level === "warning") this.notes.push(text);
        });
        this.on("Runtime.bindingCalled", ({name, payload}) => {
            if (name === "fluxdeskViolation") this.problems.push("CSP violation: " + payload);
        });
        this.requests = [];
        this.loading = new Set();
        this.quiet = Date.now();
        this.on("Network.requestWillBeSent", ({requestId, request}) => {
            this.loading.add(requestId);
            this.requests.push(request.method + " " + request.url);
            this.quiet = Date.now();
        });
        const settled = ({requestId}) => { this.loading.delete(requestId); this.quiet = Date.now(); };
        this.on("Network.loadingFinished", settled);
        this.on("Network.loadingFailed", settled);
        for (const domain of ["Runtime", "Log", "Page", "Network"]) await this.send(domain + ".enable");
        await this.send("Runtime.addBinding", {name: "fluxdeskViolation"});
        await this.send("Page.addScriptToEvaluateOnNewDocument", {source: WATCH});
        await this.send("Emulation.setDeviceMetricsOverride", {width: 1280, height: 800, deviceScaleFactor: 1, mobile: false});
        await this.send("Emulation.setFocusEmulationEnabled", {enabled: true});
        await this.send("Page.bringToFront");
    }
    async open(url) {
        const loaded = this.waitFor("Page.loadEventFired");
        const {errorText} = await this.send("Page.navigate", {url});
        if (errorText) throw Error("Cannot open " + url + ": " + errorText);
        await loaded;
    }
    // Runs a function in the page's main world, where the globals of its classic scripts live.
    async evaluate(fn, ...args) {
        const expression = typeof fn === "function" ? `(${fn})(...${JSON.stringify(args)})` : fn;
        const {result, exceptionDetails} = await this.send("Runtime.evaluate", {expression, awaitPromise: true, returnByValue: true});
        if (exceptionDetails) throw Error("Evaluation failed: " + (exceptionDetails.exception?.description || exceptionDetails.text));
        return result.value;
    }
    async until(fn, what, timeout = 15000, ...args) {
        const end = Date.now() + timeout;
        for (;;) {
            const value = await this.evaluate(fn, ...args);
            if (value) return value;
            if (Date.now() > end) throw Error("Timed out waiting for " + what);
            await pause(40);
        }
    }
    // No request for a while, after the scripts of the page fetched what they need.
    async idle(quiet = 300, timeout = 15000) {
        const end = Date.now() + timeout;
        while (this.loading.size || Date.now() - this.quiet < quiet) {
            if (Date.now() > end) throw Error("The page kept loading: " + this.requests.slice(-3).join(", "));
            await pause(40);
        }
    }
    mouse(type, x, y, extra = {}) {
        return this.send("Input.dispatchMouseEvent", {type, x, y, button: "none", buttons: 0, ...extra});
    }
    // Where a real person would click: the middle of the element, which must be on top there.
    // The text picks one of several matches, and the row the table row that contains it.
    async spot(selector, text, row) {
        const box = await this.evaluate((selector, text, row) => {
            const node = [...document.querySelectorAll(selector)].find(e =>
                (text === null || e.textContent.trim() === text) && (row === null || e.closest("tr")?.textContent.includes(row)));
            if (!node) return null;
            node.scrollIntoView({block: "nearest", inline: "nearest"});
            const r = node.getBoundingClientRect(), x = Math.round(r.left + r.width / 2), y = Math.round(r.top + r.height / 2);
            const hit = document.elementFromPoint(x, y);
            return {x, y, shown: r.width > 0 && r.height > 0, top: Boolean(hit && (hit === node || node.contains(hit)))};
        }, selector, text ?? null, row ?? null);
        if (!box?.shown || !box.top) throw Error("Cannot click " + [selector, text, row].filter(Boolean).join(" ") + ": " + JSON.stringify(box));
        return box;
    }
    async click(selector, text, row) {
        const {x, y} = await this.spot(selector, text, row);
        await this.mouse("mouseMoved", x, y);
        await this.mouse("mousePressed", x, y, {button: "left", buttons: 1, clickCount: 1});
        await this.mouse("mouseReleased", x, y, {button: "left", buttons: 0, clickCount: 1});
    }
    async key(type, key, modifiers = 0) {
        const {code, name, keyCode, text, location = 0} = key;
        await this.send("Input.dispatchKeyEvent", {type: type === "keyDown" && !text ? "rawKeyDown" : type, code, key: name,
            windowsVirtualKeyCode: keyCode, location, isKeypad: location === 3, modifiers,
            ...(type === "keyDown" && text ? {text, unmodifiedText: text} : {})});
    }
    async type(selector, text) {
        await this.click(selector);
        await this.send("Input.insertText", {text});
    }
    async close() {
        await this.browser.send("Target.closeTarget", {targetId: this.targetId}).catch(() => {});
    }
}
module.exports = {find, Browser, pause};
