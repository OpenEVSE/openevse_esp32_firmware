#if defined(ENABLE_DEBUG) && !defined(ENABLE_DEBUG_EVSE_MAN)
#undef ENABLE_DEBUG
#endif

#include <openevse.h>

#include "evse_man.h"

#include <algorithm>

#define EVSE_CONNECT_RETRY_MIN_MS   1000
#define EVSE_CONNECT_RETRY_MAX_MS  10000
#include "debug.h"

#include "event_log.h"
#include "deadline_timer.h"
#include "divert.h"
#include "current_shaper.h"
#include "manual.h"
#ifndef DIVERT_SIM
#include "input.h"
#include "rfid.h"
#endif

static EvseProperties nullProperties;

EvseProperties::EvseProperties() :
  _state(EvseState::None),
  _charge_current(UINT32_MAX),
  _max_current(UINT32_MAX),
  _auto_release(false)
{
}

EvseProperties::EvseProperties(EvseState state) :
  _state(state),
  _charge_current(UINT32_MAX),
  _max_current(UINT32_MAX),
  _auto_release(false)
{
}

void EvseProperties::clear()
{
  _state = EvseState::None;
  _charge_current = UINT32_MAX;
  _max_current = UINT32_MAX;
  _auto_release = false;
}

EvseProperties & EvseProperties::operator = (EvseProperties &rhs)
{
  _state = rhs._state;
  _charge_current = rhs._charge_current;
  _max_current = rhs._max_current;
  _auto_release = rhs._auto_release;
  return *this;
}

bool EvseProperties::deserialize(JsonObject &obj)
{
  if(!obj["state"].isNull()) {
    obj["state"] == "clear" ? _state.None : _state.fromString(obj["state"]);
  }

  if(!obj["charge_current"].isNull()) {
    obj["charge_current"] == "clear" ? _charge_current = UINT32_MAX :_charge_current = obj["charge_current"];
  }

  if(!obj["max_current"].isNull()) {
    obj["max_current"] == "clear" ? _max_current = UINT32_MAX : _max_current = obj["max_current"];
  }

  if(!obj["auto_release"].isNull()) {
    _auto_release = obj["auto_release"];
    _has_auto_release = true;
  }

  return true;
}

bool EvseProperties::serialize(JsonObject &obj)
{
  if(EvseState::None != _state) {
    obj["state"] = _state.toString();
  }
  if(UINT32_MAX != _charge_current) {
    obj["charge_current"] = _charge_current;
  }
  if(UINT32_MAX != _max_current) {
    obj["max_current"] = _max_current;
  }

  obj["auto_release"] = _auto_release;

  return true;
}

EvseManager::Claim::Claim() :
  _client(EvseClient_NULL),
  _priority(0),
  _properties(),
  _aboveDefault(false)
{
}

bool EvseManager::Claim::claim(EvseClient client, int priority, EvseProperties &target, bool aboveDefault)
{
  if(_client != client ||
     _priority != priority ||
     _properties != target ||
     _aboveDefault != aboveDefault)
  {
    _client = client;
    _priority = priority;
    _properties = target;
    _aboveDefault = aboveDefault;
    return true;
  }

  return false;
}

void EvseManager::Claim::release()
{
  _client = EvseClient_NULL;
}

EvseManager::EvseManager(Stream &port, EventLog &eventLog) :
  MicroTasks::Task(),
  _sender(&port),
  _openevse(),
  _monitor(_openevse),
  _eventLog(eventLog),
  _clients(),
  _evseStateListener(this),
  _evseBootListener(this),
  _sessionCompleteListener(this),
  _replugListener(this),
  _settingsChangedListener(this),
  _targetProperties(EvseState::Active),
  _hasClaims(false),
  _charge_current_above_default(false),
  _evaluateClaims(true),
  _evaluateTargetState(false),
  _evseConnectRetryMs(EVSE_CONNECT_RETRY_MIN_MS),
  _vehicleValid(0),
  _vehicleUpdated(0),
  _vehicleLastUpdated(0),
  _vehicleStateOfCharge(0),
  _vehicleRange(0),
  _vehicleEta(0),
  _vehicleChargeLimit(0)
{
}

EvseManager::~EvseManager()
{
}

void EvseManager::initialiseEvse()
{
  // Check state the OpenEVSE is in.
  _monitor.begin(_sender);
}

