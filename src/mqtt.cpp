#if defined(ENABLE_DEBUG) && !defined(ENABLE_DEBUG_MQTT)
#undef ENABLE_DEBUG
#endif

#include "mqtt.h"
#include "mqtt_reconnect.h"
#include "app_config.h"
#include <cstring>
#include "openevse.h"
#include "divert.h"
#include "input.h"
#include "espal.h"
#include "net_manager.h"
#include "web_server.h"
#include "manual.h"
#include "scheduler.h"
#include "current_shaper.h"
#include "home_battery.h"
#include "http_update.h"

Mqtt mqtt(evse); // global instance

Mqtt::Mqtt(EvseManager &evseManager) :
  MicroTasks::Task(),
  _evse(&evseManager),
  _connectedSince(0),
  _lastRxTime(0)
{
  _brokerIp[0]      = '\0';
  _brokerVersion[0] = '\0';
  _errorCategory[0] = '\0';
  _errorDetail[0]   = '\0';
}

Mqtt::~Mqtt() {
  if (_mqttclient.connected()) {
    _mqttclient.disconnect();
  }
}

void Mqtt::setError(const char *category, const char *detail) {
  strncpy(_errorCategory, category ? category : "", sizeof(_errorCategory) - 1);
  _errorCategory[sizeof(_errorCategory) - 1] = '\0';
  strncpy(_errorDetail, detail ? detail : "", sizeof(_errorDetail) - 1);
  _errorDetail[sizeof(_errorDetail) - 1] = '\0';
}

void Mqtt::begin() {
  MicroTask.startTask(this);
}

void Mqtt::setup() {
  DBUGLN("Mqtt::setup called");
  // Initialization that needs to run once when the task is set up.

  _configVersion = INITIAL_CONFIG_VERSION -1; // Force initial publish
  // Initialize versions to force publish on first connect
  _claimsVersion = evse.getClaimsVersion() == 0 ? 1 : evse.getClaimsVersion() -1; // ensure different
  _overrideVersion = manual.getVersion() == 0 ? 1 : manual.getVersion() -1;
  _scheduleVersion = scheduler.getVersion() == 0 ? 1 : scheduler.getVersion() -1;
  _limitVersion = limit.getVersion() == 0 ? 1 : limit.getVersion() -1;
  _boostVersion = boost.getVersion() == 0 ? 1 : boost.getVersion() - 1;

  // Setup MQTT client callbacks
  _mqttclient.onMessage([this](MongooseString topic, MongooseString payload) {
    this->handleMqttMessage(topic, payload);
  });

  _mqttclient.onError([this](const char *err) {
    DBUGF("MQTT error: %s", err ? err : "unknown");
    this->onMqttDisconnect(-1, err ? err : "ERROR");
    _error_time = millis();
  });

  _mqttclient.onClose([this]() {
    DBUGLN("MQTT connection closed");
    if (millis() - _error_time > 100) { // Avoid double event if error just occurred
        this->onMqttDisconnect(-1, "CLOSED");
    }
  });
}

