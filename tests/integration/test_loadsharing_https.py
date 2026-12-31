"""Load sharing with a member that has HTTPS enabled, on standalone native firmware.

Run with pytest --noconftest; NATIVE_BINARY_PATH can select a preserved native build.

A member's certificate is self-signed, so a controller that verified it never got
a status and showed the member offline as soon as it joined. The controller now
uses the member's plain HTTP listener where there is one, and otherwise accepts
the certificate (on hardware, only with PSRAM fitted).
"""

import os
import subprocess
import time
from contextlib import contextmanager
from pathlib import Path

import pytest
import requests
import urllib3

from .test_https_listener_state import occupied_port, seed_server_certificate

urllib3.disable_warnings(urllib3.exceptions.InsecureRequestWarning)

GROUP_KEY = "0123456789abcdef-group-key"


def free_port():
    with occupied_port() as port:
        return port


@contextmanager
def charger(directory, name, chip, *config):
    """One native instance with its own identity, filesystem and settings."""
    binary = Path(os.environ.get("NATIVE_BINARY_PATH", str(
        Path(__file__).resolve().parents[2] / ".pio/build/native_openevse/program"))).resolve()
    assert binary.is_file(), "Build native_openevse before running these tests"
    runtime = directory / name
    runtime.mkdir()
    filesystem = runtime / "epoxyfsdata"
    seed_server_certificate(filesystem, runtime)
    environment = os.environ.copy()
    environment["EPOXY_FS_ROOT"] = str(filesystem)
    # Distinct ids: a peer with our own id is taken for ourselves.
    environment["OPENEVSE_CHIP_ID"] = f"{0x1234567890AC0000 + chip:016x}"
    arguments = [str(binary)]
    for option in ("ssid=EPX_OK", "pass=integration", f"hostname=openevse-{name}",
                   f"loadsharing_group_key={GROUP_KEY}", *config):
        arguments += ["--set-config", option]
    with (runtime / "native.log").open("wb") as log:
        process = subprocess.Popen(arguments, cwd=runtime, env=environment,
                                   stdout=log, stderr=subprocess.STDOUT)
        try:
            yield process
        finally:
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)


def wait_for(what, check, timeout):
    """Poll `check` until it returns something truthy, and return that."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            result = check()
            if result:
                return result
        except requests.RequestException:
            pass
        time.sleep(0.5)
    pytest.fail(f"timed out waiting for {what}")


@pytest.mark.timeout(180)
@pytest.mark.parametrize("http_enabled, scheme", [(True, "http"), (False, "https")])
def test_member_with_https_joins_and_stays_online(tmp_path, http_enabled, scheme):
    """The controller must reach the member, configure it and keep it online."""
    controller_port, http_port, https_port = free_port(), free_port(), free_port()
    controller = f"http://127.0.0.1:{controller_port}"
    member = f"https://127.0.0.1:{https_port}"
    host = f"openevse-member-{http_port}.local"

    def peer():
        peers = requests.get(f"{controller}/loadsharing/peers", timeout=5).json()
        return next((p for p in peers if p["host"].startswith(host)), None)

    def member_get(path):
        response = requests.get(f"{member}{path}", timeout=5, verify=False)
        response.raise_for_status()
        return response.json()

    with charger(tmp_path, f"member-{http_port}", 1,
                 f"www_http_port={http_port}", f"www_https_port={https_port}",
                 "www_certificate_id=1234", "www_https_enabled=true",
                 f"www_http_enabled={'true' if http_enabled else 'false'}"), \
         charger(tmp_path, f"controller-{controller_port}", 2,
                 f"www_http_port={controller_port}", "loadsharing_enabled=true",
                 "loadsharing_group_max_current=32"):
        wait_for("the member's web server", lambda: member_get("/status"), 45)
        found = wait_for("discovery", peer, 60)
        port = http_port if http_enabled else https_port
        assert found["url"].startswith(f"{scheme}://"), found
        assert found["url"].endswith(f":{port}"), found

        response = requests.post(f"{controller}/loadsharing/peers",
                                 json={"host": found["host"]}, timeout=10)
        assert response.status_code == 200, response.text

        def connected():
            status = requests.get(f"{controller}/loadsharing/status", timeout=5).json()
            return status["online_count"] == 2 and status["offline_count"] == 0

        wait_for("the member to come online", connected, 45)
        # The config push reached it...
        wait_for("the member role", lambda: member_get("/config")["loadsharing_role"], 30)
        # ...and so do allocations, over the WebSocket.
        wait_for("an allocation", lambda: not member_get("/loadsharing/status")["failsafe_active"], 30)
        time.sleep(12)  # past the heartbeat timeout
        assert connected()

        # Leaving the group must reach the member as well.
        response = requests.delete(f"{controller}/loadsharing/peers/{found['host']}", timeout=10)
        assert response.status_code == 200, response.text
        wait_for("the member to be released",
                 lambda: not member_get("/config")["loadsharing_role"], 30)
