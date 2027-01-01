#ifndef _DIVERT_SIM_SIM_SCENARIO_H
#define _DIVERT_SIM_SIM_SCENARIO_H

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

#include "time_series.h"

namespace sim {

struct PeerEvent
{
  long t_sec;
  bool set_online = false;
  bool online = false;
  bool set_vehicle = false;
  bool vehicle = false;
  bool set_request_current = false;
  bool request_current = false;
  bool set_aux_load_kw = false;
  double aux_load_kw = 0.0;

  // {"boost": {"type": "time", "value": 900}} arms; {"boost": "cancel"} cancels.
  bool set_boost = false;
  bool boost_cancel = false;
  std::string boost_type;
  uint32_t boost_value = 0;

  // {"manual": "disabled"|"active"|"release"} drives the peer's ManualOverride
  // (priority 1000), which outranks Boost (200).
  bool set_manual = false;
  std::string manual_state;

  // {"samples": false} stops delivering solar/grid readings until {"samples": true}.
  bool set_samples = false;
  bool samples = true;

  // {"live_pwr_samples": false} stops delivering live_pwr readings to the
  // shaper until {"live_pwr_samples": true}.
  bool set_live_pwr_samples = false;
  bool live_pwr_samples = true;
};

struct PeerScenario
{
  std::string id;
  double voltage = 240.0;
  double min_current = 6.0;
  double max_current = 32.0;
  int priority = 0;

  // EV battery model
  double battery_capacity_kwh = 75.0;
  double initial_soc = 50.0;
  double max_charge_rate_kw = 7.2;
  bool initial_request_current = true;
  double initial_aux_load_kw = 0.0;

  // Initial state
  bool initial_online = true;
  bool initial_vehicle = true;

  // Time-series inputs
  TimeSeries solar;
  TimeSeries grid_ie;
  TimeSeries live_pwr;
  TimeSeries vrms;     // optional per-tick AC RMS voltage (overrides fixed 'voltage')

  // Optional per-peer override of divert mode: "off" (default), "solar", "grid".
  // When unset, divert is enabled if the peer has any solar/grid_ie data.
  std::string divert_mode;

  // Optional per-peer override of shaper enable (defaults to true if live_pwr
  // has data, false otherwise).
  bool shaper_enabled = false;
  bool shaper_enabled_set = false;

  std::vector<PeerEvent> events;
};

struct GroupScenario
{
  bool enabled = false;
  double max_current = 0.0;
  double safety_factor = 1.0;
  std::string failsafe_mode = "safe_current";
  double failsafe_peer_assumed_current = 6.0;
  double failsafe_safe_current = 6.0;
  uint32_t rotation_interval = 1800;
};

struct Scenario
{
  // simulation
  long duration_sec = 3600;
  long tick_interval_sec = 5;
  std::time_t start_epoch = 0;
  double nominal_voltage = 240.0;

  // raw config JSON to apply to app_config (or empty)
  std::string config_json;

  GroupScenario group;
  double supply_max_pwr_w = 0.0;
  TimeSeries supply_live_pwr;
  std::vector<PeerScenario> peers;

  // Directory containing the scenario file (used to resolve CSV refs).
  std::string scenario_dir;

  // Load a scenario from a JSON file. Returns false on parse error
  // (with details printed to stderr).
  bool loadFromFile(const std::string &path);
};

} // namespace sim

#endif // _DIVERT_SIM_SIM_SCENARIO_H
