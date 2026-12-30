"""Collect production UART status and run a renderer check without printing."""
import argparse
import json
import time
from pathlib import Path

import serial


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", default="COM8")
    parser.add_argument("--command", choices=("status", "render-dry", "render-stress"), default="status")
    parser.add_argument("--timeout", type=float, default=900)
    parser.add_argument("--wait-ready", action="store_true")
    parser.add_argument("--watch-running", action="store_true")
    parser.add_argument("--bytes", type=int)
    parser.add_argument("--crc")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--log", type=Path)
    args = parser.parse_args()
    port = serial.Serial(port=None, baudrate=115200, timeout=0.2)
    port.dtr = False
    port.rts = False
    port.port = args.port
    port.open()
    log = args.log.open("w", encoding="utf-8") if args.log else None
    try:
        command = "status" if args.watch_running else args.command
        port.write(("\n" + command + "\n").encode("ascii"))
        running_seen = False
        accepted = args.command == "status" or args.watch_running
        capture = False
        deadline = time.monotonic() + args.timeout
        next_request = time.monotonic() + 1
        while time.monotonic() < deadline:
            if (args.command != "status" or args.wait_ready) and time.monotonic() >= next_request:
                port.write(b"status\n")
                next_request = time.monotonic() + 10
            line = port.readline().decode("utf-8", errors="replace").strip()
            if log and line:
                log.write(line + "\n")
                log.flush()
            if "test queued; no print data" in line:
                accepted = True
            if line == "Renderer busy":
                raise RuntimeError("Renderer is busy; no automatic retry")
            if line == "BEGIN_L310_PRODUCTION_JSON":
                capture = True
            elif line == "END_L310_PRODUCTION_JSON":
                capture = False
            elif capture and line.startswith("{"):
                try:
                    report = json.loads(line)
                except json.JSONDecodeError:
                    continue
                if report.get("firmware") != "0.10.0-l310-escp2" or report.get("autoPhoto") is not False:
                    raise RuntimeError("Unexpected firmware or fixed auto-photo enabled")
                if args.wait_ready and not report.get("ready"):
                    continue
                if args.command != "status":
                    dry = report["dryRun"]
                    running_seen |= dry["running"]
                    if not accepted or dry["running"]:
                        continue
                    if dry.get("stress", False) != (args.command == "render-stress"):
                        continue
                    if not dry["passed"]:
                        raise RuntimeError(dry.get("error") or "Renderer check failed")
                    if args.bytes is not None and dry["bytes"] != args.bytes:
                        raise RuntimeError("Printer stream size differs from host reference")
                    if args.crc is not None and dry["crc32"] != int(args.crc, 16):
                        raise RuntimeError("Printer stream CRC differs from host reference")
                    report["check"] = {"command": args.command, "runningObserved": running_seen,
                                       "watchOnly": args.watch_running,
                                       "referenceMatched": args.bytes is not None and args.crc is not None,
                                       "scope": "S3 renderer only; no USB print data"}
                text = json.dumps(report, ensure_ascii=False, indent=2)
                if args.output:
                    args.output.write_text(text + "\n", encoding="utf-8")
                print(text)
                return 0
        raise TimeoutError("No completed production UART check")
    finally:
        if log:
            log.close()
        port.dtr = False
        port.rts = False
        port.close()


if __name__ == "__main__":
    raise SystemExit(main())
