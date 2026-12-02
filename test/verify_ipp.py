"""Verify the portable IPP server on loopback; output is files, never USB."""
import argparse
import hashlib
import http.client
import json
import os
import socket
import struct
import subprocess
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def attribute(tag, name, value):
    name = name.encode("ascii")
    value = value.encode("utf-8") if isinstance(value, str) else value
    return bytes([tag]) + struct.pack(">H", len(name)) + name + struct.pack(">H", len(value)) + value


def request(operation, port, extra=(), job=()):
    body = struct.pack(">BBHI", 2, 0, operation, 7) + b"\x01"
    body += attribute(0x47, "attributes-charset", "utf-8")
    body += attribute(0x48, "attributes-natural-language", "en")
    body += attribute(0x45, "printer-uri", f"ipp://127.0.0.1:{port}/ipp/print")
    for item in extra:
        body += attribute(*item)
    if job:
        body += b"\x02"
        for item in job:
            body += attribute(*item)
    return body + b"\x03"


def response(raw):
    if len(raw) < 9:
        raise AssertionError("Short IPP response")
    result = {"status": struct.unpack_from(">H", raw, 2)[0], "attributes": {}}
    at = 8
    name = ""
    while at < len(raw):
        tag = raw[at]
        at += 1
        if tag == 3:
            break
        if tag < 16:
            continue
        name_bytes = struct.unpack_from(">H", raw, at)[0]
        at += 2
        if name_bytes:
            name = raw[at:at + name_bytes].decode("utf-8")
        at += name_bytes
        count = struct.unpack_from(">H", raw, at)[0]
        at += 2
        value = raw[at:at + count]
        at += count
        result["attributes"].setdefault(name, []).append(
            value.decode("utf-8", errors="replace") if tag >= 0x40 else value.hex())
    return result


def call(port, body, headers=None, chunked=False):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=180)
    try:
        pieces = (body[at:at + 37] for at in range(0, len(body), 37)) if chunked else body
        connection.request("POST", "/ipp/print", pieces,
                           {"Content-Type": "application/ipp", **(headers or {})},
                           encode_chunked=chunked)
        reply = connection.getresponse()
        assert reply.status == 200, reply.status
        return response(reply.read())
    finally:
        connection.close()