bool EvseManager::findClaim(EvseClient client, Claim **claim)
{
  for(size_t i = 0; i < EVSE_MANAGER_MAX_CLIENT_CLAIMS; i++)
  {
    if(_clients[i].isValid() && _clients[i] == client)
    {
      if(claim) {
        *claim = &(_clients[i]);
      }
      return true;
    }
  }

  return false;
}

bool EvseManager::evaluateClaims(EvseProperties &properties)
{
  // Clear the target state and set to active by default
  properties.clear();
  properties.setState(config_default_state());

  bool foundClaim = false;

  int statePriority = 0;
  int chargeCurrentPriority = 0;
  int maxCurrentPriority = 0;

  _state_client = EvseClient_NULL;
  _charge_current_client = EvseClient_NULL;
  _max_current_client = EvseClient_NULL;
  _charge_current_above_default = false;

  for(size_t i = 0; i < EVSE_MANAGER_MAX_CLIENT_CLAIMS; i++)
  {
    if(_clients[i].isValid())
    {
      foundClaim = true;

      DBUGF("Found client, slot %d", i);
      EvseManager::Claim &claim = _clients[i];

      DBUGVAR(claim.getPriority());
      DBUGVAR(claim.getState().toString());
      DBUGVAR(claim.getChargeCurrent());
      DBUGVAR(claim.getMaxCurrent());

      if(claim.getPriority() > statePriority &&
         claim.getState() != EvseState::None)
      {
        properties.setState(claim.getState());
        statePriority = claim.getPriority();
        _state_client = claim.getClient();
      }

      if(claim.getPriority() > chargeCurrentPriority &&
         claim.getChargeCurrent() != UINT32_MAX)
      {
        properties.setChargeCurrent(claim.getChargeCurrent());
        chargeCurrentPriority = claim.getPriority();
        _charge_current_client = claim.getClient();
        _charge_current_above_default = claim.allowsAboveDefault();
      }

      if(claim.getPriority() > maxCurrentPriority &&
         claim.getMaxCurrent() != UINT32_MAX)
      {
        properties.setMaxCurrent(claim.getMaxCurrent());
        maxCurrentPriority = claim.getPriority();
        _max_current_client = claim.getClient();
      }

      if(claim.getClient() == EvseClient_OpenEVSE_Manual) {
        // update manual_override event to socket & mqtt
        JsonDocument event;
        event["manual_override"] = 1;
        event_send(event);
      }
    }
  }

 return foundClaim;
}

void EvseManager::setup()
{
  _monitor.onBootReady(&_evseBootListener);
  _monitor.onStateChange(&_evseStateListener);
  _monitor.onSessionComplete(&_sessionCompleteListener);
  _monitor.onReplug(&_replugListener);
  _monitor.onSettingsChanged(&_settingsChangedListener);
}

bool EvseManager::setTargetState(EvseProperties &target)
{
  bool changeMade = false;
  DBUGVAR(target.getState().toString());
  DBUGVAR(getActiveState().toString());

  EvseState state = target.getState();
  if(EvseState::None != state && state != getActiveState())
  {
    if(EvseState::Active == state)
    {
      DBUGLN("EVSE: enable");
      _monitor.enable();
    }
    else
    {
      if(sleepForDisable()) {
        DBUGLN("EVSE: sleep");
        _monitor.sleep();
      } else {
        DBUGLN("EVSE: disable");
        _monitor.disable();
      }
    }

    changeMade = true;
  }

  // Work out the charge current. The configured (soft) current is the
  // default and caps every claim, except one marked aboveDefault (a manual
  // override, a scheduled rule's own current): that may go up to the
  // hardware max, as a volatile pilot that leaves the saved default alone.
  uint32_t charge_current = _monitor.getMaxConfiguredCurrent();
  DBUGVAR(charge_current);
  if(UINT32_MAX != target.getChargeCurrent())
  {
    uint32_t requested = target.getChargeCurrent();
    if(requested < charge_current) {
      charge_current = requested;
    } else if(_charge_current_above_default) {
      uint32_t hardware_max = _monitor.getMaxHardwareCurrent();
      charge_current = (hardware_max > 0 && requested > hardware_max) ? hardware_max : requested;
    }
  }
  DBUGVAR(charge_current);

  // Then the max current (shaper, load sharing, limits) caps it
  if(UINT32_MAX != target.getMaxCurrent() && target.getMaxCurrent() < charge_current) {
    charge_current = target.getMaxCurrent();
  }
  DBUGVAR(charge_current);

  if(charge_current < _monitor.getMinCurrent()) {
    charge_current = _monitor.getMinCurrent();
  }
  DBUGVAR(charge_current);

  if(charge_current != _monitor.getPilot())
  {
    DBUGF("Set pilot to %d", charge_current);
    _monitor.setPilot(charge_current);
    changeMade = true;
  }

  return changeMade;
}

