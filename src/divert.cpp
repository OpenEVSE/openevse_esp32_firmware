#if defined(ENABLE_DEBUG) && !defined(ENABLE_DEBUG_DIVERT)
#undef ENABLE_DEBUG
#endif

// Solar PV power diversion
// Modulate charge rate based on solar PV output
// Glyn Hudson | OpenEnergyMonitor.org

#include <Arduino.h>
#include "emonesp.h"
#include "divert.h"
#include "emoncms.h"
#include "event.h"

#include <sys/time.h>

// 1: Normal / Fast Charge (default):
// Charging at maximum rate irrespective of solar PV / grid_ie output

// 2: Eco :
// Either modulate charge rate based solar PV generation (if only solar PV feed is available)

// Or modulate charge rate based on on excess power (if grid feed (positive import / negative export) is available) i.e. power that would otherwise be exported to the grid is diverted to EVSE
// Note: it's Assumed EVSE power is included in grid feed e.g. (charge rate = gen - use - EVSE).

// It's better to never import current from the grid but because of charging current quantification (min value of 6A and change in steps of 1A),
// it may be better to import a fraction of the charge current and use the next charging level sooner, depending on electricity buying/selling prices.
// The marginal fraction of current that is required to come from PV is the divert_PV_ratio. The requiring a pure PV charge is obtained by
// setting divert_PV_ratio to 1.0. This is the best choice when the kWh selling price is the same as the kWh night buying price.  If instead the night tarif
// is the same as the day tarif, any available current is good to take and divert_PV_ratio optimal setting is close to 0.0. Beyond 1.0, the excess of
// divert_PV_ratio indicates the amount of power (in kW) that OpenEVSE will try to preserve. A value of 1.1 will start charging only when the
// PV power - 100 W (reserve) reaches the minimum charging power (reproducing the legacy behavior of OpenEVSE).

// If EVSE is sleeping, charging will start as soon as solar PV / excess power exceeds the divert_PV_ratio fraction of the minimum charging power.
// Once charging begins it will not pause before a minimum amount of time has passed and this even if solar PV / excess power drops less then minimum charge rate.
// This avoids wear on the relay and the car.

// Default to normal charging unless set. Divert mode always defaults back to 1 if unit is reset (_mode not saved in EEPROM)

// define as 'weak' so the simulator can override
time_t __attribute__((weak)) divertmode_get_time()
{
  struct timeval now;
  gettimeofday(&now, NULL);
  return now.tv_sec;
}

DivertTask::DivertTask(EvseManager &evse) :
  _evse(&evse),
  _mode(DivertMode::Normal),
  _state(EvseState::None),
  _last_update(0),
  _failsafe_since(0),
  _applied(false),
  _update_pending(false),
  _charge_rate(0),
  _evseState(this),
  _available_current(0),
  _smoothed_available_current(0),
  _min_charge_end(0),
  _timer_divert_active(false),
  _stale(false),
  _stale_was_active(false),
  _stale_charge_rate(0),
  _solar(0),
  _grid_ie(0),
  _last_data(0),
  _grid_ev_valid(false),
  _grid_amps(0),
  _grid_voltage(0)
{

}

DivertTask::~DivertTask()
{

}

void DivertTask::begin()
{
  // remove this after few versions
  initDivertType();
  // 
  MicroTask.startTask(this);
}

void DivertTask::setup()
{
  _evse->onStateChange(&_evseState);
}

