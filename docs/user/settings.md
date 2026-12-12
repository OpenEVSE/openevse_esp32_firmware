# Settings reference

The Settings hub groups every configuration page into four sections; pages
that need particular hardware (e.g. the TFT display) only appear when that
hardware is present.

![Settings hub](screenshots/settings-dark-desktop.png)

## Connectivity

- **[Network](screenshots/settings-network-dark-desktop.png)** — WiFi
  scan/join, access-point fallback, hostname, wired Ethernet on supported
  boards. See [Getting started](getting-started.md). While the charger has no
  WiFi network and is running its own setup hotspot, an idle charger prompts
  for setup: the TFT shows a QR code for joining the hotspot and the status
  LEDs blink. Plugging in a vehicle, or a fault, brings back the normal
  charging or fault screen and LED colours, and the prompt returns when the
  vehicle is unplugged. For a charger that will never have WiFi, the **Setup
  prompt** switch in the access-point section (`wifi_setup_prompt`, on by
  default) turns both off; the hotspot itself stays available.
- **[HTTP](screenshots/settings-http-dark-desktop.png)** — web access:
  admin username/password (strongly recommended — HTTP auth then protects
  every request including the input APIs), TLS certificate selection, UI
  language (English, Spanish, French, Hungarian), and the temperature unit
  (`temp_unit`, Celsius or Fahrenheit) applied across the web UI and the
  on-device display.
- **[MQTT](screenshots/settings-mqtt-dark-desktop.png)** — broker, credentials,
  base topic. See [Integrations](integrations.md).
- **[OCPP](screenshots/settings-ocpp-dark-desktop.png)** — see [OCPP](ocpp.md).

## Charger

- **[Charger](screenshots/settings-evse-dark-desktop.png)** — service level,
  maximum current, LCD/LED options, button behaviour, three-phase mode
  (`is_threephase`). Two related keys in `/config` have no control of their
  own: `charge_mode` is the divert mode, the string `"fast"` (Normal) or
  `"eco"`, which the [divert](solar-divert.md) mode is restored from at boot,
  and `factory_write_lock` is set by the firmware once the factory settings
  have been written, to stop them being overwritten.
- **[Safety](screenshots/settings-safety-dark-desktop.png)** — see
  [Safety](safety.md).
- **Time & Date** <a id="time--date"></a>
  ([screenshot](screenshots/settings-time-dark-desktop.png)) — SNTP time sync,
  timezone (POSIX rules, DST handled automatically), manual sync. Schedules
  depend on this being right. If the DHCP server hands out an NTP server
  (option 42) it is used in preference to the configured one — handy on
  isolated networks — falling back to the configured host if it stops
  answering; the page shows which server is in use. Turn off *Use NTP
  server from DHCP* to always use the configured host.
- **[RFID](screenshots/settings-rfid-dark-desktop.png)** — see [RFID](rfid.md).
- **[Vehicle](screenshots/settings-vehicle-dark-desktop.png)** — see
  [Vehicle](vehicle.md).

## Energy

- **[Self-production](screenshots/settings-solar-dark-desktop.png)** — see
  [Solar divert](solar-divert.md).
- **[Load Shaper](screenshots/settings-shaper-dark-desktop.png)** — see
  [Load shaper](load-shaper.md).
- **Load Sharing** (Labs; shown once *Enable Labs features* is on under
  Terminal) — see [Load sharing](load-sharing.md).
- **[EmonCMS](screenshots/settings-emoncms-dark-desktop.png)** — see
  [Integrations](integrations.md).

## System

- **[Firmware](screenshots/settings-firmware-dark-desktop.png)** — see
  [Firmware update](firmware-update.md).
- **[Certificates](screenshots/settings-certificates-dark-desktop.png)** —
  upload/manage TLS certificates used for MQTTS and HTTPS connections to your
  broker and servers.
- **[Developer Tools](screenshots/settings-terminal-dark-desktop.png)** — a
  live RAPI terminal to the controller and the gateway debug console. RAPI
  command reference: [rapi.md](../rapi.md). Its **OpenEVSE Labs** switch
  (`labs_enabled`, off by default) reveals in-development features — Load
  Sharing, RFID tag names, and heap fragmentation probes — and lists them with
  links once on. It is stored on the charger, so it applies to every browser.
- **Installer Tools** (`/settings/installer`) — password-protected
  commissioning controls: the one-time hardware maximum current, the safety
  check switches, and the installer password. See
  [Installer tools](installer-tools.md).
- **[Display](screenshots/settings-display-dark-desktop.png)** — theme,
  brightness, and sleep timeout for the on-device TFT touchscreen (only shown
  on TFT-equipped hardware). The status LEDs can also go dark while the
  screen is asleep (`tft_standby_leds_off`, off by default); anything that
  wakes the screen lights them again. On chargers with the 2-line character LCD
  instead: the backlight type (RGB, or monochrome for a JuiceBox v2
  conversion), clock format (`lcd_12h_clock`, on by default so the Time,
  Start, and Stop lines stay 12-hour; turn it off for 24-hour), and the
  same idle timeout, which switches the LCD backlight
  off; it stays lit while charging or in a fault, and any state change or
  button press lights it again. "Never" keeps it always on.
- **[About](screenshots/settings-about-dark-desktop.png)** — versions, device
  info, and diagnostics.