unsigned long Mqtt::loop(MicroTasks::WakeReason reason) {
  Profile_Start(Mqtt_loop);

  // Handle MQTT restart requests
  if (_mqttRestartTime > 0 && (long)(millis() - _mqttRestartTime) >= 0) {
    _mqttRestartTime = 0;
    if (_mqttclient.connected()) {
      DBUGLN("Disconnecting MQTT for restart");
      _mqttclient.disconnect(); // This should trigger onClose and then onMqttDisconnect
    }
     _reconnectNow = true; // Force immediate reconnect attempt
     _connecting = false; // Reset connecting flag
  }

  // An online firmware update needs the heap this connection holds (see
  // http_update.cpp). Drop it and stay down until the update fails; a
  // successful update reboots, and a failed one reconnects on the next pass.
  if (http_update_in_progress()) {
    if (_mqttclient.connected() || _connecting) {
      DEBUG_PORT.println(F("MQTT: disconnecting for firmware update"));
      _mqttclient.disconnect();
      _connecting = false;
    }
    _reconnectNow = true;
    Profile_End(Mqtt_loop, 5);
    return MQTT_LOOP_INTERVAL;
  }

  // If a connection attempt has been in progress too long with no callback, reset and retry.
  // This handles the case where the TCP stack hangs without firing onError or onClose.
  unsigned long connectTimeout = MQTT_MQTTS == config_mqtt_protocol() ?
    MQTT_TLS_CONNECT_TIMEOUT : MQTT_CONNECT_TIMEOUT * 2;
  if (_connecting && (millis() - _connectStartTime) > connectTimeout) {
    DBUGLN("MQTT connection attempt timed out, will retry");
    _connecting = false;
    _lastMqttConnectAttempt = millis(); // next retry one interval from now
    setError("timeout", "Server not responding");
    JsonDocument doc;
    doc["mqtt_connected"]    = 0;
    doc["mqtt_status"]       = "disconnected";
    doc["mqtt_error"]        = _errorCategory;
    doc["mqtt_error_detail"] = _errorDetail;
    web_server_event(doc);
  }

  // Manage connection state
  if (net.isConnected() && config_mqtt_enabled() && !_mqttclient.connected() && !_connecting) {
    unsigned long now = millis();
    if (mqtt_reconnect_due(_reconnectNow, _lastMqttConnectAttempt, now, _retryInterval)) {
      _reconnectNow = false;
      _lastMqttConnectAttempt = now;
      attemptConnection();
    }
  }

  // If connected, perform periodic checks and the deferred broker IP lookup
  if (_mqttclient.connected()) {
    if (millis() - _loop_timer > MQTT_LOOP_INTERVAL) {
      _loop_timer = millis();
      checkAndPublishUpdates();
    }
  }

  // Periodic status push so GUI always reflects the real connection state
  // (covers cases where the page loads between connect/disconnect events).
  // WebSocket only — do not re-publish status fields back to the broker.
  if (millis() - _lastStatusPush > 15000) {
    _lastStatusPush = millis();
    JsonDocument status_event;
    status_event["mqtt_connected"] = (int)_mqttclient.connected();
    status_event["mqtt_status"]    = getMqttStatus();
    web_server_event(status_event);
  }

  Profile_End(Mqtt_loop, 5);
  return MQTT_LOOP_INTERVAL;
}

void Mqtt::attemptConnection() {
  if (!config_mqtt_enabled() || _connecting || _mqttclient.connected()) {
    return;
  }
  _connecting = true;
  _connectStartTime = millis();
  _retryInterval = MQTT_CONNECT_TIMEOUT;
  _brokerIp[0] = '\0';   // clear stale DNS badge while new attempt is in flight
  DBUGF("MQTT attempting connection... (%s)\n", net.isConnected() ? "connected" : "not connected");

  String mqtt_host = mqtt_server + ":" + String(mqtt_port);
  DBUGF("MQTT Connecting to... %s://%s", MQTT_MQTT == config_mqtt_protocol() ? "mqtt" : "mqtts", mqtt_host.c_str());

  JsonDocument willDoc;
  willDoc["state"] = "disconnected";
  willDoc["id"] = ESPAL.getLongId();
  willDoc["name"] = esp_hostname;
  _lastWill = "";
  serializeJson(willDoc, _lastWill);

  if (!config_mqtt_reject_unauthorized()) {
    DEBUG.println("WARNING: Certificate verification disabled");
  }

  _mqttclient.setTlsHost(mqtt_server);
  _mqttclient.setCredentials(mqtt_user, mqtt_pass);
  _mqttclient.setLastWillAndTestimment(mqtt_announce_topic, _lastWill, true);
  _mqttclient.setRejectUnauthorized(config_mqtt_reject_unauthorized());

  if (mqtt_certificate_id != "") {
    // A malformed stored id used to throw out of std::stoull and reboot the
    // unit on every connect attempt. Skip the client certificate instead, so a
    // bad id costs authentication rather than the device.
    uint64_t cert_id = 0;
    if (certificate_id_from_string(mqtt_certificate_id.c_str(), cert_id)) {
      const char *cert = certs.getCertificate(cert_id);
      const char *key = certs.getKey(cert_id);
      if (NULL != cert && NULL != key) {
        _mqttclient.setCertificate(cert, key);
      }
    } else {
      DBUGF("Ignoring malformed mqtt_certificate_id '%s'", mqtt_certificate_id.c_str());
    }
  }

  _connecting = _mqttclient.connect((MongooseMqttProtocol)config_mqtt_protocol(), mqtt_host, esp_hostname, [this]() {
    this->onMqttConnect();
  });

  if(!_connecting) { // if connect call itself failed immediately
      DBUGLN("MQTT immediate connection attempt failed.");
      // onError or onClose should handle the detailed reason if it gets to that stage.
      // If connect() returns false, it means it couldn't even start the attempt.
      onMqttDisconnect(-100, "Initial connection failed"); // Custom error
  }
}

