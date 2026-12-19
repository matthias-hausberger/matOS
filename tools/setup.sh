#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ESP_EMU_VERSION="1.5.0"

echo "==> Setting up matOS Studio in ${ROOT_DIR}"

# 1. Detect platform for esp-emu
OS="$(uname -s)"
ARCH="$(uname -m)"
if [[ "$OS" == "Darwin" && "$ARCH" == "arm64" ]]; then
  ASSET="esp-emu-${ESP_EMU_VERSION}-aarch64-apple-darwin.tar.gz"
  DIR_NAME="esp-emu-${ESP_EMU_VERSION}-aarch64-apple-darwin"
elif [[ "$OS" == "Linux" && "$ARCH" == "x86_64" ]]; then
  ASSET="esp-emu-${ESP_EMU_VERSION}-x86_64-unknown-linux-gnu.tar.gz"
  DIR_NAME="esp-emu-${ESP_EMU_VERSION}-x86_64-unknown-linux-gnu"
elif [[ "$OS" == "Linux" && "$ARCH" == "aarch64" ]]; then
  ASSET="esp-emu-${ESP_EMU_VERSION}-aarch64-unknown-linux-gnu.tar.gz"
  DIR_NAME="esp-emu-${ESP_EMU_VERSION}-aarch64-unknown-linux-gnu"
else
  echo "Unsupported platform: ${OS} ${ARCH}. Please download esp-emu manually from https://github.com/espressif/esp-emulator/releases"
  exit 1
fi

mkdir -p "${ROOT_DIR}/.tools/bin" "${ROOT_DIR}/firmwares"

if [[ ! -x "${ROOT_DIR}/.tools/bin/esp-emu" ]]; then
  echo "==> Downloading esp-emu v${ESP_EMU_VERSION} (${ASSET})..."
  URL="https://github.com/espressif/esp-emulator/releases/download/v${ESP_EMU_VERSION}/${ASSET}"
  curl -fSL "${URL}" -o "${ROOT_DIR}/.tools/${ASSET}"
  tar -xzf "${ROOT_DIR}/.tools/${ASSET}" -C "${ROOT_DIR}/.tools/"
  rm -f "${ROOT_DIR}/.tools/${ASSET}"
  ln -sf "../${DIR_NAME}/esp-emu" "${ROOT_DIR}/.tools/bin/esp-emu"
fi

echo "==> esp-emu ready: $("${ROOT_DIR}/.tools/bin/esp-emu" --version | tail -n 1)"

# 2. Python backend environment via uv
echo "==> Syncing Python server environment with uv..."
cd "${ROOT_DIR}/server"
uv sync

# 3. Frontend dependencies via pnpm (workspace root installs studio/ too)
echo "==> Installing web dependencies with pnpm..."
cd "${ROOT_DIR}"
pnpm install

echo ""
echo "Setup complete! Run 'pnpm dev' to launch matOS Studio."
