/*
 * Copyright (c) 2015-2016 Chris Howell
 *
 * -------------------------------------------------------------------
 *
 * Additional Adaptation of OpenEVSE ESP Wifi
 * by Trystan Lea, Glyn Hudson, OpenEnergyMonitor
 * All adaptation GNU General Public License as below.
 *
 * -------------------------------------------------------------------
 *
 * This file is part of Open EVSE.
 * Open EVSE is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3, or (at your option)
 * any later version.
 * Open EVSE is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License
 * along with Open EVSE; see the file COPYING.  If not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 */

#include <Arduino.h>
#include <WiFiUdp.h>
#include <ArduinoOTA.h>               // local OTA update from Arduino IDE
#include <MongooseCore.h>
#include <MicroTasks.h>
#include <LittleFS.h>

#include "emonesp.h"
#include "app_config.h"
#include "net_manager.h"
#include "web_server.h"
#include "flash_migrate.h"
#include "input.h"
#include "log_budget.h"
#include "loop_wdt.h"
#include "emoncms.h"
#include "mqtt.h"
#include "divert.h"
#include "ota.h"
#include "lcd.h"
#include "openevse.h"
#include "root_ca.h"
#include "espal.h"
#include "time_man.h"
#include "rtc_ds3231.h"
#include "sd_card.h"
#include "sdlog_store.h"
#include "config_backup.h"
#include "tesla_client.h"
#include "event.h"
#include "ocpp.h"
#include "rfid.h"
#include "current_shaper.h"
#include "temp_throttle.h"
#include "limit.h"
#include "diagnostics.h"
#include "psram.h"
#include "boost.h"
#include "notifications.h"
#include "rapi_activity_led.h"
#include "shelly_lnm.h"

#if defined(ENABLE_PN532)
#include "pn532.h"
#endif

#if defined(ENABLE_RC522)
#include "rc522.h"
#endif

#if defined(ENABLE_CLRC663)
#include "clrc663.h"
#endif

#if defined(RFID_MULTI_READER)
#include "rfid_select.h"
#endif

#include "LedManagerTask.h"
#include "event_log.h"
#include "evse_man.h"
#include "scheduler.h"
#include "loadsharing_discovery_task.h"
#include "loadsharing_peer_client.h"
#include "loadsharing_peer_poller.h"
#include "loadsharing_types.h"
#ifndef ENABLE_TSDB
#include "energy_logger.h"
#else
#include "tsdb_energy_logger.h"
#endif

#include "certificates.h"

EventLog eventLog;
CertificateStore certs;

// RAPI_EVSE_STREAM is RAPI_PORT unless the board fits RAPI activity LEDs, in
// which case it is the counting decorator wrapped around it.
EvseManager evse(RAPI_EVSE_STREAM, eventLog);
Scheduler scheduler(evse);
ManualOverride manual(evse);
DivertTask divert(evse);
#ifndef ENABLE_TSDB
EnergyLogger energyLogger;
#endif

NetManagerTask net(lcd, ledManager, timeManager);

RapiSender &rapiSender = evse.getSender();

unsigned long Timer3; // Timer for events once every 2 seconds

static uint32_t start_mem = 0;
static uint32_t last_mem = 0;

// Get running firmware version from build tag environment variable
#define TEXTIFY(A) #A
#define ESCAPEQUOTE(A) TEXTIFY(A)
String currentfirmware = ESCAPEQUOTE(BUILD_TAG);
String buildenv = ESCAPEQUOTE(BUILD_ENV_NAME);
String serial;

OcppTask ocpp = OcppTask();

static void hardware_setup();
static void handle_serial();

#if defined(EPOXY_DUINO)
#include "debug.h" // for debug_set_rapi_path
static void process_command_line();
static void process_early_command_line();
#if defined(ENABLE_SCREEN_LVGL_TFT)
#include "lvgl_tft/lvgl_capture.h"
#include "lvgl_tft/lvgl_panel.h"
static const char *lvgl_capture_dir = nullptr;
#endif
#endif