// Derived from config on every use rather than cached.
//
// The previous cached copy was only ever written from the config-change
// handler, never at boot, so it kept the constructor default until some
// unrelated flags key happened to be written. A value latched at the wrong
// moment then stuck for the life of the boot, and pauses went to DISABLED when
// the config asked for SLEEPING.
//
// That distinction is not cosmetic. J1772EVSEController::Disable() drives the
// pilot to N12 while Sleep() holds it at P12, and the controller cannot detect
// plug/unplug at N12 -- it leaves ECVF_EV_CONNECTED at whatever it was when the
// pause began. So the wrong branch here freezes `vehicle` in /status until the
// EVSE next wakes.
bool EvseManager::sleepForDisable()
{
  return !config_pause_uses_disabled();
}

void EvseManager::setSleepForDisable(bool sleepForDisable)
{
  // config is the source of truth now; this only re-applies the choice to a
  // pause that is already in progress.
  if(EvseState::Disabled != getActiveState()) {
    return;
  }

  // The config-change handler fires for every flags key, not just this one, so
  // check the controller's actual state rather than re-issuing each time.
  uint8_t want = sleepForDisable ? OPENEVSE_STATE_SLEEPING : OPENEVSE_STATE_DISABLED;
  if(want == _monitor.getEvseState()) {
    return;
  }

  if(sleepForDisable) {
    DBUGLN("EVSE: sleep");
    _monitor.sleep();
  } else {
    DBUGLN("EVSE: disable");
    _monitor.disable();
  }
}

void EvseManager::unlock() {
  _monitor.unlock();
}

unsigned long EvseManager::loop(MicroTasks::WakeReason reason)
{
  DBUG("EVSE manager woke: ");
  DBUG(WakeReason_Scheduled == reason ? "WakeReason_Scheduled" :
       WakeReason_Event == reason ? "WakeReason_Event" :
       WakeReason_Message == reason ? "WakeReason_Message" :
       WakeReason_Manual == reason ? "WakeReason_Manual" :
       "UNKNOWN");
  DBUG(" connected: ");
  DBUGLN(_openevse.isConnected());

  DBUGVAR(getActiveState().toString());
  DBUGVAR(_monitor.getEvseState());
  DBUGVAR(_monitor.getPilotState());

  // Lapse the installer's RAPI console override on time even if nothing asks
  // about it: the wake scheduled at the end of this loop lands here.
  expireRapiConsoleUnlock();

  // If we are not connected yet try and connect to the EVSE module
  if(!_openevse.isConnected())
  {
    initialiseEvse();
    unsigned long retry = _evseConnectRetryMs;
    _evseConnectRetryMs = std::min<uint32_t>(_evseConnectRetryMs * 2, EVSE_CONNECT_RETRY_MAX_MS);
    return retry;
  }
  _evseConnectRetryMs = EVSE_CONNECT_RETRY_MIN_MS;

  DBUGVAR(_evseBootListener.IsTriggered());
  if(_evseBootListener.IsTriggered()) {
    _evaluateTargetState = true;
#ifndef DIVERT_SIM
    handleRapiRead();
#endif
  }

  DBUGVAR(_evseStateListener.IsTriggered());
  if(_evseStateListener.IsTriggered())
  {
      _evaluateTargetState = true;

    _eventLog.log(_monitor.isError() ? EventType::Warning : EventType::Information,
                  getState(),
                  _monitor.getEvseState(),
                  _monitor.getFlags(),
                  _monitor.getPilotState(),
                  _monitor.getPilot(),
                  _monitor.getSessionEnergy(),
                  _monitor.getSessionElapsed(),
                  _monitor.getTemperature(EVSE_MONITOR_TEMP_MONITOR),
                  _monitor.getTemperature(EVSE_MONITOR_TEMP_MAX),
                  divert.isActive(),
                  shaper.getState()
#ifndef DIVERT_SIM
                  ,rfid.getAuthenticatedTag()
#endif
                  );
  }

  DBUGVAR(_sessionCompleteListener.IsTriggered());
  if(_sessionCompleteListener.IsTriggered())
  {
    // Session complete, clear any auto release claims
    releaseAutoReleaseClaims();
    // clear Session counter
    _monitor.clearEnergyMeterSession();
  }

  // This runs in its own wake, after the session-complete wake. MicroTasks
  // wakes this task once per triggered event, in event-list order, and that
  // order comes from EvseMonitor declaring _session_complete before
  // _replugged. Keep it: the other order would release this claim straight
  // away via releaseAutoReleaseClaims().
  DBUGVAR(_replugListener.IsTriggered());
  if(_replugListener.IsTriggered() && config_replug_override() && !manual.isActive())
  {
    // Unplug and replug: charge now, whatever the timer or eco mode says,
    // until the vehicle is next unplugged. A manual override with the default
    // auto_release was already released by the unplug, so this raises Active.
    // Only an override with auto_release: false survives the unplug, and that
    // one, on or off, is left alone.
    EvseProperties props(EvseState::Active);
    manual.claim(props);
  }

  DBUGVAR(_settingsChangedListener.IsTriggered());
  if(_settingsChangedListener.IsTriggered())
  {
    // Settings have changed, re-evaluate claims
    _evaluateClaims = true;

    DBUGVAR(_monitor.getPilot());
    DBUGVAR(_monitor.getMinCurrent());
    DBUGVAR(_monitor.getMaxConfiguredCurrent());
    DBUGVAR(_monitor.getMaxHardwareCurrent());
  }

  DBUGVAR(_evaluateClaims);
  if(_evaluateClaims)
  {
    _evaluateClaims = false;

    // Work out the state we should try and get in too
    _hasClaims = evaluateClaims(_targetProperties);
    DBUGVAR(_hasClaims);
    DBUGVAR(_targetProperties.getState().toString());
    DBUGVAR(_targetProperties.getChargeCurrent());
    DBUGVAR(_targetProperties.getMaxCurrent());

    _evaluateTargetState = true;
  }

  DBUGVAR(_evaluateTargetState);
  if(_evaluateTargetState)
  {
    _evaluateTargetState = false;
    setTargetState(_targetProperties);
  }

  // Wake again when the RAPI console override is due to lapse.
  if(_rapiConsoleUnlockUntil) {
    int32_t left = (int32_t)(_rapiConsoleUnlockUntil - millis());
    return left > 0 ? (unsigned long)left : 1;
  }
  return MicroTask.Infinate;
}

