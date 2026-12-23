"use strict";
(() => {
    const root = document.documentElement;
    const key = "fluxdesk.appearance";
    let saved;
    try { saved = window.localStorage.getItem(key); } catch { /* Storage is optional. */ }
    let toggle;
    function render() {
        const theme = saved === "dark" ? "dark" : "light";
        root.dataset.theme = theme;
        if (toggle) {
            toggle.textContent = theme === "dark" ? "Light theme" : "Dark theme";
            toggle.title = theme === "dark" ? "Switch to light theme" : "Switch to dark theme";
            toggle.hidden = false;
        }
    }
    render();
    document.addEventListener("DOMContentLoaded",() => {
        toggle = document.getElementById("theme");
        toggle.onclick = () => {
            saved = root.dataset.theme === "dark" ? "light" : "dark";
            render();
            try { window.localStorage.setItem(key,saved); } catch { /* Keep the tab's choice. */ }
        };
        render();
    });
})();
