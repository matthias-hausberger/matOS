<h1 align="center">MatOS</h1>

<p align="center">
  A pocket operating system for the <a href="https://docs.m5stack.com/en/core/StickS3"><b>M5Stack M5StickS3</b></a>.<br>
  It includes a virtual pet, time tracking, weather, push-to-talk, a walkie-talkie and games, and you set it up from your browser.
</p>

<p align="center">
  <a href="https://matoscompanion.mattxp.com"><b>Open the Companion</b></a> ·
  <a href="https://github.com/matthias-hausberger/matOS/releases/latest">Latest release</a> ·
  <a href="#local-development">Local development</a>
</p>

<p align="center">
  <img src="docs/images/stick-apps.webp" alt="MatOS on the M5StickS3: home screen, Matty at home, Matty in space, Weather, Horizon, Brick Tilt and Pomodoro" width="100%">
</p>

MatOS replaces the stock firmware of the M5StickS3 with a set of small apps that you control with the stick's two buttons and by tilting it. You install it, pair it and configure it with the **MatOS Companion**. The Companion is a web app that talks to the stick over USB-C and Bluetooth, so you don't need to install any software.

## What you need

- **An [M5StickS3](https://docs.m5stack.com/en/core/StickS3)** (M5Stack SKU K150: ESP32-S3 with 8 MB flash and 8 MB PSRAM, 1.14" display, microphone, speaker and IMU). You can buy it in the [M5Stack store](https://shop.m5stack.com).
- **A USB-C data cable** for the first install.
- **Chrome or Edge on a desktop computer** (Windows, macOS or Linux). The Companion uses Web Serial and Web Bluetooth, and other browsers can't use them. You only need Bluetooth if you want to connect without the cable.
- Optional:
  - A 2.4 GHz Wi-Fi network for weather, Clockify and updates straight from GitHub.
  - A [Clockify](https://clockify.me) account.
  - [Wispr Flow](https://wisprflow.ai) on macOS (only with [local development](#web-app-or-local-development)).

## Features

### Apps on the stick

| App | What it does |
| --- | --- |
| **Matty on a Stick** | Matty is a virtual pet that lives in a bottle. Matty reacts to tilting, shaking and treats, follows the time of day from sunrise to night, drinks coffee, builds things and goes diving, and has surprise events and mini games. Works fully offline. |
| **Clockify** | One-button time tracking. Start and stop your Clockify timer from the stick, optionally by turning it. |
| **Weather** | Current conditions and the forecast for your city, from [Open-Meteo](https://open-meteo.com) (no API key needed). |
| **Push-to-Talk** | Hold the M5 button to stream the microphone to your computer over Bluetooth or Wi-Fi. |
| **Horizon** | A 3D level with compass, gyroscope and acceleration views from the built-in IMU. |
| **Walkie-Talkie** | Sends voice and call beeps from stick to stick over ESP-NOW on 8 channels, with no router. The Companion can talk on the channel through a stick that is connected over Bluetooth. |
| **Games** | Three tilt-controlled mini games: Tilt Marble, Gyro Dodge and Brick Tilt. |
| **Pomodoro** | A focus timer that you control by turning the stick. On its side means work, and flat or upright means break. |

You can turn each app on or off and change their order. Settings are kept when the stick reboots and when you update it.

### Companion

- **Install MatOS on a brand-new stick** over USB-C with one click. You don't need drivers or tools.
- **Pair** a stick over USB-C, or over Bluetooth with a 4-digit PIN from the stick.
- **Update** over USB-C or Bluetooth from the stable, beta or alpha channel. USB-C updates keep the stick's settings, unless you choose to reset them.
- **Configure everything**: which apps are shown and in what order, Matty, screen timeouts, Wi-Fi networks, Clockify, the weather location and voice settings.
- **Use the live tools**: a live waveform and the latest push-to-talk recording, the walkie-talkie from your computer, and the weather card.
- **Manage several sticks** in one browser. The Companion keeps its pairing tokens in that browser's local storage.

<p align="center">
  <img src="docs/images/companion-tools.webp" alt="MatOS Companion with the Clockify, Weather, Push-to-Talk and Walkie-Talkie cards" width="900">
</p>

### Studio (local development)

- **Visual emulator**: runs the real MatOS firmware in Espressif's [esp-emulator](https://github.com/espressif/esp-emulator). It shows a flat or 3D M5StickS3 with clickable buttons and keyboard shortcuts, and lets you tilt and shake the stick. It also simulates the IMU, temperature, battery, USB power, infrared, Wi-Fi and Bluetooth.
- **Serial monitor** for the emulated stick.
- **Local firmware builds** with ESP-IDF, with a one-click **Rebuild**.
- **Firmware hub**: run other StickS3 firmwares (M5Launcher, Bruce) or any `.bin` / `.elf` file in the emulator, or flash them over USB-C.
- **The Companion with every feature**, including the Wi-Fi features below.

<p align="center">
  <img src="docs/images/studio-develop.webp" alt="MatOS Studio: emulated M5StickS3 with hardware panel and serial monitor" width="900">
</p>

## Getting started

1. Open **[matoscompanion.mattxp.com](https://matoscompanion.mattxp.com)** in Chrome or Edge.
2. Connect the stick with a USB-C cable.
   - **Brand-new stick:** first hold the power button on its side for about 2 seconds until the green LED blinks. This puts the stick in download mode. You only need this once: MatOS restarts into download mode by itself for later updates.
3. Click **Add Device → Install Latest MatOS & Pair** and select the stick's serial port.
   - When the install is done, the stick should restart on its own. If it doesn't (common after manual download mode), press the power button on its side once. The Companion waits up to a minute for the stick and then pairs it.
4. Change the settings and click **Save to Device**.

If the stick already runs MatOS, click **Add Device → Find stick over Bluetooth**. On the stick, open **Settings → Studio → Pairing** and hold M5 to show the PIN.

<p align="center">
  <img src="docs/images/web-add-device.webp" alt="Add Device dialog: install over USB-C or pair over Bluetooth" width="440">
</p>

### Updating

The update channel is a setting on the stick: **stable** (releases only), **beta** (also betas and release candidates) or **alpha** (every build). Switching to a more stable channel offers that channel's newest build, even if it is older than the one installed.

- **In the Companion:** open the **Firmware** section, pick the channel and click **Check for Updates**.
- **On the stick:** open **Settings → Studio → Software Update**. When the stick is connected to a Companion over Bluetooth, the update comes through the Companion and needs no Wi-Fi. Otherwise the stick downloads the newest release of its channel from GitHub over Wi-Fi. Press the side button there to choose the channel (M5 switches, hold the side button to go back).

## Controls

All screens use the same two buttons:

| Button | Short press | Long press |
| --- | --- | --- |
| **M5** (front) | Next | Open / apply |
| **Side** | Previous | Back |

In push-to-talk and the walkie-talkie, hold M5 to talk.

## Web app or local development?

The hosted Companion is a static website. Everything runs in your browser, and the browser can reach the stick only over Bluetooth and USB-C. It can't find devices on your local network or press keys on your computer. You get these features when you run the Companion locally from this repository:

| | Web app | Local development |
| --- | :---: | :---: |
| Install MatOS over USB-C | ✓ | ✓ |
| Pair, configure and update over Bluetooth or USB-C | ✓ | ✓ |
| Push-to-talk and walkie-talkie over Bluetooth | ✓ | ✓ |
| Find and pair sticks on your Wi-Fi | | ✓ |
| Settings, updates and push-to-talk over Wi-Fi | | ✓ |
| Dictate with Wispr Flow by holding M5 (macOS) | | ✓ |
| Emulator, local firmware builds and firmware hub | | ✓ |

Use local development if you want to use the stick over Wi-Fi when it is out of Bluetooth range, dictate with Wispr Flow, or work on MatOS itself. In the web app, these features are visible but disabled ("Only available in local development").

Bluetooth and USB-C always go through the browser, in local development too.

## Local development

Requirements:

- macOS on Apple silicon, or Linux (x86_64 or arm64). The emulator only runs on these platforms.
- [Node.js](https://nodejs.org) 24 or later and [pnpm](https://pnpm.io) 10
- [uv](https://docs.astral.sh/uv/) for the Python server
- [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/v5.4/esp32s3/get-started/) v5.4 in `~/esp/esp-idf` (only to build firmware)
- Chrome or Edge

```bash
git clone https://github.com/matthias-hausberger/matOS.git
cd matOS
pnpm install
pnpm dev
```

Then open http://127.0.0.1:5173.

`pnpm dev` runs `dev.sh`. It starts the Python server (`server/`, port 8765) and the Studio UI (`studio/`, port 5173). On the first run it calls `tools/setup.sh`, which downloads `esp-emu` v1.5.0, creates the Python environment with `uv` and installs the web dependencies.

<p align="center">
  <img src="docs/images/studio-home.webp" alt="MatOS Studio home: MatOS and the firmware hub" width="900">
</p>

In [Paseo](https://paseo.sh), start the `dev` workspace script. The `companion-web` script runs the Companion exactly as it is deployed (web build mode).

## Releasing

1. Bump `MATOS_VERSION` in `firmware/matos/main/main.c` and `companion_version` in `studio/src/companion/compat.json`. If the Companion supports the new firmware, raise `max_fw` in `compat.json`.
2. Commit, then tag and push: `git tag v0.11.0 && git push origin v0.11.0`.

The **Release MatOS** workflow (`.github/workflows/release.yml`) checks that the tag matches `MATOS_VERSION`. It builds generic firmware without any secrets and publishes a GitHub release with these files:

- `MatOS-m5sticks3.bin`: the full 8 MB flash image, written from `0x0`
- `MatOS-m5sticks3-ota.bin`: the app image only, for updates over Wi-Fi and Bluetooth
- `manifest.json`: the version, sizes and SHA-256 checksums

Tags that contain `alpha`, `beta`, `rc`, `nightly` or `dev` become pre-releases, for example `v0.12.0-beta.1` or `v0.12.0-alpha.2` (`MATOS_VERSION` must match). Beta and RC tags go to the beta channel, all other pre-releases to the alpha channel. The deployed Companion always comes from `main`, so raise `max_fw` there before you tag a pre-release with a newer minor version.

## Deployment

`.github/workflows/deploy.yml` deploys the Companion to Cloudflare Workers on every push to `main` and after every release. The Worker is `esp32-matos-companion` with the custom domain `matoscompanion.mattxp.com` (see `wrangler.jsonc`). It serves only static files and runs no server code.

During `pnpm build`, `scripts/fetch-firmware.mjs` copies the newest releases into `dist/companion/firmware/`. This is necessary because browsers can't download GitHub release files directly (GitHub sends no CORS headers).

The only GitHub secrets you need are `CLOUDFLARE_API_TOKEN` and `CLOUDFLARE_ACCOUNT_ID`.

## Project structure

```text
matOS/
├── firmware/matos/        # MatOS (ESP-IDF, ESP32-S3)
├── studio/                # Vite + React + Tailwind: Studio (local) and Companion (web build)
│   └── src/companion/     # Companion device layer (Web Bluetooth, Web Serial), compat.json
├── server/                # FastAPI server for local development (emulator, builds, Wi-Fi, Wispr)
├── scripts/               # Build helpers (fetch-firmware.mjs)
├── tools/setup.sh         # Installs esp-emu, the uv environment and the pnpm dependencies
├── docs/images/           # README screenshots
├── wrangler.jsonc         # Cloudflare Workers config (static files only)
├── dev.sh                 # Starts the server and Studio (`pnpm dev`)
└── firmwares/             # Downloaded and built .bin / .elf files (gitignored)
```

## License

[MIT](LICENSE)