#if defined(ESP32) && !defined(EPOXY_DUINO)
// Two paths run mbedTLS or flash work deep inside loop -> Mongoose.poll -> the
// web server's handlers, and overflow the default 8KB Arduino loop-task stack:
//  - generating a self-signed certificate, on every board (mbedTLS's ECDSA
//    signing; seen on the S3, crash service #42 and #43);
//  - the flash-repartition migration, where it is compiled in, which panicked
//    mid-stream writing flash from the receive path.
// Native builds define ESP32 too, but have no loop task.
SET_LOOP_TASK_STACK_SIZE(16 * 1024);
#endif

// -------------------------------------------------------------------
// SETUP
// -------------------------------------------------------------------
void setup()
{
  // Parse command line early so we can set options (e.g. RAPI PTY path)
#if defined(EPOXY_DUINO)
  process_early_command_line();
#endif

  diagnostics_begin();
  psram_setup();

  hardware_setup();
  ESPAL.begin();

  DEBUG.println();
  DEBUG.printf("OpenEVSE WiFI %s\n", ESPAL.getShortId().c_str());
  DEBUG.printf("Firmware: %s\n", currentfirmware.c_str());
  DEBUG.printf("Git Hash: " ESCAPEQUOTE(BUILD_HASH) "\n");
  DEBUG.printf("Build date: " __DATE__ " " __TIME__ "\n");
  DEBUG.printf("IDF version: %s\n", ESP.getSdkVersion());
  DEBUG.printf("Free: %d\n", ESPAL.getFreeHeap());

  serial = ESPAL.getLongId();
  serial.toUpperCase();

  if(!LittleFS.begin(FORMAT_LITTLEFS_IF_FAILED)){
    DEBUG.println("LittleFS Mount Failed");
    // Arm here too: this path returns early and would otherwise skip the
    // enableLoopWDT() at the end of setup(), leaving loop() unguarded.
    enableLoopWDT();
    return;
  }

  // Read saved settings from the config
  config_load_settings();
#if defined(EPOXY_DUINO)
  process_command_line();
#if defined(ENABLE_SCREEN_LVGL_TFT)
  if(lvgl_capture_dir != nullptr) {
    if(!lvgl_capture_write_samples(lvgl_capture_dir)) {
      fflush(NULL);
      _Exit(1);
    }
    fflush(NULL);
    _Exit(0);
  }
#endif
#endif

  DBUGF("After config_load_settings: %d", ESPAL.getFreeHeap());

  eventLog.begin();
  DBUGF("After eventLog.begin: %d", ESPAL.getFreeHeap());

  // Before timeManager, and before any consumer of wall-clock time: on boards with
  // a battery-backed RTC this is what gets the clock past the tsdb validity floor
  // when the EVSE has been off and NTP has not answered yet. No-op elsewhere.
  rtc_begin();
  rtc_seed_system_time();

  // The card is preferred over internal flash for the energy log when one is
  // fitted, and is simply absent otherwise -- an empty slot must degrade to the
  // existing tsdb path, not to no history at all. sd_card_loop() opens the log
  // ring (creating it in the background on a fresh card).
  //
  // A board with no stored config but a config mirror on the card is a wiped
  // or replaced module: restore and restart so everything from WiFi up starts
  // from the restored settings. The mirror is armed only after this decision,
  // so the default-config housekeeping commits above cannot clobber it.
  if(sd_card_begin()) {
    if(!config_loaded_from_storage() && config_restore_from_card()) {
      DBUGLN("Config restored from the card, restarting");
      delay(100);
      restart_system();
    }
  }
  config_backup_arm();

  timeManager.begin();
  DBUGF("After timeManager.begin: %d", ESPAL.getFreeHeap());

  evse.begin();
  DBUGF("After evse.begin: %d", ESPAL.getFreeHeap());

#ifdef ENABLE_RAPI_ACTIVITY_LED
  rapiActivityLed.begin(evse);
#endif

  scheduler.begin();
  DBUGF("After scheduler.begin: %d", ESPAL.getFreeHeap());

  divert.begin();
  DBUGF("After divert.begin: %d", ESPAL.getFreeHeap());

  limit.begin(evse);
  DBUGF("After limit.begin: %d", ESPAL.getFreeHeap());

  boost.begin(evse);
  DBUGF("After boost.begin: %d", ESPAL.getFreeHeap());

  notifications.begin(evse);
  DBUGF("After notifications.begin: %d", ESPAL.getFreeHeap());

  lcd.begin(evse, scheduler, manual);
  DBUGF("After lcd.begin: %d", ESPAL.getFreeHeap());

#if defined(RFID_MULTI_READER)
  // Every compiled-in driver; registration order is the auto-detect order.
  // PN532 is on I2C so probing it can't disturb an SPI chip. CLRC663 goes
  // before RC522: its probe is a read the RC522 ignores, while the RC522's
  // init writes would land in CLRC663 registers.
#if defined(ENABLE_PN532)
  rfidSelect.add(pn532);
#endif
#if defined(ENABLE_CLRC663)
  rfidSelect.add(clrc663);
#endif
#if defined(ENABLE_RC522)
  rfidSelect.add(rc522);
#endif
  rfid.begin(evse, rfidSelect);
  rfidSelect.begin();
#elif defined(ENABLE_PN532)
  pn532.begin();
  rfid.begin(evse, pn532);
#elif defined(ENABLE_CLRC663)
  clrc663.begin();
  rfid.begin(evse, clrc663);
#elif defined(ENABLE_RC522)
  rc522.begin();
  rfid.begin(evse, rc522);
#else
  rfid.begin(evse, rfidNullDevice);
#endif
  DBUGF("After rfid.begin: %d", ESPAL.getFreeHeap());

  ledManager.begin(evse);
  DBUGF("After ledManager.begin: %d", ESPAL.getFreeHeap());

  // Initialise the WiFi
  net.begin();
  certs.begin();
  DBUGF("After net_setup: %d", ESPAL.getFreeHeap());

  // Mongoose 7 logs at MG_LL_DEBUG to stdout by default, and stdout is UART0:
  // the RAPI link to the EVSE controller on the OpenEVSE WiFi boards. Send
  // errors to the debug port instead and drop the rest. Set before begin(),
  // which already logs.
  // Capped per second (log_budget.h): a send buffer that cannot grow makes
  // Mongoose log once per byte of the reply, and those blocking UART writes
  // held loopTask past the task watchdog (crash service #33).
  mg_log_set_fn([](char c, void *) {
    static LogBudget budget(2048, 1000);
    if(budget.allow(millis())) {
      DEBUG_PORT.write(c);
    }
  }, nullptr);
  mg_log_set(MG_LL_ERROR);

  // Initialise Mongoose networking library
  Mongoose.begin();
  Mongoose.setRootCaCallback([]() -> const char *{
    return loadSharingPeerTlsStarting() ? "" : certs.getRootCa();
  });
  DBUGF("After Mongoose.begin: %d", ESPAL.getFreeHeap());

  // Bring up the web server
  web_server_setup();
  DBUGF("After web_server_setup: %d", ESPAL.getFreeHeap());

  // Initialize load sharing group state:
  // - Load persisted group peers from LittleFS
  // - Register callback to wake poller when peer list changes
  loadSharingGroupState.loadGroupPeers();
  loadSharingGroupState.setOnPeerChange([]() {
    MicroTask.wakeTask(&loadSharingPeerPoller);
  });
  DBUGF("After loadSharingGroupState init: %d", ESPAL.getFreeHeap());

  // Initialize background discovery task for load sharing
  // Discovery will push results into group state via onDiscoveryComplete()
  loadSharingDiscoveryTask.begin(loadSharingGroupState);
  DBUGF("After loadSharingDiscoveryTask.begin: %d", ESPAL.getFreeHeap());

  // Initialize background peer poller task for load sharing
  // Maintains WebSocket connections to group peers for real-time status updates
  loadSharingPeerPoller.begin(loadSharingGroupState);
  DBUGF("After loadSharingPeerPoller.begin: %d", ESPAL.getFreeHeap());
#ifdef ENABLE_TSDB
  tsdbEnergyLogger.begin(evse);
  DBUGF("After tsdbEnergyLogger.begin: %d", ESPAL.getFreeHeap());
#else
  energyLogger.begin(&evse);
  DBUGF("After energyLogger.begin: %d", ESPAL.getFreeHeap());
#endif

#ifdef ENABLE_OTA
  ota_setup();
  DBUGF("After ota_setup: %d", ESPAL.getFreeHeap());
#endif

  input_setup();

  mqtt.begin();

  ocpp.begin(evse, lcd, eventLog, rfid);
  DBUGF("After ocpp.begin: %d", ESPAL.getFreeHeap());

  shaper.begin(evse);
  DBUGF("After shaper.begin: %d", ESPAL.getFreeHeap());

  tempThrottle.begin(evse);
  DBUGF("After tempThrottle.begin: %d", ESPAL.getFreeHeap());

  shelly_lnm.begin();
  DBUGF("After shelly_lnm.begin: %d", ESPAL.getFreeHeap());

  lcd.display(F("OpenEVSE WiFI"), 0, 0, 0, LCD_CLEAR_LINE);
  lcd.display(currentfirmware, 0, 1, 5 * 1000, LCD_CLEAR_LINE);

  start_mem = last_mem = ESPAL.getFreeHeap();

  // Arm the loop watchdog last. Arduino's loopTask only feeds it once per
  // loop() iteration and never during setup(), so arming it at the top (where
  // hardware_setup() used to) put a 5s panic timer over the whole of setup
  // with nothing resetting it. Anything slow in here -- LittleFS
  // format-on-corrupt, TSDB recovery, a stalled DNS lookup -- would panic and
  // reboot, then hit the same slow path again on the next boot.
  //
  // The trade-off is that a hang inside setup() is now unguarded. That is the
  // better failure: it stops at the hang where serial can show it, instead of
  // rebooting in a loop that looks identical to every other reset.
  enableLoopWDT();
} // end setup

