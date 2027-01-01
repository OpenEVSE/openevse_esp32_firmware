#include "emonesp.h"
#include "espal.h"

#include <Arduino.h>
#include <EEPROM.h>             // Save config settings
#include <ConfigJson.h>
#include "config_backup.h"
#include <LittleFS.h>
#include "fs_usage.h"

#include "app_config.h"
#ifdef ENABLE_SD_CARD
#include "sd_card.h"
#include "sdlog_store.h"
#endif
#if defined(ESP32) && !defined(EPOXY_DUINO)
#include <esp_idf_version.h>
#endif
#include "app_config_mqtt.h"
#include "app_config_mode.h"
#include "temp_throttle.h"
#include "flash_migrate.h"

#include "web_auth_secret.h"
#include "rfid_hw.h"
#if defined(RFID_MULTI_READER)
#include "rfid_select.h"
#endif

// Needed unconditionally: ConfigOptLoadSharingRole (below) uses
// loadSharingRoleFromJson() to register the loadsharing_role opt, and that
// registration isn't gated by ENABLE_CONFIG_CHANGE_NOTIFICATION -- unlike
// this file's other loadsharing-adjacent includes, which are only for
// config_changed()'s notification body.
#include "loadsharing_types.h"

#if ENABLE_CONFIG_CHANGE_NOTIFICATION
#include <esp_ota_ops.h>
#include "divert.h"
#include "net_manager.h"
#include "mqtt.h"
#include "ocpp.h"
#include "tesla_client.h"
#include "emoncms.h"
#include "input.h"
#include "LedManagerTask.h"
#include "lcd.h"
#include "current_shaper.h"

#include "limit.h"
#include "shelly_lnm.h"
#endif

#ifndef HTTP_SERVER_PORT
#define HTTP_SERVER_PORT 80
#endif

#ifndef HTTPS_SERVER_PORT
#define HTTPS_SERVER_PORT 443
#endif

#define EEPROM_SIZE       4096

#define CONFIG_OFFSET     0
#define CONFIG_SIZE       3072

#define FACTORY_OFFSET    CONFIG_SIZE
#define FACTORY_SIZE      1024

uint32_t config_ver = INITIAL_CONFIG_VERSION;

// Wifi Network Strings
String esid;
String epass;
String ap_ssid;
String ap_pass;

// Language
String lang;

// Web server authentication (leave blank for none)
String www_username;
String www_password;
String www_certificate_id;
bool www_https_enabled;

// Session HMAC key — generated on first load, rotated on credential change.
String server_secret;

// Installer-tools password (gates the GUI's Installer Tools page and the
// one-time hardware-current write). Not a public setting: see
// config_strip_internal().
String installer_password;

// Web server ports
uint32_t www_http_port;
uint32_t www_https_port;

// Advanced settings
String esp_hostname;
String sntp_hostname;

// Device-wide temperature display unit ("c" | "f").
String temp_unit;

// On-device LVGL TFT display theme ("dark" | "light").
String tft_theme;
uint32_t tft_brightness;
uint32_t tft_standby_brightness;
bool tft_standby_leds_off;
bool wifi_setup_prompt = true;  // non-TFT builds have no option; keep the hotspot blink

// LCD backlight timeout (in seconds, 0 = never timeout). Shared key with the
// char-LCD / TFT_eSPI energy-saving timeout (upstream PR #1039).
uint32_t lcd_backlight_timeout;

// LIMIT Settings
String limit_default_type;
uint32_t limit_default_value;

// EMONCMS SERVER strings
String emoncms_server;
String emoncms_node;
String emoncms_apikey;
String emoncms_fingerprint;

// MQTT Settings
String mqtt_server;
uint32_t mqtt_port;
String mqtt_topic;
String mqtt_user;
String mqtt_pass;
String mqtt_certificate_id;
String mqtt_solar;
String mqtt_grid_ie;
String mqtt_vrms;
String mqtt_live_pwr;
String mqtt_vehicle_soc;
String mqtt_vehicle_range;
String mqtt_vehicle_eta;
String mqtt_vehicle_charge_limit;
String mqtt_home_battery_soc;
String mqtt_home_battery_power;
String mqtt_announce_topic;

// OCPP 1.6 Settings
String ocpp_server;
String ocpp_chargeBoxId;
String ocpp_authkey;
String ocpp_idtag;

// Time
String time_zone;

// 24-bits of Flags
uint32_t flags;
uint32_t flags_changed;

// Second flags word (flags above is full)
uint32_t flags2;
uint32_t flags2_changed;


// Divert settings
int8_t divert_type;
double divert_PV_ratio;
uint32_t divert_attack_smoothing_time;
uint32_t divert_decay_smoothing_time;
uint32_t divert_min_charge_time;
uint32_t divert_data_maxinterval; // seconds; 0 disables the stale-feed failsafe

// Shelly LNM settings
bool shelly_lnm_enabled;
String shelly_lnm_addr;
uint16_t shelly_lnm_port;
String shelly_lnm_power_field;
String shelly_lnm_voltage_field;
String shelly_lnm_device;

// Current Shaper settings
uint32_t current_shaper_max_pwr;
uint32_t current_shaper_smoothing_time;
uint32_t current_shaper_min_pause_time;   // in seconds
uint32_t current_shaper_data_maxinterval; // in seconds

// Temperature Throttle settings
uint32_t temp_throttle_setpoint;

// Over-temperature shutdown threshold (degrees C)
uint32_t over_temp_shutdown;

// Voltage for power calculations (centivolt, 0 = use EVSE default)
uint32_t voltage_cfg;

// Heartbeat Supervision settings
uint32_t heartbeat_interval_cfg;
uint32_t heartbeat_current_cfg;

// Tesla Client settings
String tesla_access_token;
String tesla_refresh_token;
uint64_t tesla_created_at;
uint64_t tesla_expires_in;

String tesla_vehicle_id;

// Vehicle
uint8_t vehicle_data_src;

#if RGB_LED
uint8_t led_brightness;
#endif

// RFID storage
String rfid_storage;
#if defined(RFID_MULTI_READER)
String rfid_type;
#endif

// Scheduler settings
uint32_t scheduler_start_window;

// Load Sharing settings
bool loadsharing_enabled;
String loadsharing_group_id;
String loadsharing_group_key;
double loadsharing_group_max_current;
double loadsharing_safety_factor;
uint32_t loadsharing_heartbeat_timeout;
String loadsharing_failsafe_mode;
double loadsharing_failsafe_safe_current;
double loadsharing_failsafe_peer_assumed_current;
uint32_t loadsharing_config_version;
uint32_t loadsharing_config_updated_at;
uint32_t loadsharing_peers_version;
uint32_t loadsharing_status_version;
bool loadsharing_role;
String loadsharing_controller_host;
uint32_t loadsharing_rotation_interval;

// Advisory acknowledgements: "key:hextoken;" repeated, plus the firmware
// version that wrote them. A version change drops the lot - a firmware
// update is a service event, where a power cut is not.
String notification_acks;
String notification_acks_fw;

String esp_hostname_default = "openevse-"+ESPAL.getShortId();

void config_changed(String name);

#ifndef CONFIG_DEFAULT_STATE_DEFAULT
#define CONFIG_DEFAULT_STATE_DEFAULT CONFIG_DEFAULT_STATE
#endif

#ifndef CONFIG_TEMP_THROTTLE_DEFAULT
#define CONFIG_TEMP_THROTTLE_DEFAULT CONFIG_TEMP_THROTTLE
#endif

#define CONFIG_DEFAULT_FLAGS (CONFIG_SERVICE_SNTP | \
                              CONFIG_OCPP_AUTO_AUTH | \
                              CONFIG_OCPP_OFFLINE_AUTH | \
                              CONFIG_HTTP_ENABLED | \
                              CONFIG_TEMP_THROTTLE_DEFAULT | \
                              CONFIG_DEFAULT_STATE_DEFAULT | \
                              CONFIG_LCD_NETWORK_INFO)

