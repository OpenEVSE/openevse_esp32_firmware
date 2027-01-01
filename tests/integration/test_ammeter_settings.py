"""POST /config accepts the ammeter `scale` and `offset` together or alone.

The controller only takes them as a pair ($SA scale offset), but the web UI
saves one field at a time. A lone field used to be dropped while the UI showed
it as saved.

An emulator without $SA cannot show that the value arrived, so what the
controller stored is only checked when it answers $SA. That the firmware acted
on the request is checked either way.
"""

import time

import pytest
import requests

HEADERS = {"X-Requested-With": "OpenEVSE"}


def rapi(url, cmd):
    r = requests.get(f"{url}/r", params={"json": 1, "rapi": cmd},
                     headers=HEADERS, timeout=15)
    r.raise_for_status()
    return r.json().get("ret", "")


def settings(url):
    c = requests.get(f"{url}/config", timeout=5).json()
    return c["scale"], c["offset"]


def save(url, body):
    r = requests.post(f"{url}/config", json=body, timeout=15)
    assert r.status_code == 200, r.text
    return r.json()["msg"]


@pytest.mark.timeout(120)
def test_scale_and_offset_can_be_saved_separately(instance_pair_auto):
    url = instance_pair_auto()["native_url"]
    # Wait for the settings to be read from the controller at boot
    deadline = time.time() + 30
    while settings(url)[0] == 0 and time.time() < deadline:
        time.sleep(0.5)
    scale, offset = settings(url)
    stores = rapi(url, f"$SA {scale} {offset}").startswith("$OK")

    assert save(url, {"scale": scale + 10}) == "done"
    if stores:
        assert settings(url) == (scale + 10, offset)
        scale += 10

    assert save(url, {"offset": offset + 5}) == "done"
    if stores:
        assert settings(url) == (scale, offset + 5)
        assert rapi(url, "$GA").split("^")[0].split()[1:] == [str(scale), str(offset + 5)]
        offset += 5

    # Saving what is already set is not a change
    assert save(url, {"scale": scale}) == "no change"
    assert save(url, {"offset": offset}) == "no change"