// -------------------------------------------------------------------
// LOOP
// -------------------------------------------------------------------
void loop()
{
  Profile_Start(loop);

  Profile_Start(Mongoose);
  loop_wdt_mongoose_poll();
  Profile_End(Mongoose, 10);

  // Follow HTTP OTA redirects only after Mongoose.poll() has destroyed the
  // previous TLS connection, avoiding two simultaneous TLS contexts.
  http_update_loop();

  web_server_loop();
  diagnostics_loop();
  sd_card_loop();
  flash_migrate_loop();
#ifdef ENABLE_OTA
  ota_loop();
#endif
  rapiSender.loop();

#ifdef HEAP_DEBUG_INTEGRITY
  // Heap-corruption trap (openevse_s3_lcd_heapdebug env): walk every heap
  // and abort on the first bad block, so a corrupter dies within ~10 s of
  // its write instead of whenever the block is next reused.
  {
    static uint32_t last_check = 0;
    if(millis() - last_check >= 10000) {
      last_check = millis();
      if(!heap_caps_check_integrity_all(true)) {
        abort();
      }
    }
  }
#endif

  Profile_Start(MicroTask);
  MicroTask.update();
  Profile_End(MicroTask, 10);

  // NOTE: import_timers() was removed from the first-connect block; reviving it
  // would auto-import (and clear) the controller's delay timer into Charge
  // Manager rules — a deliberate decision for a separate change.  The clock
  // read (handleRapiRead) is now driven from EvseManager on boot-ready.

  if(net.isConnected())
  {
    if (vehicle_data_src == VEHICLE_DATA_SRC_TESLA) {
      teslaClient.loop();
    }

    if(emoncms_updated)
    {
      // Send the current state to check the config
      JsonDocument data;
      create_rapi_json(data);
      emoncms_publish(data);
      emoncms_updated = false;
    }
  } // end WiFi connected

  if(DEBUG_PORT.available()) {
    handle_serial();
  }

#ifdef ENABLE_DEBUG_MEMORY_MONITOR
  if ((millis() - Timer3) >= 2000) {
    uint32_t current = ESPAL.getFreeHeap();
    int32_t diff = (int32_t)(last_mem - current);
    if(diff != 0) {
      DEBUG.printf("%s: Free memory %u - diff %d %d\n", time_format_time(time(NULL)).c_str(), current, diff, start_mem - current);
      last_mem = current;
    }
    Timer3 = millis();
  }
#endif

  Profile_End(loop, 10);
} // end loop


