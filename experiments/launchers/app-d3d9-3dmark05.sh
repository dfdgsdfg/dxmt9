#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
caller_wine_loader=${WINELOADER:-}
caller_wine_arch=${WINEARCH:-}
caller_dyld_fallback_library_path=${DYLD_FALLBACK_LIBRARY_PATH:-}
source "$script_dir/common.sh"
source "$script_dir/3dmark_lane_presets.sh"

dxmt_resolve_3dmark_lane \
  05 "${DXMT9_3DMARK05_LANE:-gt1}" "${DXMT9_3DMARK05_ARGS:-}"
dxmt_ensure_3dmark_nojit
dxmt_3dmark05_auto_enter_pid=""

validate_timeout_app-d3d9-3dmark05() {
  local name=$1
  local value=$2
  if [[ ! "$value" =~ ^[0-9]+([.][0-9]+)?$ ||
        "$value" =~ ^0+([.]0+)?$ ]]; then
    echo "$name must be positive numeric seconds" >&2
    exit 2
  fi
}

resolve_launcher_timeout_app-d3d9-3dmark05() {
  if [[ -n "${DXMT9_3DMARK05_LAUNCHER_TIMEOUT:-}" ]]; then
    validate_timeout_app-d3d9-3dmark05 DXMT9_3DMARK05_LAUNCHER_TIMEOUT "$DXMT9_3DMARK05_LAUNCHER_TIMEOUT"
    printf '%s\n' "$DXMT9_3DMARK05_LAUNCHER_TIMEOUT"
  elif [[ -n "${DXMT9_3DMARK05_DIRECT_TIMEOUT:-}" ]]; then
    validate_timeout_app-d3d9-3dmark05 DXMT9_3DMARK05_DIRECT_TIMEOUT "$DXMT9_3DMARK05_DIRECT_TIMEOUT"
    printf '%s\n' "$DXMT9_3DMARK05_DIRECT_TIMEOUT"
  else
    printf '120\n'
  fi
}

self_supervise_app-d3d9-3dmark05_if_needed() {
  if [[ "${DXMT9_3DMARK05_SELF_SUPERVISED:-0}" != "0" ||
        -n "${DXMT9_EXPERIMENT_NAME:-}" ||
        "${DXMT9_3DMARK05_ALLOW_UNSUPERVISED:-0}" != "0" ]]; then
    return 0
  fi

  local timeout_sec
  timeout_sec=$(resolve_launcher_timeout_app-d3d9-3dmark05)

  if [[ "${DXMT9_3DMARK05_DIRECT_DRY_RUN:-0}" != "0" ]]; then
    echo "launcher_timeout: ${timeout_sec}s"
    local dry_run_args="$DXMT9_3DMARK_RESOLVED_ARGS"
    if [[ -n "${DXMT9_3DMARK05_RESULT_FILE:-}" ]]; then
      dry_run_args+=" $DXMT9_3DMARK05_RESULT_FILE"
    fi
    echo "[3dmark05-dry-run] args=$dry_run_args"
    printf 'launcher_cmd: DXMT9_3DMARK05_SELF_SUPERVISED=1'
    printf ' %q' "$0" "$@"
    printf '\n'
    exit 0
  fi

  "$exp_repo_root/scripts/run_python.sh" - "$0" "$timeout_sec" "$@" <<'PY'
import os
import signal
import subprocess
import sys

launcher = sys.argv[1]
timeout_sec = float(sys.argv[2])
launcher_args = sys.argv[3:]
cmd = [launcher, *launcher_args]


def terminate_process_group(process, timeout):
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    try:
        process.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait(timeout=timeout)


env = os.environ.copy()
env["DXMT9_3DMARK05_SELF_SUPERVISED"] = "1"

print(f"[3dmark05-launcher-timeout] timeout={timeout_sec:g}s", flush=True)
process = subprocess.Popen(cmd, cwd=os.getcwd(), env=env, start_new_session=True)
try:
    returncode = process.wait(timeout=timeout_sec)
except subprocess.TimeoutExpired:
    print(
        f"[3dmark05-launcher-timeout] timeout after {timeout_sec:g}s; terminating process group",
        file=sys.stderr,
        flush=True,
    )
    terminate_process_group(process, 5)
    sys.exit(124)
except KeyboardInterrupt:
    print(
        "[3dmark05-launcher-timeout] interrupted; terminating process group",
        file=sys.stderr,
        flush=True,
    )
    terminate_process_group(process, 5)
    sys.exit(130)

sys.exit(returncode)
PY
  exit "$?"
}