unsigned long DivertTask::loop(MicroTasks::WakeReason reason)
{
  DBUG("Divert woke: ");
  DBUGLN(WakeReason_Scheduled == reason ? "WakeReason_Scheduled" :
         WakeReason_Event == reason ? "WakeReason_Event" :
         WakeReason_Message == reason ? "WakeReason_Message" :
         WakeReason_Manual == reason ? "WakeReason_Manual" :
         "UNKNOWN");

  if(_evseState.IsTriggered() && _evse_last_state != _evse->getEvseState())
  {
    _evse_last_state = _evse->getEvseState();
    if(_evse->isCharging()) {
      _min_charge_end = divertmode_get_time() + divert_min_charge_time;
    }
  }

  // A sample arrived during the quiet period. Apply it once the interval has
  // elapsed, even if no newer reading shows up. This runs before the stale
  // check so a held sample clears a pause instead of being reported stale.
  if(_update_pending && isUpdateDue(millis())) {
    update_state();
  }

  unsigned long next = MicroTask.Infinate;

  // While Eco is on and the failsafe is enabled, wake often enough to notice
  // a dead feed. 10 s is the same order as a normal solar sample.
  // 0 disables it, including a pause that is already in effect.
  if(_mode == DivertMode::Eco && divert_data_maxinterval == 0)
  {
    if(_stale)
    {
      DBUGLN("Divert failsafe disabled, clearing stale pause");
      _stale = false;
      if(_stale_was_active)
      {
        _charge_rate = _stale_charge_rate;
        _state = EvseState::Active;
        EvseProperties props(EvseState::Active);
        props.setChargeCurrent(_charge_rate);
        _evse->claim(EvseClient_OpenEVSE_Divert,
          _timer_divert_active ? EvseManager_Priority_TimerFeature : EvseManager_Priority_Divert,
          props);
      }
      _stale_was_active = false;

      JsonDocument event;
      event["divert_stale"] = false;
      event["divert_active"] = isActive();
      event["charge_rate"] = _charge_rate;
      event_send(event);
    }
  }
  else if(_mode == DivertMode::Eco && divert_data_maxinterval > 0)
  {
    // Unsigned subtraction wraps across the 49-day millis() rollover. A signed
    // cast of that elapsed time becomes negative after about 24.9 days.
    // This difference is only sampled every poll. A limit inside that window
    // of the wrap is skipped, and a silent feed then stays unpaused for
    // another full cycle. Two polls of headroom still catch a late wake.
    const uint32_t poll_ms = 10000u;
    const uint32_t max_ms = 4294967295u - (poll_ms * 2u);
    uint32_t limit_ms = divert_data_maxinterval;
    if(limit_ms > max_ms / 1000u)
    {
      limit_ms = max_ms;
    }
    else
    {
      limit_ms *= 1000u;
    }
    uint32_t now = millis();
    if(!_stale && (now - _failsafe_since) >= limit_ms)
    {
      // The last charge decision would otherwise run forever and import from
      // the grid. Pause immediately — do not wait out divert_min_charge_time.
      // Drop the smoothed surplus too, or the next sample decays from the old
      // value for divert_decay_smoothing_time and charging starts again.
      DBUGLN("Divert feed stale, pausing charge");
      _stale = true;
      _stale_was_active = _evse->getState(EvseClient_OpenEVSE_Divert) == EvseState::Active;
      _stale_charge_rate = _charge_rate;
      _available_current = 0;
      _smoothed_available_current = 0;
      _charge_rate = 0;
      _state = EvseState::Disabled;

      if(_stale_was_active)
      {
        // Same priority as a normal low-surplus stop. Disabled at Divert (50)
        // would outrank a priority-10 claim that the normal stop allows.
        EvseProperties props(EvseState::Disabled);
        _evse->claim(EvseClient_OpenEVSE_Divert,
          _timer_divert_active ? EvseManager_Priority_TimerFeature : EvseManager_Priority_Default,
          props);
      }

      JsonDocument event;
      event["divert_stale"] = true;
      event["divert_active"] = false;
      event["charge_rate"] = 0;
      event["available_current"] = 0;
      event["smoothed_available_current"] = 0;
      event_send(event);
    }
    next = poll_ms;
  }

  // Wake in time for a held sample if that comes before the stale poll.
  if(_update_pending) {
    uint32_t elapsed = millis() - _last_update;
    uint32_t wait = elapsed >= DIVERT_UPDATE_INTERVAL ? 1 : DIVERT_UPDATE_INTERVAL - elapsed;
    if(wait < next) {
      next = wait;
    }
  }

  return next;
}

