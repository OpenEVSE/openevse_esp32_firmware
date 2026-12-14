# Firmware update

![Firmware settings](screenshots/settings-firmware-dark-desktop.png)

The Firmware page shows the versions of everything in the box — the EVSE
controller firmware, this WiFi gateway firmware, and the web UI.

## Via the web UI (recommended)

Settings → Firmware can check GitHub for the latest release and update
over-the-air, or accept an uploaded `.bin` release file. Releases are
published at
[github.com/OpenEVSE/openevse_esp32_firmware/releases](https://github.com/OpenEVSE/openevse_esp32_firmware/releases).

> Be sure to pick the correct `.bin` for your hardware (e.g.
> `openevse_wifi_v1.bin` for the standard OpenEVSE WiFi module,
> `olimex_esp32-gateway-e.bin` for the wired-Ethernet gateway).
> The page shows the build this station runs ("Device Build Environment");
> the file to upload is that name plus `.bin`.

Every image is named after the build it was made for, both on the releases
page and inside the zip of a CI build artifact. When you choose a file, the
page compares its name with the running build:

- **Names match**: the page says so and installs as normal.
- **Names differ**: the page warns that the hardware (display,
  communications, LEDs, etc.) may not work as expected and turns **Install
  firmware** red. Clicking it opens a last "Install a different build?"
  dialog, where you can install anyway or cancel. A generic `firmware.bin`
  (a local build, or a CI artifact from before images were named) also gets
  the warning, because its name says nothing about the board it is for.

- **A support file** (`bootloader.bin`, `partitions.bin`,
  `ota_data_initial.bin`, `boot_app0.bin`): these come in the same zip but
  are not firmware; they are only written over USB (see below). The page
  says so and **Install firmware** stays disabled.

A browser's copy suffix (`openevse_wifi_v1 (1).bin`) is ignored. The check
reads only the file name, so a renamed file can still pass it.

If the web interface won't load, the same upload works from the command line:

```bash
curl -F 'file=@firmware.bin' http://<IP-ADDRESS>/update && echo
```

## Via network OTA (developers)

```bash
platformio run -t upload --upload-port <IP-ADDRESS>
```

## Via USB serial

Using a [USB-to-serial programmer](https://shop.openenergymonitor.com/programmer-usb-to-serial-uart/)
and [esptool](https://github.com/espressif/esptool). Flashing a factory-fresh
ESP32 needs the bootloader and partition table once:

```bash
esptool.py --baud 921600 --before default_reset --after hard_reset write_flash -z \
  --flash_mode dio --flash_freq 40m --flash_size detect \
  0x1000 bootloader.bin 0x8000 partitions.bin 0x10000 firmware.bin
```

Subsequent uploads only need the firmware:

```bash
esptool.py --baud 921600 --before default_reset --after hard_reset write_flash -z \
  --flash_mode dio --flash_freq 40m --flash_size detect 0x10000 firmware.bin
```

Notes: Huzzah ESP32 boards may need BOOT held while pressing RESET to enter
the bootloader; use 115200 baud for the ESP32 Ethernet gateway. The
[NodeMCU PyFlasher](https://github.com/marcelstoer/nodemcu-pyflasher) GUI is an
alternative with Windows/Mac executables. If the unit reboot-loops after an
update, see [Troubleshooting](troubleshooting.md).