void Mqtt::publishBrokerIp()
{
  if ('\0' == _brokerIp[0]) {
    return;
  }
  // WebSocket only — this is a UI status field, not broker data
  StaticJsonDocument<128> dns_event;
  dns_event["mqtt_broker_ip"] = _brokerIp;
  web_server_event(dns_event);
}

void Mqtt::onMqttConnect() {
  DBUGLN("MQTT connected");
  _connecting = false;
  _reconnectNow = true; // if this connection drops, retry at once
  _connectedSince  = time(NULL);
  _brokerVersion[0] = '\0';   // fresh — will arrive via $SYS/broker/version
  _errorCategory[0] = '\0';  // clear any prior failure reason
  _errorDetail[0]   = '\0';

  // Mongoose resolved the broker to open this connection, so the address is
  // already known. Reading it back costs nothing and cannot block, where a
  // lookup of our own would either stall this callback until the broker drops
  // the connection or have to be deferred and handed back across threads.
  strncpy(_brokerIp, _mqttclient.remoteAddress(), sizeof(_brokerIp) - 1);
  _brokerIp[sizeof(_brokerIp) - 1] = '\0';
  publishBrokerIp();

  MicroTask.wakeTask(this);

  JsonDocument doc;
  doc["state"] = "connected";
  doc["id"] = ESPAL.getLongId();
  doc["name"] = esp_hostname;
  doc["mqtt"] = mqtt_topic;
  doc["http"] = "http://" + net.getIp() + "/";

  String announce = "";
  serializeJson(doc, announce);
  _mqttclient.publish(mqtt_announce_topic, announce, true);

  doc.clear();
  doc["mqtt_connected"]      = 1;
  doc["mqtt_status"]         = "connected";
  doc["mqtt_connected_since"] = (uint32_t)_connectedSince;
  if (_brokerIp[0] != '\0') doc["mqtt_broker_ip"] = _brokerIp;
  doc["mqtt_broker_version"] = "";   // reset; will be updated when $SYS reply arrives
  event_send(doc);

  subscribeTopics();
  publishInitialState();
}

void Mqtt::onMqttDisconnect(int err, const char *reason) {
  DBUGLN("MQTT disconnected");
  if (_connecting && MQTT_MQTTS == config_mqtt_protocol()) {
    // Time the wait from the end of the attempt, not its start: the handshake
    // alone can outlast the retry interval.
    unsigned long now = millis();
    _retryInterval = mqtt_retry_interval(now - _connectStartTime,
      MQTT_CONNECT_TIMEOUT, MQTT_TLS_MAX_RETRY_INTERVAL);
    _lastMqttConnectAttempt = now;
  }
  _connecting = false;

  // Mongoose clears the peer address when a name does not resolve, so an empty
  // one here says the failure was DNS -- no lookup of our own needed to tell
  // "never resolved" from "resolved, but the broker would not talk to us".
  if ('\0' == _mqttclient.remoteAddress()[0]) {
    strncpy(_brokerIp, "failed", sizeof(_brokerIp) - 1);
    _brokerIp[sizeof(_brokerIp) - 1] = '\0';
    publishBrokerIp();
  }

  MicroTask.wakeTask(this);

  // Mongoose 7 wrapper reports disconnect errors as text, so classify by reason.
  const char *category = "network";
  if(reason && (strstr(reason, "BAD_AUTH") || strstr(reason, "NOT_AUTHORIZED"))) {
    category = "auth";
  } else if(reason && strstr(reason, "SERVER_UNAVAILABLE")) {
    category = "unavailable";
  } else if(reason && strstr(reason, "IDENTIFIER_REJECTED")) {
    category = "id_rejected";
  } else if(reason && strstr(reason, "UNACCEPTABLE_VERSION")) {
    category = "version";
  }
  setError(category, reason);

  JsonDocument doc;
  doc["mqtt_connected"]    = 0;
  doc["mqtt_status"]       = "disconnected";
  doc["mqtt_close_code"]   = err;
  doc["mqtt_close_reason"] = reason;
  doc["mqtt_error"]        = _errorCategory;
  doc["mqtt_error_detail"] = _errorDetail;
  event_send(doc);
}

