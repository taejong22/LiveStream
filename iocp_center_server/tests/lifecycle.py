"""Exercise real v1 Heartbeat deadlines and connection cleanup on loopback."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from pathlib import Path
import secrets
import select
import socket
import struct
import sys
from tempfile import TemporaryDirectory
from time import monotonic, sleep

from registration import METADATA, authenticate, expect_closed, expect_error
from tcp_iocp import PC_ID, connect, frame, running_server


HEARTBEAT_INTERVAL = 30
HEARTBEAT_TIMEOUT = 2 * HEARTBEAT_INTERVAL


def wait_until(target):
    delay = target - monotonic()
    if delay > 0:
        sleep(delay)


def register_ready(peer, token, pc_id):
    started = monotonic()
    authenticate(peer, token, pc_id)
    peer.sendall(frame(2, METADATA, pc_id))
    return started


def check_current(peer, pc_id):
    peer.sendall(frame(4, pc_id=pc_id) + frame(4, pc_id=pc_id + 10))
    expect_error(peer, "ID_MISMATCH", 4, pc_id)


def check_disconnects(port, token):
    for disconnect in ("fin", "rst", "goodbye"):
        with connect(port) as old:
            register_ready(old, token, PC_ID)
            if disconnect == "rst":
                old.sendall(frame(2, METADATA)[:-1])
                old.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("HH", 1, 0))
                old.close()
            else:
                if disconnect == "fin":
                    old.shutdown(socket.SHUT_WR)
                else:
                    old.sendall(frame(5))
                expect_closed(old)
            with connect(port) as current:
                register_ready(current, token, PC_ID)
                check_current(current, PC_ID)


def assert_alive(peer):
    if select.select([peer], [], [], 0)[0]:
        raise AssertionError("Session closed or sent data before its deadline")


def expect_timeout(peer, started):
    peer.settimeout(max(1, started + HEARTBEAT_TIMEOUT + 2 - monotonic()))
    expect_closed(peer)
    elapsed = monotonic() - started
    if not HEARTBEAT_TIMEOUT - 0.25 <= elapsed <= HEARTBEAT_TIMEOUT + 2:
        raise AssertionError(f"Unexpected heartbeat timeout after {elapsed:.2f}s")


def reconnect_at_expiry(port, token, old, pc_id, started, offset):
    wait_until(started + HEARTBEAT_TIMEOUT + offset)
    with connect(port) as current:
        register_ready(current, token, pc_id)
        expect_closed(old)
        check_current(current, pc_id)


def check_heartbeat_timeouts(port, token):
    with ExitStack() as stack, ThreadPoolExecutor(max_workers=3) as racers:
        quiet = stack.enter_context(connect(port))
        quiet_started = register_ready(quiet, token, PC_ID)
        refreshed = stack.enter_context(connect(port))
        refreshed_started = register_ready(refreshed, token, PC_ID + 1)
        races = []
        for index, offset in enumerate((-0.075, 0, 0.075), start=2):
            pc_id = PC_ID + index
            old = stack.enter_context(connect(port))
            started = register_ready(old, token, pc_id)
            old.sendall(frame(2, METADATA, pc_id)[:-1])
            races.append(racers.submit(reconnect_at_expiry, port, token, old, pc_id, started, offset))

        # A missed 30s heartbeat is tolerated. Metadata does not reset its timer.
        wait_until(quiet_started + HEARTBEAT_INTERVAL + 0.05)
        assert_alive(quiet)
        quiet.sendall(frame(2, METADATA))
        assert_alive(refreshed)
        wait_until(refreshed_started + HEARTBEAT_INTERVAL)
        heartbeat_sent = monotonic()
        refreshed.sendall(frame(4, pc_id=PC_ID + 1))
        expect_timeout(quiet, quiet_started)
        assert_alive(refreshed)
        for race in races:
            race.result(timeout=5)
        expect_timeout(refreshed, heartbeat_sent)


def main(executable, *options):
    token = secrets.token_urlsafe(32)
    records = []
    with TemporaryDirectory() as directory:
        config = Path(directory) / "agents.txt"
        config.write_text("".join(f"{PC_ID + index} {token}\n" for index in range(6)), encoding="ascii")
        with ExitStack() as open_peers, running_server(
            executable, f"--agents={config}", *options, records=records
        ) as port:
            check_disconnects(port, token)
            check_heartbeat_timeouts(port, token)
            # Leave a receive outstanding and an incomplete frame during server shutdown.
            peer = open_peers.enter_context(connect(port))
            register_ready(peer, token, PC_ID)
            peer.sendall(frame(2, METADATA)[:-1])

    active = {}
    refreshed_states = []
    for record in records:
        if record["type"] != "pc_status":
            continue
        pc_id, generation = record["pc_id"], record["generation"]
        if pc_id == PC_ID + 1:
            refreshed_states.append(record["online"])
        if record["online"]:
            active[pc_id] = generation
        elif active.pop(pc_id, None) != generation:
            raise AssertionError("Late offline event changed a replacement generation")
    if active or refreshed_states != [True, False]:
        raise AssertionError("Heartbeat expiry or shutdown did not publish its offline event")

    print("PASS: 30s heartbeat, both 60s deadlines, FIN/RST/GOODBYE, "
          "three timeout/reconnect races, ordered status output and shutdown with an outstanding receive")


if __name__ == "__main__":
    main(*sys.argv[1:])
