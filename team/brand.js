"use strict";
// Applies the workspace name and logo chosen by its operator. Pages stay
// usable with the FluxDesk defaults when this request fails.
(() => {
    async function apply() {
        let brand;
        try {
            const response = await fetch("/brand.json", {credentials: "omit", cache: "no-store"});
            brand = response.ok ? await response.json() : {};
        } catch { return; }
        if (!brand.name && !brand.logo) return;
        if (brand.name) {
            document.title = document.title.replace(/FluxDesk/g, brand.name);
            for (const node of document.querySelectorAll("[data-brand-text]")) node.textContent = brand.name;
        }
        for (const mark of document.querySelectorAll("svg.logo")) {
            let replacement;
            if (brand.logo) {
                replacement = document.createElement("img");
                replacement.src = "/brand-logo?" + encodeURIComponent(brand.tag || "");
                replacement.alt = brand.name || "";
                replacement.height = 30;
            } else {
                replacement = document.createElement("strong");
                replacement.textContent = brand.name;
            }
            replacement.className = "logo brand";
            mark.replaceWith(replacement);
        }
    }
    if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", apply);
    else apply();
})();