void event_send(String &json)
{
  JsonDocument event;
  deserializeJson(event, json);
  event_send(event);
}

void event_send(JsonDocument &event)
{
  #ifdef ENABLE_DEBUG
  serializeJson(event, DEBUG_PORT);
  DBUGLN("");
  #endif
  web_server_event(event);
  yield();
  mqtt.publishData(event);
  yield();
}

void hardware_setup()
{
  debug_setup();
  // enableLoopWDT() deliberately moved to the end of setup() -- see there.
}

class SystemRestart : public MicroTasks::Alarm
{
  public:
    void Trigger()
    {
      DBUGLN("Restarting...");
#ifndef ENABLE_TSDB
      energyLogger.end();
#endif
      evse.saveEnergyMeter();
      net.wifiStop();
      ESPAL.reset();
    }
} systemRestartAlarm;

void restart_system()
{
  systemRestartAlarm.Set(1000, false);
}

void handle_serial()
{
  String line = DEBUG_PORT.readStringUntil('\n');
  int command_separator = line.indexOf(':');
  if(command_separator > 0)
  {
    String command = line.substring(0, command_separator);
    command.trim();
    String json = line.substring(command_separator + 1);
    json.trim();

    DBUGVAR(command);
    DBUGVAR(json);

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, json);
    if(error) {
      DEBUG_PORT.println("{\"code\":400,\"msg\":\"Could not parse JSON\"}");
      return;
    }

    if(command == "factory" || command == "config")
    {
      if(command.equals("factory") && config_factory_write_lock()) {
        DEBUG_PORT.println("{\"code\":423,\"msg\":\"Factory settings locked\"}");
        return;
      }

      bool factory = command == "factory";
      bool config_modified = config_deserialize(doc) || config_has_unsaved_changes(factory);
      if(config_modified) {
        if(!config_commit(factory)) {
          DEBUG_PORT.println("{\"code\":500,\"msg\":\"save failed\"}");
          return;
        }
        DBUGLN("Config updated");
      }
      DEBUG_PORT.printf("{\"code\":200,\"msg\":\"%s\"}\n", config_modified ? "done" : "no change");
    }
  }
}