self_supervise_app-d3d9-3dmark05_if_needed "$@"

append_result_file_app-d3d9-3dmark05() {
  if [[ -n "${DXMT9_3DMARK05_RESULT_FILE:-}" ]]; then
    dxmt_3dmark05_args+=("$DXMT9_3DMARK05_RESULT_FILE")
  fi
}

resolve_auto_enter_app-d3d9-3dmark05() {
  if [[ -n "${DXMT9_3DMARK05_AUTO_ENTER:-}" ]]; then
    printf '%s\n' "$DXMT9_3DMARK05_AUTO_ENTER"
  elif [[ -n "${DXMT9_3DMARK05_RESULT_FILE:-}" ]]; then
    printf '0\n'
  else
    printf '1\n'
  fi
}

focus_app-d3d9-3dmark05() {
  osascript \
    -e 'tell application "System Events"' \
    -e '  set matched to (every process whose name contains "3DMark05")' \
    -e '  if (count of matched) is 0 then' \
    -e '    set matched to (every process whose (name of every window) contains "3DMark05")' \
    -e '  end if' \
    -e '  if (count of matched) is 0 then error "3DMark05 window not found"' \
    -e '  set frontmost of item 1 of matched to true' \
    -e 'end tell'
}

send_enter_app-d3d9-3dmark05() {
  focus_app-d3d9-3dmark05 && \
    osascript -e 'tell application "System Events" to key code 36'
}

require_unlocked_session_app-d3d9-3dmark05() {
  if [[ "${DXMT9_3DMARK05_REQUIRE_UNLOCKED:-1}" == "0" ]]; then
    return 0
  fi
  if command -v ioreg >/dev/null 2>&1; then
    local session_state
    session_state=$(ioreg -n Root -d1 2>/dev/null || true)
    if [[ "$session_state" == *'"CGSSessionScreenIsLocked"=Yes'* ]]; then
      echo "[3dmark05] macOS session is locked; unlock the desktop or set DXMT9_3DMARK05_REQUIRE_UNLOCKED=0 to bypass" >&2
      exit 2
    fi
  fi
}

schedule_app-d3d9-3dmark05_enter() {
  local default_focus_keepalive=${1:-120}
  (
    echo "[3dmark05-auto-enter] delay=${DXMT9_3DMARK05_ENTER_DELAY_SEC:-20}s count=${DXMT9_3DMARK05_ENTER_COUNT:-3} interval=${DXMT9_3DMARK05_ENTER_INTERVAL_SEC:-2}s"
    sleep "${DXMT9_3DMARK05_ENTER_DELAY_SEC:-20}"

    local enter_count=${DXMT9_3DMARK05_ENTER_COUNT:-3}
    local enter_interval=${DXMT9_3DMARK05_ENTER_INTERVAL_SEC:-2}
    if [[ ! "$enter_count" =~ ^[0-9]+$ ]]; then
      enter_count=3
    fi
    if [[ ! "$enter_interval" =~ ^[0-9]+$ ]]; then
      enter_interval=2
    fi

    local i=0
    while (( i < enter_count )); do
      echo "[3dmark05-auto-enter] enter attempt $((i + 1))/$enter_count"
      if ! send_enter_app-d3d9-3dmark05; then
        echo "[3dmark05-auto-enter] enter attempt failed"
      fi
      i=$((i + 1))
      if (( i < enter_count )); then
        sleep "$enter_interval"
      fi
    done

    local remaining=${DXMT9_3DMARK05_FOCUS_KEEPALIVE_SEC:-$default_focus_keepalive}
    while [[ "$remaining" =~ ^[0-9]+$ ]] && (( remaining > 0 )); do
      sleep 1
      focus_app-d3d9-3dmark05 >/dev/null 2>&1 || true
      remaining=$((remaining - 1))
    done
  ) &
  dxmt_3dmark05_auto_enter_pid=$!
}

