"""Exercise v1 framing against the loopback IOCP test mode."""

from concurrent.futures import ThreadPoolExecutor, TimeoutError
from contextlib import ExitStack, contextmanager
import json
import select
import socket
import struct
import subprocess
import sys
from threading import Barrier


HEADER = struct.Struct("!2sBBIQ")
MAX_BODY = 65536 - HEADER.size
PC_ID = 0x0102030405060708


def header(kind, size, pc_id=PC_ID, magic=b"MP", version=1):
    return HEADER.pack(magic, version, kind, size, pc_id)


def frame(kind, body=b"", pc_id=PC_ID):
    return header(kind, len(body), pc_id) + body


def connect(port):
    return socket.create_connection(("127.0.0.1", port), timeout=5)


def receive_all(peer):
    received = bytearray()
    while block := peer.recv(4093):
        received.extend(block)
    return received


def check_echo(port, identifier, connected=None):
    pattern = struct.pack("<I", identifier) + bytes(range(256))
    first = frame(2, (pattern * 300)[:MAX_BODY])
    rest = frame(3, pattern) + frame(3, pattern[::-1])
    with connect(port) as peer:
        if connected is not None:
            connected.wait(timeout=5)
        peer.sendall(first[:7])
        if select.select([peer], [], [], 0.05)[0]:
            raise AssertionError("Incomplete header was processed")
        peer.sendall(first[7:-1])
        if select.select([peer], [], [], 0.05)[0]:
            raise AssertionError("Incomplete body was processed")
        peer.sendall(first[-1:] + frame(4) + rest)
        peer.shutdown(socket.SHUT_WR)
        received = receive_all(peer)
    if received != first + rest:
        raise AssertionError(f"Echo mismatch on connection {identifier}")


def check_header_validation(port):
    invalid_headers = (
        header(3, 1, magic=b"XX"), header(3, 1, version=2),
        header(3, MAX_BODY + 1), header(3, 0), header(3, 1, pc_id=0),
        header(4, 1), header(1, 257), header(255, 257),
    )
    for invalid in invalid_headers:
        with connect(port) as peer:
            peer.sendall(invalid)
            if peer.recv(1):
                raise AssertionError("Invalid header returned bytes")

    for kind in (0x6F, 0x81):
        with connect(port) as peer:
            echo = frame(3, b"first")
            peer.sendall(echo + frame(kind))
            reply = receive_all(peer)
            if reply[:len(echo)] != echo:
                raise AssertionError("Fatal ERROR passed an earlier frame in the FIFO")
            start = len(echo)
            magic, version, reply_type, size, pc_id = HEADER.unpack_from(reply, start)
            body = reply[start + HEADER.size:]
            if (magic, version, reply_type, size, pc_id) != (b"MP", 1, 255, len(body), 0):
                raise AssertionError("Invalid ERROR frame")
            if json.loads(body) != {"code": "BAD_TYPE", "for_type": kind}:
                raise AssertionError("Invalid ERROR body")

    with connect(port) as peer:
        # REGISTER is structurally accepted, but the test echo must not return its body.
        peer.sendall(frame(1, b'{"token":"test"}'))
        peer.shutdown(socket.SHUT_WR)
        if receive_all(peer):
            raise AssertionError("REGISTER was echoed")


def reset_connections(port):
    for _ in range(48):
        with connect(port) as peer:
            peer.sendall(frame(3, b"reset")[:-1])
            peer.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("HH", 1, 0))


def slow_connection(port):
    peer = socket.socket()
    try:
        peer.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
        peer.settimeout(5)
        peer.connect(("127.0.0.1", port))
        return peer
    except OSError:
        peer.close()
        raise


def check_queue_limit(port, batch):
    with slow_connection(port) as peer:
        try:
            peer.sendall(batch)
            # Give the server a chance to fill its send queue before allowing reads.
            select.select([], [], [peer], 0.25)
            echoed = receive_all(peer)
        except (ConnectionResetError, ConnectionAbortedError):
            return
        if len(echoed) >= len(batch):
            raise AssertionError("A slow peer did not hit the send queue limit")


@contextmanager
def running_server(executable, *options, records=None, live=False):
    server = subprocess.Popen(
        [executable, "0", "--stop-on-stdin", *options],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
    )
    try:
        with ThreadPoolExecutor(max_workers=1) as startup:
            line = startup.submit(server.stdout.readline)
            try:
                ready = line.result(timeout=5)
            except TimeoutError:
                server.kill()
                raise
        if not ready.startswith("Listening on 127.0.0.1:"):
            raise AssertionError(f"Server failed to bind: {ready!r}")
        port = int(ready.rsplit(":", 1)[1])
        if live:
            def consume():
                for line in server.stdout:
                    if line.rstrip() == "Stopped":
                        return True
                    records.append(json.loads(line))
                return False

            with ThreadPoolExecutor(max_workers=1) as output:
                reader = output.submit(consume)
                try:
                    yield port, server.pid
                    server.stdin.write("\n")
                    server.stdin.flush()
                    if server.wait(timeout=10) or not reader.result(timeout=2) or server.stderr.read():
                        raise AssertionError("Unexpected server output or exit status")
                finally:
                    if server.poll() is None:
                        server.kill()
                        server.wait(timeout=5)
            return
        yield port
        output, errors = server.communicate(input="\n", timeout=10)
        lines = output.splitlines()
        if server.returncode != 0 or not lines or lines[-1] != "Stopped" or errors:
            raise AssertionError("Unexpected server output or exit status")
        events = [json.loads(line) for line in lines[:-1]]
        if records is not None:
            records.extend(events)
    finally:
        if server.poll() is None:
            server.kill()
            server.communicate(timeout=5)


def main(executable):
    with ExitStack() as peers, running_server(executable, "--frame-echo") as port:
        connected = Barrier(16)
        with ThreadPoolExecutor(max_workers=16) as clients:
            list(clients.map(lambda identifier: check_echo(port, identifier, connected), range(16)))
        check_header_validation(port)
        reset_connections(port)
        check_queue_limit(port, frame(3, b"x") * 16000)
        check_queue_limit(port, frame(3, b"x" * MAX_BODY) * 64)

        # Leave one idle peer and one peer with backpressure open during shutdown.
        peers.enter_context(connect(port))
        slow_peer = peers.enter_context(slow_connection(port))
        slow_peer.sendall(frame(3, b"x" * MAX_BODY) * 2)
        check_echo(port, 16)

    print("PASS: 16 concurrent sessions, split/coalesced and max-size frames, header/ERROR validation, "
          "FIFO, queue bounds, 48 resets and shutdown with open peers")


if __name__ == "__main__":
    main(sys.argv[1])