ConfigOptDefinition<uint32_t> flagsOpt = ConfigOptDefinition<uint32_t>(flags, CONFIG_DEFAULT_FLAGS, "flags", "f");
ConfigOptDefinition<uint32_t> flagsChanged = ConfigOptDefinition<uint32_t>(flags_changed, 0, "flags_changed", "c");

// No CONFIG2_* default is on yet, so flags2 needs none of flags' upgrade
// migration dance (see config_load_settings()) - it starts out all zero.
#define CONFIG_DEFAULT_FLAGS2 0
ConfigOptDefinition<uint32_t> flags2Opt = ConfigOptDefinition<uint32_t>(flags2, CONFIG_DEFAULT_FLAGS2, "flags2", "f2");
ConfigOptDefinition<uint32_t> flags2Changed = ConfigOptDefinition<uint32_t>(flags2_changed, 0, "flags2_changed", "c2");

// Defined here rather than in loadsharing_types.cpp (its natural home)
// because that file isn't compiled into the native_simulator build (see its
// build_src_filter in platformio.ini) -- load sharing was deliberately kept
// out of the simulator -- but this opt needs the helper in every build.
bool loadSharingRoleFromJson(JsonVariant v) {
  if (v.is<const char*>()) {
    // Only the literal "member" was ever a member; "controller" and "" (the
    // unset default) were both controller.
    return String(v.as<const char*>()) == "member";
  }
  return v.as<bool>();
}

// loadsharing_role was a String ("", "controller", "member") before it became
// a bool. ArduinoJson's asBoolean() returns true for any string value,
// including "" and "controller" (VariantImpl.hpp's default case), so a plain
// ConfigOptDefinition<bool> deserializing an already-persisted legacy string
// -- on the very next boot load, via ConfigJson::load() -> deserialize() --
// would read every existing controller as a member. This subclass routes
// through loadSharingRoleFromJson() so a legacy value maps to the exact same
// role it always meant, on both the boot-time load
// and POST /config paths (they share this one deserialize()).
class ConfigOptLoadSharingRole : public ConfigOpt
{
protected:
  bool &_val;
  bool _default;

public:
  ConfigOptLoadSharingRole(bool &v, bool d, const char *l, const char *s) :
    ConfigOpt(l, s), _val(v), _default(d)
  {
  }

  bool get() { return _val; }

  bool set(bool value) {
    if(_val != value) {
      _val = value;
      return true;
    }
    return false;
  }

  virtual bool serialize(CONFIG_JSON_DOC &doc, bool longNames, bool compactOutput, bool hideSecrets) {
    if(!compactOutput || _val != _default) {
      doc[name(longNames)] = _val;
      return true;
    }
    return false;
  }

  virtual bool deserialize(CONFIG_JSON_DOC &doc) {
    JsonVariant v;
#if ARDUINOJSON_VERSION_MAJOR >= 7
    if(!doc[_long].isNull()) {
      v = doc[_long];
    } else if(!doc[_short].isNull()) {
      v = doc[_short];
    } else {
      return false;
    }
#else
    if(doc.containsKey(_long)) {
      v = doc[_long];
    } else if(doc.containsKey(_short)) {
      v = doc[_short];
    } else {
      return false;
    }
#endif
    return set(loadSharingRoleFromJson(v));
  }

  virtual void setDefault() { _val = _default; }
};
ConfigOptLoadSharingRole loadsharingRoleOpt = ConfigOptLoadSharingRole(loadsharing_role, false, "loadsharing_role", "lsr");