if [[ "${DXMT9_3DMARK05_DIRECT:-0}" != "0" ]]; then
  requested_prefix=${DXMT9_3DMARK05_PREFIX:-${DXMT9_EXPERIMENT_PREFIX:-}}
  wine_root=${DXMT9_3DMARK05_WINE_ROOT:-${DXMT9_EXPERIMENT_WINE_ROOT:-"$exp_repo_root/experiments/wine/hadron-0.4.1/dist"}}
  wine_bin=${DXMT9_3DMARK05_WINE_BIN:-${DXMT9_EXPERIMENT_WINE_BIN:-"$wine_root/bin/wine"}}
  wine_server=${DXMT9_3DMARK05_WINESERVER:-${WINESERVER:-"$wine_root/bin/wineserver"}}
  export DXMT9_EXPERIMENT_WINE_ROOT="$wine_root"
  if [[ -z "${DXMT9_EXPERIMENT_WINE_HOST_ARCH:-}" ]]; then
    if [[ -d "$wine_root/lib/wine/aarch64-unix" ]]; then
      export DXMT9_EXPERIMENT_WINE_HOST_ARCH=arm64
    elif [[ -d "$wine_root/lib/wine/x86_64-unix" ]]; then
      export DXMT9_EXPERIMENT_WINE_HOST_ARCH=x86_64
    fi
  fi
  wine_unix_dir=$(exp_wine_unix_dir)
  if [[ "$wine_unix_dir" == */aarch64-unix ]]; then
    prefix=${requested_prefix:-"$exp_repo_root/experiments/prefixs/hadron-0.4.1/app-d3d9-3dmark05"}
  else
    prefix=${requested_prefix:-"$exp_repo_root/experiments/prefixs/app-d3d9-3dmark05"}
  fi
  if [[ -n "${DXMT9_3DMARK05_WORKDIR:-}" ]]; then
    exe_dir=$DXMT9_3DMARK05_WORKDIR
  elif [[ -n "${DXMT9_3DMARK05_BINARY:-${DXMT9_EXPERIMENT_BINARY:-}}" ]]; then
    exe_dir=$(dirname -- "${DXMT9_3DMARK05_BINARY:-$DXMT9_EXPERIMENT_BINARY}")
  elif [[ -n "$requested_prefix" && "$wine_unix_dir" != */aarch64-unix ]]; then
    exe_dir="$prefix/drive_c/Program Files (x86)/Futuremark/3DMark05"
  else
    exe_dir="$exp_repo_root/experiments/apps_3rd/app-d3d9-3dmark05/3DMark05"
  fi
  exe=${DXMT9_3DMARK05_BINARY:-${DXMT9_EXPERIMENT_BINARY:-$exe_dir/3DMark05.exe}}
  exe_dir=$(dirname -- "$exe")
  log_path=${DXMT9_3DMARK05_LOG:-/tmp/3dmark05-direct.log}

  cleanup_app_d3d9_3dmark05_direct() {
    local status=${1:-$?}
    trap - EXIT INT TERM
    if [[ -n "${dxmt_3dmark05_auto_enter_pid:-}" ]]; then
      kill "$dxmt_3dmark05_auto_enter_pid" >/dev/null 2>&1 || true
    fi
    if [[ "${DXMT9_3DMARK05_KILL_SERVER_ON_EXIT:-1}" != "0" ]]; then
      WINEPREFIX="$prefix" "$wine_server" -k >/dev/null 2>&1 || true
    fi
    exit "$status"
  }

  trap 'cleanup_app_d3d9_3dmark05_direct $?' EXIT
  trap 'cleanup_app_d3d9_3dmark05_direct 130' INT
  trap 'cleanup_app_d3d9_3dmark05_direct 143' TERM

  if [[ ! -x "$wine_bin" ]]; then
    echo "missing wine binary: $wine_bin" >&2
    exit 2
  fi

  if [[ ! -f "$exe" ]]; then
    echo "missing 3DMark05 executable: $exe" >&2
    exit 2
  fi

  export DXMT9_EXPERIMENT_PREFIX="$prefix"
  export DXMT9_EXPERIMENT_BINARY="$exe"
  if [[ "$wine_unix_dir" == */aarch64-unix ]]; then
    default_unix_build_dir="$exp_repo_root/build-arm64-builtin/src"
    export DXMT9_EXPERIMENT_PE_BUILD_DIR="${DXMT9_3DMARK05_PE_BUILD_DIR:-${DXMT9_EXPERIMENT_PE_BUILD_DIR:-}}"
    export DXMT9_EXPERIMENT_RUNTIME_PE_BUILD_DIR="${DXMT9_3DMARK05_RUNTIME_PE_BUILD_DIR:-${DXMT9_EXPERIMENT_RUNTIME_PE_BUILD_DIR:-}}"
  else
    default_unix_build_dir="$exp_repo_root/build-x86_64-builtin/src"
    export DXMT9_EXPERIMENT_PE_BUILD_DIR="${DXMT9_3DMARK05_PE_BUILD_DIR:-${DXMT9_EXPERIMENT_PE_BUILD_DIR:-$exp_repo_root/build-win32-x64-builtin/src/win32}}"
    export DXMT9_EXPERIMENT_RUNTIME_PE_BUILD_DIR="${DXMT9_3DMARK05_RUNTIME_PE_BUILD_DIR:-${DXMT9_EXPERIMENT_RUNTIME_PE_BUILD_DIR:-$exp_repo_root/build-win32-x64-builtin/src/winemetal}}"
  fi
  export DXMT9_EXPERIMENT_WOW64_PE_BUILD_DIR="${DXMT9_3DMARK05_WOW64_PE_BUILD_DIR:-${DXMT9_EXPERIMENT_WOW64_PE_BUILD_DIR:-$exp_repo_root/build-win32-x86-builtin/src/win32}}"
  export DXMT9_EXPERIMENT_WOW64_RUNTIME_PE_BUILD_DIR="${DXMT9_3DMARK05_WOW64_RUNTIME_PE_BUILD_DIR:-${DXMT9_EXPERIMENT_WOW64_RUNTIME_PE_BUILD_DIR:-$exp_repo_root/build-win32-x86-builtin/src/winemetal}}"
  export DXMT9_EXPERIMENT_UNIX_BUILD_DIR="${DXMT9_3DMARK05_UNIX_BUILD_DIR:-${DXMT9_EXPERIMENT_UNIX_BUILD_DIR:-$default_unix_build_dir}}"
  winemetal_so=${DXMT9_WINEMETAL_SO:-"$DXMT9_EXPERIMENT_UNIX_BUILD_DIR/winemetal/unix/winemetal_dxmt9.so"}
  if [[ "$wine_unix_dir" == */aarch64-unix ]]; then
    exp_configure_wine
  else
    export WINELOADER="${caller_wine_loader:-$wine_bin}"
    export WINESERVER="$wine_server"
    if [[ -n "$caller_wine_arch" ]]; then
      export WINEARCH=$caller_wine_arch
    else
      unset WINEARCH
    fi
    if [[ -n "$caller_dyld_fallback_library_path" ]]; then
      export DYLD_FALLBACK_LIBRARY_PATH=$caller_dyld_fallback_library_path
    else
      unset DYLD_FALLBACK_LIBRARY_PATH
    fi
  fi

  if [[ "${DXMT9_3DMARK05_STAGE:-1}" != "0" ]]; then
    exp_stage_dxmt9
  fi

  if [[ "${DXMT9_3DMARK05_KILL_SERVER:-1}" != "0" ]]; then
    WINEPREFIX="$prefix" "$wine_server" -k >/dev/null 2>&1 || true
  fi

  mkdir -p "$(dirname -- "$log_path")"
  : > "$log_path"

  read -r -a dxmt_3dmark05_args <<< "$DXMT9_3DMARK_RESOLVED_ARGS"
  append_result_file_app-d3d9-3dmark05

  export DXMT9_EXPERIMENT_WORKDIR
  DXMT9_EXPERIMENT_WORKDIR="$exe_dir"

  echo "[3dmark05-direct] prefix=$prefix"
  echo "[3dmark05-direct] wine=$wine_bin"
  echo "[3dmark05-direct] wine_unix_dir=$wine_unix_dir provider=$winemetal_so"
  echo "[3dmark05-direct] log=$log_path"
  dxmt_print_3dmark_lane_identity 05
  echo "[3dmark05-direct] args=${dxmt_3dmark05_args[*]}"

  require_unlocked_session_app-d3d9-3dmark05

  if [[ "$(resolve_auto_enter_app-d3d9-3dmark05)" != "0" ]]; then
    schedule_app-d3d9-3dmark05_enter 0
  fi

  exp_resolve_profile_defaults
  echo "[3dmark05-direct] profile=$EXP_PROFILE_NAME"

  cd "$DXMT9_EXPERIMENT_WORKDIR"
  WINEPREFIX="$prefix" \
  WINEDLLOVERRIDES="${DXMT9_3DMARK05_DLLOVERRIDES:-${DXMT9_EXPERIMENT_WINE_DLLOVERRIDES:-d3d9,winemetal_dxmt9=n,b;d3dx9_25,d3dx9_26,d3dx9_27,d3dx9_28,d3dcompiler_43,d3dcompiler_47=n,b}}" \
  WINEDEBUG="${WINEDEBUG:-$EXP_DEFAULT_WINEDEBUG}" \
  DYLD_LIBRARY_PATH="$wine_unix_dir${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}" \
  DYLD_FALLBACK_LIBRARY_PATH="${DYLD_FALLBACK_LIBRARY_PATH:-}" \
  DXMT9_VALIDATE="${DXMT9_VALIDATE:-$EXP_DEFAULT_DXMT9_VALIDATE}" \
  DXMT9_PERF_COUNTERS="${DXMT9_PERF_COUNTERS:-$EXP_DEFAULT_DXMT9_PERF_COUNTERS}" \
  DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS="${DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS:-$EXP_DEFAULT_DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS}" \
  DXMT9_OFFLOAD_COMMIT_REPLAY="${DXMT9_OFFLOAD_COMMIT_REPLAY:-$EXP_DEFAULT_DXMT9_OFFLOAD_COMMIT_REPLAY}" \
  DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE="${DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE:-$EXP_DEFAULT_DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE}" \
  DXMT9_ALLOW_RUNTIME_PROVIDER_FALLBACK="${DXMT9_ALLOW_RUNTIME_PROVIDER_FALLBACK:-1}" \
  DXMT9_WINEMETAL_SO="$winemetal_so" \
  DXMT9_LOG_LEVEL="${DXMT9_LOG_LEVEL:-$EXP_DEFAULT_DXMT9_LOG_LEVEL}" \
  DXMT9_LOG_PATH="${DXMT9_LOG_PATH:-$(dirname -- "$log_path")}" \
  "$wine_bin" "$exe" "${dxmt_3dmark05_args[@]}" 2>&1 | tee -a "$log_path"
  exit "${PIPESTATUS[0]}"
