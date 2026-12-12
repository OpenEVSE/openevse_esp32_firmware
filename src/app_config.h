#ifndef _EMONESP_CONFIG_H
#define _EMONESP_CONFIG_H

#include <Arduino.h>
#include <ArduinoJson.h>
#include "evse_state.h"

#ifndef ENABLE_CONFIG_V1_IMPORT
#define ENABLE_CONFIG_V1_IMPORT 1
#endif

#ifndef ENABLE_CONFIG_CHANGE_NOTIFICATION
#define ENABLE_CONFIG_CHANGE_NOTIFICATION 1
#endif

// -------------------------------------------------------------------
// Load and save the OpenEVSE WiFi config.
//
// This initial implementation saves the config to the EEPROM area of flash
// -------------------------------------------------------------------

// Global config varables

// Wifi Network Strings
extern String esid;
extern String epass;
extern String ap_ssid;
extern String ap_pass;
// Language
extern String lang;

// Web server authentication (leave blank for none)
extern String www_username;
extern String www_password;
extern String www_certificate_id;

// Session HMAC key — generated on first load, rotated on credential change.
extern String server_secret;

// Web server ports
extern uint32_t www_http_port;
extern uint32_t www_https_port;

// Advanced settings
extern String esp_hostname;
extern String esp_hostname_default;
extern String sntp_hostname;

// Device-wide temperature display unit: "c" (Celsius) or "f" (Fahrenheit).
// Source of truth for both the on-device display and the web UI.
extern String temp_unit;

// On-device LVGL TFT display theme: "dark" (nightshift) or "light".
extern String tft_theme;
extern uint32_t tft_brightness;
extern uint32_t tft_standby_brightness;
extern bool tft_standby_leds_off;
extern bool wifi_setup_prompt;

// LCD backlight timeout (in seconds, 0 = never timeout). Shared key with the
// char-LCD / TFT_eSPI energy-saving timeout (upstream PR #1039).
extern uint32_t lcd_backlight_timeout;

// LIMIT Settings
extern String limit_default_type;
extern uint32_t limit_default_value;

// EMONCMS SERVER strings
extern String emoncms_server;
extern String emoncms_node;
extern String emoncms_apikey;
extern String emoncms_fingerprint;

// MQTT Settings
extern String mqtt_server;
extern uint32_t mqtt_port;
extern String mqtt_topic;
extern String mqtt_user;
extern String mqtt_pass;
extern String mqtt_certificate_id;
extern String mqtt_solar;
extern String mqtt_grid_ie;
extern String mqtt_vrms;
extern String mqtt_live_pwr;
extern String mqtt_vehicle_soc;
extern String mqtt_vehicle_range;
extern String mqtt_vehicle_eta;
extern String mqtt_vehicle_charge_limit;
extern String mqtt_home_battery_soc;
extern String mqtt_home_battery_power;
extern String mqtt_announce_topic;

// OCPP 1.6 Settings
extern String ocpp_server;
extern String ocpp_chargeBoxId;
extern String ocpp_authkey;
extern String ocpp_idtag;

// RFID storage
extern String rfid_storage;
// RFID reader hardware, multi-reader builds only: "auto" or a driver id
extern String rfid_type;

// Time
extern String time_zone;

// Divert settings
extern int8_t divert_type;
extern double divert_PV_ratio;
extern uint32_t divert_attack_smoothing_time;
extern uint32_t divert_decay_smoothing_time;
extern uint32_t divert_min_charge_time;
extern uint32_t divert_data_maxinterval; // seconds without a solar/grid sample before Eco pauses; 0 disables

// Shelly LNM settings (local grid power / voltage source)
extern bool shelly_lnm_enabled;
extern String shelly_lnm_addr;
extern uint16_t shelly_lnm_port;
extern String shelly_lnm_power_field;
extern String shelly_lnm_voltage_field;
extern String shelly_lnm_device;

// Scheduler settings
extern uint32_t scheduler_start_window;

// Load Sharing settings
extern bool loadsharing_enabled;
extern String loadsharing_group_id;
extern String loadsharing_group_key;
extern double loadsharing_group_max_current;
extern double loadsharing_safety_factor;
extern uint32_t loadsharing_heartbeat_timeout;
extern String loadsharing_failsafe_mode;
extern double loadsharing_failsafe_safe_current;
extern double loadsharing_failsafe_peer_assumed_current;
extern uint32_t loadsharing_config_version;
extern uint32_t loadsharing_config_updated_at;
extern uint32_t loadsharing_peers_version;
extern uint32_t loadsharing_status_version;
extern bool loadsharing_role;  // false = controller (default), true = member
extern String loadsharing_controller_host;
extern uint32_t loadsharing_rotation_interval;

