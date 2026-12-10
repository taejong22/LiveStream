"""Exercise production telemetry validation with exact Agent JSON payloads."""

from concurrent.futures import ThreadPoolExecutor
from copy import deepcopy
import json
from pathlib import Path
import secrets
import select
import subprocess
import sys
from tempfile import TemporaryDirectory
from time import time_ns

from registration import OTHER_PC, authenticate, expect_error
from tcp_iocp import PC_ID, connect, frame, running_server


def collect_payloads(agent):
    def collect(stream):
        payloads = {}
        for line in stream:
            kind = json.loads(line)["type"]
            if kind in ("metadata", "metric"):
                payloads.setdefault(kind, line.split(b'"payload":', 1)[1].rstrip(b"\r\n")[:-1])
            if len(payloads) == 2:
                return payloads["metadata"], payloads["metric"]
        raise AssertionError("Agent did not emit both standalone payloads")

    agent_process = subprocess.Popen([agent, "--standalone"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    with ThreadPoolExecutor(1) as reader:
        try:
            return reader.submit(collect, agent_process.stdout).result(timeout=20)
        finally:
            if agent_process.poll() is None:
                agent_process.terminate()
            agent_process.wait(timeout=5)


def body(value):
    return json.dumps(value, separators=(",", ":")).encode()


def finish_with_id_check(peer, pc_id=PC_ID):
    peer.sendall(frame(4, pc_id=OTHER_PC if pc_id == PC_ID else PC_ID))
    expect_error(peer, "ID_MISMATCH", 4, pc_id)


def invalid_metrics(real_metric):
    for key, subfield, value in (
        ("cpu", "cpu_usage", "wrong type"), ("cpu", "cpu_usage", 100.01),
        ("cpu", "cpu_temperature", -274), ("network", "packet_loss", -1),
        ("network", "rtt", -0.1), ("network", "jitter", 1e60),
        ("memory", "memory_used", -1), ("disk", "volumes", [{"volume_id": "", "disk_usage": 0}]),
        ("disk", "volumes", [{"volume_id": "C:", "disk_usage": 101}]),
    ):
        metric = deepcopy(real_metric)
        metric[key][subfield] = value
        yield body(metric)
    for ids in (["", "valid"], ["same", "same"], ["control\x00", "valid"]):
        metric = deepcopy(real_metric)
        metric["gpus"] = [{"gpu_id": device} for device in ids]
        yield body(metric)
    now = time_ns() // 1_000_000
    for timestamp in (None, 0, now - 301_000, now + 301_000, 2**64 - 1):
        yield body(dict(real_metric, timestamp=timestamp))
    missing = dict(real_metric)
    del missing["timestamp"]
    yield body(missing)
    yield b'{"cpu":'


def main(executable, agent):
    metadata, metric = collect_payloads(agent)
    metadata_update = body(dict(json.loads(metadata), os_version="telemetry-test"))
    real_metric = json.loads(metric)
    now = time_ns() // 1_000_000
    nullable = {
        "cpu": {"cpu_usage": 0, "cpu_temperature": None},
        "memory": {"memory_usage": None, "memory_used": 0, "memory_available": None},
        "disk": {"physical_disks": None, "volumes": [{"volume_id": "C:", "disk_usage": 100}]},
        "network": {"rtt": 0, "jitter": None, "packet_loss": 0, "connection_status": False},
        "gpus": [{"gpu_id": "new-device", "gpu_usage": 0, "temperature": None}],
        "system_uptime": 0,
        "timestamp": now - 120_000,
    }

    token, other_token = secrets.token_urlsafe(32), secrets.token_urlsafe(32)
    with TemporaryDirectory() as directory:
        config = Path(directory) / "agents.txt"
        config.write_text(f"{PC_ID} {token}\n{OTHER_PC} {other_token}\n", encoding="ascii")
        with running_server(executable, f"--agents={config}") as port:
            with connect(port) as peer:
                authenticate(peer, token)
                peer.sendall(frame(2, metadata) + frame(3, metric) + frame(2, metadata_update)
                             + frame(3, body(nullable)) + frame(3, body(dict(nullable, timestamp=now + 120_000))))
                finish_with_id_check(peer)

            for invalid in invalid_metrics(real_metric):
                with connect(port) as peer:
                    authenticate(peer, token)
                    peer.sendall(frame(2, metadata) + frame(3, invalid))
                    expect_error(peer, "BAD_METRIC", 3, PC_ID, closes=False)
                    peer.sendall(frame(3, metric))
                    finish_with_id_check(peer)

            with connect(port) as peer:
                authenticate(peer, token)
                peer.sendall(frame(2, metadata) + frame(3, b"{}") * 8)
                expect_error(peer, "BAD_METRIC", 3, PC_ID, closes=False)
                if select.select([peer], [], [], 0.15)[0]:
                    raise AssertionError("BAD_METRIC responses were not throttled")
                peer.sendall(frame(3, metric))
                finish_with_id_check(peer)

            for invalid in (
                b'{"os_type":false}', b'{"os_type":"Windows","logical_processor_count":0}',
                b'{"os_type":"Windows","disks":[{"disk_id":"disk"},{"disk_id":"disk"}]}',
                b'{"os_type":"Windows","network_interfaces":[{"interface_id":"  "}]}',
            ):
                with connect(port) as bad, connect(port) as other:
                    authenticate(bad, token)
                    authenticate(other, other_token, OTHER_PC)
                    bad.sendall(frame(2, metadata) + frame(2, invalid))
                    expect_error(bad, "BAD_METADATA", 2, PC_ID)
                    other.sendall(frame(2, metadata, OTHER_PC) + frame(3, metric, OTHER_PC))
                    finish_with_id_check(other, OTHER_PC)

    print("PASS: live Agent Metadata/Metric, updates, null/zero, clock skew, invalid data, "
          "BAD_METRIC throttling and session isolation")


if __name__ == "__main__":
    main(*sys.argv[1:])