// inspired from https://www.snad.cz/en/2018/12/21/uptime-and-esp8266/
uint64_t uptimeMillis()
{
    static uint32_t low32, high32;
    uint32_t new_low32 = millis();
    if (new_low32 < low32) high32++;
    low32 = new_low32;
    return (uint64_t) high32 << 32 | low32;
}

#ifdef EPOXY_DUINO

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
// Flag to indicate if command line processing should exit early
static bool cmdline_exit_requested = false;

// Early pass: parse only flags that must be applied before serial/network init
static void process_early_command_line();

/** Shift argument parameters to the left by one slot. */
static void shift(int& argc, const char* const*& argv) {
  argc--;
  argv++;
}

/** Return true if 2 strings are equal. */
static bool argEquals(const char* s, const char* t) {
  return strcmp(s, t) == 0;
}

static void process_early_command_line()
{
  for (int i = 1; i < epoxy_argc; i++) {
    const char* arg = epoxy_argv[i];
    if (argEquals(arg, "--rapi-serial") || argEquals(arg, "--rapi")) {
      if (i + 1 < epoxy_argc) {
        const char* path = epoxy_argv[i + 1];
        debug_set_rapi_path(path);
        fprintf(stderr, "Set RAPI serial path: %s\n", path);
        i++; // skip value
      } else {
        fprintf(stderr, "Error: --rapi-serial requires a path argument\n");
        cmdline_exit_requested = true;
        // Do not exit here; let later processing handle usage/exit
      }
    }
  }
}

/** Print usage. */
static void printUsage() {
  const char *lvgl_usage = "";
#if defined(ENABLE_SCREEN_LVGL_TFT)
  lvgl_usage =
    "  --dump-lvgl-screens DIR  Render sample LVGL UI screens into DIR as PPM files\n"
    "  --lvgl-display MODE      Select native LVGL display mode: headless or window\n";
#endif

  fprintf(
    stderr,
    "Usage: %s [--help|-h] [--rapi-serial PATH] [--set-config NAME=VALUE] [--] [args ...]\n"
    "Config options can be set with: --set-config NAME=VALUE\n"
    "  Examples:\n"
    "    --set-config www_http_port=8080\n"
    "    --set-config www_https_port=8443\n"
    "    --set-config hostname=my-openevse\n"
    "    --set-config mqtt_server=192.168.1.100\n"
    "    --set-config mqtt_port=1883\n"
    "Runtime options (EPOXY_DUINO native build):\n"
    "  --rapi-serial PATH   Set PTY/serial path for RAPI (e.g., /dev/pts/5)\n"
    "Environment variables:\n"
    "  OPENEVSE_CHIP_ID     Set unique chip ID (hex, e.g. 0xAABBCCDDEEFF) for\n"
    "                       multi-instance testing. Affects default hostname and\n"
    "                       mDNS device ID.\n",
    epoxy_argv[0]
  );
}