// Advisory acknowledgements (internal state, not a /config setting)
extern String notification_acks;
extern String notification_acks_fw;

//Shaper settings
extern uint32_t current_shaper_max_pwr;
extern uint32_t current_shaper_smoothing_time;
extern uint32_t current_shaper_min_pause_time;
extern uint32_t current_shaper_data_maxinterval;

// Temperature Throttle settings
extern uint32_t temp_throttle_setpoint;

// Heartbeat Supervision settings (stored in ESP32 config, applied to EVSE on boot)
extern uint32_t heartbeat_interval_cfg;
extern uint32_t heartbeat_current_cfg;

// Over-temperature shutdown threshold (degrees C)
extern uint32_t over_temp_shutdown;

// Voltage for power calculations (centivolt, 0 = use EVSE default)
extern uint32_t voltage_cfg;

// Vehicle
extern uint8_t vehicle_data_src;

enum vehicle_data_src {
  VEHICLE_DATA_SRC_NONE,
  VEHICLE_DATA_SRC_TESLA,
  VEHICLE_DATA_SRC_MQTT,
  VEHICLE_DATA_SRC_HTTP
};

// 24-bits of Flags
extern uint32_t flags;

// HTTPS listener toggle, stored outside flags
extern bool www_https_enabled;

// Second word of flags: `flags` above is full (every bit spoken for, see the
// retired-bit note at CONFIG_SERVICE_SNTP), so new on/off settings go here.
extern uint32_t flags2;

#define CONFIG_SERVICE_EMONCMS      (1 << 0)
#define CONFIG_SERVICE_MQTT         (1 << 1)
// Bit 2 was CONFIG_SERVICE_OHM (OhmConnect), removed in #1186. Leave it
// retired rather than reuse it: devices that had Ohm enabled still carry
// that bit set in their stored `flags`, and repurposing it would make
// their upgrade silently flip on whatever moves in.
#define CONFIG_SERVICE_SNTP         (1 << 3)
#define CONFIG_MQTT_PROTOCOL        (7 << 4) // Maybe leave a bit of space after for additional protocols
#define CONFIG_MQTT_ALLOW_ANY_CERT  (1 << 7)
#define CONFIG_SERVICE_TESLA        (1 << 8)
#define CONFIG_SERVICE_DIVERT       (1 << 9)
#define CONFIG_CHARGE_MODE          (7 << 10) // 3 bits for mode
#define CONFIG_PAUSE_USES_DISABLED  (1 << 13)
#define CONFIG_SERVICE_OCPP         (1 << 14)
#define CONFIG_OCPP_ACCESS_SUSPEND  (1 << 15)
#define CONFIG_OCPP_ACCESS_ENERGIZE (1 << 16)
#define CONFIG_VEHICLE_RANGE_MILES  (1 << 17)
#define CONFIG_RFID                 (1 << 18)
#define CONFIG_SERVICE_CUR_SHAPER   (1 << 19)
#define CONFIG_MQTT_RETAINED        (1 << 20)
#define CONFIG_FACTORY_WRITE_LOCK   (1 << 21)
#define CONFIG_OCPP_AUTO_AUTH       (1 << 22)
#define CONFIG_OCPP_OFFLINE_AUTH    (1 << 23)
#define CONFIG_THREEPHASE           (1 << 24)
#define CONFIG_WIZARD               (1 << 25)
#define CONFIG_DEFAULT_STATE        (1 << 26)
#define CONFIG_TEMP_THROTTLE        (1 << 27)
#define CONFIG_LCD_NETWORK_INFO     (1 << 28)
// Inverted sense: bit SET disables the $SYS/broker/version probe. Existing
// installs have this bit clear, so they keep probing exactly as before.
#define CONFIG_MQTT_NO_SYS_QUERY    (1 << 29)
// TFT panel clock in 12-hour form. Clear (the default) keeps the 24-hour clock.
#define CONFIG_TFT_12H_CLOCK        (1 << 30)
// HTTP listener control. HTTPS is a plain bool (www_https_enabled) because
// bit 31 below took the last free flag bit.
//
// Bit 2 is reclaimed from CONFIG_SERVICE_OHM, removed in a93fa8f2. An install
// that had OhmConnect enabled therefore comes up with this bit set, which reads
// as "HTTP enabled" -- the default anyway, so nothing changes for them.
#define CONFIG_HTTP_ENABLED         (1UL << 2)
// Inverted sense: bit SET ignores the NTP server offered by DHCP (option 42)
// and always uses sntp_hostname. Clear - the default, and what every existing
// install already has stored - prefers the DHCP one. Last free bit.
#define CONFIG_SNTP_NO_DHCP         (1u << 31)