bool DivertTask::isUpdateDue(uint32_t now) const
{
  // _applied distinguishes "never" from a sample taken when millis() is 0.
  // Unsigned subtraction wraps across the 49-day millis() rollover. A signed
  // cast of that elapsed time becomes negative after about 24.9 days.
  return !_applied ||
         (now - _last_update) >= (uint32_t)DIVERT_UPDATE_INTERVAL;
}

// Update divert mode e.g. Normal / Eco
// function called when divert mode is changed
void DivertTask::setMode(DivertMode mode)
{
  DBUGF("Set _mode: %d", mode);

  // A timer window owns Eco: ignore requests to drop back to Normal while the
  // scheduler's divert feature is active (the GUI normalises divertmode to 1
  // when the user reselects Auto after a manual override; MQTT clients can
  // send the same). End-of-window cleanup is unaffected — setTimerDivertActive
  // clears _timer_divert_active before restoring the configured mode. To stop
  // eco charging inside a window, use a manual override (which outranks it).
  if(_timer_divert_active && DivertMode::Normal == mode)
  {
    DBUGLN("Ignoring divertmode Normal while timer divert active");
    return;
  }

  if(_mode != mode)
  {
    _mode = mode;

    JsonDocument event;
    event["divertmode"] = (uint8_t)_mode;
    _state = EvseState::None;
    event["divert_active"] = false;

    switch(_mode)
    {
      case DivertMode::Normal:
        _stale = false;
        _stale_was_active = false;
        _evse->release(EvseClient_OpenEVSE_Divert);
        break;

      case DivertMode::Eco:
      {
        _stale = false;
        _stale_was_active = false;
        // Arm the failsafe here so a feed that is already quiet does not look
        // stale for the whole uptime the moment Eco is selected. Leave
        // _last_update alone: divert_update is the age of the last sample.
        _failsafe_since = millis();
        _min_charge_end = 0;

        event["charge_rate"] = _charge_rate = 0;
        event["available_current"] = _available_current = 0;
        event["smoothed_available_current"] = _smoothed_available_current = 0;

        // Timer-driven divert must outrank the schedule's base Timer claim
        // (100) so "solar only" wins (idle = EVSE off when there's no excess
        // solar), but stays below Manual so an override still works.
        // Always-on (config) divert keeps its normal low priority.
        EvseProperties props(EvseState::Disabled);
        _evse->claim(EvseClient_OpenEVSE_Divert,
          _timer_divert_active ? EvseManager_Priority_TimerFeature : EvseManager_Priority_Default, props);
      } break;

      default:
        return;
    }

    event["divert_stale"] = false;
    event_send(event);
    if(_mode == DivertMode::Eco) {
      MicroTask.wakeTask(this);
    }
  }
}

void DivertTask::setGridIe(int value)
{
  setGridIe(value, _evse->getVoltage());
}

void DivertTask::setGridIe(int value, double voltage)
{
  _grid_ie = value;
  _last_data = millis();
  // The meter reading includes whatever the EV is drawing right now. Keep that
  // current with the reading so a deferred apply does not pair it with a later
  // EV load. voltage, when in range, is the voltage measured with these watts.
  _grid_amps = _evse->getAmps();
  if(!(voltage >= VOLTAGE_MINIMUM && voltage <= VOLTAGE_MAXIMUM)) {
    voltage = _evse->getVoltage();
  }
  if(config_threephase_enabled()) {
    voltage *= 3;
  }
  _grid_voltage = voltage;
  _grid_ev_valid = true;
}