bool EvseManager::begin()
{
  _version = 0;
  MicroTask.startTask(this);

  return true;
}

bool EvseManager::claim(EvseClient client, int priority, EvseProperties &target, bool aboveDefault)
{
  Claim *slot = NULL;

  DBUGF("Claim from 0x%08x, priority %d, %s", client, priority, target.getState().toString());

  for (size_t i = 0; i < EVSE_MANAGER_MAX_CLIENT_CLAIMS; i++)
  {
    DBUGF("Slot %d %s %p", i, _clients[i].isValid() ? "valid" : "free", slot);
    if(_clients[i] == client) {
      slot = &(_clients[i]);
      break;
    } else if (NULL == slot && !_clients[i].isValid()) {
      slot = &(_clients[i]);
    }
  }

  if(slot)
  {
    DBUGF("Found slot");
    if(slot->claim(client, priority, target, aboveDefault))
    {
      DBUGF("Claim added/updated, waking task");
      _evaluateClaims = true;
      MicroTask.wakeTask(this);
      JsonDocument event;
      event["claims_version"] = ++_version;
      if (client == EvseClient_OpenEVSE_Manual) {
          event["override_version"] = manual.setVersion(manual.getVersion() + 1);
      }
      event_send(event);
    }
    return true;
  }

  return false;
}

bool EvseManager::release(EvseClient client)
{
  Claim *claim;

  if(findClaim(client, &claim))
  {
    // if claim is manual override, publish data to socket & mqtt
    if (claim->getClient() == EvseClient_OpenEVSE_Manual) {
      JsonDocument event;
      event["manual_override"] = 0;
      event_send(event);
    }
    claim->release();
    _evaluateClaims = true;
    MicroTask.wakeTask(this);
    JsonDocument event;
    event["claims_version"] = ++_version;
    if (client == EvseClient_OpenEVSE_Manual) {
          event["override_version"] = manual.setVersion(manual.getVersion() + 1);

    }
    event_send(event);
    return true;
  }

  return false;
}

