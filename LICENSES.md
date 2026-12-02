# Source And Licenses

The production firmware and corresponding application source are distributed
under GPL-2.0-or-later because they link the Gutenprint renderer.
The full GPL text is in `LICENSE` and `lib/gutenprint/COPYING`. Preserve upstream notices.

- Gutenprint 5.3.4: GPL-2.0-or-later; Mini-XML files retain their LGPL notices.
- The portable IPP/HTTP/URF/PWG code: MIT, `lib/l310_ipp/LICENSE` and `NOTICE.md`.
- pngle: MIT, `lib/pngle/LICENSE`; miniz retains its own source-file notice.
- Lucide icons: ISC, `web/LICENSE-LUCIDE`.
- Arduino-ESP32 and ESP-IDF: their respective upstream licenses, provided
  with the pinned PlatformIO framework and SDK packages.

Local Gutenprint changes include static L310 registration, the private config
header, PSRAM allocation including XML strings, an ESP-IDF small-parameter heap,
cooperative yields, filtered
resolution profiles, and bounded dynamically sized compressed weave buffers.
The IPP changes include strict framing, a four-connection limit, same-host
WebUI CORS, L310 raster transport, and propagation of late USB failures.

The release includes application, library, profile, and build source needed
for `l310_production`. Historical fixed-photo assets, flash dumps, credentials,
and personal media are intentionally not distributed. The production build
does not need those assets.