// flags2: a second flags word for new on/off settings now that `flags` above
// is full.
// Web UI: reveal OpenEVSE Labs (in-development) features. Stored on the
// device so it applies to every browser.
#define CONFIG2_LABS_ENABLED        (1 << 0)
// Character LCD clock. Inverted: bit SET is 24-hour. Clear — the default,
// and what an existing install already has stored — keeps the 12-hour clock
// the 16x2 has always shown, so lcd_12h_clock reads true until changed.
#define CONFIG2_LCD_24H_CLOCK       (1 << 1)
// Unplugging and replugging the vehicle within a few seconds raises a manual
// override (see replug_detector.h).
#define CONFIG2_REPLUG_OVERRIDE     (1 << 2)

#define INITIAL_CONFIG_VERSION  1

inline bool config_emoncms_enabled() {
  return CONFIG_SERVICE_EMONCMS == (flags & CONFIG_SERVICE_EMONCMS);
}

inline bool config_mqtt_enabled() {
  return CONFIG_SERVICE_MQTT == (flags & CONFIG_SERVICE_MQTT);
}

inline bool config_http_enabled() {
  return CONFIG_HTTP_ENABLED == (flags & CONFIG_HTTP_ENABLED);
}

inline bool config_https_enabled() {
  return www_https_enabled;
}

inline bool config_sntp_enabled() {
  return CONFIG_SERVICE_SNTP == (flags & CONFIG_SERVICE_SNTP);
}

inline uint8_t config_mqtt_protocol() {
  return (flags & CONFIG_MQTT_PROTOCOL) >> 4;
}

inline bool config_mqtt_retained() {
  return CONFIG_MQTT_RETAINED == (flags & CONFIG_MQTT_RETAINED);
}

// Query broker metadata via $SYS/broker/version. Must be off for managed
// brokers (AWS IoT Core): they have no $SYS tree and answer an unauthorised
// subscribe by closing the connection rather than failing the SUBACK.
inline bool config_sntp_dhcp() {
  return 0 == (flags & CONFIG_SNTP_NO_DHCP);
}

inline bool config_mqtt_sys_query() {
  return 0 == (flags & CONFIG_MQTT_NO_SYS_QUERY);
}

inline bool config_mqtt_reject_unauthorized() {
  return 0 == (flags & CONFIG_MQTT_ALLOW_ANY_CERT);
}

inline bool config_ocpp_enabled() {
  return CONFIG_SERVICE_OCPP == (flags & CONFIG_SERVICE_OCPP);
}

inline bool config_ocpp_access_can_suspend() {
  return CONFIG_OCPP_ACCESS_SUSPEND == (flags & CONFIG_OCPP_ACCESS_SUSPEND);
}

inline bool config_ocpp_access_can_energize() {
  return CONFIG_OCPP_ACCESS_ENERGIZE == (flags & CONFIG_OCPP_ACCESS_ENERGIZE);
}

inline bool config_ocpp_auto_authorization() {
  return CONFIG_OCPP_AUTO_AUTH == (flags & CONFIG_OCPP_AUTO_AUTH);
}

inline bool config_ocpp_offline_authorization() {
  return CONFIG_OCPP_OFFLINE_AUTH == (flags & CONFIG_OCPP_OFFLINE_AUTH);
}

inline bool config_divert_enabled() {
  return CONFIG_SERVICE_DIVERT == (flags & CONFIG_SERVICE_DIVERT);
}

inline bool config_current_shaper_enabled() {
  return CONFIG_SERVICE_CUR_SHAPER == (flags & CONFIG_SERVICE_CUR_SHAPER);
}