ConfigOpt *opts[] =
{
// Wifi Network Strings
  new ConfigOptDefinition<String>(esid, "", "ssid", "ws"),
  new ConfigOptSecret(epass, "", "pass", "wp"),
  new ConfigOptDefinition<String>(ap_ssid, "", "ap_ssid", "ss"),
  new ConfigOptSecret(ap_pass, "", "ap_pass", "sp"),

// Language String
  new ConfigOptDefinition<String>(lang, "", "lang", "lan"),

// Web server authentication (leave blank for none)
  new ConfigOptDefinition<String>(www_username, "", "www_username", "au"),
  new ConfigOptSecret(www_password, "", "www_password", "ap"),
  new ConfigOptDefinition<String>(www_certificate_id, "", "www_certificate_id", "wc"),
  new ConfigOptDefinition<bool>(www_https_enabled, false, "www_https_enabled", "wse"),
  new ConfigOptSecret(server_secret, "", "server_secret", "wsk"),

// Installer password; the default is what a fresh or factory-reset unit uses.
  new ConfigOptSecret(installer_password, INSTALLER_PASSWORD_DEFAULT, "installer_password", "ipw"),

// Web server ports
  new ConfigOptDefinition<uint32_t>(www_http_port, HTTP_SERVER_PORT, "www_http_port", "whp"),
  new ConfigOptDefinition<uint32_t>(www_https_port, HTTPS_SERVER_PORT, "www_https_port", "wsp"),

// Advanced settings
  new ConfigOptDefinition<String>(esp_hostname, esp_hostname_default, "hostname", "hn"),
  new ConfigOptDefinition<String>(sntp_hostname, SNTP_DEFAULT_HOST, "sntp_hostname", "sh"),

// Temperature display unit ("c" | "f") — device-wide, read by the display and
// the web UI so both agree. Default Celsius (the device always reports °C).
  new ConfigOptDefinition<String>(temp_unit, "c", "temp_unit", "tu"),

#ifdef ENABLE_SCREEN_LVGL_TFT
// On-device display theme (only present on LVGL-TFT builds; its presence in
// /config is the GUI's capability signal that this device has the panel).
  new ConfigOptDefinition<String>(tft_theme, "dark", "tft_theme", "tt"),
  new ConfigOptDefinition<uint32_t>(tft_brightness, 100, "tft_brightness", "tb"),
  new ConfigOptDefinition<uint32_t>(tft_standby_brightness, 15, "tft_standby_brightness", "tsb"),
  new ConfigOptDefinition<bool>(tft_standby_leds_off, false, "tft_standby_leds_off", "tslo"),
  new ConfigOptDefinition<bool>(wifi_setup_prompt, true, "wifi_setup_prompt", "wspr"),
#endif

// LCD backlight timeout
  new ConfigOptDefinition<uint32_t>(lcd_backlight_timeout, LCD_BACKLIGHT_TIMEOUT_DEFAULT, "lcd_backlight_timeout", "lbt"),

// Time
  new ConfigOptDefinition<String>(time_zone, DEFAULT_TIME_ZONE, "time_zone", "tz"),

// Limit
  new ConfigOptDefinition<String>(limit_default_type, LIMIT_DEFAULT_TYPE_DEFAULT, "limit_default_type", "ldt"),
  new ConfigOptDefinition<uint32_t>(limit_default_value, LIMIT_DEFAULT_VALUE_DEFAULT, "limit_default_value", "ldv"),

// EMONCMS SERVER strings
  new ConfigOptDefinition<String>(emoncms_server, "https://emoncms.org", "emoncms_server", "es"),
  new ConfigOptDefinition<String>(emoncms_node, esp_hostname, "emoncms_node", "en"),
  new ConfigOptSecret(emoncms_apikey, "", "emoncms_apikey", "ea"),
  new ConfigOptDefinition<String>(emoncms_fingerprint, "", "emoncms_fingerprint", "ef"),

// MQTT Settings
  new ConfigOptDefinition<String>(mqtt_server, "", "mqtt_server", "ms"),
  new ConfigOptDefinition<uint32_t>(mqtt_port, 1883, "mqtt_port", "mpt"),
  new ConfigOptDefinition<String>(mqtt_topic, esp_hostname, "mqtt_topic", "mt"),
  new ConfigOptDefinition<String>(mqtt_user, "", "mqtt_user", "mu"),
  new ConfigOptSecret(mqtt_pass, "", "mqtt_pass", "mp"),
  new ConfigOptDefinition<String>(mqtt_certificate_id, "", "mqtt_certificate_id", "mct"),
  new ConfigOptDefinition<String>(mqtt_solar, "", "mqtt_solar", "mo"),
  new ConfigOptDefinition<String>(mqtt_grid_ie, "", "mqtt_grid_ie", "mg"),
  new ConfigOptDefinition<String>(mqtt_vrms, "", "mqtt_vrms", "mv"),
  new ConfigOptDefinition<String>(mqtt_live_pwr, "", "mqtt_live_pwr", "map"),
  new ConfigOptDefinition<String>(mqtt_vehicle_soc, "", "mqtt_vehicle_soc", "mc"),
  new ConfigOptDefinition<String>(mqtt_vehicle_range, "", "mqtt_vehicle_range", "mr"),
  new ConfigOptDefinition<String>(mqtt_vehicle_eta, "", "mqtt_vehicle_eta", "met"),
  new ConfigOptDefinition<String>(mqtt_vehicle_charge_limit, "", "mqtt_vehicle_charge_limit", "mcl"),
  new ConfigOptDefinition<String>(mqtt_home_battery_soc, "", "mqtt_home_battery_soc", "mhs"),
  new ConfigOptDefinition<String>(mqtt_home_battery_power, "", "mqtt_home_battery_power", "mhp"),
  new ConfigOptDefinition<String>(mqtt_announce_topic, "openevse/announce/" + ESPAL.getShortId(), "mqtt_announce_topic", "ma"),

// OCPP 1.6 Settings
  new ConfigOptDefinition<String>(ocpp_server, "", "ocpp_server", "ows"),
  new ConfigOptDefinition<String>(ocpp_chargeBoxId, "", "ocpp_chargeBoxId", "cid"),
  new ConfigOptDefinition<String>(ocpp_authkey, "", "ocpp_authkey", "oky"),
  new ConfigOptDefinition<String>(ocpp_idtag, "DefaultIdTag", "ocpp_idtag", "idt"),


// Divert settings
  new ConfigOptDefinition<int8_t>(divert_type, -1, "divert_type", "dm"),
  new ConfigOptDefinition<double>(divert_PV_ratio, 1.1, "divert_PV_ratio", "dpr"),
  new ConfigOptDefinition<uint32_t>(divert_attack_smoothing_time, 20, "divert_attack_smoothing_time", "das"),
  new ConfigOptDefinition<uint32_t>(divert_decay_smoothing_time, 600, "divert_decay_smoothing_time", "dds"),
  new ConfigOptDefinition<uint32_t>(divert_min_charge_time, 600, "divert_min_charge_time", "dt"),
  new ConfigOptDefinition<uint32_t>(divert_data_maxinterval, 3600, "divert_data_maxinterval", "ddm"),

// Shelly LNM settings
  new ConfigOptDefinition<bool>(shelly_lnm_enabled, false, "shelly_lnm_enabled", "sle"),
  new ConfigOptDefinition<String>(shelly_lnm_addr, "239.255.55.55", "shelly_lnm_addr", "sla"),
  new ConfigOptDefinition<uint16_t>(shelly_lnm_port, 5555, "shelly_lnm_port", "slpt"),
  new ConfigOptDefinition<String>(shelly_lnm_power_field, "act_power", "shelly_lnm_power_field", "slpf"),
  new ConfigOptDefinition<String>(shelly_lnm_voltage_field, "voltage", "shelly_lnm_voltage_field", "slvf"),
  new ConfigOptDefinition<String>(shelly_lnm_device, "", "shelly_lnm_device", "sld"),

// Current Shaper settings
  new ConfigOptDefinition<uint32_t>(current_shaper_max_pwr, 0, "current_shaper_max_pwr", "smp"),
  new ConfigOptDefinition<uint32_t>(current_shaper_smoothing_time, 60, "current_shaper_smoothing_time", "sst"),
  new ConfigOptDefinition<uint32_t>(current_shaper_min_pause_time, 300, "current_shaper_min_pause_time", "spt"),
  new ConfigOptDefinition<uint32_t>(current_shaper_data_maxinterval, 120, "current_shaper_data_maxinterval", "sdm"),

// Temperature Throttle settings
  new ConfigOptDefinition<uint32_t>(temp_throttle_setpoint, TEMP_THROTTLE_SETPOINT_DEFAULT, "temp_throttle_setpoint", "tts"),
  new ConfigOptDefinition<uint32_t>(over_temp_shutdown, 72, "over_temp_shutdown", "ots"),
  new ConfigOptDefinition<uint32_t>(voltage_cfg, 0, "voltage", "sv"),
  new ConfigOptDefinition<uint32_t>(heartbeat_interval_cfg, 5, "heartbeat_interval", "hbi"),
  new ConfigOptDefinition<uint32_t>(heartbeat_current_cfg, 6, "heartbeat_current", "hbc"),

// Vehicle settings
  new ConfigOptDefinition<uint8_t>(vehicle_data_src, 0, "vehicle_data_src", "vds"),

// Tesla client settings
  new ConfigOptSecret(tesla_access_token, "", "tesla_access_token", "tat"),
  new ConfigOptSecret(tesla_refresh_token, "", "tesla_refresh_token", "trt"),
  new ConfigOptDefinition<uint64_t>(tesla_created_at, -1, "tesla_created_at", "tc"),
  new ConfigOptDefinition<uint64_t>(tesla_expires_in, -1, "tesla_expires_in", "tx"),
  new ConfigOptDefinition<String>(tesla_vehicle_id, "", "tesla_vehicle_id", "ti"),

// RFID storage
  new ConfigOptDefinition<String>(rfid_storage, "", "rfid_storage", "rs"),
#if defined(RFID_MULTI_READER)
  new ConfigOptDefinition<String>(rfid_type, "auto", "rfid_type", "rft"),
#endif

#if RGB_LED
// LED brightness
  new ConfigOptDefinition<uint8_t>(led_brightness, LED_DEFAULT_BRIGHTNESS, "led_brightness", "lb"),
#endif

// Load Sharing settings
  new ConfigOptDefinition<bool>(loadsharing_enabled, false, "loadsharing_enabled", "lse"),
  new ConfigOptDefinition<String>(loadsharing_group_id, "", "loadsharing_group_id", "lsgi"),
  new ConfigOptSecret(loadsharing_group_key, "", "loadsharing_group_key", "lsgk"),
  new ConfigOptDefinition<double>(loadsharing_group_max_current, 0.0, "loadsharing_group_max_current", "lsgmc"),
  new ConfigOptDefinition<double>(loadsharing_safety_factor, 1.0, "loadsharing_safety_factor", "lssf"),
  new ConfigOptDefinition<uint32_t>(loadsharing_heartbeat_timeout, 30, "loadsharing_heartbeat_timeout", "lsht"),
  new ConfigOptDefinition<String>(loadsharing_failsafe_mode, "safe_current", "loadsharing_failsafe_mode", "lsfm"),
  new ConfigOptDefinition<double>(loadsharing_failsafe_safe_current, 6.0, "loadsharing_failsafe_safe_current", "lsfsc"),
  new ConfigOptDefinition<double>(loadsharing_failsafe_peer_assumed_current, 6.0, "loadsharing_failsafe_peer_assumed_current", "lsfpac"),
  new ConfigOptDefinition<uint32_t>(loadsharing_config_version, 0, "loadsharing_config_version", "lscv"),
  new ConfigOptDefinition<uint32_t>(loadsharing_config_updated_at, 0, "loadsharing_config_updated_at", "lscua"),
  &loadsharingRoleOpt,
  new ConfigOptDefinition<String>(loadsharing_controller_host, "", "loadsharing_controller_host", "lsch"),
  // Rotation interval in seconds (0 disables). Effective max ~49 days on 32-bit millis; larger values wrap.
  new ConfigOptDefinition<uint32_t>(loadsharing_rotation_interval, 1800, "loadsharing_rotation_interval", "lsri"),

// Advisory acknowledgements: "key:hextoken;" repeated, plus the firmware
// version that wrote them. A version change drops the lot - a firmware
// update is a service event, where a power cut is not.
  new ConfigOptDefinition<String>(notification_acks, "", "notification_acks", "nak"),
  new ConfigOptDefinition<String>(notification_acks_fw, "", "notification_acks_fw", "nkv"),

// Scheduler options
  new ConfigOptDefinition<uint32_t>(scheduler_start_window, SCHEDULER_DEFAULT_START_WINDOW, "scheduler_start_window", "ssw"),

// Flags
  &flagsOpt,
  &flagsChanged,
  &flags2Opt,
  &flags2Changed,

// Virtual Options
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_SERVICE_EMONCMS, CONFIG_SERVICE_EMONCMS, "emoncms_enabled", "ee"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_SERVICE_MQTT, CONFIG_SERVICE_MQTT, "mqtt_enabled", "me"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_MQTT_ALLOW_ANY_CERT, 0, "mqtt_reject_unauthorized", "mru"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_MQTT_RETAINED, CONFIG_MQTT_RETAINED, "mqtt_retained", "mrt"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_MQTT_NO_SYS_QUERY, 0, "mqtt_sys_query", "msq"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_SERVICE_SNTP, CONFIG_SERVICE_SNTP, "sntp_enabled", "se"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_SNTP_NO_DHCP, 0, "sntp_dhcp", "sd"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_SERVICE_TESLA, CONFIG_SERVICE_TESLA, "tesla_enabled", "te"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_SERVICE_DIVERT, CONFIG_SERVICE_DIVERT, "divert_enabled", "de"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_SERVICE_CUR_SHAPER, CONFIG_SERVICE_CUR_SHAPER, "current_shaper_enabled", "cse"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_PAUSE_USES_DISABLED, CONFIG_PAUSE_USES_DISABLED, "pause_uses_disabled", "pd"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_VEHICLE_RANGE_MILES, CONFIG_VEHICLE_RANGE_MILES, "mqtt_vehicle_range_miles", "mvru"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_SERVICE_OCPP, CONFIG_SERVICE_OCPP, "ocpp_enabled", "ope"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_OCPP_AUTO_AUTH, CONFIG_OCPP_AUTO_AUTH, "ocpp_auth_auto", "oaa"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_OCPP_OFFLINE_AUTH, CONFIG_OCPP_OFFLINE_AUTH, "ocpp_auth_offline", "ooa"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_OCPP_ACCESS_SUSPEND, CONFIG_OCPP_ACCESS_SUSPEND, "ocpp_suspend_evse", "ops"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_OCPP_ACCESS_ENERGIZE, CONFIG_OCPP_ACCESS_ENERGIZE, "ocpp_energize_plug", "opn"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_RFID, CONFIG_RFID, "rfid_enabled", "rf"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_FACTORY_WRITE_LOCK, CONFIG_FACTORY_WRITE_LOCK, "factory_write_lock", "fwl"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_THREEPHASE, CONFIG_THREEPHASE, "is_threephase", "itp"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_WIZARD, CONFIG_WIZARD, "wizard_passed", "wzp"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_DEFAULT_STATE, CONFIG_DEFAULT_STATE, "default_state", "dfs"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_TEMP_THROTTLE, CONFIG_TEMP_THROTTLE, "temp_throttle_enabled", "tte"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_LCD_NETWORK_INFO, CONFIG_LCD_NETWORK_INFO, "lcd_network_info", "lni"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_TFT_12H_CLOCK, CONFIG_TFT_12H_CLOCK, "tft_12h_clock", "t12"),
  new ConfigOptVirtualMaskedBool(flagsOpt, flagsChanged, CONFIG_HTTP_ENABLED, CONFIG_HTTP_ENABLED, "www_http_enabled", "whe"),
  new ConfigOptVirtualMqttProtocol(flagsOpt, flagsChanged, "mqtt_protocol", "mprt"),
  new ConfigOptVirtualChargeMode(flagsOpt, flagsChanged, "charge_mode", "chmd"),