void EvseManager::releaseAutoReleaseClaims()
{
  for (size_t i = 0; i < EVSE_MANAGER_MAX_CLIENT_CLAIMS; i++)
  {
    if(_clients[i].isValid() && _clients[i].isAutoRelease())
    {
      DBUGF("Release claim from 0x%08x, priority %d, %s", _clients[i].getClient(), _clients[i].getPriority(), _clients[i].getState().toString());
      _clients[i].release();
      _evaluateClaims = true;
    }
  }
}

bool EvseManager::clientHasClaim(EvseClient client) {
  return findClaim(client);
}

uint8_t EvseManager::getClaimsVersion() {
  return _version;
}


EvseProperties &EvseManager::getClaimProperties(EvseClient client)
{
  if(EvseClient_NULL == client) {
    return _targetProperties;
  }

  Claim *claim;
  if(findClaim(client, &claim)) {
    return claim->getProperties();
  }

  return nullProperties;
}

EvseState EvseManager::getState(EvseClient client)
{
  return getClaimProperties(client).getState();
}

uint8_t EvseManager::getStateColour()
{
  switch(getEvseState())
  {
    case OPENEVSE_STATE_STARTING:
      // Do nothing
      break;
    case OPENEVSE_STATE_NOT_CONNECTED:
      return OPENEVSE_LCD_GREEN;

    case OPENEVSE_STATE_CONNECTED:
      return OPENEVSE_LCD_YELLOW;

    case OPENEVSE_STATE_CHARGING:
      // TODO: Colour should also take into account the temperature, >60 YELLOW
      return OPENEVSE_LCD_TEAL;

    case OPENEVSE_STATE_VENT_REQUIRED:
    case OPENEVSE_STATE_DIODE_CHECK_FAILED:
    case OPENEVSE_STATE_GFI_FAULT:
    case OPENEVSE_STATE_NO_EARTH_GROUND:
    case OPENEVSE_STATE_STUCK_RELAY:
    case OPENEVSE_STATE_GFI_SELF_TEST_FAILED:
    case OPENEVSE_STATE_OVER_TEMPERATURE:
    case OPENEVSE_STATE_OVER_CURRENT:
    case OPENEVSE_STATE_RELAY_CLOSURE_FAULT:
    case OPENEVSE_STATE_PP_SHORTED:
    case OPENEVSE_STATE_PP_MISSING:
    case OPENEVSE_STATE_EEPROM_FAILURE:
      return OPENEVSE_LCD_RED;

    case OPENEVSE_STATE_SLEEPING:
    case OPENEVSE_STATE_DISABLED:
      return isVehicleConnected() ? OPENEVSE_LCD_WHITE : OPENEVSE_LCD_VIOLET;
      break;
  }

  return OPENEVSE_LCD_OFF;
}

uint32_t EvseManager::getChargeCurrent(EvseClient client)
{
  if(EvseClient_NULL == client) {
    return _monitor.getPilot();
  }

  return getClaimProperties(client).getChargeCurrent();
}

uint32_t EvseManager::getMaxCurrent(EvseClient client)
{
  if(EvseClient_NULL == client) {
    return _monitor.getMaxConfiguredCurrent();
  }

  return getClaimProperties(client).getMaxCurrent();
}

void EvseManager::setVehicleStateOfCharge(int vehicleStateOfCharge)
{
  _vehicleStateOfCharge = vehicleStateOfCharge;
  _vehicleValid |= EVSE_VEHICLE_SOC;
  _vehicleUpdated |= EVSE_VEHICLE_SOC;
  _vehicleLastUpdated = millis();
  MicroTask.wakeTask(this);
}

void EvseManager::setVehicleRange(int vehicleRange)
{
  _vehicleRange = vehicleRange;
  _vehicleValid |= EVSE_VEHICLE_RANGE;
  _vehicleUpdated |= EVSE_VEHICLE_RANGE;
  _vehicleLastUpdated = millis();
  MicroTask.wakeTask(this);
}

void EvseManager::setVehicleEta(int vehicleEta)
{
  _vehicleEta = vehicleEta;
  _vehicleValid |= EVSE_VEHICLE_ETA;
  _vehicleUpdated |= EVSE_VEHICLE_ETA;
  _vehicleLastUpdated = millis();
  MicroTask.wakeTask(this);
}

void EvseManager::setVehicleChargeLimit(int vehicleChargeLimit)
{
  _vehicleChargeLimit = vehicleChargeLimit;
  _vehicleValid |= EVSE_VEHICLE_CHARGE_LIMIT;
  _vehicleUpdated |= EVSE_VEHICLE_CHARGE_LIMIT;
  _vehicleLastUpdated = millis();
  MicroTask.wakeTask(this);
}

