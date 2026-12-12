# RFID

With an NFC reader fitted (PN532 on I2C, or MFRC522/RC522 or NXP CLRC663 on
SPI), the charger can require a card/tag scan before it will charge — useful for
shared driveways, workplaces, and multi-tenant parking.

## Supported readers and builds

| Build | Readers |
|---|---|
| `openevse_wifi_v1_16mb` | **All three**, chosen at runtime (see below) |
| `openevse_wifi_v1` (4 MB) | PN532 |
| `openevse_wifi_v1_rc522` (4 MB) | RC522 |
| any env + `-D ENABLE_CLRC663` | CLRC663 |

The SPI readers use the RFID header on the VSPI pins: **SCK = IO18, MISO = IO19,
MOSI = IO23, chip-select (NSS / SDA) = IO5**; RC522 reset is IO4 (so it doesn't
share GPIO22, I2C SCL / MCP9808). These are the defaults whenever an env doesn't
set the `CLRC663_*` / `RC522_*` pin flags. The CLRC663's PDOWN pin is optional
(`-D CLRC663_PDOWN_PIN=<gpio>`); most breakouts pull it low.

The CLRC663 driver reads the UID of any ISO/IEC 14443A card or tag (MIFARE
Classic / Ultralight / DESFire, NTAG, phone wallets that emulate one). UIDs are
formatted the same way on every reader, so tags registered on one reader keep
working after a swap to another.

### Choosing the reader (16 MB builds)

Settings → RFID → **Reader hardware** lists *Auto-detect* plus every driver in
the build (config `rfid_type`; the list comes from `rfid_types` in `/config`).

- **Auto-detect** (default) probes PN532 (I2C), then CLRC663, then RC522 at boot
  and uses the first one that answers. If none does, it tries again every 2 s,
  five attempts in all (about 10 s after boot), and then stops. Detection runs
  whether or not RFID is enabled, so the page can show the fitted reader before
  you switch it on; switching RFID on does not detect again.
  Once a reader is found it is kept until reboot or a change of setting.
- A scheduled RFID window that starts during that boot window is enforced
  (a badge is required) rather than skipped, since the reader may still be
  found. If detection then finds nothing, the window stays locked and the
  status shows a reader failure until it ends.
- **Readers are not hot-pluggable.** Fit or connect the reader with the unit
  powered off; a reader connected after boot is not picked up until a reboot
  (or a change of the *Reader hardware* setting, which starts a new detection
  pass).
- Picking a specific reader skips detection; if it isn't answering, the status
  shows a reader failure and the driver keeps retrying.

`/status` reports the driver in use as `rfid_reader_type`, and the RFID page
shows it on the reader badge.

## Reader health

The SPI readers' version register is checked independently of card detection.
Polling is spaced by 250 ms; three invalid version reads indicate a lost reader,
and failed initialization is retried after 5 seconds. Verify these timings and
reader recovery with real hardware before production deployment.

![RFID settings](screenshots/settings-rfid-dark-desktop.png)

- Enable RFID under Settings → RFID, then **scan a new card** to register it;
  stored tags can be named (backed by the device's `/rfid/users` endpoint) so
  [History](history.md) shows who charged.
- With RFID enabled, the charger stays locked until a registered tag is
  presented; the session is attributed to that tag.
- RFID authorisation acts above manual control but below OCPP in the
  [claim priority order](../developer/architecture.md#evsemanager-and-the-clientpriority-system) —
  a CSMS can still supervise an RFID-enabled charger.
