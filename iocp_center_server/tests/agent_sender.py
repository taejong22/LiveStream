"""Send actual Agent JSON over v1 at 1 Hz and check sustained process resources."""

from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import secrets
import socket
import struct
import sys
from tempfile import TemporaryDirectory
from threading import Barrier
from time import monotonic, sleep, time_ns

from lifecycle import wait_until
from registration import expect_ack, expect_closed, register_frame
from tcp_iocp import PC_ID, connect, frame, running_server
from telemetry import collect_payloads


class ProcessMemory(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
        (name, ctypes.c_size_t) for name in (
            "peak_working_set", "working_set", "peak_paged_pool", "paged_pool",
            "peak_nonpaged_pool", "nonpaged_pool", "commit", "peak_commit", "private_bytes"
        )
    ]


def process_usage(pid):
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    psapi = ctypes.WinDLL("psapi", use_last_error=True)
    kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.GetProcessHandleCount.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD))
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    psapi.GetProcessMemoryInfo.argtypes = (wintypes.HANDLE, ctypes.POINTER(ProcessMemory), wintypes.DWORD)
    handle = kernel.OpenProcess(0x0400 | 0x0010, False, pid)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        count = wintypes.DWORD()
        memory = ProcessMemory()
        memory.size = ctypes.sizeof(memory)
        if (not kernel.GetProcessHandleCount(handle, ctypes.byref(count))
            or not psapi.GetProcessMemoryInfo(handle, ctypes.byref(memory), memory.size)):
            raise ctypes.WinError(ctypes.get_last_error())
        return count.value, memory.private_bytes
    finally:
        kernel.CloseHandle(handle)


def send_agent(port, pc_id, token, metadata, template, count, connected):
    """Return the exact measurement timestamp for each v1 Metric sent."""
    timestamps = []
    with connect(port) as peer:
        registration = register_frame(token, pc_id)
        peer.sendall(registration[:7])
        peer.sendall(registration[7:] + frame(2, metadata, pc_id))
        expect_ack(peer, pc_id)
        connected.wait(timeout=10)
        started = monotonic()
        for index in range(count):
            wait_until(started + index)
            timestamp = time_ns() // 1_000_000
            timestamps.append(timestamp)
            metric = dict(template, timestamp=timestamp, system_uptime=index)
            packet = frame(3, json.dumps(metric, ensure_ascii=False).encode("utf-8"), pc_id)
            if index == 30:
                update = dict(json.loads(metadata), os_version="정상 주기 검증")
                packet = (frame(4, pc_id=pc_id)
                          + frame(2, json.dumps(update, ensure_ascii=False).encode("utf-8"), pc_id) + packet)
            elif index and index % 30 == 0:
                packet = frame(4, pc_id=pc_id) + packet
            peer.sendall(packet)
        peer.sendall(frame(5, pc_id=pc_id))
        expect_closed(peer)
    return pc_id, timestamps


def churn(port, tokens, workers, repeats):
    def cycle(index):
        pc_id, token = PC_ID + index, tokens[index]
        for _ in range(repeats):
            with connect(port) as peer:
                peer.sendall(register_frame(token, pc_id) + frame(5, pc_id=pc_id))
                expect_ack(peer, pc_id)
                expect_closed(peer)
            with connect(port) as reset:
                reset.sendall(register_frame(token, pc_id)[:9])
                reset.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("HH", 1, 0))

    list(workers.map(cycle, range(len(tokens))))


def at_idle(pid, baseline_handles=None):
    for _ in range(30):
        current = process_usage(pid)
        if baseline_handles is None or current[0] <= baseline_handles:
            return current
        sleep(0.1)
    raise AssertionError(f"Handle count did not return to baseline: {current[0]} > {baseline_handles}")


def main(executable, agent, count=70, clients=16):
    metadata, raw_metric = collect_payloads(agent)
    template = json.loads(raw_metric)
    tokens = [secrets.token_urlsafe(32) for _ in range(clients)]
    records = []
    with TemporaryDirectory() as directory:
        config = Path(directory) / "agents.txt"
        config.write_text("".join(f"{PC_ID + i} {token}\n" for i, token in enumerate(tokens)), encoding="ascii")
        with running_server(executable, f"--agents={config}", records=records, live=True) as (port, pid):
            connected = Barrier(clients)
            with ThreadPoolExecutor(max_workers=clients) as workers:
                # Measure repeated growth against an idle server after warm-up.
                churn(port, tokens, workers, 8)
                sleep(0.25)
                usage = [at_idle(pid)]
                initial_handles = usage[0][0]
                pending = [workers.submit(send_agent, port, PC_ID + i, token, metadata, template, count, connected)
                           for i, token in enumerate(tokens)]
                expected = dict(job.result(timeout=count + 15) for job in pending)
                usage.append(at_idle(pid, initial_handles))
                for _ in range(5):
                    churn(port, tokens, workers, 8)
                    usage.append(at_idle(pid, initial_handles))

    if any(record["type"] == "storage_overflow" and any(
        record[key] for key in ("dropped_metrics", "rejected_metadata", "rejected_registrations")
    ) for record in records):
        raise AssertionError("Telemetry or status overflow occurred with a continuously drained console")
    processed = {pc_id: [] for pc_id in expected}
    updates = Counter()
    latency = []
    for record in records:
        pc_id = record.get("pc_id")
        if record["type"] == "metric":
            payload = record["payload"]
            timestamps = processed[pc_id]
            if (payload["system_uptime"] != len(timestamps)
                or payload["timestamp"] != record["measured_at_ms"]):
                raise AssertionError("Metric loss, duplication, or reordering")
            timestamps.append(payload["timestamp"])
            latency.append(record["received_at_ms"] - record["measured_at_ms"])
        elif record["type"] == "metadata":
            updates[pc_id] += 1
            if updates[pc_id] == 2 and record["payload"]["os_version"] != "정상 주기 검증":
                raise AssertionError("UTF-8 metadata update changed in transit")
    if processed != expected or updates != Counter({pc_id: 1 + (count > 30) for pc_id in expected}):
        raise AssertionError("Missing or mismatched telemetry")
    spreads = [later - earlier for series in expected.values() for earlier, later in zip(series, series[1:])]
    if not all(900 <= interval <= 1100 for interval in spreads):
        raise AssertionError("The sender did not sustain a 1-second cadence")
    private = [sample[1] for sample in usage]
    if max(private) - min(private) > 8 * 1024 * 1024:
        raise AssertionError(f"Private bytes did not stabilize after warmup: {private}")
    print(f"PASS normal 1 Hz: {clients} PCs, {len(latency)} metrics, zero loss/overflow, "
          f"sample intervals {min(spreads)}-{max(spreads)} ms, max localhost receive delay {max(latency)} ms")
    print(f"PASS resources: {12 * 8 * clients} connections, handles {[sample[0] for sample in usage]}, "
          f"private KiB {[value // 1024 for value in private]}")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], *(int(x) for x in sys.argv[3:]))
