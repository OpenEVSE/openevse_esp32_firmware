"""
How two charging stations split the circuit, seen from the EVs' real draw.

The controller caps a station at what its EV is using. A station whose draw
sits a little under its pilot (ammeter calibration, or a cautious EV) must keep
its share, and one whose EV really is limited must give the rest up. The
controller reads its own current in amps but its members' from /status, in mA,
so each case runs with the station in question in either role.
"""

import time

import pytest
import requests

GROUP_MAX_A = 32


def ev(pair, path, body=None):
    r = requests.post(f"{pair['emulator_url']}/api/ev/{path}", json=body, timeout=5)
    assert r.status_code == 200, r.text


def draw(pair):
    """What the EV is drawing, in amps, from the firmware's own status."""
    return requests.get(f"{pair['native_url']}/status", timeout=5).json()["amp"] / 1000


def pilot(pair):
    return requests.get(f"{pair['native_url']}/status", timeout=5).json()["pilot"]


def wait_for(condition, timeout_s, what):
    deadline = time.time() + timeout_s
    seen = None
    while time.time() < deadline:
        ok, seen = condition()
        if ok:
            return
        time.sleep(1)
    pytest.fail(f"{what}: last saw {seen}")


def start_group(pairs):
    controller, member = pairs
    for pair in pairs:
        ev(pair, "soc", {"soc": 20})
        ev(pair, "max_rate", {"amps": 48})
    r = requests.post(f"{controller['native_url']}/config", json={
        "loadsharing_enabled": True,
        "loadsharing_group_max_current": GROUP_MAX_A,
        "loadsharing_safety_factor": 1.0,
        "loadsharing_heartbeat_timeout": 10,
    }, timeout=10)
    assert r.status_code == 200, r.text
    r = requests.post(f"{controller['native_url']}/loadsharing/peers",
                      json={"host": f"localhost:{member['native_port']}"}, timeout=10)
    assert r.status_code == 200, r.text
    for pair in pairs:
        ev(pair, "connect")
        ev(pair, "request_charge")

    def equal():
        pilots = [pilot(p) for p in pairs]
        return pilots == [GROUP_MAX_A / 2] * 2 and min(draw(p) for p in pairs) > 12, pilots
    wait_for(equal, 90, "group never settled on an equal split")


@pytest.mark.timeout(300)
@pytest.mark.parametrize("which", [0, 1], ids=["controller", "member"])
def test_station_drawing_just_under_its_pilot_keeps_its_share(multi_instance_group, which):
    pairs = multi_instance_group(2)
    start_group(pairs)
    # 0.8 A under the 16 A pilot: the size of an ordinary ammeter error
    ev(pairs[which], "max_rate", {"amps": GROUP_MAX_A / 2 - 0.8})

    deadline = time.time() + 75
    while time.time() < deadline:
        assert [pilot(p) for p in pairs] == [GROUP_MAX_A / 2] * 2
        time.sleep(1)


@pytest.mark.timeout(300)
@pytest.mark.parametrize("which", [0, 1], ids=["controller", "member"])
def test_limited_station_yields_and_reclaims(multi_instance_group, which):
    pairs = multi_instance_group(2)
    limited, other = pairs[which], pairs[1 - which]
    start_group(pairs)

    ev(limited, "max_rate", {"amps": 7})
    wait_for(lambda: ((d := draw(other)) >= GROUP_MAX_A - 7 - 3, d), 60,
             "the other EV was not given the unused current")
    assert draw(limited) > 6

    ev(limited, "max_rate", {"amps": 48})
    wait_for(lambda: ((d := [draw(p) for p in pairs]) == [GROUP_MAX_A / 2] * 2, d), 90,
             "the limited EV did not get its share back")