void Mqtt::subscribeTopics() {
  String mqtt_sub_topic;

  // RAPI commands
  mqtt_sub_topic = mqtt_topic + "/rapi/in/#";
  _mqttclient.subscribe(mqtt_sub_topic);
  yield();

  // Divert / shaper feeds: subscribe whenever a topic is configured, not only
  // when the config enable flag is set — the scheduler's Divert and Shaper
  // timer features activate these at runtime without touching the config
  // flags, and they need the feed data to already be flowing.
  if (divert_type == DIVERT_TYPE_SOLAR && mqtt_solar != "") {
    _mqttclient.subscribe(mqtt_solar); yield();
  }
  // Shelly LNM provides the grid excess feed when enabled
  if (divert_type == DIVERT_TYPE_GRID && mqtt_grid_ie != "" && !shelly_lnm_enabled) {
    _mqttclient.subscribe(mqtt_grid_ie); yield();
  }

  if (mqtt_live_pwr != "" && mqtt_live_pwr != mqtt_grid_ie) {
    _mqttclient.subscribe(mqtt_live_pwr); yield();
  }

  // Vehicle data
  if (mqtt_vehicle_soc != "") { _mqttclient.subscribe(mqtt_vehicle_soc); yield(); }
  if (mqtt_vehicle_range != "") { _mqttclient.subscribe(mqtt_vehicle_range); yield(); }
  if (mqtt_vehicle_eta != "") { _mqttclient.subscribe(mqtt_vehicle_eta); yield(); }
  if (mqtt_vehicle_charge_limit != "") { _mqttclient.subscribe(mqtt_vehicle_charge_limit); yield(); }
  if (mqtt_home_battery_soc != "") { _mqttclient.subscribe(mqtt_home_battery_soc); yield(); }
  if (mqtt_home_battery_power != "") { _mqttclient.subscribe(mqtt_home_battery_power); yield(); }
  // Shelly LNM provides the voltage feed when enabled
  if (mqtt_vrms != "" && !shelly_lnm_enabled) { _mqttclient.subscribe(mqtt_vrms); yield(); }

  // Settable topics
  _mqttclient.subscribe(mqtt_topic + "/divertmode/set"); yield();
  _mqttclient.subscribe(mqtt_topic + "/shaper/set"); yield();
  _mqttclient.subscribe(mqtt_topic + "/override/set"); yield();
  _mqttclient.subscribe(mqtt_topic + "/claim/set"); yield();
  _mqttclient.subscribe(mqtt_topic + "/schedule/set"); yield();
  _mqttclient.subscribe(mqtt_topic + "/schedule/clear"); yield();
  _mqttclient.subscribe(mqtt_topic + "/limit/set"); yield();
  _mqttclient.subscribe(mqtt_topic + "/boost/set"); yield();
  _mqttclient.subscribe(mqtt_topic + "/config/set"); yield();
  _mqttclient.subscribe(mqtt_topic + "/restart"); yield();

  // Broker metadata — most brokers publish this as a retained message.
  //
  // Off for managed brokers (AWS IoT Core): they have no $SYS tree and answer a
  // subscribe to an unauthorised topic by closing the connection, not by failing
  // the SUBACK. So this cannot be "try it and tolerate the failure" — probing
  // kills the session and the client reconnects straight back into the same
  // probe. _brokerVersion stays "", which is exactly what it means: unknown.
  if (config_mqtt_sys_query()) {
    _mqttclient.subscribe("$SYS/broker/version"); yield();
  }

  DBUGLN("MQTT Subscriptions complete");
}

