"""Exercise the storage worker using the server's redirected console as the sink."""

from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import json
from pathlib import Path
import secrets
import sys
from tempfile import TemporaryDirectory
from threading import Barrier
from time import time_ns

from registration import METADATA, authenticate, expect_closed, expect_error, read_exact, register_frame
from tcp_iocp import HEADER, PC_ID, connect, frame, running_server


def epoch_ms():
    return time_ns() // 1_000_000


def metric(pc_id, marker, measured_at):
    body = {"cpu": {"cpu_usage": 0, "cpu_temperature": None}, "memory": {}, "disk": {},
            "network": {}, "system_uptime": marker, "timestamp": measured_at}
    return frame(3, json.dumps(body).encode(), pc_id)


def fence(peer, pc_id):
    # A nonfatal error response proves preceding valid frames were handled.
    peer.sendall(frame(3, b"{}", pc_id))
    expect_error(peer, "BAD_METRIC", 3, pc_id, closes=False)


def check_normal(executable, option, tokens):
    records = []
    measured_at = epoch_ms() - 2000
    simultaneous = Barrier(12)
    with ExitStack() as open_peers, running_server(executable, option, records=records) as port:
        def client(index):
            pc_id = PC_ID + index
            with connect(port) as peer:
                simultaneous.wait(timeout=5)
                authenticate(peer, tokens[index], pc_id)
                peer.sendall(frame(2, METADATA, pc_id) + metric(pc_id, index, measured_at) + frame(5, pc_id=pc_id))
                expect_closed(peer)

        with ThreadPoolExecutor(max_workers=12) as clients:
            list(clients.map(client, range(12)))

        pc_id = PC_ID + 12
        old = open_peers.enter_context(connect(port))
        authenticate(old, tokens[12], pc_id)
        old.sendall(frame(2, METADATA, pc_id) + metric(pc_id, 12, measured_at))
        fence(old, pc_id)
        current = open_peers.enter_context(connect(port))
        authenticate(current, tokens[12], pc_id)
        expect_closed(old)
        current.sendall(frame(2, b'{"os_type":"Windows","os_version":"updated"}', pc_id)
                        + metric(pc_id, 13, measured_at))
        fence(current, pc_id)
        # The current connection remains open while server shutdown drains the queue.

    records = [r for r in records if r["type"] != "session_error"]
    if Counter(r["type"] for r in records) != {"pc_status": 27, "metadata": 14, "metric": 14}:
        raise AssertionError("Normal storage did not deliver each admitted record exactly once")
    metrics = [r for r in records if r["type"] == "metric"]
    for record in metrics:
        payload = record["payload"]
        if (record["measured_at_ms"] != measured_at or payload["timestamp"] != measured_at
            or record["received_at_ms"] <= measured_at or payload["cpu"]["cpu_usage"] != 0
            or payload["cpu"]["cpu_temperature"] is not None):
            raise AssertionError("Metric fields were changed in storage")
    if {(r["pc_id"], r["payload"]["system_uptime"]) for r in metrics} != {
        (PC_ID + min(marker, 12), marker) for marker in range(14)
    }:
        raise AssertionError("A queued metric was associated with the wrong PC or replaced")
    replacement = [r for r in records if r["pc_id"] == PC_ID + 12]
    if [r["type"] for r in replacement] != [
        "pc_status", "metadata", "metric", "pc_status", "metadata", "metric", "pc_status"
    ]:
        raise AssertionError("Replacement generation changed storage ordering")
    previous, current = replacement[:3], replacement[3:]
    if (len({r["generation"] for r in previous}) != 1 or len({r["generation"] for r in current}) != 1
        or previous[0]["generation"] >= current[0]["generation"] or not previous[0]["online"]
        or not current[0]["online"] or current[-1]["online"]
        or current[1]["payload"]["os_version"] != "updated"):
        raise AssertionError("Stale closure or shutdown changed the replacement PC state")


def fill_state_slots(port, token, pc_id):
    for admitted in range(200):
        with connect(port) as peer:
            peer.sendall(register_frame(token, pc_id))
            _, _, kind, size, received_id = HEADER.unpack(read_exact(peer, HEADER.size))
            if kind == 0x81 and size == 0 and received_id == pc_id:
                peer.sendall(frame(5, pc_id=pc_id))
                expect_closed(peer)
            elif kind == 0xFF and received_id == 0:
                if json.loads(read_exact(peer, size)) != {"code": "BUSY", "for_type": 1}:
                    raise AssertionError("Unexpected state capacity response")
                expect_closed(peer)
                return admitted
            else:
                raise AssertionError("Unexpected registration response")
    raise AssertionError("Status queue did not enforce its limit")