def raster(pwg=False, pages=1, color=False):
    width, height, dpi = 2480, 3508, 300
    if pwg:
        data = bytearray(b"RaS2")
    else:
        data = bytearray(b"UNIRAST\0" + struct.pack(">I", pages))
    for _ in range(pages):
        if pwg:
            header = bytearray(1796)
            for offset, value in ((276, dpi), (280, dpi), (372, width), (376, height),
                                  (384, 8), (388, 24), (392, width * 3), (400, 19)):
                struct.pack_into(">I", header, offset, value)
        else:
            header = bytearray(32)
            header[:4] = bytes([24, 1, 1, 4])
            struct.pack_into(">III", header, 12, width, height, dpi)
        data += header
        row = 0
        while row < height:
            repeat = min(256, height - row, 868 - row % 868) if color else min(256, height - row)
            data.append(repeat - 1)
            if color:
                pixel = ((0, 255, 255), (255, 0, 255), (255, 255, 0), (0, 0, 0))[(row // 868) % 4]
                for x in range(0, width, 128):
                    data.append(min(128, width - x) - 1)
                    data += bytes(pixel)
            else:
                data.append(128)
            row += repeat
    return bytes(data)

def control(port, mode):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    try:
        connection.request("GET", "/test/" + mode)
        reply = connection.getresponse()
        assert reply.status == 200
        reply.read()
    finally:
        connection.close()


def http_probe(port, headers, body=b""):
    with socket.create_connection(("127.0.0.1", port), timeout=10) as connection:
        connection.sendall(
            f"POST /ipp/print HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n".encode() +
            headers + b"Connection: close\r\n\r\n" + body)
        connection.shutdown(socket.SHUT_WR)
        reply = bytearray()
        while True:
            piece = connection.recv(4096)
            if not piece:
                return bytes(reply)
            reply += piece


def integer(result, name):
    return int(result["attributes"][name][0], 16)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", required=True, type=Path)
    parser.add_argument("--profiles", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--port", type=int, default=18632)
    args = parser.parse_args()
    assert 10000 <= args.port <= 65535
    args.output.mkdir(parents=True, exist_ok=True)
    with socket.socket() as check:
        check.bind(("127.0.0.1", args.port))
    environment = dict(os.environ, STP_DATA_PATH=str(args.profiles))
    with (args.output / "server.log").open("wb") as log:
        process = subprocess.Popen([str(args.server), str(args.port), str(args.output)],
                                   stdout=log, stderr=log, env=environment)
        try:
            deadline = time.monotonic() + 10
            while True:
                try:
                    with socket.create_connection(("127.0.0.1", args.port), timeout=1):
                        break
                except OSError:
                    assert process.poll() is None, "Host server exited"
                    if time.monotonic() > deadline:
                        raise TimeoutError("Host IPP did not start")
                    time.sleep(0.1)
            checks = []
            attrs = call(args.port, request(0x0b, args.port))
            assert attrs["status"] == 0
            formats = attrs["attributes"]["document-format-supported"]
            assert "image/pwg-raster" in formats and "image/urf" in formats
            assert "application/vnd.cups-raw" in formats
            assert attrs["attributes"]["printer-resolution-default"] == [struct.pack(">iiB", 300, 300, 3).hex()]
            assert "application/pdf" not in formats and "image/jpeg" not in formats
            checks.append("Implemented raster/native formats; 300 DPI default remains in supported resolutions")
            bad = call(args.port, request(4, args.port, ((0x49, "document-format", "application/pdf"),)))
            assert bad["status"] == 0x040a
            checks.append("Unsupported PDF document refused before output")
            for pwg in (False, True):
                fmt = "image/pwg-raster" if pwg else "image/urf"
                result = call(args.port, request(2, args.port, ((0x49, "document-format", fmt),)) + raster(pwg))
                assert result["status"] == 0, result
            first = (args.output / "job-1.prn").read_bytes()
            second = (args.output / "job-2.prn").read_bytes()
            assert first == second and len(first) > 0
            checks.append("URF and PWG over HTTP generate identical L310 printer streams")
            colour_stream = b""
            for pwg in (False, True):
                fmt = "image/pwg-raster" if pwg else "image/urf"
                colored = call(args.port, request(2, args.port, ((0x49, "document-format", fmt),)) +
                               raster(pwg, color=True), chunked=True)
                assert colored["status"] == 0 and integer(colored, "job-state") == 9, colored
            files = [args.output / "job-3.prn", args.output / "job-4.prn"]
            assert all(path.is_file() for path in files)
            colour_stream = files[0].read_bytes()
            assert colour_stream == files[1].read_bytes() and len(colour_stream) > 4096
            checks.append("Dense CMYK input over fragmented chunked HTTP; URF/PWG printer bytes match")
            multi = call(args.port, request(2, args.port, ((0x49, "document-format", "image/urf"),)) + raster(pages=2))
            assert multi["status"] == 0
            checks.append("Two-page A4 job")
            broken = call(args.port, request(2, args.port, ((0x49, "document-format", "image/urf"),)) + raster()[:-1])
            assert broken["status"] >= 0x0400, broken
            checks.append("Truncated page fails without a completed-job claim")
            for index, body in enumerate((b"broken", b"UNIRAST\0" + struct.pack(">I", 1)), 5):
                invalid = call(args.port, request(2, args.port) + body)
                assert invalid["status"] >= 0x0400
            checks.append("Malformed and header-only streams refused")
            control(args.port, "fail-close")
            late = call(args.port, request(2, args.port) + raster())
            assert late["status"] == 0x0504 and integer(late, "job-state") == 8, late
            checks.append("Late platform flush failure is aborted, not completed")
            control(args.port, "fail-write")
            failed = call(args.port, request(2, args.port) + raster(color=True))
            assert failed["status"] >= 0x0400 and integer(failed, "job-state") == 8, failed
            checks.append("Mid-stream output failure ends without replay")
            control(args.port, "slow")
            with ThreadPoolExecutor(max_workers=1) as pool:
                printing = pool.submit(call, args.port, request(2, args.port) + raster(color=True))
                deadline = time.monotonic() + 10
                while True:
                    jobs = call(args.port, request(0x0a, args.port,
                                ((0x44, "requested-attributes", "all"),)))
                    states = jobs["attributes"].get("job-state", [])
                    ids = jobs["attributes"].get("job-id", [])
                    running = next((int(ids[i], 16) for i, state in enumerate(states) if int(state, 16) == 5), None)
                    if running:
                        break
                    assert not printing.done(), "Job finished before cancellation test"
                    assert time.monotonic() < deadline, "No processing job"
                    time.sleep(0.05)
                canceled = call(args.port, request(8, args.port,
                                ((0x21, "job-id", struct.pack(">I", running)),)))
                assert canceled["status"] == 0
                stopped = printing.result(timeout=30)
                assert integer(stopped, "job-state") == 7, stopped
            checks.append("Concurrent Cancel-Job stops the renderer and settles as canceled")
            control(args.port, "reset")
            for headers in (b"Content-Length: -1\r\n", b"Content-Length: 0\r\nContent-Length: 0\r\n",
                            b"Content-Length: 0\r\nTransfer-Encoding: chunked\r\n",
                            b"Transfer-Encoding: gzip\r\n"):
                assert http_probe(args.port, headers).startswith(b"HTTP/1.1 400 "), headers
            checks.append("Conflicting or invalid HTTP framing is rejected")
            document = request(2, args.port) + raster()
            for trailer in (b"X\r\n0\r\n\r\n", b"\r\n0\r\n"):
                malformed = http_probe(args.port,
                    b"Content-Type: application/ipp\r\nTransfer-Encoding: chunked\r\n",
                    f"{len(document):x}\r\n".encode() + document + trailer)
                raw = malformed.split(b"\r\n\r\n", 1)[1]
                assert response(raw)["status"] >= 0x0400
            checks.append("Truncated chunk terminators and bad chunk delimiters never claim completion")
            native = b"\0\0\x1b@\x1b(G\x01\0\x01" + bytes(range(256)) * 8192
            raw_result = call(args.port, request(2, args.port,
                              ((0x49, "document-format", "application/vnd.cups-raw"),)) + native,
                              chunked=True)
            assert raw_result["status"] == 0 and integer(raw_result, "job-state") == 9, raw_result
            native_file = args.output / f"job-{integer(raw_result, 'job-id')}.prn"
            assert native_file.read_bytes() == native
            checks.append("2 MiB native printer stream passes through byte-for-byte without raster rendering")
            for invalid_native in (b"%PDF-1.7\n\x1b@", b"\x89PNG\r\n\x1b@", b"\xff\xd8\x1b@", b"plain text"):
                rejected = call(args.port, request(2, args.port,
                                ((0x49, "document-format", "application/vnd.cups-raw"),)) + invalid_native)
                assert rejected["status"] >= 0x0400, rejected
                rejected_file = args.output / f"job-{integer(rejected, 'job-id')}.prn"
                assert not rejected_file.read_bytes()
            checks.append("Mislabeled PDF/PNG/JPEG/text rejected before any native printer output")
            control(args.port, "fail-write")
            raw_failure = call(args.port, request(2, args.port,
                               ((0x49, "document-format", "application/vnd.cups-raw"),)) + native)
            assert raw_failure["status"] >= 0x0400 and integer(raw_failure, "job-state") == 8
            control(args.port, "reset")
            checks.append("Native output failure aborts without replay or a completed-job claim")
            standard = []
            for name in ("ipp-1.1.test", "ipp-2.0.test"):
                run = subprocess.run(["ipptool", "-I", "-t",
                                      f"ipp://127.0.0.1:{args.port}/ipp/print", name],
                                     capture_output=True, text=True, timeout=90)
                (args.output / f"{name}.log").write_text(run.stdout + run.stderr)
                standard.append({"name": name, "passed": run.stdout.count("[PASS]"),
                                 "failed": run.stdout.count("[FAIL]"), "exitCode": run.returncode})
            assert all(suite["failed"] == 0 and suite["exitCode"] == 0 for suite in standard), standard
            result = {"passed": True, "scope": "Loopback host; no ESP32 or physical printer",
                      "checks": checks, "streamSha256": hashlib.sha256(first).hexdigest(),
                      "streamBytes": len(first), "standardSuites": standard}
            result["colourStreamBytes"] = len(colour_stream)
            result["colourStreamSha256"] = hashlib.sha256(colour_stream).hexdigest()
            (args.output / "verification.json").write_text(json.dumps(result, indent=2))
            print(json.dumps(result, indent=2))
        finally:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=10)


if __name__ == "__main__":
    main()