void Mqtt::publishInitialState() {
    DBUGLN("MQTT Publishing initial state");
    // Force publish everything on new connection
    _configVersion = INITIAL_CONFIG_VERSION -1;
    _claimsVersion = evse.getClaimsVersion() == 0 ? 1 : evse.getClaimsVersion() -1;
    _overrideVersion = manual.getVersion() == 0 ? 1 : manual.getVersion() -1;
    _scheduleVersion = scheduler.getVersion() == 0 ? 1 : scheduler.getVersion() -1;
    _limitVersion = limit.getVersion() == 0 ? 1 : limit.getVersion() -1;
    _boostVersion = boost.getVersion() == 0 ? 1 : boost.getVersion() - 1;

    checkAndPublishUpdates(); // This will now publish everything
}


void Mqtt::checkAndPublishUpdates() {
  if (!isConnected()) return;

  if (_claimsVersion != _evse->getClaimsVersion()) {
    publishClaim();
    DBUGLN("Claims has changed, publishing to MQTT");
    _claimsVersion = _evse->getClaimsVersion();
  }

  if (_overrideVersion != manual.getVersion()) {
    publishOverride();
    DBUGLN("Override has changed, publishing to MQTT");
    _overrideVersion = manual.getVersion();
  }

  if (_scheduleVersion != scheduler.getVersion()) {
    publishSchedule();
    DBUGLN("Schedule has changed, publishing to MQTT");
    _scheduleVersion = scheduler.getVersion();
  }
  if (_limitVersion != limit.getVersion()) {
    publishLimit();
    DBUGLN("Limit has changed, publishing to MQTT");
    _limitVersion = limit.getVersion();
  }

  if (_boostVersion != boost.getVersion()) {
    publishBoost();
    DBUGLN("Boost has changed, publishing to MQTT");
    _boostVersion = boost.getVersion();
  }

  if (_configVersion != config_version()) {
    publishConfig(); // publishConfig now returns void
    DBUGLN("Config has changed, publishing to MQTT");
    _configVersion = config_version();
  }
}

