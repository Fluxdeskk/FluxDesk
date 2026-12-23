<!-- header -->
<p align="center">
  <a href="https://fluxdeskk.github.io/">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="../branding/fluxdesk-logo-on-dark.svg">
      <img src="../branding/fluxdesk-logo-on-light.svg" width="240" alt="FluxDesk">
    </picture>
  </a>
</p>

<p align="center">
  <a href="https://fluxdeskk.github.io/"><strong>Website</strong></a> ·
  <a href="https://fluxdeskk.github.io/download/">Download</a> ·
  <a href="https://fluxdeskk.github.io/docs/">Documentation</a> ·
  <a href="../README.md">FluxDesk README</a>
</p>
<!-- /header -->

# FluxDesk logo

A D, divided by one even gap into an F and the part that holds it. Two parts make one whole, like the two computers in a session.

| File | Use |
| --- | --- |
| `fluxdesk-logo-on-dark.svg`, `fluxdesk-logo-on-light.svg` | The mark with the name. The usual choice |
| `fluxdesk-mark-on-dark.svg`, `fluxdesk-mark-on-light.svg` | The mark alone, where the name is already nearby |
| `fluxdesk-icon.svg`, `fluxdesk-icon.png` | Application icon, avatars and favicons. Works on any background |
| `…-black.svg`, `…-white.svg` | One color, for print, engraving and stamps |

| Color | Value | Where |
| --- | --- | --- |
| Ink | `#0B0F14` | The F and the name on light backgrounds. The background of the icon |
| White | `#FFFFFF` | The F and the name on dark backgrounds |
| Flux blue | `#22D3EE` | The second part on dark backgrounds |
| Deep blue | `#0A8FAD` | The second part on light backgrounds |

- Leave clear space around the logo, at least as wide as the stem of the F.
- Don't show the mark below 16 pixels or the full logo below 20 pixels high.
- Don't stretch, tilt, outline or recolor it, and don't add shadows or gradients.

`src/brand.h` draws the same shapes inside the application. Run the `FluxIcons` target from the project root after changing them. It writes `packaging/FluxDesk.ico` and `packaging/FluxDesk.icns`.

The name is set in [Instrument Sans](https://github.com/Instrument/instrument-sans), weight 640, and converted to outlines. The SIL Open Font License 1.1 allows its use in a logo.

<!-- footer -->
<p align="center">
  <a href="https://fluxdeskk.github.io/"><img src="../docs/mark.svg" width="40" alt="FluxDesk"></a><br>
  <sub><a href="https://fluxdeskk.github.io/">fluxdeskk.github.io</a> · Made by TLK Industries</sub>
</p>
