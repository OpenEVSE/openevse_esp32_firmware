#include "sim_evse.h"

#include <algorithm>

SimEvse::SimEvse() = default;

double SimEvse::actualCurrent() const
{
  if (!vehicle_connected || !request_current || state != OPENEVSE_STATE_CHARGING || pilot <= 0) {
    return 0.0;
  }
  if (soc >= 100.0 && aux_load_kw <= 0.0) {
    return 0.0;
  }

  double offered_w = static_cast<double>(pilot) * voltage;
  double battery_w = soc >= 100.0 ? 0.0 : max_charge_rate_kw * 1000.0;

  if (soc > SIM_EVSE_TAPER_START_SOC) {
    double taper = 1.0 - ((soc - SIM_EVSE_TAPER_START_SOC) / SIM_EVSE_TAPER_RANGE);
    if (taper < 0.0) taper = 0.0;
    battery_w *= taper;
  }

  double actual_w = std::min(offered_w, battery_w + (aux_load_kw * 1000.0));

  return actual_w / voltage;
}

double SimEvse::measuredCurrent() const
{
  double actual = actualCurrent();
  return actual > 0.0 ? std::max(0.0, actual + meter_offset_a) : 0.0;
}

void SimEvse::tick(double dt_seconds)
{
  double amps = actualCurrent();
  if (amps <= 0.0 || dt_seconds <= 0.0) {
    return;
  }
  double charge_w = std::max(0.0, (amps * voltage) - (aux_load_kw * 1000.0));
  if (charge_w <= 0.0) {
    return;
  }
  double energy_kwh = (charge_w / 1000.0) * (dt_seconds / 3600.0);
  double soc_delta = (energy_kwh / battery_capacity_kwh) * 100.0;
  soc = std::min(100.0, soc + soc_delta);
}

void SimEvse::setVehicleConnected(bool connected)
{
  vehicle_connected = connected;
  if (!connected) {
    state = OPENEVSE_STATE_NOT_CONNECTED;
  } else if (state == OPENEVSE_STATE_NOT_CONNECTED) {
    state = OPENEVSE_STATE_CONNECTED;
  }
}
