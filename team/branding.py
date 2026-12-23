"""Workspace name, colors and logo for the browser pages.

FLUX_BRAND_NAME replaces the product name on the console, support portal, help
form and guest viewer. FLUX_BRAND_ACCENT sets the accent color as #rrggbb.
FLUX_BRAND_LOGO names a PNG or SVG file of at most 256 KiB. The AGPL notice in
the page footers and the source link stay, as NOTICE requires.
"""
import hashlib
import json
import re
from pathlib import Path

if __package__:
    from .identity import require
else:
    from identity import require

NAME = re.compile(r"[^\x00-\x1f\x7f<>&\"'`\\]{1,40}")
COLOR = re.compile(r"#[0-9a-fA-F]{6}")
LOGOS = {".png": ("image/png", b"\x89PNG\r\n\x1a\n"), ".svg": ("image/svg+xml", None)}


class Brand:
    def __init__(self, name, accent, logo, mime):
        self.name, self.accent, self.logo, self.mime = name, accent, logo, mime
        tag = hashlib.sha256(json.dumps([name, accent]).encode() + (logo or b"")).hexdigest()[:16]
        self.tag = tag

    def css(self):
        if not self.accent:
            return b""
        c = self.accent
        r, g, b = (int(c[i:i + 2], 16) for i in (1, 3, 5))
        # Pick readable text on the accent from its relative luminance.
        lum = sum(w * (v / 255 if v / 255 <= 0.03928 else ((v / 255 + 0.055) / 1.055) ** 2.4)
                  for w, v in ((0.2126, r), (0.7152, g), (0.0722, b)))
        ink = "#00161b" if lum > 0.4 else "white"
        rules = (f"--accent:{c}; --primary:{c}; --hover:color-mix(in srgb,{c} 82%,black); "
                 f"--pressed:color-mix(in srgb,{c} 70%,black); --tint:color-mix(in srgb,{c} 16%,transparent); "
                 f"--logo-rest:{c}; --on-accent:{ink}")
        return f":root,:root[data-theme=dark] {{ {rules} }}\n".encode()

    def info(self):
        return {"name": self.name, "accent": self.accent, "logo": bool(self.logo), "tag": self.tag}


def configure(ws, config):
    ws.brand = None
    name = config.get("FLUX_BRAND_NAME", "").strip()
    accent = config.get("FLUX_BRAND_ACCENT", "").strip()
    path = config.get("FLUX_BRAND_LOGO", "").strip()
    if not (name or accent or path):
        return
    require(not name or NAME.fullmatch(name), "Use a FLUX_BRAND_NAME of 1–40 characters without markup.")
    require(not accent or COLOR.fullmatch(accent), "Use a FLUX_BRAND_ACCENT such as #1556d9.")
    logo = mime = None
    if path:
        file = Path(path)
        kind = LOGOS.get(file.suffix.lower())
        require(kind and file.is_absolute() and file.is_file(), "FLUX_BRAND_LOGO must be an absolute path to a .png or .svg file.")
        logo = file.read_bytes()
        mime, magic = kind
        require(0 < len(logo) <= 262144 and (not magic or logo.startswith(magic)), "The brand logo must be a PNG or SVG of at most 256 KiB.")
        if mime == "image/svg+xml":
            require(b"<svg" in logo[:4096] and not re.search(rb"<!DOCTYPE|<!ENTITY", logo, re.I),
                    "The SVG logo must not contain a document type declaration.")
    ws.brand = Brand(name or None, accent.lower() or None, logo, mime)


def _brand(ws):
    return getattr(ws, "brand", None)


def stylesheet(ws, env):
    brand = _brand(ws)
    return 200, [("Content-Type", "text/css; charset=utf-8")], brand.css() if brand else b""


def information(ws, env):
    brand = _brand(ws)
    body = json.dumps(brand.info() if brand else {}).encode()
    return 200, [("Content-Type", "application/json")], body


def logo(ws, env):
    brand = _brand(ws)
    require(brand and brand.logo, "No logo is configured.", 404)
    # An SVG opened on its own must not run script in the workspace origin.
    return 200, [("Content-Type", brand.mime),
                 ("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; sandbox")], brand.logo


def directory(ctx):
    brand = _brand(ctx.ws)
    return brand.info() if brand else None


ACTIONS = {}
ROUTES = {("GET", "/brand.css"): stylesheet, ("GET", "/brand.json"): information, ("GET", "/brand-logo"): logo}
ASSETS = {"/brand.js": ("brand.js", "text/javascript")}
