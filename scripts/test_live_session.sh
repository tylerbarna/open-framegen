#!/usr/bin/env bash
set -euo pipefail

resolve_win_dir() {
    local var_name="$1"
    local val
    val="$(cd /mnt/c/Windows && /mnt/c/Windows/System32/cmd.exe /q /c "echo %${var_name}%" < /dev/null 2>/dev/null | tr -d '\r\n')"
    if [[ -n "$val" && "$val" != "%${var_name}%" ]]; then
        wslpath -u "$val"
    fi
}

TEMP_DIR="$(resolve_win_dir TEMP)"
if [[ -z "$TEMP_DIR" ]]; then
    if [[ -n "${TMPDIR:-}" ]]; then
        TEMP_DIR="${TMPDIR%/}"
    else
        USERPROF_DIR="$(resolve_win_dir USERPROFILE)"
        TEMP_DIR="${USERPROF_DIR}/AppData/Local/Temp"
    fi
fi

BUILD_DIR="${TEMP_DIR}/open-framegen-build"
TARGET_EXE="${BUILD_DIR}/ofg-test-target.exe"
APP_EXE="${BUILD_DIR}/open-framegen.exe"

if [[ ! -x "$TARGET_EXE" && ! -f "$TARGET_EXE" ]]; then
    echo "Missing $TARGET_EXE. Run scripts/build_and_test.sh first." >&2
    exit 1
fi

"$TARGET_EXE" --seconds 6.5 < /dev/null > /tmp/ofg_test_target.log 2>&1 &
TARGET_PID=$!
trap 'kill "$TARGET_PID" 2>/dev/null || true' EXIT

sleep 1.0
"$APP_EXE" --window-title "ofg-test-target-window" --target-fps 144 --max-seconds 2.5 --no-foreground-gate < /dev/null
APP_RC=$?
wait "$TARGET_PID" || true
trap - EXIT

if [[ "$APP_RC" -ne 0 ]]; then
    echo "open-framegen exited with code $APP_RC" >&2
    exit "$APP_RC"
fi

sleep 0.5
if /mnt/c/Windows/System32/tasklist.exe | grep -qiE "open-framegen\.exe|ofg-test-target\.exe"; then
    echo "ERROR: leftover test process still running" >&2
    exit 1
fi

echo "Live test verified clean exit and zero leftover processes."