// Set charge rate depending on divert mode and solar / grid_ie
void DivertTask::update_state()
{
  // Feeds can arrive about once a second. Applying each one floods events,
  // EmonCMS and the RAPI queue, and the smoothing filter only consumes whole
  // seconds. Keep the newest solar/grid values (already stored by the caller)
  // and apply them at most every DIVERT_UPDATE_INTERVAL.
  uint32_t now = millis();
  if(!isUpdateDue(now)) {
    if(!_update_pending) {
      _update_pending = true;
      MicroTask.wakeTask(this);
    }
    return;
  }

  _update_pending = false;
  _applied = true;
  _last_update = now;
  // An applied sample restarts the stale-feed clock. A held sample is applied
  // within DIVERT_UPDATE_INTERVAL, far below any useful failsafe limit.
  _failsafe_since = now;

  Profile_Start(DivertTask::update_state);

  // A sample means the feed is alive again. Normal divert math below
  // replaces the stale pause, including the charge claim.
  _stale = false;

  JsonDocument event;
  event["divert_update"] = 0;

  if (divert_type == DIVERT_TYPE_GRID)
  {
    event["grid_ie"] = _grid_ie;
  }
  else if (divert_type == DIVERT_TYPE_SOLAR)
  {
    event["solar"] = _solar;
  }

  // If divert mode = Eco (2)
  if (_mode == DivertMode::Eco)
  {
    double voltage = _evse->getVoltage();
    if (config_threephase_enabled()) {
      voltage = voltage * 3;
    }

    // Calculate current
    if (divert_type == DIVERT_TYPE_GRID)
    {
      // if grid feed is available and exporting increment the charge rate,
      // if importing drop the charge rate.
      // grid_ie is negative when exporting
      // If grid feeds is available and exporting (negative).
      // voltage and amps were stored with the reading; use those so a deferred
      // apply does not pair this grid value with a later EV load.
      double amps;
      if(_grid_ev_valid) {
        voltage = _grid_voltage;
        amps = _grid_amps;
      } else {
        amps = _evse->getAmps();
      }

      DBUGVAR(voltage);
      double Igrid_ie = (double)_grid_ie / voltage;
      DBUGVAR(Igrid_ie);

      // Subtract the current charge the EV is using from the Grid IE
      DBUGVAR(amps);

      Igrid_ie -= amps;
      DBUGVAR(Igrid_ie);

      if (Igrid_ie < 0)
      {
        // If excess power
        double reserve = (1000.0 * ((divert_PV_ratio > 1.0) ? (divert_PV_ratio - 1.0) : 0.0)) / voltage;
        DBUGVAR(reserve);
        _available_current = (-Igrid_ie - reserve);
      }
      else
      {
        // no excess, so use the min charge
        _available_current = 0;
      }
    }
    else if (divert_type == DIVERT_TYPE_SOLAR)
    {
      // if grid feed is not available: charge rate = solar generation
      DBUGVAR(voltage);
      _available_current = (double)_solar / voltage;
    }

    if(_available_current < 0) {
      _available_current = 0;
    }
    DBUGVAR(_available_current);

    double scale = (_available_current > _smoothed_available_current ?
                      divert_attack_smoothing_time :
                      divert_decay_smoothing_time);
    _smoothed_available_current = _inputFilter.filter(_available_current, _smoothed_available_current, scale);
    DBUGVAR(_smoothed_available_current);

    _charge_rate = (int)floor(_available_current);
    // if the remaining current can be used with a sufficient ratio of PV current in it, use it
    if ((_available_current - _charge_rate) > min(1.0, divert_PV_ratio)) {
      _charge_rate += 1;
    }

    DBUGVAR(_charge_rate);

    time_t min_charge_time_remaining = getMinChargeTimeRemaining();
    DBUGVAR(min_charge_time_remaining);

    double trigger_current = _evse->getMinCurrent() * min(1.0, divert_PV_ratio);

    // the smoothed current suffices to ensure a sufficient ratio of PV power
    if (_smoothed_available_current >= trigger_current + EVSE_DIVERT_HYSTERESIS)
    {
      EvseProperties props(EvseState::Active);
      props.setChargeCurrent(_charge_rate);
      _evse->claim(EvseClient_OpenEVSE_Divert,
        _timer_divert_active ? EvseManager_Priority_TimerFeature : EvseManager_Priority_Divert, props);
    }
    else if (_smoothed_available_current <= trigger_current)
    {
      if( EvseState::Active == _evse->getState(EvseClient_OpenEVSE_Divert) && 0 == min_charge_time_remaining)
      {
        EvseProperties props(EvseState::Disabled);
        _evse->claim(EvseClient_OpenEVSE_Divert,
          _timer_divert_active ? EvseManager_Priority_TimerFeature : EvseManager_Priority_Default, props);
      }
    }

    EvseState current_evse_state = _evse->getState();
    if(_evse->getState(EvseClient_OpenEVSE_Divert) == current_evse_state)
    {
      // We are in the state we expect
      if(_state != current_evse_state)
      {
        _state = current_evse_state;
      }
    }

    event["divert_stale"] = false;
    event["divert_active"] = isActive();
    event["charge_rate"] = _charge_rate;
    event["trigger_current"] = trigger_current;
    event["voltage"] = voltage;
    event["available_current"] = _available_current;
    event["smoothed_available_current"] = _smoothed_available_current;
    event["pilot"] = _evse->getChargeCurrent();
    event["min_charge_end"] = min_charge_time_remaining;
    event["divert_data_age"] = getDataAge();
  } // end ecomode

  event_send(event);
  emoncms_publish(event);

  Profile_End(DivertTask::update_state, 5);
} //end divert_update_state