// flags2 virtual options
  new ConfigOptVirtualMaskedBool(flags2Opt, flags2Changed, CONFIG2_LABS_ENABLED, CONFIG2_LABS_ENABLED, "labs_enabled", "labs"),
  // expected 0: the bit is clear on every existing install, and that is 12-hour.
  new ConfigOptVirtualMaskedBool(flags2Opt, flags2Changed, CONFIG2_LCD_24H_CLOCK, 0, "lcd_12h_clock", "l12"),
  new ConfigOptVirtualMaskedBool(flags2Opt, flags2Changed, CONFIG2_REPLUG_OVERRIDE, CONFIG2_REPLUG_OVERRIDE, "replug_override", "rpo")
};

ConfigJson user_config(opts, sizeof(opts) / sizeof(opts[0]), EEPROM_SIZE, CONFIG_OFFSET, CONFIG_SIZE);
ConfigJson factory_config(opts, sizeof(opts) / sizeof(opts[0]), EEPROM_SIZE, FACTORY_OFFSET);

// Set at boot when a stored user config exists but can't be read. Defaults are in
// RAM by then, and saving them would turn what may be a passing fault into
// permanent loss, so only a successful save of a change someone asked for may
// replace that record, and that save is what clears this.
// The factory record is checked separately at load and isn't covered.
static bool config_storage_held = false;

// Set when a save failed, so RAM holds settings the record doesn't. A retry of the
// same request changes nothing in RAM and would otherwise never reach storage.
static bool config_user_unsaved = false;
static bool config_factory_unsaved = false;

// Saves go through ConfigJson::commit(), which refuses a record that didn't render
// in full or doesn't fit its region, and leaves the stored record alone then.
static bool config_store_user(bool requested = false)
{
  if(config_storage_held && !requested) {
    DBUGLN("Config not saved: stored config is unreadable");
    return false;
  }

  config_user_unsaved = !user_config.commit();
  if(!config_user_unsaved) {
    config_storage_held = false;
  }
  return !config_user_unsaved;
}

static bool config_store_factory()
{
  config_factory_unsaved = !factory_config.commit();
  return !config_factory_unsaved;
}

bool config_has_unsaved_changes(bool factory)
{
  return factory ? config_factory_unsaved : config_user_unsaved;
}

// Whether user_config.load() found a stored config at boot (false = running on
// defaults). Read by boot to decide whether a card mirror should be restored.
static bool config_loaded = false;

// -------------------------------------------------------------------
// config version handling
// -------------------------------------------------------------------
uint32_t
config_version() {
  return config_ver;
}

void
increment_config() {
  config_ver++;
  DBUGVAR(config_ver);

  #if ENABLE_CONFIG_CHANGE_NOTIFICATION
  JsonDocument event;
  event["config_version"] = config_ver;
  event_send(event);
  #endif
}

// -------------------------------------------------------------------
// Reset EEPROM, wipes all settings
// -------------------------------------------------------------------
void
ResetEEPROM() {
  EEPROM.begin(EEPROM_SIZE);

  //DEBUG.println("Erasing EEPROM");
  for (int i = CONFIG_OFFSET; i < (CONFIG_OFFSET + CONFIG_SIZE); ++i) {
    EEPROM.write(i, 0xff);
    //DEBUG.print("#");
  }
  EEPROM.end();
}