def check_pressure(executable, option, tokens):
    records = []
    sent = 512
    with ExitStack() as open_peers, running_server(executable, option, records=records) as port:
        primary = open_peers.enter_context(connect(port))
        authenticate(primary, tokens[0])
        # Stdout is unread until context exit. This record exceeds the pipe buffer.
        large_metadata = json.dumps({"os_type": "Windows", "os_version": "X" * 60_000}).encode()
        primary.sendall(frame(2, large_metadata))

        other_id = PC_ID + 1
        with connect(port) as other:
            authenticate(other, tokens[1], other_id)
            other.sendall(frame(2, METADATA, other_id))
            measured_at = epoch_ms() - 500
            with ThreadPoolExecutor(max_workers=2) as producers:
                a = producers.submit(primary.sendall,
                                     b"".join(metric(PC_ID, i, measured_at) for i in range(sent // 2)))
                b = producers.submit(other.sendall,
                                     b"".join(metric(other_id, i, measured_at) for i in range(sent // 2, sent)))
                a.result(timeout=5)
                b.result(timeout=5)
            fence(primary, PC_ID)
            fence(other, other_id)
            other.sendall(frame(5, pc_id=other_id))
            expect_closed(other)

        rejected_id = PC_ID + 2
        with connect(port) as rejected:
            authenticate(rejected, tokens[2], rejected_id)
            rejected.sendall(frame(2, METADATA, rejected_id))
            expect_error(rejected, "BUSY", 2, rejected_id)

        cycling_id = PC_ID + 3
        admitted = fill_state_slots(port, tokens[3], cycling_id)
        # State capacity is exhausted. The already active PC can still send and
        # gets its reserved offline event even if it remains open during shutdown.
        primary.sendall(frame(4))

    metrics = [r for r in records if r["type"] == "metric"]
    losses = [r for r in records if r["type"] == "storage_overflow"]
    dropped = sum(r["dropped_metrics"] for r in losses)
    if not dropped or len(metrics) + dropped != sent or len(metrics) > 256:
        raise AssertionError("Metric output and loss counts did not reconcile")
    if len({r["payload"]["system_uptime"] for r in metrics}) != len(metrics):
        raise AssertionError("Metric output contains a duplicate")
    if sum(r["rejected_metadata"] for r in losses) != 1 or sum(r["rejected_registrations"] for r in losses) != 1:
        raise AssertionError("Metadata or registration rejections were not reported exactly once")
    if sorted(r["pc_id"] for r in records if r["type"] == "metadata") != [PC_ID, other_id]:
        raise AssertionError("Rejected Metadata was reported as processed")
    states = [r for r in records if r["type"] == "pc_status"]
    for pc_id, connections in ((PC_ID, 1), (other_id, 1), (rejected_id, 1), (cycling_id, admitted)):
        pc_states = [r for r in states if r["pc_id"] == pc_id]
        if [r["online"] for r in pc_states] != [True, False] * connections:
            raise AssertionError("Storage saturation lost a reserved state transition")
        if any(a["generation"] != b["generation"] for a, b in zip(pc_states[::2], pc_states[1::2])):
            raise AssertionError("An offline event did not match the associated online generation")
    print(f"Backpressure: {len(metrics)} metrics printed, {dropped} dropped, "
          f"{len(states)} status events retained")


def main(executable):
    tokens = [secrets.token_urlsafe(32) for _ in range(13)]
    with TemporaryDirectory() as directory:
        config = Path(directory) / "agents.txt"
        config.write_text("".join(f"{PC_ID + i} {token}\n" for i, token in enumerate(tokens)), encoding="ascii")
        option = f"--agents={config}"
        check_normal(executable, option, tokens)
        check_pressure(executable, option, tokens)
    print("PASS: 12 concurrent sessions, owned records, FIFO across replacement, "
          "isolated backpressure policies, reserved offline events and shutdown drain")


if __name__ == "__main__":
    main(sys.argv[1])
