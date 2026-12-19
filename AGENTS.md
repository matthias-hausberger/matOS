# Repository Agent Guidelines

## UI & Copy Language
- **Strict English-only UI:** All user-facing text in MatOS Studio, MatOS Companion, Stick Firmware UI, and server status/log/error messages shown in the UI **MUST be in English**. Never write German (or any other non-English language) in UI components, tooltips, banners, logs, or firmware screens.

## Hardware Constraints (M5StickS3 / K150)
- **AW8737 Speaker Amplifier + 250 mAh LiPo Battery:** On battery power (without USB-C), keep ES8311 DAC volume moderate (e.g., `<= 0x9C`) and tone/voice amplitude scaled down so peak current draw does not trigger an ESP32-S3 brownout reset. M5PM1 GPIO3 (`PYG3`, `reg 0x16` func=00, `reg 0x13` bit 3=0 push-pull, `reg 0x10` bit 3=1 output, `reg 0x11` bit 3=1 high) controls AW8737 enable.
- **Full-Duplex I2S (`I2S_NUM_1`):** TX owns the shared BCLK/WS/MCLK clock tree on ESP32-S3; always enable/disable TX and RX together whenever mic or speaker is active.
- **USB-C Flashing:** Default USB-C updates must preserve the NVS partition (`0x9000..0xf000`) so Wi-Fi, Studio pairing, and API keys survive flashing. Only erase NVS when the user explicitly opts into resetting to default settings.
- **No Secrets in Git:** Never commit API keys, Wi-Fi credentials, or `device_config.json` / `secrets.defaults` into the repository.

## Versioning
- **Bump the patch version on every firmware change:** `MATOS_VERSION` in `firmware/matos/main/main.c` and `companion_version` in `studio/src/companion/compat.json`, so the user can see on the Stick that the newest build is installed. `compat.json` is the single source of truth for the Companion version and the supported firmware range (`min_fw`/`max_fw`); the local server reads it too. Raise `max_fw` when the Companion supports a newer firmware.
- **Releases:** a `vX.Y.Z` tag must equal `MATOS_VERSION`; `.github/workflows/release.yml` publishes `MatOS-m5sticks3.bin`, `MatOS-m5sticks3-ota.bin` and `manifest.json`.

## Stick UX Standard (all list/settings screens)
- **M5 short** = next item, **Side short** = previous item, **M5 long** = change/apply/open, **Side long** = leave/back.
- Footer hints use `Next/<long action>` on the left and `Prev/Back` on the right.

## Settings Persistence
- **Persist every setting:** All settings of every tool/app (Stick, Companion, Studio) MUST survive reboot and power-off. Do not keep settings in RAM only. Save on every change and load at init.
  - **Stick:** NVS + JSON via `matos_config.c`.
  - **Web Companion:** its own settings (pairing tokens, preferences) in the browser's `localStorage`; device settings live on the stick.
  - **Local server:** `server/config_store.py` only backs local development (build defaults, emulator, LAN Wi-Fi sticks).

## Companion Web App (Cloudflare)
- **Static assets only:** the Worker `esp32-matos-companion` (`wrangler.jsonc`) has no `main` script. Never add Worker code, server functions or APIs; everything runs client-side.
- **Device I/O only in the browser:** Bluetooth LE via Web Bluetooth, USB-C via Web Serial (esptool-js), in the web build and in local development alike. The Python server must not talk to sticks over BLE or USB.
- **Wi-Fi/LAN features only via the local server** (LAN discovery/pairing, Wi-Fi config push, LAN OTA, Wi-Fi push-to-talk) and the Wispr Flow hotkey; the web build shows them as disabled ("Only available in local development").
- **Firmware files** are copied from GitHub releases into `dist/companion/firmware/` at build time (`scripts/fetch-firmware.mjs`), because GitHub release downloads have no CORS headers. The stick itself downloads straight from GitHub.
- **Secrets:** CI only uses `CLOUDFLARE_API_TOKEN` and `CLOUDFLARE_ACCOUNT_ID` (plus the built-in `GITHUB_TOKEN`).

## Memory Placement (ESP32-S3: internal RAM vs. PSRAM)
- **Flash writes disable the cache, so PSRAM is unreachable meanwhile.** A task whose stack lives in PSRAM must never write flash itself (NVS, OTA, partitions) — it asserts and reboots. `matos_config_save` / `matos_config_nv_set_*` are safe from any task (they hop to an internal-stack task); raw `nvs_*`, `esp_ota_*`, `esp_partition_*` writes are not.
- **Create tasks with `matos_task_start_psram()` (`matos_task.h`)** for workers that never write flash. Tasks that write flash directly (OTA install) use a static internal stack in `.bss`.
- **Internal RAM only:** ISR code/data, DMA buffers (LCD framebuffer, I2S), Wi-Fi/BLE controller memory, stacks of flash-writing tasks.
- **PSRAM preferred:** HTTP/TLS buffers (`MBEDTLS_EXTERNAL_MEM_ALLOC`), audio staging, OTA staging, large scratch buffers.
- Never assume internal RAM is contiguous: it is fragmented (see `int_max` in the `PWR`/`HEAP` logs); persistent workers beat per-request task creation.