// -------------------------------------------------------------------
// Load saved settings from EEPROM
// -------------------------------------------------------------------
void
config_load_settings()
{
  user_config.onChanged(config_changed);

  config_user_unsaved = false;
  config_factory_unsaved = false;
  config_storage_held = user_config.storedUnreadable();
  if(config_storage_held) {
    DBUGLN("Stored config is unreadable, keeping it and running on defaults");
  }

  factory_config.load(false);
  config_loaded = user_config.load(true);
  if(!config_loaded)
  {
#if ENABLE_CONFIG_V1_IMPORT
    DBUGF("No JSON config found, trying v1 settings");
    config_load_v1_settings();
#else
    DBUGF("No JSON config found, using defaults");
#endif
  }

  // Handle setting the newly added flag changed bits
  if(0 == flags_changed)
  {
    // Assume all flags that do not match the default value have changed
    uint32_t new_changed = (flags ^ CONFIG_DEFAULT_FLAGS);

#if CONFIG_DEFAULT_STATE_DEFAULT != 0
    // Handle the default charge state differently as that was set as a default to 0 previously, but is now 1
    // We will assume that if set to 1 it was intentional, but if 0 we will assume it was the just the default
    // and not an intentinal change
    new_changed &= ~CONFIG_DEFAULT_STATE;
    if(flags != CONFIG_DEFAULT_FLAGS &&
       CONFIG_DEFAULT_STATE == (flags & CONFIG_DEFAULT_STATE))
    {
      new_changed |= CONFIG_DEFAULT_STATE;
    }
#endif

#if CONFIG_TEMP_THROTTLE_DEFAULT != 0
    // Temperature throttle default flipped from 0 to 1: a current 0 is treated
    // as the old default (not an intentional change) so it becomes enabled on
    // upgrade; a current 1 is kept as an intentional setting.
    new_changed &= ~CONFIG_TEMP_THROTTLE;
    if(flags != CONFIG_DEFAULT_FLAGS &&
       CONFIG_TEMP_THROTTLE == (flags & CONFIG_TEMP_THROTTLE))
    {
      new_changed |= CONFIG_TEMP_THROTTLE;
    }
#endif

    // Save any changes
    // Through user_config so ConfigJson marks the record modified; setting the
    // option directly leaves commit() with nothing to write.
    if(user_config.set("flags_changed", new_changed)) {
      if(config_store_user()) {
        config_backup_to_card();
      }
    }
  }

  // now lets apply any default flags that have not explicitly been set by the user
  flags |= CONFIG_DEFAULT_FLAGS & ~flags_changed;

  // Generate server_secret on first boot (empty after load means the key was
  // never stored). web_auth_ensure_secret() persists via config_user_commit().
  web_auth_ensure_secret();
}

void config_changed(String name)
{
  DBUGF("%s changed", name.c_str());

  // Security: invalidate all sessions whenever credentials change.
  // This must run regardless of ENABLE_CONFIG_CHANGE_NOTIFICATION.
  if(name == "www_password" || name == "www_username") {
    web_auth_rotate_secret();
  }

#if ENABLE_CONFIG_CHANGE_NOTIFICATION
  if(name == "time_zone") {
    timeManager.setTimeZone(time_zone);
  } else if(name == "flags") {
    if(!divert.isTimerDivertActive()) {
      divert.setMode((config_divert_enabled() && 1 == config_charge_mode()) ? DivertMode::Eco : DivertMode::Normal);
    }
    if(mqtt.isConnected() != config_mqtt_enabled()) {
      mqtt.restartConnection();
    }
    if(emoncms_connected != config_emoncms_enabled()) {
      emoncms_updated = true;
    }
    timeManager.setSntpEnabled(config_sntp_enabled());
    timeManager.setDhcpEnabled(config_sntp_dhcp());
    OcppTask::notifyConfigChanged();
    evse.setSleepForDisable(!config_pause_uses_disabled());
#if defined(RFID_MULTI_READER)
  } else if(name == "rfid_type") {
    rfidSelect.notifyConfigChanged();
#endif
  } else if(name.startsWith("mqtt_")) {
    mqtt.restartConnection();
  } else if(name.startsWith("shelly_lnm_")) {
    shelly_lnm.notifyConfigChanged();
    if(name == "shelly_lnm_enabled") {
      mqtt.restartConnection();
    }
  } else if(name.startsWith("ocpp_")) {
    OcppTask::notifyConfigChanged();
  } else if(name.startsWith("emoncms_")) {
    emoncms_updated = true;
  } else if(name.startsWith("scheduler_")) {
    scheduler.notifyConfigChanged();
  } else if(name == "divert_enabled" || name == "charge_mode") {
    DBUGVAR(config_divert_enabled());
    DBUGVAR(config_charge_mode());
    if(!divert.isTimerDivertActive()) {
      divert.setMode((config_divert_enabled() && 1 == config_charge_mode()) ? DivertMode::Eco : DivertMode::Normal);
    }
  } else if(name.startsWith("divert_")) {
    // Picks up divert_data_maxinterval while Eco is asleep (interval was 0).
    MicroTask.wakeTask(&divert);
  } else if(name.startsWith("current_shaper_")) {
    shaper.notifyConfigChanged(config_current_shaper_enabled()?1:0,current_shaper_max_pwr);
  } else if(name.startsWith("temp_throttle_")) {
    tempThrottle.notifyConfigChanged(config_temp_throttle_enabled(), temp_throttle_setpoint);
  } else if(name == "tesla_vehicle_id") {
    teslaClient.setVehicleId(tesla_vehicle_id);
  } else if(name.startsWith("tesla_")) {
    teslaClient.setCredentials(tesla_access_token, tesla_refresh_token, tesla_created_at, tesla_expires_in);
#if RGB_LED
  } else if(name == "led_brightness") {
    ledManager.setBrightness(led_brightness);
#endif
  } else if(name.startsWith("limit_default_")) {
    limit.setDefaultLimit(limit_default_type.c_str(), limit_default_value);
  } else if(name == "sntp_enabled") {
    timeManager.setSntpEnabled(config_sntp_enabled());
  } else if(name == "sntp_dhcp") {
    timeManager.setDhcpEnabled(config_sntp_dhcp());
  } else if(name == "sntp_hostname") {
    timeManager.setHost(sntp_hostname.c_str());
  } else if(name == "lcd_backlight_timeout" || name == "tft_standby_leds_off" ||
            name == "wifi_setup_prompt") {
    // The display task sleeps until its next scheduled update; nudge it so a
    // new timeout (or "never"), or the LEDs-in-standby switch, applies now
    // rather than at the next state change (likewise the setup-prompt switch,
    // which also decides the LED pattern)
    MicroTask.wakeTask(&lcd);
    if(name == "wifi_setup_prompt") {
      ledManager.refresh();
    }
  }
#endif
}

bool config_commit(bool factory, bool requested)
{
  ConfigJson &config = factory ? factory_config : user_config;
  uint32_t unlocked_flags = flags;
  uint32_t unlocked_flags_changed = flags_changed;
  config.set("factory_write_lock", true);
  if(!factory) {
    bool saved = config_store_user(requested);
    if(saved) {
      config_backup_to_card();
    }
    return saved;
  }

  // Nothing reached the factory record, so it stays writable and the save can be
  // retried. Set directly because undoing it through config.set() can need heap.
  bool saved = config_store_factory();
  if(!saved) {
    flags = unlocked_flags;
    flags_changed = unlocked_flags_changed;
  }
  return saved;
}

// Persist user config without touching the factory_write_lock flag.
// Use this from code that writes individual fields (e.g. server_secret) and
// must not inadvertently lock the factory partition.
void config_user_commit()
{
  if(config_store_user()) {
    config_backup_to_card();
  }
}

bool config_loaded_from_storage()
{
  return config_loaded;
}

// Persist the notification ack state.
//
// Routed through deserialize() so an unchanged ack list costs no EEPROM write.
void config_save_notification_acks(const String &acks, const String &fw)
{
  JsonDocument doc;
  doc["notification_acks"] = acks;
  doc["notification_acks_fw"] = fw;
  if(user_config.deserialize(doc)) {
    config_store_user();
  }
}

// notification_acks / notification_acks_fw ride the EEPROM-backed opts[]
// array for load/save, but they are the persisted advisory-ack blob, not a
// user-facing setting. They are stripped from every public path in both
// directions: a /config POST, an MQTT config/set or a RAPI config command
// must not be able to overwrite the ack state, and a /config response or an
// MQTT config publish must not carry it. config_save_notification_acks() is
// the one writer and goes to user_config directly.
//
// installer_password gets the same treatment: only POST /installer/password,
// which checks the current password first, may change it, and it is never
// sent back to the browser (not even masked).
static void config_strip_internal(JsonDocument &doc)
{
  doc.remove("notification_acks");
  doc.remove("notification_acks_fw");
  doc.remove("nak");
  doc.remove("nkv");
  doc.remove("installer_password");
  doc.remove("ipw");
}

const String &config_installer_password()
{
  return installer_password;
}