bool DivertTask::isActive()
{
  return EvseState::Active == _state;
}

time_t DivertTask::getMinChargeTimeRemaining()
{
  return (isActive() &&
          _evse->isCharging() &&
          divertmode_get_time() < _min_charge_end) ?
            _min_charge_end - divertmode_get_time() :
            0;
}

void DivertTask::setTimerDivertActive(bool active)
{
  _timer_divert_active = active;
  if(active) {
    if(_mode == DivertMode::Eco) {
      // Already in Eco — setMode() would no-op.  Re-issue the current claim
      // immediately at Priority_TimerFeature so the schedule's Timer(100)
      // claim can't override us while we wait for the next MQTT
      // update_state() call.
      // If already charging, re-issue Active with the last known charge_rate;
      // update_state() will correct it on the next solar/grid MQTT message.
      if(_evse->getState(EvseClient_OpenEVSE_Divert) == EvseState::Active) {
        EvseProperties props(EvseState::Active);
        props.setChargeCurrent(_charge_rate);
        _evse->claim(EvseClient_OpenEVSE_Divert, EvseManager_Priority_TimerFeature, props);
      } else {
        EvseProperties props(EvseState::Disabled);
        _evse->claim(EvseClient_OpenEVSE_Divert, EvseManager_Priority_TimerFeature, props);
      }
    } else {
      setMode(DivertMode::Eco);
    }
  } else {
    bool configured_eco = config_divert_enabled() && 1 == config_charge_mode();
    DivertMode target = configured_eco ? DivertMode::Eco : DivertMode::Normal;
    if(_mode == DivertMode::Eco && target == DivertMode::Eco) {
      // Staying in Eco — downgrade back to Default priority immediately.
      if(_evse->getState(EvseClient_OpenEVSE_Divert) == EvseState::Active) {
        EvseProperties props(EvseState::Active);
        props.setChargeCurrent(_charge_rate);
        _evse->claim(EvseClient_OpenEVSE_Divert, EvseManager_Priority_Divert, props);
      } else {
        EvseProperties props(EvseState::Disabled);
        _evse->claim(EvseClient_OpenEVSE_Divert, EvseManager_Priority_Default, props);
      }
    } else {
      setMode(target);
    }
  }
  // Wake update_state so the next MQTT value corrects the charge_rate.
  MicroTask.wakeTask(this);
}

// compatiblity trick, to remove after few version upgrade
void DivertTask::initDivertType() {

  if (divert_type == DIVERT_TYPE_UNSET) {
    // divert_type unset, guess previous version setup for smoother upgrade
    if (mqtt_grid_ie) {
      divert_type = DIVERT_TYPE_GRID;
    }
    else {
      divert_type = DIVERT_TYPE_SOLAR;
    }
    JsonDocument doc;
    doc["divert_type"] = divert_type;
    config_deserialize(doc);
    config_commit(false, false);
  }
}
//