fi

exp_stage_dxmt9

export DXMT9_EXPERIMENT_WORKDIR
DXMT9_EXPERIMENT_WORKDIR="${DXMT9_3DMARK05_WORKDIR:-$(dirname -- "$DXMT9_EXPERIMENT_BINARY")}"

require_unlocked_session_app-d3d9-3dmark05

cleanup_app_d3d9_3dmark05() {
  local status=${1:-$?}
  trap - EXIT INT TERM
  if [[ -n "${dxmt_3dmark05_auto_enter_pid:-}" ]]; then
    kill "$dxmt_3dmark05_auto_enter_pid" >/dev/null 2>&1 || true
  fi
  exit "$status"
}

trap 'cleanup_app_d3d9_3dmark05 $?' EXIT
trap 'cleanup_app_d3d9_3dmark05 130' INT
trap 'cleanup_app_d3d9_3dmark05 143' TERM

if [[ "$(resolve_auto_enter_app-d3d9-3dmark05)" != "0" ]]; then
  schedule_app-d3d9-3dmark05_enter 120
fi

read -r -a dxmt_3dmark05_args <<< "$DXMT9_3DMARK_RESOLVED_ARGS"
append_result_file_app-d3d9-3dmark05
dxmt_print_3dmark_lane_identity 05
echo "[3dmark05] args=${dxmt_3dmark05_args[*]}"
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${dxmt_3dmark05_args[@]}"
