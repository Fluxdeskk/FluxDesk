"use strict";
// Add this script to an allowed website. It opens the workspace's support
// form in a frame on request. data-label changes the button text.
(() => {
    const script = document.currentScript;
    if (!script) return;
    const origin = new URL(script.src).origin;
    const button = document.createElement("button");
    let frame;
    button.type = "button";
    button.textContent = script.dataset.label || "Get help";
    button.setAttribute("aria-expanded", "false");
    Object.assign(button.style, {
        position: "fixed", right: "20px", bottom: "20px", zIndex: "2147483646", padding: "12px 18px",
        border: "0", background: "#195ce7", color: "#fff", font: "600 15px system-ui,sans-serif", cursor: "pointer"
    });
    function close() {
        if (frame) frame.remove();
        frame = undefined;
        button.setAttribute("aria-expanded", "false");
        button.focus();
    }
    button.onclick = () => {
        if (frame) return close();
        frame = document.createElement("iframe");
        frame.src = origin + "/help?embed=1";
        frame.title = "Support request";
        frame.setAttribute("sandbox", "allow-scripts allow-same-origin allow-forms");
        frame.setAttribute("referrerpolicy", "no-referrer");
        frame.allow = "clipboard-write";
        Object.assign(frame.style, {
            position: "fixed", right: "20px", bottom: "76px", zIndex: "2147483647", border: "1px solid #c4cfe0",
            width: "min(420px, calc(100vw - 40px))", height: "min(640px, calc(100vh - 110px))", background: "#fff"
        });
        document.body.append(frame);
        button.setAttribute("aria-expanded", "true");
    };
    window.addEventListener("message", event => {
        if (event.origin === origin && event.data === "fluxdesk:close") close();
    });
    document.addEventListener("keydown", event => { if (event.key === "Escape" && frame) close(); });
    const start = () => document.body.append(button);
    if (document.body) start();
    else document.addEventListener("DOMContentLoaded", start);
})();
