#!/usr/bin/env bash
# Helper for the ECU monitor project (run from WSL / Linux).
#
#   scripts/ecu.sh build       Build the firmware for native_sim into ./build
#   scripts/ecu.sh test        Run the ztest unit tests with twister
#   scripts/ecu.sh run         Run the firmware alone (interactive Zephyr shell)
#   scripts/ecu.sh dashboard   Start the dashboard bridge on http://localhost:3000
#   scripts/ecu.sh all         build + test + dashboard
#
# Environment:
#   ZEPHYR_WORKSPACE  west workspace (default: ~/zephyrproject)
#   ZEPHYR_VENV       Python venv holding west (default: ~/zephyr-venv)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WS="${ZEPHYR_WORKSPACE:-$HOME/zephyrproject}"
VENV="${ZEPHYR_VENV:-$HOME/zephyr-venv}"
BUILD="$ROOT/build"

setup_env() {
  # shellcheck disable=SC1091
  [[ -f "$VENV/bin/activate" ]] && source "$VENV/bin/activate"
  command -v west >/dev/null || { echo "west not found (activate your Zephyr venv)"; exit 1; }
  export ZEPHYR_BASE="${ZEPHYR_BASE:-$WS/zephyr}"
  # native_sim is compiled with the host GCC; no Zephyr SDK needed.
  export ZEPHYR_TOOLCHAIN_VARIANT="${ZEPHYR_TOOLCHAIN_VARIANT:-host}"
}

build() {
  setup_env
  west build -b native_sim "$ROOT/firmware" -d "$BUILD" "$@"
}

test_unit() {
  setup_env
  west twister -T "$ROOT/tests" -T "$ROOT/firmware" -p native_sim \
    --outdir "$BUILD/twister" --inline-logs "$@"
}

run_fw() {
  [[ -x "$BUILD/zephyr/zephyr.exe" ]] || build
  "$BUILD/zephyr/zephyr.exe"
}

dashboard() {
  # nvm is normally loaded only by interactive shells (~/.bashrc)
  if ! command -v node >/dev/null && [[ -s "${NVM_DIR:-$HOME/.nvm}/nvm.sh" ]]; then
    source "${NVM_DIR:-$HOME/.nvm}/nvm.sh" >/dev/null
  fi
  command -v node >/dev/null || { echo "node not found (Node.js >= 18 required)"; exit 1; }
  ECU_EXE="${ECU_EXE:-$BUILD/zephyr/zephyr.exe}" node "$ROOT/dashboard/server.js"
}

case "${1:-}" in
  build) shift; build "$@" ;;
  test) shift; test_unit "$@" ;;
  run) run_fw ;;
  dashboard) dashboard ;;
  all) build && test_unit && dashboard ;;
  *) sed -n '2,13p' "$0"; exit 1 ;;
esac