inline uint8_t config_charge_mode() {
  return (flags & CONFIG_CHARGE_MODE) >> 10;
}

inline bool config_pause_uses_disabled() {
  return CONFIG_PAUSE_USES_DISABLED == (flags & CONFIG_PAUSE_USES_DISABLED);
}

inline bool config_vehicle_range_miles() {
  return CONFIG_VEHICLE_RANGE_MILES == (flags & CONFIG_VEHICLE_RANGE_MILES);
}

inline bool config_rfid_enabled() {
  return CONFIG_RFID == (flags & CONFIG_RFID);
}

inline bool config_labs_enabled() {
  return CONFIG2_LABS_ENABLED == (flags2 & CONFIG2_LABS_ENABLED);
}

inline bool config_replug_override() {
  return CONFIG2_REPLUG_OVERRIDE == (flags2 & CONFIG2_REPLUG_OVERRIDE);
}

// 12-hour on the 16x2 character LCD. True while CONFIG2_LCD_24H_CLOCK is clear.
inline bool config_lcd_12h_clock() {
  return 0 == (flags2 & CONFIG2_LCD_24H_CLOCK);
}

inline bool config_factory_write_lock() {
  return CONFIG_FACTORY_WRITE_LOCK == (flags & CONFIG_FACTORY_WRITE_LOCK);
}

inline bool config_threephase_enabled() {
  return CONFIG_THREEPHASE == (flags & CONFIG_THREEPHASE);
}

inline bool config_wizard_passed()
{
  return CONFIG_WIZARD == (flags & CONFIG_WIZARD);
}

inline EvseState config_default_state()
{
  return CONFIG_DEFAULT_STATE == (flags & CONFIG_DEFAULT_STATE) ? EvseState::Active : EvseState::Disabled;
}

inline bool config_temp_throttle_enabled()
{
  return CONFIG_TEMP_THROTTLE == (flags & CONFIG_TEMP_THROTTLE);
}

inline bool config_lcd_network_info_enabled()
{
  return CONFIG_LCD_NETWORK_INFO == (flags & CONFIG_LCD_NETWORK_INFO);
}

inline bool config_tft_12h_clock()
{
  return CONFIG_TFT_12H_CLOCK == (flags & CONFIG_TFT_12H_CLOCK);
}

extern uint32_t config_version();

// -------------------------------------------------------------------
// Load saved settings
// -------------------------------------------------------------------
extern void config_load_settings();
#if ENABLE_CONFIG_V1_IMPORT
extern void config_load_v1_settings();
#endif

// -------------------------------------------------------------------
// Reset the config back to defaults
// -------------------------------------------------------------------
extern void config_reset();

bool config_set(const char *name, uint32_t val);
bool config_set(const char *name, String val);
bool config_set(const char *name, bool val);
bool config_set(const char *name, double val);

// Parse and set config value from string (used for command line arguments)
// Tries to infer the value type from its string representation.
// Returns true if applying the value modified the config (unknown keys or unchanged values return false).
bool config_set_opt_string(const char *name, const char *value);

// Read config settings from JSON object
bool config_deserialize(String& json);
bool config_deserialize(const char *json);
bool config_deserialize(JsonDocument &doc);
// False if the save was refused or failed. `requested` says someone asked for this
// change: only then may a user save replace a stored config that could not be read.
// Boot-time and background saves pass false, and stay blocked while it is preserved.
bool config_commit(bool factory = false, bool requested = true);
void config_user_commit();  // persist user config without touching factory_write_lock

// True when a save of this record failed and nothing has stored its settings since
bool config_has_unsaved_changes(bool factory);
bool config_loaded_from_storage();  // false when boot found no stored config (defaults in use)
// Persist notification_acks / notification_acks_fw. Writing those globals and
// calling commit() is not enough - see the definition.
void config_save_notification_acks(const String &acks, const String &fw);

// Installer-tools password. Never serialised or accepted through the public
// config paths; the web server's /installer/* handlers are the only users.
#define INSTALLER_PASSWORD_DEFAULT "installer"
const String &config_installer_password();
bool config_installer_password_set(const char *password);

// Write config settings to JSON object
bool config_serialize(String& json, bool longNames = true, bool compactOutput = false, bool hideSecrets = false);
bool config_serialize(JsonDocument &doc, bool longNames = true, bool compactOutput = false, bool hideSecrets = false);

#endif // _EMONESP_CONFIG_H