bool config_installer_password_set(const char *password)
{
  // Same route as the ack blob: only write when the value really changed. A
  // failed save puts the old password back, so it stays in force and the change
  // can simply be tried again.
  String previous = installer_password;
  bool unsaved = config_user_unsaved;

  JsonDocument doc;
  doc["installer_password"] = password;
  if(user_config.deserialize(doc)) {
    if(!config_store_user(true)) {
      installer_password = previous;
      config_user_unsaved = unsaved;
    }
  }
  return installer_password == password;
}

bool config_deserialize(String& json) {
  return config_deserialize(json.c_str());
}

bool config_deserialize(const char *json)
{
  // Same capacity ConfigJson::deserialize(const char *) uses, so anything it
  // could parse still parses here.
  JsonDocument doc;
  if(DeserializationError::Code::Ok != deserializeJson(doc, json)) {
    return false;
  }
  config_strip_internal(doc);
  // True means "parsed", as ConfigJson::deserialize(const char *) reports it,
  // not "something changed": divert_sim feeds its scenario config through
  // here and treats false as a malformed file.
  user_config.deserialize(doc);
  return true;
}

bool config_deserialize(JsonDocument &doc)
{
  config_strip_internal(doc);
  bool config_modified = user_config.deserialize(doc);

  #if ENABLE_CONFIG_CHANGE_NOTIFICATION
  // Update EVSE config
  // Update the EVSE setting flags, a little low level, may move later
  // Presence, not type: isNull() rather than is<T>() so a numeric string or
  // a float still applies, as it did with v6's containsKey(). An explicit
  // JSON null is the one case that is now ignored instead of read as 0.
  if(!doc["diode_check"].isNull())
  {
    bool enable = doc["diode_check"];
    if(enable != evse.isDiodeCheckEnabled()) {
      evse.enableDiodeCheck(enable);
      config_modified = true;
      DBUGLN("diode_check changed");
    }
  }

  if(!doc["gfci_check"].isNull())
  {
    bool enable = doc["gfci_check"];
    if(enable != evse.isGfiTestEnabled()) {
      evse.enableGfiTestCheck(enable);
      config_modified = true;
      DBUGLN("gfci_check changed");
    }
  }

  if(!doc["ground_check"].isNull())
  {
    bool enable = doc["ground_check"];
    if(enable != evse.isGroundCheckEnabled()) {
      evse.enableGroundCheck(enable);
      config_modified = true;
      DBUGLN("ground_check changed");
    }
  }

  if(!doc["relay_check"].isNull())
  {
    bool enable = doc["relay_check"];
    if(enable != evse.isStuckRelayCheckEnabled()) {
      evse.enableStuckRelayCheck(enable);
      config_modified = true;
      DBUGLN("relay_check changed");
    }
  }

  if(!doc["vent_check"].isNull())
  {
    bool enable = doc["vent_check"];
    if(enable != evse.isVentRequiredEnabled()) {
      evse.enableVentRequired(enable);
      config_modified = true;
      DBUGLN("vent_check changed");
    }
  }

  if(!doc["temp_check"].isNull())
  {
    bool enable = doc["temp_check"];
    if(enable != evse.isTemperatureCheckEnabled()) {
      evse.enableTemperatureCheck(enable);
      config_modified = true;
      DBUGLN("temp_check changed");
    }
  }

  if(!doc["overcurrent_monitor"].isNull())
  {
    bool enable = doc["overcurrent_monitor"];
    if(enable != evse.isOvercurrentMonitorEnabled()) {
      evse.enableOvercurrentMonitor(enable);
      config_modified = true;
      DBUGLN("overcurrent_monitor changed");
    }
  }

  if(!doc["over_temp_shutdown"].isNull())
  {
    uint32_t val = doc["over_temp_shutdown"];
    if(val != over_temp_shutdown || val != evse.getPanicTemperature()) {
      over_temp_shutdown = val;
      evse.setPanicTemperature(val);
      config_modified = true;
      DBUGLN("over_temp_shutdown changed");
    }
  }

  if(!doc["voltage"].isNull())
  {
    uint32_t val = doc["voltage"];
    if(val > 0) {
      double new_volts = (double)val / 100.0;
      if(new_volts != evse.getVoltage()) {
        evse.setVoltage(new_volts);
        config_modified = true;
        DBUGLN("voltage changed");
      }
    }
  }

  if(!doc["front_button"].isNull())
  {
    bool enable = doc["front_button"];
    if(enable != evse.isFrontButtonEnabled()) {
      evse.enableFrontButton(enable);
      config_modified = true;
      DBUGLN("front_button changed");
    }
  }

  if(!doc["boot_lock"].isNull())
  {
    bool enable = doc["boot_lock"];
    if(enable != evse.isBootLockEnabled()) {
      evse.enableBootLock(enable);
      config_modified = true;
      DBUGLN("boot_lock changed");
    }
  }

  // Skipped entirely once a $S0 write has actually been rejected with $NK:
  // that means this controller build doesn't have LCD16X2+RGBLCD compiled
  // in, getLcdType() can never change no matter what's requested, and
  // retrying on every POST would just re-trigger a config-change
  // notification for a write that can't take. See the comment on
  // EvseMonitor::_lcd_type_supported.
  if(!doc["lcd_type"].isNull() && evse.isLcdTypeSupported())
  {
    const char *val = doc["lcd_type"];
    // ArduinoJson hands back nullptr for a non-string value, so this also
    // covers {"lcd_type": true}/{"lcd_type": 0} etc. Anything other than
    // exactly "mono" or "rgb" is ignored rather than silently treated as
    // RGB - there's no existing precedent for a string-valued EVSE setting
    // here to inherit a looser convention from.
    bool isMono = val && 0 == strcmp(val, "mono");
    bool isRgb  = val && 0 == strcmp(val, "rgb");
    if(isMono || isRgb) {
      EvseMonitor::LcdType type = isMono ? EvseMonitor::LcdType::Mono : EvseMonitor::LcdType::RGB;
      if(type != evse.getLcdType()) {
        evse.setLcdType(type);
        config_modified = true;
        DBUGLN("lcd_type changed");
      }
    }
  }

  if(!doc["pp_auto"].isNull())
  {
    bool enable = doc["pp_auto"];
    if(enable != evse.isPPAutoAmpacityEnabled()) {
      evse.enablePPAutoAmpacity(enable);
      config_modified = true;
      DBUGLN("pp_auto changed");
    }
  }

  if(!doc["zero_cross"].isNull())
  {
    bool enable = doc["zero_cross"];
    if(enable != evse.isZeroCrossSwitchEnabled()) {
      evse.enableZeroCrossSwitch(enable);
      config_modified = true;
      DBUGLN("zero_cross changed");
    }
  }

#ifdef ENABLE_CABLE_TEMP
  if(!doc["cable_temp"].isNull())
  {
    bool enable = doc["cable_temp"];
    // isCableTempEnabled() now trusts EvseMonitor's cached commanded value
    // over its NOT_INSTALLED-inference fallback (see _cable_temp_commanded),
    // so it no longer misreports "off" immediately after a successful
    // enable with no source assigned yet - the guard is safe here like it
    // is for its neighbours, PROVIDED that fallback hasn't actually been
    // used: a controller that already had the feature on with zero sources
    // assigned - from before this ESP32 last rebooted, so nothing has been
    // commanded yet this session - would otherwise still read as (falsely)
    // off, and an incoming {"cable_temp": false} would then match that false
    // reading and never actually get sent. isCableTempCommandKnown() is
    // false in exactly that situation, so send unconditionally then.
    if(!evse.isCableTempCommandKnown() || enable != evse.isCableTempEnabled()) {
      evse.enableCableTemp(enable);
      config_modified = true;
      DBUGLN("cable_temp changed");
    }
  }
#endif // ENABLE_CABLE_TEMP

  if(!doc["relay_dc1"].isNull())
  {
    bool enable = doc["relay_dc1"];
    if(enable != evse.isDC1RelayEnabled()) {
      evse.setRelayEnable(1, enable);
      config_modified = true;
      DBUGLN("relay_dc1 changed");
    }
  }

  if(!doc["relay_dc2"].isNull())
  {
    bool enable = doc["relay_dc2"];
    if(enable != evse.isDC2RelayEnabled()) {
      evse.setRelayEnable(2, enable);
      config_modified = true;
      DBUGLN("relay_dc2 changed");
    }
  }

  if(!doc["relay_ac"].isNull())
  {
    bool enable = doc["relay_ac"];
    if(enable != evse.isACRelayEnabled()) {
      evse.setRelayEnable(3, enable);
      config_modified = true;
      DBUGLN("relay_ac changed");
    }
  }

  if(!doc["heartbeat_interval"].isNull() || !doc["heartbeat_current"].isNull())
  {
    uint32_t interval = !doc["heartbeat_interval"].isNull() ? (uint32_t)doc["heartbeat_interval"] : heartbeat_interval_cfg;
    uint32_t current  = !doc["heartbeat_current"].isNull()  ? (uint32_t)doc["heartbeat_current"]  : heartbeat_current_cfg;
    if(interval != evse.getHeartbeatInterval() || current != evse.getHeartbeatCurrent()) {
      heartbeat_interval_cfg = interval;
      heartbeat_current_cfg  = current;
      evse.setHeartbeatSupervision(interval, current);
      config_modified = true;
      DBUGLN("heartbeat changed");
    }
  }

  if(!doc["service"].isNull())
  {
    // Only L1/L2 are valid; Auto (0, no longer offered) and anything else are
    // ignored so a stale stored value can't put $SL A on the wire.
    uint8_t value = doc["service"].as<uint8_t>();
    if(1 == value || 2 == value)
    {
      EvseMonitor::ServiceLevel service = static_cast<EvseMonitor::ServiceLevel>(value);
      if(service != evse.getServiceLevel()) {
        evse.setServiceLevel(service);
        config_modified = true;
        DBUGLN("service changed");
      }
    }
  }

  // Default (boot) current, saved to the controller's EEPROM with `$SC amps`.
  // It is the current the station starts at, not a limit: the ceiling is
  // max_current_hard. `max_current_soft` is the deprecated name, still
  // accepted; `default_current` wins if a request carries both.
  JsonVariantConst defaultCurrent = doc["default_current"];
  if(defaultCurrent.isNull()) {
    defaultCurrent = doc["max_current_soft"];
  }
  if(!defaultCurrent.isNull())
  {
    long current = defaultCurrent.as<long>();
    if(current != evse.getMaxConfiguredCurrent()) {
      evse.setMaxConfiguredCurrent(current);
      config_modified = true;
      DBUGLN("default_current changed");
    }
  }

  if(!doc["max_current_hard"].isNull())
  {
    // This value can only be written once so we need to check if the value has changed after setting
    long current = doc["max_current_hard"];
    if(current != evse.getMaxHardwareCurrent()) {
      evse.setMaxHardwareCurrent(current);
      config_modified = true;
      DBUGLN("max_current_hard changed");
    }
  }

  // The controller sets both in one command ($SA), but a client may send either
  // alone (the web UI saves one field at a time). Keep the other as it is.
  if(!doc["scale"].isNull() || !doc["offset"].isNull())
  {
    long scale = doc["scale"].isNull() ? evse.getCurrentSensorScale() : doc["scale"].as<long>();
    long offset = doc["offset"].isNull() ? evse.getCurrentSensorOffset() : doc["offset"].as<long>();
    if(scale != evse.getCurrentSensorScale() || offset != evse.getCurrentSensorOffset()) {
      evse.configureCurrentSensorScale(scale, offset);
      config_modified = true;
      DBUGLN("scale changed");
      evse.getAmmeterSettings();
    }
  }
  #endif

  if(config_modified)
  {
    #if ENABLE_CONFIG_CHANGE_NOTIFICATION
    // HACK: force a flush of the RAPI command queue to make sure the config
    //       is updated before we send the response
    DBUG("Flushing RAPI command queue ...");
    rapiSender.flush();
    DBUGLN(" Done");
    #endif

    increment_config();
  }

  return config_modified;
}

