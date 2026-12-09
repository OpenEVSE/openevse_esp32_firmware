"""
Unplug and replug to charge now (replug_override).

With the option on, unplugging the vehicle and plugging it back in within
REPLUG_WINDOW_MS (3.5 s) raises a manual override that starts charging over
whatever is holding the station off. These tests drive the plug through the
emulator. The emulator does not report the plug while the station sleeps, as
a real controller does, so the replugs here happen with the station awake.
"""

import time

import pytest
import requests

TIMEOUT = 5
HOLD_CLAIM_ID = 9997
STATE_DISABLED = 255
# Longer than REPLUG_WINDOW_MS in src/replug_detector.h
SLOW_REPLUG_S = 5.0


def status(pair):
    return requests.get(f"{pair['native_url']}/status", timeout=TIMEOUT).json()


def wait_status(pair, predicate, timeout=10):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            last = status(pair)
            if predicate(last):
                return last
        except (requests.RequestException, ValueError):
            pass
        time.sleep(0.1)
    return last


def set_config(pair, **options):
    r = requests.post(f"{pair['native_url']}/config", json=options, timeout=TIMEOUT)
    assert r.status_code == 200, r.text


def plug(pair, connected):
    action = "connect" if connected else "disconnect"
    r = requests.post(f"{pair['emulator_url']}/api/ev/{action}", timeout=TIMEOUT)
    assert r.status_code == 200, r.text
    s = wait_status(pair, lambda s: s.get("vehicle") == (1 if connected else 0))
    assert s and s.get("vehicle") == (1 if connected else 0), f"plug {action} not seen: {s}"


def hold_off(pair):
    """Keep the station off the way a timer would: a claim below manual priority."""
    r = requests.post(f"{pair['native_url']}/claims/{HOLD_CLAIM_ID}",
                      json={"state": "disabled"}, timeout=TIMEOUT)
    assert r.status_code in (200, 201), r.text


def release_hold(pair):
    r = requests.delete(f"{pair['native_url']}/claims/{HOLD_CLAIM_ID}", timeout=TIMEOUT)
    assert r.status_code == 200, r.text


def stays_without_override(pair, hold_s=3.0):
    end = time.time() + hold_s
    while time.time() < end:
        s = status(pair)
        assert s["manual_override"] == 0, f"override raised: {s}"
        time.sleep(0.2)


@pytest.mark.timeout(90)
def test_quick_replug_raises_a_manual_override(evse_instance):
    set_config(evse_instance, replug_override=True)
    plug(evse_instance, True)
    assert status(evse_instance)["manual_override"] == 0

    plug(evse_instance, False)
    plug(evse_instance, True)

    s = wait_status(evse_instance, lambda s: s.get("manual_override") == 1)
    assert s["manual_override"] == 1, f"no override after a quick replug: {s}"
    override = requests.get(f"{evse_instance['native_url']}/override", timeout=TIMEOUT).json()
    assert override.get("state") == "active", override

    # The override lasts until the vehicle is next unplugged.
    plug(evse_instance, False)
    s = wait_status(evse_instance, lambda s: s.get("manual_override") == 0)
    assert s["manual_override"] == 0, f"override survived the unplug: {s}"


@pytest.mark.timeout(90)
def test_replug_does_nothing_when_the_option_is_off(evse_instance):
    assert requests.get(f"{evse_instance['native_url']}/config",
                        timeout=TIMEOUT).json()["replug_override"] is False
    plug(evse_instance, True)

    plug(evse_instance, False)
    plug(evse_instance, True)

    stays_without_override(evse_instance)


@pytest.mark.timeout(90)
def test_slow_replug_does_nothing(evse_instance):
    set_config(evse_instance, replug_override=True)
    plug(evse_instance, True)

    plug(evse_instance, False)
    time.sleep(SLOW_REPLUG_S)
    plug(evse_instance, True)

    stays_without_override(evse_instance)


@pytest.mark.timeout(90)
def test_replug_leaves_an_existing_manual_override_alone(evse_instance):
    """A manual override set to outlast an unplug is the user's choice; a
    replug does not replace it."""
    set_config(evse_instance, replug_override=True)
    plug(evse_instance, True)
    r = requests.post(f"{evse_instance['native_url']}/override",
                      json={"state": "active", "charge_current": 10, "auto_release": False},
                      timeout=TIMEOUT)
    assert r.status_code in (200, 201), r.text

    plug(evse_instance, False)
    plug(evse_instance, True)

    time.sleep(2.0)
    override = requests.get(f"{evse_instance['native_url']}/override", timeout=TIMEOUT).json()
    assert override.get("charge_current") == 10, f"manual override was replaced: {override}"


@pytest.mark.timeout(90)
def test_pause_by_disabling_is_not_a_replug(evse_instance):
    """While DISABLED the controller cannot see the plug, so the vehicle reads
    as not connected. Pausing and resuming must not count as a replug."""
    set_config(evse_instance, replug_override=True, pause_uses_disabled=True)
    plug(evse_instance, True)

    hold_off(evse_instance)
    s = wait_status(evse_instance, lambda s: s.get("state") == STATE_DISABLED)
    assert s["state"] == STATE_DISABLED, f"station did not disable: {s}"
    release_hold(evse_instance)
    s = wait_status(evse_instance, lambda s: s.get("state") != STATE_DISABLED)
    assert s["state"] != STATE_DISABLED, f"station did not resume: {s}"

    stays_without_override(evse_instance)