void Mqtt::handleMqttMessage(MongooseString topic, MongooseString payload) {
  String topic_string = topic.toString();
  String payload_str = payload.toString();

  DBUGLN("Mqtt received:");
  DBUGLN("Topic: " + topic_string);
  DBUGLN("Payload: " + payload_str);

  // Record last receive time silently. Do NOT event_send() here — event_send()
  // re-publishes to the broker, which on a busy broker (subscribed to 1 Hz topics
  // like emon/emonpi/power1) would create a publish storm. The GUI reads this via
  // its periodic GET /mqtt poll instead.
  _lastRxTime = time(NULL);

  // Broker version advertised by the broker itself
  if (topic_string == "$SYS/broker/version") {
    strncpy(_brokerVersion, payload_str.c_str(), sizeof(_brokerVersion) - 1);
    _brokerVersion[sizeof(_brokerVersion) - 1] = '\0';
    // WebSocket only — do not echo broker metadata back to the broker
    JsonDocument ver_event;
    ver_event["mqtt_broker_version"] = _brokerVersion;
    web_server_event(ver_event);
    return;
  }

  // Logic from old mqttmsg_callback
  // The same non-empty topic on both feeds hits this branch first. In grid
  // mode that message is the selected feed, so the grid branch has to see it.
  if (topic_string == mqtt_solar &&
      !(mqtt_solar.length() > 0 && mqtt_solar == mqtt_grid_ie &&
        divert_type == DIVERT_TYPE_GRID)) {
    int solar = payload_str.toInt();
    divert.setSolar(solar);
    DBUGF("solar:%dW", solar);
    // The other feed stays subscribed across a divert_type change. Its samples
    // must not clear a stale pause or refresh the failsafe clock.
    if (divert_type == DIVERT_TYPE_SOLAR) {
      divert.update_state();
    }
    if (shaper.getState()) {
      shaper.shapeCurrent();
    }
  }
  else if (topic_string == mqtt_grid_ie && !shelly_lnm_enabled) {
    int grid_ie = payload_str.toInt();
    divert.setGridIe(grid_ie);
    DBUGF("grid:%dW", grid_ie);
    if (divert_type == DIVERT_TYPE_GRID) {
      divert.update_state();
    }
    if (mqtt_live_pwr == mqtt_grid_ie) {
      shaper.setLivePwr(divert.getGridIe());
    }
  }
  else if (topic_string == mqtt_live_pwr) {
      shaper.setLivePwr(payload_str.toInt());
      DBUGF("shaper: Live Pwr:%dW", shaper.getLivePwr());
  }
  else if (topic_string == mqtt_vrms && !shelly_lnm_enabled) {
    double volts = payload_str.toFloat();
    DBUGF("voltage:%.1f", volts);
    _evse->setMqttVoltage(volts);
  }
  else if (topic_string == mqtt_vehicle_soc && vehicle_data_src == VEHICLE_DATA_SRC_MQTT) {
    int vehicle_soc = payload_str.toInt();
    _evse->setVehicleStateOfCharge(vehicle_soc);
    JsonDocument event; event["battery_level"] = vehicle_soc; event_send(event);
  }
  else if (topic_string == mqtt_vehicle_range && vehicle_data_src == VEHICLE_DATA_SRC_MQTT) {
    int vehicle_range = payload_str.toInt();
    _evse->setVehicleRange(vehicle_range);
    JsonDocument event; event["battery_range"] = vehicle_range; event_send(event);
  }
  else if (topic_string == mqtt_vehicle_eta && vehicle_data_src == VEHICLE_DATA_SRC_MQTT) {
    int vehicle_eta = payload_str.toInt();
    _evse->setVehicleEta(vehicle_eta);
    JsonDocument event; event["time_to_full_charge"] = vehicle_eta; event_send(event);
  }
  else if (topic_string == mqtt_vehicle_charge_limit && vehicle_data_src == VEHICLE_DATA_SRC_MQTT) {
    int vehicle_charge_limit = payload_str.toInt();
    _evse->setVehicleChargeLimit(vehicle_charge_limit);
    JsonDocument event; event["vehicle_charge_limit"] = vehicle_charge_limit; event_send(event);
  }
  // Home/powerwall battery is display-only with no source arbitration (mirrors its
  // POST /status path), so it is gated only on the topic being configured.
  else if (mqtt_home_battery_soc != "" && topic_string == mqtt_home_battery_soc) {
    int soc = payload_str.toInt();
    home_battery_set_soc(soc);
    JsonDocument event; event["home_battery_soc"] = soc; event_send(event);
  }
  else if (mqtt_home_battery_power != "" && topic_string == mqtt_home_battery_power) {
    int power = payload_str.toInt();
    home_battery_set_power(power);
    JsonDocument event; event["home_battery_power"] = power; event_send(event);
  }
  else if (topic_string == mqtt_topic + "/divertmode/set") {
    byte newdivert = payload_str.toInt();
    if ((newdivert==1) || (newdivert==2)) {
      divert.setMode((DivertMode)newdivert);
    }
  }
  else if (topic_string == mqtt_topic + "/shaper/set") {
    byte newshaper = payload_str.toInt();
    if (newshaper==0) shaper.setState(false); else if (newshaper==1) shaper.setState(true);
  }
  else if (topic_string == mqtt_topic + "/override/set") {
    if (payload_str.equals("clear")) {
      if (manual.release()) {
        _override_props.clear();
        publishOverride();
      }
    } else if (payload_str.equals("toggle")) {
      if (manual.toggle()) publishOverride();
    } else if (_override_props.deserialize(payload_str)) {
      setClaim(true, _override_props);
    }
  }
  else if (topic_string == mqtt_topic + "/claim/set") {
    if (payload_str.equals("release")) {
      if (_evse->release(EvseClient_OpenEVSE_MQTT)) {
        _claim_props.clear();
        publishClaim();
      }
    } else if (_claim_props.deserialize(payload_str)) {
      setClaim(false, _claim_props);
    }
  }
  else if (topic_string == mqtt_topic + "/schedule/set") {
    setSchedule(payload_str); // Calls scheduler.deserialize and publishSchedule
  }
  else if (topic_string == mqtt_topic + "/schedule/clear") {
    clearSchedule(payload_str.toInt()); // Calls scheduler.removeEvent and publishSchedule
  }
  else if (topic_string == mqtt_topic + "/limit/set") {
    if (payload_str.equals("clear")) {
      limit.clear();
      publishLimit(); // Need to ensure limit publishes its state.
    } else if (_limit_props.deserialize(payload_str)) {
      setLimit(_limit_props);
    }
  }
  else if (topic_string == mqtt_topic + "/boost/set") {
    if (payload_str.equals("off") || payload_str.equals("clear") || payload_str.length() == 0) {
      boost.cancel();  // version bump makes the poll republish
    } else if (Boost_Armed != boost.arm(payload_str.c_str())) {
      DBUGLN("MQTT boost/set rejected");
    }
  }
  else if (topic_string == mqtt_topic + "/config/set") {
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, payload_str);
    if(!error) {
      if(config_deserialize(doc)) {
        config_commit(false);
        DBUGLN("Config updated via MQTT");
        // publishConfig() will be called by checkAndPublishUpdates due to configVersion change
      }
    }
  }
  else if (topic_string == mqtt_topic + "/restart") {
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, payload_str);
    if(!error && doc["device"].is<const char*>()){
        if (strcmp(doc["device"], "gateway") == 0 ) restart_system();
        else if (strcmp(doc["device"], "evse") == 0) _evse->restartEvse();
    }
  }
  else { // RAPI commands
    int rapi_character_index = topic_string.indexOf('$');
    if (rapi_character_index > 1) {
      String cmd = topic_string.substring(rapi_character_index);
      if (payload.length() > 0) cmd += " " + payload_str;

      if(!_evse->isRapiCommandBlocked(cmd)) { // Use EvseManager instance
        rapiSender.sendCmd(cmd, [this](int ret) { // Capture 'this' only
          if (RAPI_RESPONSE_OK == ret || RAPI_RESPONSE_NK == ret) {
            String rapiString = rapiSender.getResponse();
            String mqtt_sub_topic = mqtt_topic + "/rapi/out";
            _mqttclient.publish(mqtt_sub_topic, rapiString);
          }
        });
      }
    }
  }
}

