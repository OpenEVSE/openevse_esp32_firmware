"""
A member applies the allocations its controller sends it.

The controller sends {"loadsharing": {"target_current": ...}} on the
WebSocket it holds to each member. A member that never receives one stays
in failsafe (LoadSharingGroupState: failsafe is active until the first
allocation arrives), so leaving failsafe shows the allocation got through.
"""

import time

import pytest
import requests


def member_left_failsafe(member_url, timeout_s):
    """Poll the member until it reports being a member that is not in failsafe."""
    deadline = time.time() + timeout_s
    last = None
    while time.time() < deadline:
        try:
            last = requests.get(f"{member_url}/loadsharing/status", timeout=5).json()
            cfg = requests.get(f"{member_url}/config", timeout=5).json()
            if cfg.get("loadsharing_role") in (True, "member") and \
                    last.get("failsafe_active") is False:
                return True, last
        except requests.RequestException:
            pass
        time.sleep(1.0)
    return False, last


@pytest.mark.timeout(150)
def test_member_receives_allocations_from_controller(multi_instance_group):
    pairs = multi_instance_group(2)
    controller_url = pairs[0]["native_url"]
    member_url = pairs[1]["native_url"]

    r = requests.post(f"{controller_url}/config", json={
        "loadsharing_enabled": True,
        "loadsharing_group_max_current": 32.0,
        "loadsharing_heartbeat_timeout": 10,
    }, timeout=10)
    assert r.status_code == 200, r.text

    r = requests.post(f"{controller_url}/loadsharing/peers",
                      json={"host": f"localhost:{pairs[1]['native_port']}"},
                      timeout=10)
    assert r.status_code == 200, r.text

    ok, status = member_left_failsafe(member_url, 90)
    assert ok, f"member never received an allocation (still in failsafe): {status}"