void EvseManager::setMaxConfiguredCurrent(long amps)
{
  _monitor.setMaxConfiguredCurrent(amps);
  DBUGF("Max configured current set to %ld (%ld)", _monitor.getMaxConfiguredCurrent(), amps);
}

void EvseManager::setMaxHardwareCurrent(long amps)
{
  _monitor.setMaxHardwareCurrent(amps);
  DBUGF("Max hardware current set to actual: %ld, requested: %ld", _monitor.getMaxHardwareCurrent(), amps);
}

bool EvseManager::isRapiCommandBlocked(String rapi)
{
  #ifdef ENABLE_FULL_RAPI
    return false;
  #else
    // For commands starting with $G, $F0 o $FB
    return !(rapi.startsWith("$G") || rapi.startsWith("$F0") || rapi.startsWith("$FB"));
  #endif
}

void EvseManager::setRapiConsoleUnlocked(bool unlocked)
{
  bool was = isRapiConsoleUnlocked();
  if(unlocked) {
    // Unlocking again restarts the clock. 0 means "off", so never store it.
    uint32_t until = millis() + RAPI_CONSOLE_UNLOCK_TIMEOUT_MS;
    _rapiConsoleUnlockUntil = until ? until : 1;
    logRapiConsoleChange(EventType::Warning, "rapi_console_unlocked");
  } else {
    _rapiConsoleUnlockUntil = 0;
    if(was) {
      logRapiConsoleChange(EventType::Information, "rapi_console_restored");
    }
  }
  // loop() schedules its next wake for the expiry; have it work that out again.
  MicroTask.wakeTask(this);
}

bool EvseManager::isRapiConsoleUnlocked()
{
  expireRapiConsoleUnlock();
  return 0 != _rapiConsoleUnlockUntil;
}

uint32_t EvseManager::getRapiConsoleUnlockRemaining()
{
  expireRapiConsoleUnlock();
  return deadline_timer_remaining_s(_rapiConsoleUnlockUntil, millis());
}

void EvseManager::expireRapiConsoleUnlock()
{
  if(deadline_timer_expired(_rapiConsoleUnlockUntil, millis())) {
    _rapiConsoleUnlockUntil = 0;
    logRapiConsoleChange(EventType::Information, "rapi_console_expired");
  }
}

// One event-log row per change, shaped like the state-change rows in loop();
// the id rides in the row's "notification" field. log() still drops the row
// before the clock has synced, as it does for every other row.
void EvseManager::logRapiConsoleChange(EventType type, const char *id)
{
  DBUGF("RAPI console override: %s", id);
  _eventLog.log(type,
                getState(),
                _monitor.getEvseState(),
                _monitor.getFlags(),
                _monitor.getPilotState(),
                _monitor.getPilot(),
                _monitor.getSessionEnergy(),
                _monitor.getSessionElapsed(),
                _monitor.getTemperature(EVSE_MONITOR_TEMP_MONITOR),
                _monitor.getTemperature(EVSE_MONITOR_TEMP_MAX),
                divert.isActive(),
                shaper.getState(),
                "", id);
}

bool EvseManager::serializeClaims(JsonDocument &doc)
{
  doc.to<JsonArray>();

  for(size_t i = 0; i < EVSE_MANAGER_MAX_CLIENT_CLAIMS; i++)
  {
    Claim &claim = _clients[i];
    if(claim.isValid())
    {
      JsonObject obj = doc.add<JsonObject>();
      obj["client"] = claim.getClient();
      obj["priority"] = claim.getPriority();
      claim.getProperties().serialize(obj);
    }
  }

  return true;
}

bool EvseManager::serializeClaim(JsonDocument &doc, EvseClient client)
{
  Claim *claim;

  if(findClaim(client, &claim))
  {
    doc["priority"] = claim->getPriority();
    claim->getProperties().serialize(doc);
    return true;
  }

  return false;
}

bool EvseManager::serializeTarget(JsonDocument &doc)
{
  JsonObject properties = doc["properties"].to<JsonObject>();
  _targetProperties.serialize(properties);

  JsonObject claims = doc["claims"].to<JsonObject>();
  if(EvseClient_NULL != _state_client) {
    claims["state"] = _state_client;
  }
  if(EvseClient_NULL != _charge_current_client) {
    claims["charge_current"] = _charge_current_client;
  }
  if(EvseClient_NULL != _max_current_client) {
    claims["max_current"] = _max_current_client;
  }

  return true;
}