// --- Public Interface Methods ---
bool Mqtt::isConnected() {
  return _mqttclient.connected();
}

const char *Mqtt::getMqttStatus() {
  if (!config_mqtt_enabled()) return "disabled";
  if (_mqttclient.connected())  return "connected";
  if (_connecting)              return "connecting";
  return "disconnected";
}

void Mqtt::restartConnection() {
  DBUGLN("MQTT restart requested");

  // Tear down immediately rather than waiting for a scheduled restart
  if (_mqttclient.connected()) {
    _mqttclient.disconnect();
  }
  _connecting = false;
  _brokerIp[0] = '\0';
  _errorCategory[0] = '\0';   // clear stale failure reason on manual restart
  _errorDetail[0]   = '\0';
  _reconnectNow = true; // reconnect on the very next loop iteration

  // Push "connecting" status immediately so the UI reacts
  {
    JsonDocument doc;
    doc["mqtt_connected"]    = 0;
    doc["mqtt_status"]       = "connecting";
    doc["mqtt_error"]        = "";
    doc["mqtt_error_detail"] = "";
    web_server_event(doc);
  }

  MicroTask.wakeTask(this);
}

void Mqtt::publishData(JsonDocument &data) {
  if (!config_mqtt_enabled() || !_mqttclient.connected()) {
    return;
  }
  JsonObject root = data.as<JsonObject>();
  bool published = false;
  for (JsonPair kv : root) {
    String topic = mqtt_topic + "/" + kv.key().c_str();
    String val = kv.value().as<String>(); // Consider non-string values too if needed
    _mqttclient.publish(topic, val, config_mqtt_retained());
    published = true;
  }
  // "Last message" tracks any broker traffic — reset on send as well as receive
  if (published) {
    _lastRxTime = time(NULL);
  }
}

// Specific publish methods
void Mqtt::publishConfig() {
  if (!isConnected() || _evse->getEvseState() == OPENEVSE_STATE_STARTING) {
    return;
  }
  JsonDocument doc;
  config_serialize(doc, true, false, true);

  String fulltopic = mqtt_topic + "/config";
  String payload;
  serializeJson(doc, payload);
  _mqttclient.publish(fulltopic, payload, true); // Config usually retained

  if(config_version() == INITIAL_CONFIG_VERSION) {
      String versionTopic = mqtt_topic + "/config_version";
      String versionPayload = String(config_version());
      _mqttclient.publish(versionTopic, versionPayload, true);
  }
}

