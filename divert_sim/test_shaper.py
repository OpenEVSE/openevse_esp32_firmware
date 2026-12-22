#!/usr/bin/env python3
"""Scenario-driven current shaper tests."""

import json
from pathlib import Path
from tempfile import NamedTemporaryFile

import pytest

from run_simulations import run_scenario


SHAPER_SCENARIOS = sorted(Path("data/scenarios").glob("shaper_*.json"))


@pytest.mark.parametrize("scenario", SHAPER_SCENARIOS, ids=lambda p: p.stem)
def test_shaper_scenarios_generate_charge_and_limit_signal(scenario: Path):
    rows = run_scenario(str(scenario), scenario.stem)
    assert len(rows) > 50

    max_values = [float(r.get("evse-001_shaper_max_w", 0) or 0) for r in rows]
    live_values = [float(r.get("evse-001_live_pwr_w", 0) or 0) for r in rows]
    actual_values = [float(r.get("evse-001_actual_charge_w", 0) or 0) for r in rows]

    assert "evse-001_claim_state" in rows[0]
    assert "evse-001_claim_details" in rows[0]
    assert any(v > 0 for v in live_values)
    assert any(v > 0 for v in max_values)
    assert all(v >= 0 for v in actual_values)
    assert any(
        row.get("evse-001_claim_details", "") != "No active claims"
        for row in rows
    )


def test_shaper_override_max_power_changes_outcome():
    baseline = run_scenario("data/scenarios/shaper_data_shaper_default.json")
    lowered = run_scenario(
        "data/scenarios/shaper_data_shaper_default.json",
        config_overrides={"current_shaper_max_pwr": 3000},
    )

    base_peak = max(float(r.get("evse-001_actual_charge_w", 0) or 0) for r in baseline)
    low_peak = max(float(r.get("evse-001_actual_charge_w", 0) or 0) for r in lowered)

    assert low_peak <= base_peak


def _stale_live_feed_scenario(pause_at: int | None = None,
                              resume_at: int | None = None) -> dict:
    """1000 W of house load against a 5000 W cap, so the EV charges at once.

    A live_pwr_samples:false event stops the live feed the way a dead meter
    publisher does. The runner keeps clearing the load sharing limit every
    tick, as the firmware's load sharing poller does while load sharing is off.
    """
    events = []
    if pause_at is not None:
        events.append({"time": pause_at, "live_pwr_samples": False})
    if resume_at is not None:
        events.append({"time": resume_at, "live_pwr_samples": True})
    peer = {
        "id": "evse-001",
        "voltage": 240,
        "min_current": 6,
        "max_current": 32,
        "initial": {"online": True, "vehicle": True},
        "inputs": {"live_pwr": 1000},
    }
    if events:
        peer["events"] = events
    return {
        "simulation": {
            "duration": 100,
            "tick_interval": 1,
            "start_time": "2019-03-30T07:03:00Z",
        },
        "config": {
            "divert_enabled": False,
            "current_shaper_enabled": True,
            "current_shaper_max_pwr": 5000,
            "current_shaper_data_maxinterval": 30,
            "current_shaper_min_pause_time": 5,
        },
        "peers": [peer],
    }


def _run_inline(scenario: dict) -> list[dict]:
    with NamedTemporaryFile("w", suffix=".json", dir=Path.cwd(), delete=False) as tmp:
        json.dump(scenario, tmp)
        tmp_path = tmp.name
    try:
        return run_scenario(tmp_path)
    finally:
        Path(tmp_path).unlink(missing_ok=True)


def _state_at(rows: list[dict], second: int) -> str:
    assert second < len(rows)
    return rows[second]["evse-001_state"]


def test_shaper_pauses_when_the_live_feed_goes_stale_and_resumes():
    """A dead live power feed must pause the charge after
    current_shaper_data_maxinterval, even while other inputs keep setting
    the shaper's changed flag. A later sample charges again."""
    stale = _run_inline(_stale_live_feed_scenario(pause_at=15, resume_at=75))
    assert _state_at(stale, 10) == "charging"
    assert _state_at(stale, 60) != "charging"
    assert _state_at(stale, 95) == "charging"

    fresh = _run_inline(_stale_live_feed_scenario())
    assert _state_at(fresh, 10) == "charging"
    assert _state_at(fresh, 95) == "charging"
