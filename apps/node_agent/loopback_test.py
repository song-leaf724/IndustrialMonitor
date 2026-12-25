import json
import math
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time


def wait_for(action, timeout=5):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            result = action()
            if result:
                return result
        except ConnectionRefusedError:
            pass
        time.sleep(0.04)
    raise AssertionError("condition did not become true before the deadline")


def read_snapshot(reader):
    line = reader.readline()
    assert line.endswith(b"\n"), line
    snapshot = json.loads(line)
    assert isinstance(snapshot, dict), snapshot
    assert all(type(value) in (int, float) and math.isfinite(value) for value in snapshot.values()), snapshot
    assert snapshot["host.mem_used_gb"] >= 0, snapshot
    assert snapshot["host.load_1m"] >= 0, snapshot
    if "host.cpu_util" in snapshot:
        assert 0 <= snapshot["host.cpu_util"] <= 100, snapshot
    return snapshot


def exercise(agent, folder):
    executable = folder / "nvidia-smi"
    executable.write_text(
        "#!/bin/sh\n"
        'if [ -f "$NODE_AGENT_HANG" ]; then exec sleep 15; fi\n'
        "printf '0, 61, 21, 2048, 8192, N/A\\n2, 67, 44, 1024, 40960, 190.25\\n'\n"
    )
    executable.chmod(0o700)
    hang_marker = folder / "hang"
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        address = probe.getsockname()
    env = dict(os.environ, PATH=f"{folder}{os.pathsep}{os.environ['PATH']}", NODE_AGENT_HANG=str(hang_marker))

    def connect():
        return socket.create_connection(address, timeout=1)

    arguments = [agent, "--port", str(address[1]), "--interval-ms", "60", "--simulate-gpus", "2"]
    with subprocess.Popen(arguments, stdin=subprocess.PIPE, stderr=subprocess.PIPE, env=env) as process:
        def command(value):
            process.stdin.write(value + b"\n")
            process.stdin.flush()

        try:
            with wait_for(connect) as first, connect() as second, first.makefile("rb") as reader:
                def sample():
                    first.sendall(b"GET\n")
                    return read_snapshot(reader)

                def all_metrics():
                    snapshot = sample()
                    if "gpu4.temp" in snapshot and "host.cpu_util" in snapshot:
                        return snapshot

                snapshot = wait_for(all_metrics)
                assert snapshot["gpu0.vram_used_gb"] == 2, snapshot
                assert snapshot["gpu0.vram_total_gb"] == 8, snapshot
                assert "gpu0.power_w" not in snapshot, snapshot
                assert snapshot["gpu2.power_w"] == 190.25, snapshot
                assert snapshot["gpu3.vram_total_gb"] == 40 and snapshot["gpu4.vram_total_gb"] == 40, snapshot

                first.sendall(b"G")
                second.sendall(b"GET\nGET\n")
                second.shutdown(socket.SHUT_WR)
                with second.makefile("rb") as pipelined:
                    read_snapshot(pipelined)
                    read_snapshot(pipelined)
                    assert pipelined.readline() == b""
                first.sendall(b"ET\n")
                read_snapshot(reader)

                with connect() as invalid:
                    invalid.sendall(b"NO\n")
                    assert invalid.recv(1) == b""

                command(b"overheat 3")
                wait_for(lambda: sample()["gpu3.temp"] == 95)
                command(b"high-vram 3")
                wait_for(lambda: sample()["gpu3.vram_used_gb"] == 39.6)
                command(b"idle 3")
                wait_for(lambda: sample()["gpu3.util"] == 0)
                assert sample()["gpu3.vram_used_gb"] == 34
                command(b"clear 3")
                wait_for(lambda: sample()["gpu3.util"] > 0)

                hang_marker.touch()
                wait_for(lambda: "gpu0.temp" not in sample())
                snapshot = sample()
                assert "host.cpu_util" in snapshot and "gpu3.temp" in snapshot, snapshot
                hang_marker.unlink()
                wait_for(lambda: "gpu0.temp" in sample())

                command(b"drop")
                assert reader.readline() == b""
            try:
                connect().close()
            except ConnectionRefusedError:
                pass
            else:
                raise AssertionError("listener still accepted connections after drop")
            command(b"resume")
            process.stdin.close()
            with wait_for(connect) as resumed, resumed.makefile("rb") as reader:
                resumed.sendall(b"GET\n")
                assert "gpu4.temp" in read_snapshot(reader)
            process.terminate()
            assert process.wait(timeout=4) == 0, process.stderr.read().decode()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temporary:
        exercise(sys.argv[1], Path(temporary))
