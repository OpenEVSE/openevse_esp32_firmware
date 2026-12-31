# espressif32 9.0.0 platform update (16MB / "core-3" boards)

PR #1431 bumps `platform_core3` in `platformio.ini` from `espressif32@8.0.0`
to `espressif32@9.0.0`. Dependabot raised it as a one-line bump, but the 9.0.0
platform changes the framework underneath the 16MB boards by two major
versions. This page records what changed, what had to be fixed for the builds
to pass, and what still needs doing.

## What the platform bump changes

| | espressif32 8.0.0 | espressif32 9.0.0 |
|---|---|---|
| Arduino-ESP32 | 3.3.12 | **4.0.0** |
| ESP-IDF | 5.5.5 | **6.1.1** |
| mbedTLS | 3.x | **4.1.1** (crypto split out into TF-PSA-Crypto) |
| Toolchain | GCC 14 | **GCC 15** |

Release notes: [platform 9.0.0](https://github.com/platformio/platform-espressif32/releases/tag/v9.0.0),
[Arduino-ESP32 4.0.0](https://github.com/espressif/arduino-esp32/releases/tag/4.0.0),
[ESP-IDF 6.1.1](https://github.com/espressif/esp-idf/releases/tag/v6.1.1).

Envs affected: everything on `${common.platform_core3}`, which is all of the
hybrid `framework = arduino, espidf` builds:

- `openevse_wifi_v1_16mb`
- `openevse_wifi_tft_v1`, `openevse_wifi_tft_v1_dev`
- `openevse_s3_lcd`, `openevse_s3_lcd_dev` (and `openevse_s3_lcd_heapdebug`,
  which extends `_dev`)

The 4MB boards stay on `espressif32@7.1.3` (Arduino 2.x) and are not affected.

"core-3" is now a historical name for these envs. The variable
`platform_core3`, the `scripts/pio` routing and the `~/.platformio-core3` CI
cache keep that name; renaming them is not part of this change.

## Why the build failed

On the unmodified bump, all five core-3 envs failed in CI and every 4MB env
passed. A failed compile stops at the first errors, so the causes surfaced in
two rounds.

### 1. mbedTLS 4 removed the RNG parameters again

mbedTLS 3 added `f_rng`/`p_rng` parameters to several functions; mbedTLS 4
takes randomness from PSA and removed them again.

- `src/certificate_validator_mbedtls.cpp`: `mbedtls_pk_parse_key()` takes 5
  arguments, not 7.
- `src/self_signed_cert.cpp`: `mbedtls_x509write_crt_pem()` takes 3 arguments,
  not 5.

### 2. mbedTLS 4 has no public ECP API

`mbedtls_ecp_gen_key()` and `mbedtls_pk_ec()` no longer exist (there is no
public `ecp.h`, `ctr_drbg.h` or `entropy.h`). `self_signed_cert.cpp` used them
to generate the P-256 key for the device's self-signed HTTPS certificate.

### 3. ESP-IDF 6.1 turns off X.509 certificate writing by default

IDF 6.1 adds `CONFIG_MBEDTLS_X509_CREATE_C`, default **n**, and makes
`CONFIG_MBEDTLS_X509_CRT_WRITE_C` depend on it. With it off, every
`mbedtls_x509write_crt_*` function is undeclared (the struct type is still
declared, which makes the error look odd). Under IDF 5.5 certificate writing was
simply on.

### 4. GCC 15 makes `-Woverloaded-virtual` an error on ESP32

The hybrid build compiles our sources with ESP-IDF's `-Werror=all`. GCC 15
reports `-Werror=overloaded-virtual=` on ArduinoMongoose's
`onError`/`onClose`/`onConnect`/`onOpen` setters, which hide the
`MongooseSocket` virtuals of the same name. This was already seen on S3, which
is why `openevse_s3_lcd` carried `-Wno-overloaded-virtual`; with 9.0.0 the
ESP32 envs hit it too. It is a library style issue, not a bug.

### 5. ESP-IDF 6.1.1 bug with EC J-PAKE and dynamic TLS buffers

Only the envs that use the `sdkconfig.defaults.tls` overlay
(`openevse_wifi_tft_v1*`, `openevse_s3_lcd*`) hit this one.
That overlay turns on `CONFIG_MBEDTLS_DYNAMIC_BUFFER`, which compiles IDF's
`components/mbedtls/port/dynamic/esp_ssl_tls.c`. When
`MBEDTLS_KEY_EXCHANGE_ECJPAKE_ENABLED` is set, that file still uses the
mbedTLS 3 field `handshake->ecjpake_ctx`:

```
esp_ssl_tls.c:96: error: 'mbedtls_ssl_handshake_params' has no member named
'ecjpake_ctx'; did you mean 'psa_pake_ctx'?
```

This is an ESP-IDF bug. Our seeds only had EC J-PAKE on because they were taken
from Arduino's prebuilt sdkconfig; IDF's own default is off.

## Changes made in PR #1431

| Change | Files |
|---|---|
| `#if MBEDTLS_VERSION_NUMBER` guards for the 4.x signatures of `mbedtls_pk_parse_key()` and `mbedtls_x509write_crt_pem()`. The mbedTLS 2.x and 3.x paths are unchanged. | `src/certificate_validator_mbedtls.cpp`, `src/self_signed_cert.cpp` |
| On mbedTLS 4, generate the certificate key with `psa_generate_key()` (P-256, exportable) and copy it into the `mbedtls_pk_context` with `mbedtls_pk_copy_from_psa()`. The copy is independent of the PSA key and drops its policy, so the PSA key is destroyed straight away. ESP-IDF 6.1 already calls `psa_crypto_init()` at boot (`esp_psa_crypto_init.c`); the code calls it again, which is a no-op. | `src/self_signed_cert.cpp` |
| `CONFIG_MBEDTLS_X509_CREATE_C=y` and `CONFIG_MBEDTLS_X509_CRT_WRITE_C=y`. IDF 5.5 does not know `X509_CREATE_C` and ignores it. | `sdkconfig.defaults`, `sdkconfig.defaults.esp32s3` |
| EC J-PAKE off (`CONFIG_MBEDTLS_ECJPAKE_C`, `CONFIG_MBEDTLS_KEY_EXCHANGE_ECJPAKE`). Its ciphersuites are used for Thread/Matter commissioning; no server or broker this firmware connects to offers them. | `sdkconfig.defaults`, `sdkconfig.defaults.esp32s3` |
| `-Wno-overloaded-virtual` added to the `openevse_wifi_v1_16mb` and `openevse_wifi_tft_v1*` flag lists, matching S3. | `platformio.ini` |
| Version references in comments and docs updated from 8.0.0 / IDF 5.5 to 9.0.0 / IDF 6.1. | `platformio.ini`, `scripts/pio`, `.github/workflows/build.yaml`, `docs/developer/building.md` |

Things checked and found not to need changes:

- Mongoose TLS: `MG_TLS=MG_TLS_BUILTIN`, so Mongoose uses its own TLS stack, not
  mbedTLS. Its mbedTLS backend already handles mbedTLS 4 in any case.
  `src/mongoose_rng.cpp` only defines `mg_ssl_if_mbed_random()` and still
  compiles.
- `src/psram.cpp`: `mbedtls_platform_set_calloc_free()` still exists in
  TF-PSA-Crypto.
- `src/flash_migrate.cpp` uses the removed `mbedtls_sha256_*_ret()` functions,
  but `ENABLE_FLASH_MIGRATE` is only set on 4MB envs, so it is not compiled on
  core-3. If it is ever enabled on a core-3 env it will need the PSA hash API.

### Results

CI on PR #1431 after these changes: all 5 core-3 envs and every 4MB env build.
`openevse_wifi_v1_16mb` was also built locally on Windows.

Flash use from the CI flash-size report (change against master on 8.0.0):

| Env | Image | App partition used | Change |
|---|---:|---:|---:|
| `openevse_wifi_v1_16mb` | 2,101,335 B | 32.1% | +57,372 B |
| `openevse_wifi_tft_v1` | 2,512,155 B | 38.3% | +50,836 B |
| `openevse_wifi_tft_v1_dev` | 2,808,422 B | 42.9% | +66,925 B |
| `openevse_s3_lcd` | 2,675,391 B | 40.8% | +65,216 B |
| `openevse_s3_lcd_dev` | 3,016,539 B | 46.0% | +86,422 B |

About 1 percentage point of the 6.25 MB app slot per env, with plenty of room
left.

## Still needed

### Before merging

1. **Test on a 16MB board and an S3 board.** The builds compile and link;
   nothing has run on hardware. This is a new major version of both Arduino and
   ESP-IDF, so at minimum check boot, WiFi, the web UI, MQTT, RAPI to the
   controller, OTA, and the TFT/LCD on the display boards.
2. **HTTPS self-signed certificate.** Key generation now goes through PSA. On a
   board with no stored certificate, enable HTTPS and confirm a certificate is
   generated, the browser connects, and `validatePrivateKey()` accepts the key
   (for example by uploading the generated pair back through the certificate
   settings).

### Follow-ups

3. **Signed OTA on Arduino 4.0.** `src/ota_signing.cpp` (`UpdaterRSAVerifier`,
   `Update.installSignature()`) only compiles with
   `-DUPDATE_SIGN -DREQUIRE_SIGNED_OTA`, which CI adds only when the
   `OTA_SIGNING_KEY` secret exists. That secret is not set, so PR CI never
   builds this path and merging does not affect release builds.
   It was built locally with those flags for this change:
   `openevse_wifi_v1_16mb` compiles and links on Arduino 4.0.0
   (`Updater_Signing.h` is still shipped), and the verifier adds 6,888 bytes.
   What has not been tested is verifying a signed image on a device. Do that
   before adding the `OTA_SIGNING_KEY` secret.
4. **Re-seed the sdkconfig files against ESP-IDF 6.1.1.**
   `sdkconfig.defaults` and `sdkconfig.defaults.esp32s3` are still IDF 5.5.5
   configurations (taken from Arduino 3.3.11's prebuilt libs), and their header
   comments say so. IDF silently drops any symbol that no longer exists, so
   options that were renamed or removed in IDF 6.x quietly stop applying.
   The two problems above (`X509_CREATE_C`, EC J-PAKE) were the ones that broke
   the build; others may change behaviour without an error. To find them, build
   each env, then compare every `CONFIG_*` line in the seed with the generated
   `sdkconfig.<env>`: a seed setting that is missing or different in the
   generated file did not apply. Pay most attention to the TLS overlay
   (`sdkconfig.defaults.tls`: dynamic buffers, memory placement) and the S3
   PSRAM settings (`sdkconfig.defaults.s3lcd`).
5. **Arduino 4.0 runtime changes.** Compiling proves the APIs exist, not that
   they behave the same. Read the Arduino-ESP32 4.0.0 migration notes for the
   network, WiFi and Ethernet event changes and the Bluetooth refactor, and
   check them against `net_manager.cpp` and the Ethernet boards.

## Building locally

- **Use a separate PlatformIO core directory for 9.0.0**, for example
  `PLATFORMIO_CORE_DIR=~/.epio9`, so it does not replace the 8.0.0 packages in
  your normal core directory. The 9.0.0 platform with ESP-IDF 6.1.1 takes
  about 7 GB.
- **The first build of each env compiles ESP-IDF from source** and took about
  20 minutes on Windows; later builds reuse it.
- **After editing any `sdkconfig.defaults*` seed, delete the generated
  `sdkconfig.<env>`** (or run `pio run -t fullclean`). The generated file wins,
  and the edit otherwise does nothing.
- **Windows:** ESP-IDF build paths exceed 260 characters. Building works with
  `LongPathsEnabled=1`, but `git worktree remove` cannot delete the output; use
  `cmd /c rd /s /q "\\?\<full path>"`. Until #1434 is merged, Windows builds also
  fail on the `-D ARDUINOJSON_DEPRECATED\\(msg\\)=` flag; see that PR.