void Mqtt::setClaim(bool override, EvseProperties &props) {
  if (override) {
    if (manual.claim(props)) {
      publishOverride();
    }
  } else {
    if (_evse->claim(EvseClient_OpenEVSE_MQTT, EvseManager_Priority_MQTT, props)) {
      publishClaim();
    }
  }
}

void Mqtt::publishClaim() {
  if (!isConnected()) return;
  JsonDocument claimdata;
  if (_evse->clientHasClaim(EvseClient_OpenEVSE_MQTT)) {
    _evse->serializeClaim(claimdata, EvseClient_OpenEVSE_MQTT);
  } else {
    claimdata["state"] = "null";
  }
  String fulltopic = mqtt_topic + "/claim";
  String payload;
  serializeJson(claimdata, payload);
  _mqttclient.publish(fulltopic, payload, true); // Claims usually retained
}

void Mqtt::publishOverride() {
  if (!isConnected()) return;
  JsonDocument override_data;
  if (_evse->clientHasClaim(EvseClient_OpenEVSE_Manual) || manual.isActive()) {
    EvseProperties props = _evse->getClaimProperties(EvseClient_OpenEVSE_Manual);
    props.serialize(override_data);
  } else {
    override_data["state"] = "null";
  }
  String fulltopic = mqtt_topic + "/override";
  String payload;
  serializeJson(override_data, payload);
  _mqttclient.publish(fulltopic, payload, true); // Overrides usually retained
}

void Mqtt::setSchedule(String schedulePayload) {
  scheduler.deserialize(schedulePayload);
  publishSchedule();
}

void Mqtt::clearSchedule(uint32_t eventId) {
  scheduler.removeEvent(eventId);
  publishSchedule();
}

void Mqtt::publishSchedule() {
  if (!isConnected()) return;
  JsonDocument schedule_data;
  if (scheduler.serialize(schedule_data)) {
    String fulltopic = mqtt_topic + "/schedule";
    String payload;
    serializeJson(schedule_data, payload);
    _mqttclient.publish(fulltopic, payload, true); // Schedule usually retained
  }
}

void Mqtt::setLimit(LimitProperties &limitProps) {
  limit.set(limitProps);
  publishLimit(); // This will also update the version
}

void Mqtt::publishLimit() {
  if (!isConnected()) return;
  LimitProperties currentLimitProps = limit.get();
  JsonDocument limit_data;
  if (currentLimitProps.serialize(limit_data)) {
    String fulltopic = mqtt_topic + "/limit";
    String payload;
    serializeJson(limit_data, payload);
    _mqttclient.publish(fulltopic, payload, true); // Limits usually retained
  }
}

void Mqtt::publishBoost() {
  String payload;
  if (boost.isActive()) {
    JsonDocument boost_data;
    boost.serialize(boost_data);
    serializeJson(boost_data, payload);
  } else {
    payload = "{}";
  }
  String fulltopic = mqtt_topic + "/boost";
  _mqttclient.publish(fulltopic, payload, true);
}

// --- Notification methods ---
void Mqtt::notifyEvseClaimChanged() {
    if (_claimsVersion != _evse->getClaimsVersion()) {
        _claimsVersion = _evse->getClaimsVersion(); // Update internal version
        if (isConnected()) publishClaim();
    }
}

void Mqtt::notifyManualOverrideChanged() {
     if (_overrideVersion != manual.getVersion()) {
        _overrideVersion = manual.getVersion();
        if (isConnected()) publishOverride();
    }
}

void Mqtt::notifyScheduleChanged() {
    if (_scheduleVersion != scheduler.getVersion()) {
        _scheduleVersion = scheduler.getVersion();
        if (isConnected()) publishSchedule();
    }
}

void Mqtt::notifyLimitChanged() {
    if (_limitVersion != limit.getVersion()) {
        _limitVersion = limit.getVersion();
        if (isConnected()) publishLimit();
    }
}

void Mqtt::notifyConfigChanged() {
    if (_configVersion != config_version()) {
        _configVersion = config_version();
        if (isConnected()) publishConfig();
    }
}
