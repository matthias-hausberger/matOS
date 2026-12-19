#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Respect Paseo's assigned service port when launched via Paseo workspace scripts
UI_PORT="${PASEO_PORT:-${PORT:-5173}}"
API_PORT="${MATOS_API_PORT:-$((UI_PORT + 3592))}"
if [[ "$UI_PORT" == "5173" && -z "${MATOS_API_PORT:-}" ]]; then
  API_PORT=8765
fi
export PASEO_PORT="$UI_PORT"
export MATOS_API_PORT="$API_PORT"

# Auto-run setup if esp-emu or venv or node_modules missing
if [[ ! -x "${ROOT_DIR}/.tools/bin/esp-emu" || ! -d "${ROOT_DIR}/server/.venv" || ! -d "${ROOT_DIR}/node_modules" || ! -d "${ROOT_DIR}/studio/node_modules" ]]; then
  echo "==> First-time setup detected, running tools/setup.sh..."
  "${ROOT_DIR}/tools/setup.sh"
fi

cleanup() {
  echo ""
  echo "==> Stopping MatOS Studio..."
  kill "${SERVER_PID:-}" "${STUDIO_PID:-}" 2>/dev/null || true
  wait 2>/dev/null || true
}
trap cleanup EXIT INT TERM

echo "==> Starting MatOS Studio Server on http://0.0.0.0:${API_PORT} (OTA LAN ready, auto-reload)"
(cd "${ROOT_DIR}/server" && uv run uvicorn main:app --host 0.0.0.0 --port "${API_PORT}" --reload --reload-dir "${ROOT_DIR}/server") &
SERVER_PID=$!

echo "==> Starting MatOS Studio Web UI on http://127.0.0.1:${UI_PORT}"
(cd "${ROOT_DIR}" && pnpm --filter matos-studio dev --port "${UI_PORT}") &
STUDIO_PID=$!

echo ""
echo "  MatOS Studio is live: http://127.0.0.1:${UI_PORT}"
echo ""

wait
