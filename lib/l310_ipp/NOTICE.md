# IPP And Raster Transport

Imported from the MIT-licensed `ngxson/esp32-usb-to-airprint` source snapshot
already present in the workspace on 2026-11-06.

Only the portable IPP/HTTP server, URF/PWG decoder, printer-driver interface,
and JSON string helper are used. Canon printing and scanning code is not used.
The original MIT copyright and license are in `LICENSE`.

Local changes are recorded in the source: connection limits and loopback host
testing, stricter HTTP/raster bounds, L310 error propagation, and disabling the
unused event hub in the firmware.
