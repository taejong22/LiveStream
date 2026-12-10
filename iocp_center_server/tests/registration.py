"""Check the production registration path with temporary credentials."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import json
from pathlib import Path
import secrets
import select
import socket
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Barrier
from time import monotonic, sleep

from tcp_iocp import HEADER, PC_ID, connect, frame, header, running_server


OTHER_PC = PC_ID + 1
METADATA = b'{"os_type":"Windows"}'


def register_frame(token, pc_id=PC_ID):
    return frame(1, json.dumps({"token": token}).encode(), pc_id)


def read_exact(peer, size):
    data = bytearray()
    while len(data) != size:
        chunk = peer.recv(size - len(data))
        if not chunk:
            raise EOFError
        data.extend(chunk)
    return data


def expect_ack(peer, pc_id=PC_ID):
    if read_exact(peer, HEADER.size) != frame(0x81, pc_id=pc_id):
        raise AssertionError("Unexpected REGISTER_OK header")


def expect_closed(peer):
    try:
        if peer.recv(1):
            raise AssertionError("Unexpected bytes before close")
    except (ConnectionResetError, ConnectionAbortedError):
        pass


def expect_error(peer, code, failed_type, pc_id=0, *, closes=True):
    magic, version, kind, length, received_id = HEADER.unpack(read_exact(peer, HEADER.size))
    if (magic, version, kind, received_id) != (b"MP", 1, 0xFF, pc_id):
        raise AssertionError("Unexpected ERROR header")
    body = json.loads(read_exact(peer, length))
    if body != {"code": code, "for_type": failed_type}:
        raise AssertionError("Unexpected ERROR body")
    if closes:
        expect_closed(peer)


def authenticate(peer, token, pc_id=PC_ID):
    peer.sendall(register_frame(token, pc_id))
    expect_ack(peer, pc_id)


def check_authentication(port, token):
    with connect(port) as peer:
        request = register_frame(token)
        peer.sendall(request[:9])
        if select.select([peer], [], [], 0.05)[0]:
            raise AssertionError("A partial REGISTER produced a response")
        peer.sendall(request[9:] + frame(2, METADATA))
        expect_ack(peer)
        peer.sendall(frame(4) + frame(4, pc_id=OTHER_PC))
        expect_error(peer, "ID_MISMATCH", 4, PC_ID)

    for request in (register_frame(secrets.token_urlsafe(32)), register_frame(token, OTHER_PC),
                    frame(1, b'{"token":0}'), frame(1, b'{"token":"","token":""}')):
        with connect(port) as peer:
            peer.sendall(request)
            expect_error(peer, "AUTH_FAILED", 1)

    for kind in (2, 3, 4, 5):
        with connect(port) as peer:
            # A rejected data header is enough. The server must not wait for the body.
            peer.sendall(header(kind, 1024 if kind in (2, 3) else 0))
            expect_error(peer, "BAD_STATE", kind)

    for code, kind, body in (("BAD_STATE", 3, b"{}"), ("BAD_METADATA", 2, b"{}"),
                            ("BAD_STATE", 1, b"{}")):
        with connect(port) as peer:
            authenticate(peer, token)
            peer.sendall(frame(kind, body))
            expect_error(peer, code, kind, PC_ID)

    with connect(port) as peer:
        authenticate(peer, token)
        peer.sendall(frame(2, METADATA) + frame(5))
        expect_closed(peer)


def check_replacement(port, token):
    with connect(port) as old, connect(port) as new:
        authenticate(old, token)
        old.sendall(frame(2, METADATA)[:-1])
        authenticate(new, token)
        # The old session has an outstanding receive when the binding changes.
        expect_closed(old)
        with connect(port) as rejected:
            rejected.sendall(register_frame(secrets.token_urlsafe(32)))
            expect_error(rejected, "AUTH_FAILED", 1)
        new.sendall(frame(2, METADATA) + frame(4, pc_id=OTHER_PC))
        expect_error(new, "ID_MISMATCH", 4, PC_ID)


def check_concurrent_replacement(port, token):
    with ExitStack() as connections:
        peers = [connections.enter_context(connect(port)) for _ in range(8)]
        connected = Barrier(len(peers))

        def contend(peer):
            connected.wait(timeout=5)
            try:
                authenticate(peer, token)
                return True
            except (EOFError, ConnectionAbortedError, ConnectionResetError):
                return False

        with ThreadPoolExecutor(max_workers=len(peers)) as workers:
            acknowledgements = list(workers.map(contend, peers))
        remaining = [peer for peer, ack in zip(peers, acknowledgements) if ack]
        while len(remaining) > 1:
            closed, _, _ = select.select(remaining, [], [], 3)
            if not closed:
                raise AssertionError("Multiple connections stayed active for the same PC")
            for old in closed:
                expect_closed(old)
                remaining.remove(old)
        if len(remaining) != 1:
            raise AssertionError("No contender remained active")
        remaining[0].sendall(frame(2, METADATA) + frame(4, pc_id=OTHER_PC))
        expect_error(remaining[0], "ID_MISMATCH", 4, PC_ID)


def check_timeouts(port, token):
    with connect(port) as unregistered, connect(port) as no_metadata:
        started = monotonic()
        authenticate(no_metadata, token)
        for peer in (unregistered, no_metadata):
            peer.settimeout(13)
            expect_closed(peer)
            if not 9.5 <= monotonic() - started < 13:
                raise AssertionError("Registration-stage close was outside its 10-second deadline")


def check_session_limit(port, token, other_token):
    def expect_rejected():
        with connect(port) as excess:
            try:
                excess.sendall(register_frame(other_token, OTHER_PC))
            except (ConnectionResetError, ConnectionAbortedError):
                return
            expect_closed(excess)

    with connect(port) as primary:
        authenticate(primary, token)
        primary.sendall(frame(2, METADATA))
        with connect(port) as unregistered:
            unregistered.sendall(register_frame(other_token, OTHER_PC)[:9])
            for _ in range(12):
                expect_rejected()
            unregistered.shutdown(socket.SHUT_WR)
            expect_closed(unregistered)

        deadline = monotonic() + 3
        while True:
            secondary = connect(port)
            try:
                authenticate(secondary, other_token, OTHER_PC)
                break
            except (EOFError, ConnectionResetError, ConnectionAbortedError):
                secondary.close()
                if monotonic() >= deadline:
                    raise AssertionError("A closed session did not release its slot")
                sleep(0.02)
            except BaseException:
                secondary.close()
                raise

        with secondary:
            secondary.sendall(frame(2, METADATA, OTHER_PC))
            expect_rejected()
            primary.sendall(frame(4) + frame(4, pc_id=OTHER_PC))
            expect_error(primary, "ID_MISMATCH", 4, PC_ID)
            secondary.sendall(frame(5, pc_id=OTHER_PC))
            expect_closed(secondary)


def main(executable):
    # Include JSON-escaped characters and exercise a token never stored in source.
    token = secrets.token_urlsafe(32) + '"\\'
    records = []
    with TemporaryDirectory() as workspace:
        config = Path(workspace) / "registered-agents.txt"
        config.write_text(f"{PC_ID} {token}\n", encoding="ascii")
        option = f"--agents={config}"
        with running_server(executable, option, records=records) as port:
            check_authentication(port, token)
            check_replacement(port, token)
            for _ in range(5):
                check_concurrent_replacement(port, token)
            check_timeouts(port, token)

        diagnostics = [record for record in records if record["type"] == "session_error"]
        auth_rejections = [record for record in diagnostics if record["code"] == "AUTH_FAILED"]
        if (len(auth_rejections) != 5 or len({record["connection_id"] for record in auth_rejections}) != 5
            or any(record["pc_id"] != 0 for record in auth_rejections)
            or any(token in json.dumps(record) for record in diagnostics)):
            raise AssertionError("Authentication rejections were not recorded independently and safely")
        if not any(record["code"] == "ID_MISMATCH" and record["pc_id"] == PC_ID for record in diagnostics):
            raise AssertionError("Authenticated session errors could not be associated with the PC")

        config.write_text(f"{PC_ID} {token}\n{PC_ID} {token}\n", encoding="ascii")
        invalid = subprocess.run([executable, "0", "--stop-on-stdin", option],
                                 input="\n", capture_output=True, text=True, timeout=5)
        if invalid.returncode == 0 or "Listening" in invalid.stdout or token in invalid.stderr + invalid.stdout:
            raise AssertionError("Duplicate configuration was accepted or disclosed a token")

        other_token = secrets.token_urlsafe(32)
        config.write_text(f"{PC_ID} {token}\n{OTHER_PC} {other_token}\n", encoding="ascii")
        with running_server(executable, option, "--max-sessions=2") as port:
            check_session_limit(port, token, other_token)

        invalid_limit = subprocess.run([executable, "0", "--max-sessions=0"], capture_output=True, timeout=5)
        if invalid_limit.returncode == 0 or b"Listening" in invalid_limit.stdout:
            raise AssertionError("A zero session limit was accepted")

    print("PASS: registration, rejection, PC ID checks, 10s timeouts, duplicate replacement and stale close")
    print("PASS: total session limit counts unregistered connections, rejects excess and reuses freed slots")


if __name__ == "__main__":
    main(sys.argv[1])
