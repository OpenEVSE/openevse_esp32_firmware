"""
A member applies the allocations its controller sends it, and idle peers stay
online on the slim /loadsharing/ws stream.

The controller sends {"loadsharing": {"target_current": ...}} on the
WebSocket it holds to each member. A member that never receives one stays
in failsafe (LoadSharingGroupState: failsafe is active until the first
allocation arrives), so leaving failsafe shows the allocation got through.
"""

import time

import pytest
import requests

HEARTBEAT_TIMEOUT_S = 10


def is_member(member_url):
    cfg = requests.get(f"{member_url}/config", timeout=5).json()
    return cfg.get("loadsharing_role") in (True, "member")


def member_stays_out_of_failsafe(member_url, hold_s, timeout_s):
    """True once the member has been a member, out of failsafe, for hold_s.

    A device that has only just become a member can still report the
    failsafe_active=false it had before joining, until its failsafe check runs.
    A member with no allocation goes into failsafe within one heartbeat
    timeout, so holding the state for longer than that shows allocations are
    arriving.
    """
    deadline = time.time() + timeout_s
    held_since = None
    last = None
    while time.time() < deadline:
        try:
            member = is_member(member_url)
            last = requests.get(f"{member_url}/loadsharing/status", timeout=5).json()
            if member and last.get("failsafe_active") is False:
                held_since = held_since or time.time()
                if time.time() - held_since >= hold_s:
                    return True, last
            else:
                held_since = None
        except requests.RequestException:
            held_since = None
        time.sleep(1.0)
    return False, last


def peer_online(status, port):
    for p in status.get("peers", []):
        if p.get("host", "").endswith(f":{port}"):
            return p.get("online") is True, p
    return False, None


def form_group(pairs, heartbeat_timeout_s):
    controller_url = pairs[0]["native_url"]
    r = requests.post(f"{controller_url}/config", json={
        "loadsharing_enabled": True,
        "loadsharing_group_max_current": 32.0,
        "loadsharing_heartbeat_timeout": heartbeat_timeout_s,
    }, timeout=10)
    assert r.status_code == 200, r.text

    r = requests.post(f"{controller_url}/loadsharing/peers",
                      json={"host": f"localhost:{pairs[1]['native_port']}"},
                      timeout=10)
    assert r.status_code == 200, r.text


@pytest.mark.timeout(150)
def test_member_receives_allocations_from_controller(multi_instance_group):
    pairs = multi_instance_group(2)
    form_group(pairs, HEARTBEAT_TIMEOUT_S)

    ok, status = member_stays_out_of_failsafe(
        pairs[1]["native_url"], HEARTBEAT_TIMEOUT_S + 2, 100)
    assert ok, f"member never received an allocation (still in failsafe): {status}"


@pytest.mark.timeout(150)
def test_idle_member_stays_online_on_slim_stream(multi_instance_group):
    """An idle member sends few status events of its own. With a short
    heartbeat timeout the controller must still hear from it often enough to
    keep it online."""
    pairs = multi_instance_group(2)
    controller_url = pairs[0]["native_url"]
    member_port = pairs[1]["native_port"]
    form_group(pairs, 5)

    deadline = time.time() + 60
    online = False
    while time.time() < deadline and not online:
        try:
            status = requests.get(f"{controller_url}/loadsharing/status", timeout=5).json()
            online, _ = peer_online(status, member_port)
        except requests.RequestException:
            pass
        time.sleep(1.0)
    assert online, "member never came online on the controller"

    end = time.time() + 20
    while time.time() < end:
        status = requests.get(f"{controller_url}/loadsharing/status", timeout=5).json()
        online, peer = peer_online(status, member_port)
        assert online, f"idle member went offline on the controller: {peer}"
        time.sleep(1.0)
