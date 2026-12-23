<!-- header -->
<p align="center">
  <a href="https://fluxdeskk.github.io/">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="../../branding/fluxdesk-logo-on-dark.svg">
      <img src="../../branding/fluxdesk-logo-on-light.svg" width="240" alt="FluxDesk">
    </picture>
  </a>
</p>

<p align="center">
  <a href="https://fluxdeskk.github.io/"><strong>Website</strong></a> ·
  <a href="https://fluxdeskk.github.io/download/">Download</a> ·
  <a href="https://fluxdeskk.github.io/docs/">Documentation</a> ·
  <a href="../../README.md">FluxDesk README</a>
</p>
<!-- /header -->

# Weave

Two generations share this folder. Neither has external dependencies. New sessions use [Weave 2](#weave-2), which keeps a viewer in step with a display over slow connections. [Weave 1](#weave-1) remains for sessions with earlier releases.

## Weave 2

```cpp
#include "screen.h"

weave::HostScreen host{width, height, true};    // The newer way, if the viewer knows it.
weave::ViewerScreen viewer{width, height};

// Host: describe the display as it is now, then ask what to send.
host.update(view, damage, true, nowInMicroseconds);
weave::Allowance link;
link.room = 1500;    // Most bytes for this packet.
link.soon = 12500;   // What the connection carries in a tenth of a second.
link.pens = 1;       // More on fast connections, where processors are the limit.
auto packet = host.next(link, nowInMicroseconds);
// Send it, then call host.tidy() while it is on its way.

// Viewer: draw it.
viewer.decode(packet, &surface, drawTile);
```

The host never queues frames. It tracks what the display shows and what the viewer already has, and each packet closes the most useful part of that difference at the moment it is sent. Call `next` whenever the connection has room. It returns nothing when there is nothing worth sending.

| File | What it does |
|---|---|
| `screen` | Decides what goes into each packet: moved and remembered content first, then text near the point of work, then pictures, then sharpening |
| `canvas.h` | The steps a packet is made of. Host and viewer run the same code, so the host knows the viewer's exact pixels |
| `memory.h` | Recent screens, stored as pages over shared tiles. Content that comes back travels as a reference |
| `finder.h` | Finds moved content at any distance with marks that depend only on the pixels around them |
| `letters.h` | Exact text and interface pixels, for tiles side by side. Learns which color follows each small neighborhood for the whole session, and mixes several opinions about new ones |
| `film.h` | Photographs and film that aren't exact yet: prediction from the surroundings or from the moment before, moved by quarters of a pixel, a cosine transform in blocks of 8, 16 or 32, and softened block edges |
| `wave.h` | The last step to exact pixels, as a reversible wavelet of the difference from what the viewer has |
| `pixels.h` | Text in the older way, for viewers that don't know the newer one. They also get rough pictures from `wave.h` |
| `range.h` | Adaptive binary range coder |
| `crew.h` | Helper threads, shared by every display of the process and asleep between updates |
| `lanes.h`, `fast.h` | Vector operations for Intel, AMD and ARM, each with a portable version that gives the same result |

**Two ways.** A flag in every packet says whether pictures and text come in the newer way or the older one. A `ViewerScreen` draws both. Only send the newer one to viewers that know it, since earlier ones refuse it. FluxDesk viewers say so when they connect.

**Text or picture.** On a slow connection the host compares the number of new pixels in a doubtful tile with the price of a rough picture of it. Letters take nearly as much that way as they do exactly. Photographs take a fraction.

**Exactness.** Text and interface elements are exact as soon as they appear. If a connection is too slow for a photograph or video, it appears coarser first and becomes exact once it stops changing. Leave `soon` at its default and every packet is exact.

**Processors.** Planning and copying a large update is always shared between up to six threads. With `pens` above one, new text and pictures are too. Each pen draws its own stretch of the screen and learns by itself, which costs some compression. Any viewer can draw the result, whatever its processor. The result never depends on timing.

**Limits.** Deliver packets in order and without loss. A `ViewerScreen` throws `std::runtime_error` on a damaged packet, after which the stream must start again. Each side keeps up to 16,384 tiles per display, 64 MiB at 1080p, allocated as it is used.

`tests/weave.cpp` checks that both sides agree after every packet across random desktops, tight budgets, several pens, undefined pixels outside the damage, and 6,000 tampered packets. It ends with a checksum of every packet. Builds with and without `WEAVE_PORTABLE` must print the same one. Run it with `finer` for the newer way and without for the older.

## Weave 1

A stateful, CPU-only C++20 codec for ordered lossless desktop updates. On supported x86-64 builds, it checks for SSSE3 at runtime to speed up RGB packing and unpacking. Other CPUs use portable C++. Both paths use the same stream format. No patent or market exclusivity is claimed.

### Build and test

```
cmake -S lib/weave -B build-weave
cmake --build build-weave --config Release
ctest --test-dir build-weave -C Release --output-on-failure
```

### Minimal round trip

```cpp
#include "weave.h"

weave::Encoder encoder;
weave::Decoder decoder;
weave::View source{bgraPixels, width, height, strideInBytes};
weave::Target output{destinationPixels, width, height, outputStride};
auto packet = encoder.encode(source);
if (!packet.empty())
    decoder.decode(packet, width, height, &output, weave::blit);
```

Keep one encoder and decoder per display. Each input is a top-down 32-bit image with little-endian B, G, R, padding bytes. Alpha is normalized to 255. The first update covers every tile. Pass complete damage rectangles with `encode(source, boxes, true)` only when the platform guarantees all changes since the last accepted frame, including move destinations. Regions may overlap. Input pixels for each intersected 32 × 32 tile must be readable. When uncertain, provide a complete image and omit the hints.

Each tile record starts with a little-endian 16-bit row-major index and an 8-bit opcode. Solid uses a BGR triplet. Recall uses one dictionary index. Raw and predictive tiles specify a destination dictionary index followed by pixels or commands. Each predictive command carries a two-bit source (literal, left, above or linear extrapolation) and six-bit run length minus one. A short sample avoids speculative prediction on noisy regions. Recall is accepted by the encoder only after exact comparison. Each side retains 256 decoded tiles, about 1 MiB. The no-hint encoder also retains a 4-byte-per-pixel shadow for row comparisons. Framebuffer, packet storage and display resources are extra.

Deliver all nonempty packets in sequence, without drops or reordering. Dimensions are fixed for each stream. Reset both objects after disconnection, packet loss, dimension changes or decoding errors. The decoder validates indices, run lengths, references and completeness of the initial update. The sink can be called before an error is detected. Discard the affected surface in that case. An empty encoded vector means there is nothing to send.

Full-screen unpredictable movement is expensive for lossless RGB. This library targets sparse desktop changes. The main application also offers hardware video for motion-heavy workloads.

<!-- footer -->
<p align="center">
  <a href="https://fluxdeskk.github.io/"><img src="../../docs/mark.svg" width="40" alt="FluxDesk"></a><br>
  <sub><a href="https://fluxdeskk.github.io/">fluxdeskk.github.io</a> · Made by TLK Industries</sub>
</p>