bool config_serialize(String& json, bool longNames, bool compactOutput, bool hideSecrets)
{
  // Same capacity ConfigJson::serialize(String &) uses; the detour through a
  // document is only so the internal keys can be stripped before rendering.
  JsonDocument doc;
  if(!user_config.serialize(doc, longNames, compactOutput, hideSecrets)) {
    return false;
  }
  config_strip_internal(doc);
  serializeJson(doc, json);
  return true;
}

bool config_serialize(JsonDocument &doc, bool longNames, bool compactOutput, bool hideSecrets)
{
  // Static supported protocols
  JsonArray mqtt_supported_protocols = doc["mqtt_supported_protocols"].to<JsonArray>();
  mqtt_supported_protocols.add("mqtt");
  mqtt_supported_protocols.add("mqtts");
  JsonArray http_supported_protocols = doc["http_supported_protocols"].to<JsonArray>();
  http_supported_protocols.add("http");

  #if ENABLE_CONFIG_CHANGE_NOTIFICATION
  doc["buildenv"] = buildenv;
  doc["version"] = currentfirmware;
  doc["wifi_serial"] = serial;
  doc["protocol"] = "-";
  doc["espinfo"] = ESPAL.getChipInfo();
  doc["espflash"] = ESPAL.getFlashChipSize();
#if defined(ESP32) && !defined(EPOXY_DUINO)
  // Structured form of espinfo for the UI: model, silicon revision
  // (major*100+minor, e.g. 2 == v0.2), cores, and PSRAM size (0 when none).
  doc["chip_model"] = ESP.getChipModel();
#if ESP_IDF_VERSION_MAJOR >= 5
  doc["chip_rev"] = (uint32_t)ESP.getChipRevision();          // already major*100+minor
#else
  doc["chip_rev"] = (uint32_t)ESP.getChipRevision() * 100;    // IDF 4 reports the major only
#endif
  doc["chip_cores"] = (uint32_t)ESP.getChipCores();
  doc["psram_size"] = (uint32_t)ESP.getPsramSize();
#endif
  doc["heap_size"] = (uint32_t)ESP.getHeapSize();
  {
    // Cached: see fs_usage.h for why this must not touch the filesystem here.
    uint32_t lfs_total, lfs_used;
    littlefs_usage.get(millis(), lfs_total, lfs_used);
    doc["littlefs_size"] = lfs_total;
    doc["littlefs_used"] = lfs_used;
  }
#ifdef ENABLE_SD_CARD
  if(sd_card_mounted()) {
    doc["sd_size"] = sd_card_size();
    doc["sd_used"] = sd_card_used();
    doc["sd_log_size"] = (uint64_t)SDLOG_CAPACITY * SDLOG_RECORD_BYTES;
  }
#endif
  {
    const esp_partition_t *p = esp_ota_get_running_partition();
    doc["app0_size"]   = p ? (uint32_t)p->size : 0;
    doc["sketch_size"] = (uint32_t)ESP.getSketchSize();
  }
  // Flash repartition migration: lets the UI offer "Expand to 16MB" on a 16MB
  // module that was flashed with the 4MB partition layout.
  doc["partition_scheme"] = flash_migrate_partition_scheme();
  doc["can_expand_16mb"]  = flash_migrate_can_expand_16mb();
  // Scheduler understands feature "reboot" (scheduled station reboot). The UI
  // offers the action only when this is present: firmware without it would
  // load such a timer as a plain stop event.
  doc["schedule_reboot"] = true;
#if defined(RFID_MULTI_READER)
  // Reader drivers in this build, in auto-detect order. Present only on
  // multi-reader builds; the UI offers the rfid_type picker when it is.
  {
    JsonArray rfid_types = doc["rfid_types"].to<JsonArray>();
    for(uint8_t i = 0; i < rfidSelect.count(); i++) {
      rfid_types.add(rfidSelect.typeAt(i));
    }
  }
#endif

  // RAPI console (/r) accepts every command: the installer override (which
  // lapses after RAPI_CONSOLE_UNLOCK_TIMEOUT_MS or on reboot), or an
  // ENABLE_FULL_RAPI build. rapi_console_unlocked is the override alone;
  // rapi_console_unlock_remaining is its seconds left (0 when off).
  doc["rapi_console_unrestricted"] = evse.isRapiConsoleUnrestricted();
  doc["rapi_console_unlocked"] = evse.isRapiConsoleUnlocked();
  doc["rapi_console_unlock_remaining"] = evse.getRapiConsoleUnlockRemaining();

  // EVSE information are only evailable when config_version is incremented
  if(config_ver > 0) {
    // Read only information
    doc["firmware"] = evse.getFirmwareVersion();
    doc["evse_serial"] = evse.getSerial();
    // OpenEVSE module config
    doc["diode_check"] = evse.isDiodeCheckEnabled();
    doc["gfci_check"] = evse.isGfiTestEnabled();
    doc["ground_check"] = evse.isGroundCheckEnabled();
    doc["relay_check"] = evse.isStuckRelayCheckEnabled();
    doc["vent_check"] = evse.isVentRequiredEnabled();
    doc["temp_check"] = evse.isTemperatureCheckEnabled();
    doc["overcurrent_monitor"] = evse.isOvercurrentMonitorEnabled();
    // Runtime over-temperature panic threshold is set via $FO, which only
    // exists on D9+ controllers; omit so the GUI hides the control
    if(evse.isD9Supported()) {
      doc["over_temp_shutdown"] = over_temp_shutdown;
    }
    doc["front_button"] = evse.isFrontButtonEnabled();
    doc["boot_lock"] = evse.isBootLockEnabled();
    // 2-line LCD backlight type. Only meaningful on controller builds with a
    // physical character LCD (LCD16X2 + RGBLCD) - there's no RAPI capability
    // bit for that, so support is only known once a $S0 write has actually
    // been tried. Shown by default (nothing has been tried yet, so this is
    // an optimistic guess, not a confirmed capability) and omitted once a
    // write has actually come back $NK, so the GUI stops offering a control
    // that can never take effect on this hardware.
    if(evse.isLcdTypeSupported()) {
      doc["lcd_type"] = (EvseMonitor::LcdType::Mono == evse.getLcdType()) ? "mono" : "rgb";
    }
    // D9-only capability flag so clients can gate the controls below
    doc["d9_support"] = evse.isD9Supported();
    // PP auto-ampacity / zero-cross switching only exist on D9+ controllers
    if(evse.isD9Supported()) {
      doc["pp_auto"] = evse.isPPAutoAmpacityEnabled();
      doc["zero_cross"] = evse.isZeroCrossSwitchEnabled();
#ifdef ENABLE_CABLE_TEMP
      // Cable NTC monitoring: just the on/off state here. The per-source
      // configuration is 20 more fields and this document's capacity is
      // already noted as nearly exhausted (see handleConfigGet), so it lives
      // on /cabletemp instead.
      if(evse.isCableTempKnown()) {
        doc["cable_temp"] = evse.isCableTempEnabled();
      }
#endif // ENABLE_CABLE_TEMP
      // Relay-open current-zero threshold (mA), configurable on the
      // controller via $SZ. Omitted (rather than a sentinel) when the
      // controller hasn't reported one yet.
      if(evse.getZeroCrossThresholdMa() != OPENEVSE_RELAY_HEALTH_NOT_AVAILABLE) {
        doc["zero_cross_threshold_ma"] = evse.getZeroCrossThresholdMa();
      }
    }
    // Per-relay state is only emitted once $GR has actually been answered, so
    // an unknown state is omitted rather than defaulting to "enabled"
    if(evse.isRelayStatusKnown()) {
      doc["relay_dc1"] = evse.isDC1RelayEnabled();
      doc["relay_dc2"] = evse.isDC2RelayEnabled();
      doc["relay_ac"]  = evse.isACRelayEnabled();
    }
    // Relay contact-life health estimate (requires the controller's
    // RELAY_HEALTH feature). Read only; the whole block is omitted rather
    // than defaulting to 0% until $GL has actually been answered, same
    // pattern as the per-relay state above.
    if(evse.isRelayHealthKnown()) {
      doc["relay_life_pct"] = evse.getRelayLifeRemainingPct();
      doc["relay_cold_open_count"] = evse.getRelayColdOpenCount();
      doc["relay_elec_damage_x1e6"] = evse.getRelayElecDamageX1e6();
      doc["relay_transit_drift_warning"] = evse.isRelayTransitDriftWarning();
      if(evse.getRelayTransitBaselineMs() != OPENEVSE_RELAY_HEALTH_NOT_AVAILABLE) {
        doc["relay_transit_baseline_ms"] = evse.getRelayTransitBaselineMs();
      }
      doc["relay_thermal_warning_level"] = evse.getRelayThermalWarningLevel();
      if(evse.getRelayThermalIndexX100() != OPENEVSE_RELAY_HEALTH_NOT_AVAILABLE) {
        doc["relay_thermal_index_x100"] = evse.getRelayThermalIndexX100();
      }
      if(evse.getRelayThermalBaselineX100() != OPENEVSE_RELAY_HEALTH_NOT_AVAILABLE) {
        doc["relay_thermal_baseline_x100"] = evse.getRelayThermalBaselineX100();
      }
      // 0 against firmware older than 9.3.0 (the field doesn't exist there),
      // same as the controller-side default - no sentinel needed
      doc["relay_stuck_recovery_count"] = evse.getRelayStuckRecoveryCount();
    }
    doc["chip_id"] = evse.getChipId();
    doc["heartbeat_interval"] = evse.getHeartbeatInterval();
    doc["heartbeat_current"] = evse.getHeartbeatCurrent();
    doc["voltage"] = voltage_cfg;
    doc["default_current"] = evse.getMaxConfiguredCurrent();
    // Deprecated alias of default_current, kept for existing clients (Home
    // Assistant, older GUIs, load-sharing peers on older firmware).
    doc["max_current_soft"] = evse.getMaxConfiguredCurrent();
    // OpenEVSE Read only information
    doc["service"] = static_cast<uint8_t>(evse.getServiceLevel());
    doc["scale"] = evse.getCurrentSensorScale();
    doc["offset"] = evse.getCurrentSensorOffset();
    doc["min_current_hard"] = evse.getMinCurrent();
    doc["max_current_hard"] = evse.getMaxHardwareCurrent();
  }
  #endif

  bool result = user_config.serialize(doc, longNames, compactOutput, hideSecrets);
  config_strip_internal(doc);
  return result;
}

