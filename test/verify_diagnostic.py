"""No-printer bench checks over UART; does not connect the PC to the AP."""
import argparse
import json
import sys
import time

import serial

sys.stdout.reconfigure(encoding="utf-8")


def request(port, command, timeout=12):
    marker = {
        "trace": "BEGIN_L310_RUNTIME_JSON",
        "diag": "BEGIN_L310_DIAGNOSTICS_JSON",
        "report": "BEGIN_L310_PROBE_JSON",
        "ramtest": "BEGIN_L310_RAMTEST_JSON",
    }[command]
    port.write((command + "\n").encode("ascii"))
    deadline = time.monotonic() + timeout
    capturing = False
    while time.monotonic() < deadline:
        line = port.readline().decode("utf-8", errors="replace").strip()
        if line == marker:
            capturing = True
        elif capturing and line.startswith("{"):
            try:
                return json.loads(line)
            except json.JSONDecodeError:
                capturing = False
    raise RuntimeError(f"No complete {command} response")


def reset(port):
    port.dtr = False
    port.rts = True
    time.sleep(0.1)
    port.rts = False
    time.sleep(1.5)
    port.reset_input_buffer()


def wait_phase(port, name, minimum_ms, maximum_seconds):
    deadline = time.monotonic() + maximum_seconds
    while time.monotonic() < deadline:
        trace = request(port, "trace")
        assert trace["firmware"] == "0.4.2-usbdiag", trace
        assert trace["traceSchema"] == 2
        assert not trace["storageError"], trace["storageError"]
        current = trace["currentBoot"]
        metrics = current["metrics"]
        assert not metrics["faultFlags"], metrics
        assert metrics["apReady"], metrics
        if current["stage"] == name and metrics["ms"] >= minimum_ms:
            return trace
        time.sleep(2)
    raise RuntimeError(f"Did not reach {name}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", default="COM8")
    args = parser.parse_args()
    port = serial.Serial(port=None, baudrate=115200, timeout=0.2)
    port.dtr = False
    port.rts = False
    port.port = args.port
    port.open()
    try:
        reset(port)
        initial_trace = request(port, "trace")
        assert initial_trace["firmware"] == "0.4.2-usbdiag"
        original_field = initial_trace["lastUsbOrFaultRun"]
        original_report = request(port, "report")
        assert not original_report["connected"] and not original_report["seenThisBoot"], (
            "Bench must have no printer attached"
        )
        memory_test = request(port, "ramtest")
        assert memory_test["passed"], memory_test
        assert memory_test["usbClientStackBytes"] == 12288
        after_test = request(port, "report")
        assert after_test == original_report, "RAM self-test changed the printer report"
        snapshots = []
        for name, minimum in (
            ("usb_off", 5000),
            ("enum_original_schedule", 35000),
            ("enum_cooperative_schedule", 65000),
            ("printer_class_reads", 95000),
        ):
            snapshots.append(wait_phase(port, name, minimum, 45))
        assert not snapshots[0]["currentBoot"]["metrics"]["hostInstalled"]
        assert not snapshots[1]["cooperativeUsb"]
        assert snapshots[2]["cooperativeUsb"]
        assert not snapshots[2]["classReadsEnabled"]
        assert snapshots[3]["classReadsEnabled"]
        for trace in snapshots:
            metrics = trace["currentBoot"]["metrics"]
            assert metrics["idleHooksReady"]
            assert not metrics["deviceSeen"], "Bench must have no printer attached"
            assert not metrics["daemonErrors"]
            assert not metrics["clientErrors"]
            assert trace["lastUsbOrFaultRun"] == original_field, (
                "Bench or RAM self-test changed the saved USB fault archive"
            )
        before = snapshots[-1]["currentBoot"]
        time.sleep(2)
        reset(port)
        readback = wait_phase(port, "usb_off", 5000, 20)
        previous = readback["previousBoot"]
        assert previous and previous["boot"] == before["boot"]
        assert previous["stage"] == "printer_class_reads"
        assert readback["currentBoot"]["boot"] == before["boot"] + 1
        assert readback["lastUsbOrFaultRun"] == original_field, (
            "Restart changed the saved USB fault archive"
        )
        assert any(event["tag"] == "stage_enter" and event["value"] == 4
                   for event in previous["events"])
        diagnostics = request(port, "diag")
        assert diagnostics["firmware"] == "0.4.2-usbdiag"
        assert diagnostics["network"]["apReady"]
        assert diagnostics["network"]["dhcpStarted"]
        assert len(diagnostics["http"]["checks"]) == 3
        assert all(check["status"] == 200 and check["complete"]
                   for check in diagnostics["http"]["checks"])
        print(json.dumps({
            "scope": "UART bench without a printer; wireless client path not tested",
            "passed": True,
            "memorySelfTest": memory_test,
            "printerReportUnchangedBySelfTest": True,
            "previousUsbFaultArchiveUnchanged": True,
            "phases": snapshots,
            "restartPersistence": {"passed": True, "readback": readback},
            "localHttpSelfTest": diagnostics,
        }, ensure_ascii=False, indent=2))
        return 0
    finally:
        port.dtr = False
        port.rts = False
        port.close()


if __name__ == "__main__":
    raise SystemExit(main())