/**
 * Parse command line flags.
 * Returns the index of the first argument after the flags.
 */
static int parseFlags(int argc, const char* const* argv) {
  int argc_original = argc;
  shift(argc, argv); // skip the name of the program at argv[0]

  while (argc > 0) {
    if (argEquals(argv[0], "--rapi-serial") || argEquals(argv[0], "--rapi")) {
      shift(argc, argv);
      if (argc == 0) {
        fprintf(stderr, "Error: --rapi-serial requires a path argument\n");
        cmdline_exit_requested = true;
        return argc_original - argc;
      }
      const char* path = argv[0];
      // Set the RAPI PTY path before Serial begin()
      debug_set_rapi_path(path);
      fprintf(stderr, "Set RAPI serial path: %s\n", path);
    }
    else if (argEquals(argv[0], "--set-config")) {
      shift(argc, argv);
      if (argc == 0) {
        fprintf(stderr, "Error: --set-config requires an argument\n");
        cmdline_exit_requested = true;
        return argc_original - argc;
      }

      const char* config_pair = argv[0];
      const char* equals_pos = strchr(config_pair, '=');

      if (equals_pos == nullptr) {
        fprintf(stderr, "Error: --set-config argument must be in format NAME=VALUE\n");
        cmdline_exit_requested = true;
        return argc_original - argc;
      }

      // Extract name and value
      size_t name_len = equals_pos - config_pair;
      char name[64];
      if (name_len >= sizeof(name)) {
        fprintf(stderr, "Error: --set-config option name too long\n");
        cmdline_exit_requested = true;
        return argc_original - argc;
      }
      memcpy(name, config_pair, name_len);
      name[name_len] = '\0';

      const char* value = equals_pos + 1;

      // Set the config value
      if (!config_set_opt_string(name, value)) {
        fprintf(stderr, "Config option '%s' not applied (unknown key or value unchanged)\n", name);
      } else {
        fprintf(stderr, "Set config: %s = %s\n", name, value);
      }
    }
#if defined(ENABLE_SCREEN_LVGL_TFT)
    else if (argEquals(argv[0], "--dump-lvgl-screens")) {
      shift(argc, argv);
      if (argc == 0) {
        fprintf(stderr, "Error: --dump-lvgl-screens requires a directory argument\n");
        cmdline_exit_requested = true;
        return argc_original - argc;
      }

      lvgl_capture_dir = argv[0];
    }
    else if (argEquals(argv[0], "--lvgl-display")) {
      shift(argc, argv);
      if (argc == 0) {
        fprintf(stderr, "Error: --lvgl-display requires a mode argument\n");
        cmdline_exit_requested = true;
        return argc_original - argc;
      }

      if (argEquals(argv[0], "headless")) {
        lvgl_panel_set_display_mode(LVGL_PANEL_DISPLAY_HEADLESS);
      }
      else if (argEquals(argv[0], "window")) {
        lvgl_panel_set_display_mode(LVGL_PANEL_DISPLAY_WINDOW);
      }
      else {
        fprintf(stderr, "Error: unsupported LVGL display mode '%s' (expected headless or window)\n", argv[0]);
        cmdline_exit_requested = true;
        return argc_original - argc;
      }
    }
#endif
    else if (argEquals(argv[0], "--")) {
      shift(argc, argv);
      break;
    }
    else if (argEquals(argv[0], "--help") || argEquals(argv[0], "-h")) {
      printUsage();
      exit(0);
    }
    else if (argv[0][0] == '-') {
      fprintf(stderr, "Unknown flag '%s'\n", argv[0]);
      printUsage();
      cmdline_exit_requested = true;
      return argc_original - argc;
    }
    else {
      break;
    }
    shift(argc, argv);
  }

  return argc_original - argc;
}

static void process_command_line()
{
  parseFlags(epoxy_argc, epoxy_argv);
  if (cmdline_exit_requested) {
    // Exit early if there was a command line error
    exit(1);
  }
}

#endif