bool config_set(const char *name, uint32_t val) {
  return user_config.set(name, val);
}
bool config_set(const char *name, String val) {
  return user_config.set(name, val);
}
bool config_set(const char *name, bool val) {
  return user_config.set(name, val);
}
bool config_set(const char *name, double val) {
  return user_config.set(name, val);
}

bool config_set_opt_string(const char *name, const char *value) {
  // Try to determine the type from the config option definition
  // For now, we'll try as string first, then try as integer

  // Create a JSON document with the value as a string
  JsonDocument doc;
  const String value_str(value);
  // Parse common scalar types from the string
  if(value_str.equalsIgnoreCase("true")) {
    doc[name] = true;
  } else if(value_str.equalsIgnoreCase("false")) {
    doc[name] = false;
  }
  else
  {
    // Try parsing as integer
    char *endptr;
    long int_val = strtol(value, &endptr, 10);

    if (*endptr == '\0' && value != endptr)
    {
      // Successfully parsed as integer
      doc[name] = int_val;
    }
    else
    {
      // Try parsing as double
      double double_val = strtod(value, &endptr);
      if (*endptr == '\0' && value != endptr && strchr(value, '.') != nullptr) {
        // Successfully parsed as double
        doc[name] = double_val;
      } else {
        // Use as string
        doc[name] = value;
      }
    }
  }

  return config_deserialize(doc);
}

void config_reset()
{
  ResetEEPROM();
  LittleFS.format();
  config_load_settings();
  // After the load, which can commit (and so mirror) the defaults.
  config_backup_clear();
}

