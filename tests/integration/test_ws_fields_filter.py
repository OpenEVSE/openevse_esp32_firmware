"""
/ws?fields=... sends a client only the top-level status fields it asked for.

Load-sharing peers read seven status fields. Without the filter each one was
sent the full ~2.3 KB status on connect and every UI event after it, which a
no-PSRAM board in a full group could not afford (crash service #33).
"""

import json
import time

import pytest

ws_client = pytest.importorskip("websocket")

FIELDS = ["amp", "state"]


def frames(url, seconds, first_timeout=10):
    """Collect the JSON frames received on `url` within `seconds`."""
    ws = ws_client.create_connection(url, timeout=first_timeout)
    got = []
    try:
        got.append(json.loads(ws.recv()))
        ws.settimeout(0.5)
        end = time.time() + seconds
        while time.time() < end:
            try:
                got.append(json.loads(ws.recv()))
            except ws_client.WebSocketTimeoutException:
                pass
    finally:
        ws.close()
    return got


@pytest.mark.timeout(60)
def test_filtered_client_gets_only_its_fields(instance_pair_auto):
    pair = instance_pair_auto()
    got = frames(f"ws://localhost:{pair['native_port']}/ws?fields={','.join(FIELDS)}", 8)

    assert set(got[0]) == set(FIELDS), f"first frame: {got[0]}"
    for frame in got[1:]:
        assert set(frame) <= set(FIELDS), f"unrequested fields: {frame}"


@pytest.mark.timeout(60)
def test_filtered_client_hears_from_an_idle_station(instance_pair_auto):
    """An idle station sends few events with these fields. The stream must
    still carry a frame every few seconds, or a load-sharing poller with a
    5 s heartbeat timeout marks the peer stale."""
    pair = instance_pair_auto()
    got = frames(f"ws://localhost:{pair['native_port']}/ws?fields={','.join(FIELDS)}", 8)
    assert len(got) >= 3, f"only {len(got)} frames in 8 s: {got}"


@pytest.mark.timeout(60)
def test_unfiltered_client_still_gets_full_status(instance_pair_auto):
    pair = instance_pair_auto()
    got = frames(f"ws://localhost:{pair['native_port']}/ws", 1)
    assert len(got[0]) > 20, f"expected the full status, got {sorted(got[0])}"
