#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"
source "$script_dir/3dmark_lane_presets.sh"

# Wine translates the common dialogs to the host language. Autorun finds
# "Save As" by its English title.
export LC_ALL=en_US.UTF-8

dxmt_resolve_3dmark_lane \
  06 "${DXMT9_3DMARK06_LANE:-gt1}" "${DXMT9_3DMARK06_ARGS:-}"
dxmt_ensure_3dmark_nojit
dxmt_3dmark06_auto_enter_pid=""
dxmt_3dmark06_autorun_pid=""
dxmt_3dmark06_gui_result_basename=""

append_result_file_3dmark06() {
  if [[ -n "${DXMT9_3DMARK06_RESULT_FILE:-}" ]]; then
    # GUI saving is limited to the runner's explicit C:\basename.3dr form.
    # Keep other edition and manual result paths on their existing CLI path.
    if [[ "${DXMT9_3DMARK06_AUTORUN:-0}" != "0" &&
          "$DXMT9_3DMARK06_RESULT_FILE" =~ ^[Cc]:\\([A-Za-z0-9][A-Za-z0-9._-]*\.3dr)$ ]]; then
      dxmt_3dmark06_gui_result_basename=${BASH_REMATCH[1]}
      local reserved_stem=${dxmt_3dmark06_gui_result_basename%%.*}
      if [[ "$reserved_stem" =~ ^([Cc][Oo][Nn]|[Pp][Rr][Nn]|[Aa][Uu][Xx]|[Nn][Uu][Ll]|[Cc][Oo][Mm][1-9]|[Ll][Pp][Tt][1-9])$ ]]; then
        echo "[3dmark06-result] status=skip stage=gui-save reason=reserved-filename file=$dxmt_3dmark06_gui_result_basename" >&2
        dxmt_3dmark06_gui_result_basename=""
      else
        # Advanced Edition parses backslashes in argv as escapes when Run
        # is clicked. Only the Save As dialog should see the Windows path.
        return 0
      fi
    fi
    dxmt_3dmark06_args+=("$DXMT9_3DMARK06_RESULT_FILE")
  fi
}

check_3dmark06_result_targets() {
  local result_file=$dxmt_3dmark06_gui_result_basename
  [[ -n "$result_file" ]] || return 0
  local timeout_sec=${DXMT9_3DMARK06_SAVE_TIMEOUT_SEC:-900}
  if [[ ! "$timeout_sec" =~ ^[0-9]+$ ]] || (( timeout_sec < 1 || timeout_sec > 7200 )); then
    echo "[3dmark06-result] status=fail stage=preflight reason=invalid-timeout seconds=$timeout_sec" >&2
    return 1
  fi
  local candidate
  for candidate in \
    "${DXMT9_EXPERIMENT_WORKDIR:-$workdir}/$result_file" \
    "${DXMT9_EXPERIMENT_PREFIX:-}/drive_c/$result_file"; do
    if [[ -e "$candidate" || -L "$candidate" ]]; then
      echo "[3dmark06-result] status=fail stage=preflight reason=already-exists path=$candidate" >&2
      return 1
    fi
  done
}

# The helper can stall, so test selection is bounded and retried. Returns 124 when the helper had to be stopped.
run_bounded_3dmark06() {
  local limit=$1
  shift
  "$@" &
  local pid=$!
  local deadline=$((SECONDS + limit))
  while kill -0 "$pid" 2>/dev/null; do
    if (( SECONDS >= deadline )); then
      kill "$pid" 2>/dev/null || true
      wait "$pid" 2>/dev/null || true
      return 124
    fi
    sleep 0.1
  done
  wait "$pid"
}

# Each attempt clears the tree before checking one row, so repeating it cannot
# toggle the requested test off.
select_3dmark06_test() {
  local wine_bin=$1
  local winctl=$2
  local tree_y=$3
  local dialog="Select Tests"
  local attempt state
  for attempt in 1 2 3; do
    if ! run_bounded_3dmark06 20 "$wine_bin" "$winctl" dump --window "$dialog" >/dev/null 2>&1; then
      run_bounded_3dmark06 20 "$wine_bin" "$winctl" click --window "3DMark06 - " --control-id 35 >/dev/null || true
    fi
    if run_bounded_3dmark06 20 "$wine_bin" "$winctl" wait --window "$dialog" --timeout-ms 10000 >/dev/null 2>&1; then
      sleep 1
      if run_bounded_3dmark06 20 "$wine_bin" "$winctl" click --window "$dialog" --control-id 22 >/dev/null &&
         run_bounded_3dmark06 20 "$wine_bin" "$winctl" click-controlxy --window "$dialog" --control-id 20 \
           --x 50 --y "$tree_y" &&
         run_bounded_3dmark06 20 "$wine_bin" "$winctl" click --window "$dialog" --control-id 1 >/dev/null; then
        sleep 1
        state=$(run_bounded_3dmark06 20 "$wine_bin" "$winctl" dump --window "$dialog" 2>&1) || true
        if [[ "$state" == *"no top-level window matching"* ]]; then
          return 0
        fi
      fi
    fi
    echo "[3dmark06-autorun] test selection attempt $attempt/3 incomplete" >&2
  done
  return 1
}

save_3dmark06_result() {
  local wine_bin=$1
  local winctl=$2
  local result_file=$dxmt_3dmark06_gui_result_basename
  [[ -n "$result_file" ]] || return 0

  local target="$DXMT9_EXPERIMENT_PREFIX/drive_c/$result_file"
  if [[ -e "$target" || -L "$target" || -e "$DXMT9_EXPERIMENT_WORKDIR/$result_file" || -L "$DXMT9_EXPERIMENT_WORKDIR/$result_file" ]]; then
    echo "[3dmark06-result] status=fail stage=preflight reason=already-exists file=$result_file" >&2
    return 1
  fi

  local timeout_sec=${DXMT9_3DMARK06_SAVE_TIMEOUT_SEC:-900}
  if [[ ! "$timeout_sec" =~ ^[0-9]+$ ]] || (( timeout_sec < 1 || timeout_sec > 7200 )); then
    echo "[3dmark06-result] status=fail stage=preflight reason=invalid-timeout seconds=$timeout_sec" >&2
    return 1
  fi
  echo "[3dmark06-result] status=waiting stage=score file=$result_file timeout_sec=$timeout_sec"
  "$wine_bin" "$winctl" wait --window "3DMark Score" \
    --timeout-ms "$((timeout_sec * 1000))" >/dev/null 2>&1 &
  local score_waiter=$!
  # The application can exit while the helper is still waiting for a score.
  trap 'kill "$score_waiter" 2>/dev/null || true; exit 143' TERM INT
  local score_status=0
  wait "$score_waiter" || score_status=$?
  trap - TERM INT
  if (( score_status != 0 )); then
    echo "[3dmark06-result] status=fail stage=score reason=score-window-timeout seconds=$timeout_sec" >&2
    return 1
  fi

  # The top-level window can become visible before its child controls.
  sleep 1
  if ! "$wine_bin" "$winctl" click --window "3DMark Score" --control-id 22 >/dev/null 2>&1; then
    echo "[3dmark06-result] status=fail stage=open-save reason=save-button-missing" >&2
    return 1
  fi
  if ! "$wine_bin" "$winctl" wait --window "Save As" --timeout-ms 15000 >/dev/null 2>&1; then
    echo "[3dmark06-result] status=fail stage=save-dialog reason=dialog-timeout" >&2
    return 1
  fi
  local save_dump=""
  sleep 1
  if ! save_dump=$("$wine_bin" "$winctl" dump --window "Save As" 2>&1); then
    echo "[3dmark06-result] status=fail stage=save-dialog reason=dump-failed" >&2
    return 1
  fi
  if ! printf '%s\n' "$save_dump" | grep -Eq 'class="Edit" id=1148 .*visible=1'; then
    echo "[3dmark06-result] status=fail stage=save-dialog reason=filename-field-missing" >&2
    return 1
  fi

  if [[ -e "$target" || -L "$target" ]]; then
    echo "[3dmark06-result] status=fail stage=save-dialog reason=already-exists file=$result_file" >&2
    return 1
  fi
  if [[ -e "$DXMT9_EXPERIMENT_WORKDIR/$result_file" || -L "$DXMT9_EXPERIMENT_WORKDIR/$result_file" ]]; then
    echo "[3dmark06-result] status=fail stage=save-dialog reason=already-exists file=$result_file" >&2
    return 1
  fi
  if ! "$wine_bin" "$winctl" settext --window "Save As" --control-id 1148 \
    --text "C:\\$result_file" >/dev/null 2>&1; then
    echo "[3dmark06-result] status=fail stage=filename reason=settext-failed" >&2
    return 1
  fi
  # The Save button shares control id 1 with a nested list control. Post the
  # dialog's command instead, matching the verified archived Advanced Edition path.
  if ! "$wine_bin" "$winctl" command --window "Save As" --id 1 >/dev/null 2>&1; then
    echo "[3dmark06-result] status=fail stage=save reason=save-command-failed" >&2
    return 1
  fi

  local poll=0
  while (( poll < 20 )); do
    if [[ -s "$target" ]]; then
      echo "[3dmark06-result] status=saved file=$result_file bytes=$(wc -c < "$target" | tr -d ' ')"
      "$wine_bin" "$winctl" click --window "3DMark Score" --control-id 2 >/dev/null 2>&1 || true
      sleep 1
      "$wine_bin" "$winctl" close --window "3DMark06 - " >/dev/null 2>&1 || true
      return 0
    fi
    sleep 0.5
    poll=$((poll + 1))
  done
  echo "[3dmark06-result] status=fail stage=save reason=result-file-missing file=$result_file" >&2
  return 1
}

focus_3dmark06() {
  osascript \
    -e 'tell application "System Events" to set frontmost of first process whose name contains "3DMark06" to true'
}

send_enter_3dmark06() {
  osascript \
    -e 'tell application "System Events" to set frontmost of first process whose name contains "3DMark06" to true' \
    -e 'tell application "System Events" to key code 36'
}

require_unlocked_session_3dmark06() {
  if [[ "${DXMT9_3DMARK06_REQUIRE_UNLOCKED:-1}" == "0" ]]; then
    return 0
  fi
  if command -v ioreg >/dev/null 2>&1; then
    local session_state
    session_state=$(ioreg -n Root -d1 2>/dev/null || true)
    if [[ "$session_state" == *'"CGSSessionScreenIsLocked"=Yes'* ]]; then
      echo "[3dmark06] macOS session is locked; unlock the desktop or set DXMT9_3DMARK06_REQUIRE_UNLOCKED=0 to bypass" >&2
      exit 2
    fi
  fi
}

schedule_3dmark06_enter() {
  (
    local delay=${DXMT9_3DMARK06_ENTER_DELAY_SEC:-20}
    local enter_count=${DXMT9_3DMARK06_ENTER_COUNT:-3}
    local enter_interval=${DXMT9_3DMARK06_ENTER_INTERVAL_SEC:-2}
    local remaining=${DXMT9_3DMARK06_FOCUS_KEEPALIVE_SEC:-120}

    echo "[3dmark06-auto-enter] delay=${delay}s count=${enter_count} interval=${enter_interval}s"
    sleep "$delay"

    if [[ ! "$enter_count" =~ ^[0-9]+$ ]]; then
      enter_count=3
    fi
    if [[ ! "$enter_interval" =~ ^[0-9]+$ ]]; then
      enter_interval=2
    fi

    local i=0
    while (( i < enter_count )); do
      echo "[3dmark06-auto-enter] enter attempt $((i + 1))/$enter_count"
      send_enter_3dmark06 || true
      i=$((i + 1))
      if (( i < enter_count )); then
        sleep "$enter_interval"
      fi
    done

    while [[ "$remaining" =~ ^[0-9]+$ ]] && (( remaining > 0 )); do
      sleep 1
      focus_3dmark06 || true
      remaining=$((remaining - 1))
    done
  ) &
  dxmt_3dmark06_auto_enter_pid=$!
}

# Win32-side unattended start (DXMT9_3DMARK06_AUTORUN=1): wait for the main
# GUI window inside the prefix via tool-winctl, then click the Run 3DMark
# button (control id 1, IDOK). Unlike the osascript auto-enter path above,
# this needs no focus, no Accessibility permission, and works while the
# window is hidden behind macOS windows. Requires an edition whose GUI shows
# the "3DMark06 - <edition>" main window (the UL-published legacy key
# registers Advanced Edition; per-test CLI selectors stay Professional-only).
schedule_3dmark06_autorun() {
  local winctl
  winctl=$(exp_winctl_binary)
  if [[ ! -f "$winctl" ]]; then
    echo "[3dmark06-autorun] status=fail stage=helper reason=missing path=$winctl; build it with scripts/build_apps/build_tool-winctl.sh" >&2
    return 0
  fi
  (
    local wine_bin=${DXMT9_EXPERIMENT_WINE_BIN:-wine}
    local settle=${DXMT9_3DMARK06_AUTORUN_SETTLE_SEC:-3}
    local attempts=${DXMT9_3DMARK06_AUTORUN_ATTEMPTS:-12}
    export WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX"
    export WINEDEBUG=-all
    echo "[3dmark06-autorun] waiting for main window"
    if ! "$wine_bin" "$winctl" wait --window "3DMark06 - " --timeout-ms 120000 >/dev/null 2>&1; then
      echo "[3dmark06-autorun] status=fail stage=main-window reason=timeout action=none" >&2
      exit 0
    fi
    local window_dump=""
    local observed="unavailable"
    local main_visible=""
    local attempt=0
    local last_fail_reason=""
    while (( attempt < 20 )); do
      attempt=$((attempt + 1))
      local -a found_resolutions=()
      if ! window_dump=$(run_bounded_3dmark06 20 "$wine_bin" "$winctl" dump --window "3DMark06 - " 2>&1); then
        last_fail_reason="dump-failed"
        sleep 0.5
        continue
      fi
      main_visible=$(sed -nE '/^hwnd=/{s/.*visible=([01]).*/\1/p;q;}' <<< "$window_dump")
      if [[ "$main_visible" != "1" ]]; then
        last_fail_reason="main-window-not-visible"
        sleep 0.5
        continue
      fi
      last_fail_reason=""
      while IFS= read -r observed; do
        [[ -n "$observed" ]] && found_resolutions+=("$observed")
      done < <(sed -nE 's/.*class="Static".*visible=1.*text="([0-9]+)[[:space:]]+x[[:space:]]+([0-9]+)".*/\1x\2/p' <<< "$window_dump")
      if (( ${#found_resolutions[@]} == 1 )); then
        observed=${found_resolutions[0]}
        break
      elif (( ${#found_resolutions[@]} > 1 )); then
        observed=ambiguous
        break
      fi
      observed=unavailable
      sleep 0.5
    done
    if [[ -n "$last_fail_reason" ]]; then
      echo "[3dmark06-resolution] source=visible-main-window requested=1280x800 observed=unavailable status=fail reason=$last_fail_reason attempt=$attempt" >&2
      exit 1
    fi
    if [[ "$observed" != "1280x800" ]]; then
      echo "[3dmark06-resolution] source=visible-main-window requested=1280x800 observed=$observed status=fail reason=resolution-mismatch-or-missing" >&2
      exit 1
    fi
    echo "[3dmark06-resolution] source=visible-main-window requested=1280x800 observed=$observed status=pass"
    local tree_y=""
    case "$DXMT9_3DMARK_RESOLVED_LANE" in
      gt1) tree_y=21 ;;
      gt2) tree_y=34 ;;
      hdr1) tree_y=112 ;;
      hdr2) tree_y=130 ;;
    esac
    if [[ -n "$tree_y" ]]; then
      sleep "$settle"
      echo "[3dmark06-autorun] selecting only lane=$DXMT9_3DMARK_RESOLVED_LANE"
      if ! select_3dmark06_test "$wine_bin" "$winctl" "$tree_y"; then
        echo "[3dmark06-autorun] status=fail stage=select-tests reason=attempts-exhausted action=none" >&2
        exit 0
      fi
    fi
    # The main window's title appears before its child buttons are created,
    # and a started benchmark disables the main window. So: click, then treat
    # "main window disabled or gone" as the ground-truth success signal and
    # retry otherwise.
    local i=0
    while (( i < attempts )); do
      sleep "$settle"
      echo "[3dmark06-autorun] click attempt $((i + 1))/$attempts (Run 3DMark, control id 1)"
      run_bounded_3dmark06 20 "$wine_bin" "$winctl" click --window "3DMark06 - " --control-id 1 2>&1 \
        | sed 's/^/[3dmark06-autorun] /' || true
      sleep 3
      local head_line=""
      local state_dump=""
      if state_dump=$(run_bounded_3dmark06 20 "$wine_bin" "$winctl" dump --window "3DMark06 - " 2>&1); then
        head_line=$(grep -m1 '^hwnd=' <<< "$state_dump" || printf '%s' "${state_dump%%$'\n'*}")
      elif [[ "$state_dump" == *"no top-level window matching"* ]]; then
        head_line="window-gone"
      else
        echo "[3dmark06-autorun] status=fail stage=run-button reason=state-dump-failed detail=${state_dump//$'\n'/ }" >&2
        exit 1
      fi
      if [[ "$head_line" == "window-gone" || "$head_line" == *"enabled=0"* ]]; then
        local win_state="disabled"
        [[ "$head_line" == "window-gone" ]] && win_state="gone"
        echo "[3dmark06-autorun] benchmark started (main window $win_state)"
        if [[ -n "$dxmt_3dmark06_gui_result_basename" ]]; then
          save_3dmark06_result "$wine_bin" "$winctl" || exit 1
        fi
        exit 0
      fi
      i=$((i + 1))
    done
    echo "[3dmark06-autorun] status=fail stage=run-button reason=attempts-exhausted attempts=$attempts" >&2
  ) &
  dxmt_3dmark06_autorun_pid=$!
}

cleanup_3dmark06() {
  if [[ -n "$dxmt_3dmark06_auto_enter_pid" ]]; then
    kill "$dxmt_3dmark06_auto_enter_pid" >/dev/null 2>&1 || true
  fi
  if [[ -n "$dxmt_3dmark06_autorun_pid" ]]; then
    kill "$dxmt_3dmark06_autorun_pid" >/dev/null 2>&1 || true
  fi
}

default_binary="$exp_repo_root/experiments/apps_3rd/app-d3d9-3dmark06/3DMark06.exe"
binary=${DXMT9_EXPERIMENT_BINARY:-$default_binary}
workdir=$(dirname -- "$binary")
read -r -a dxmt_3dmark06_args <<< "$DXMT9_3DMARK_RESOLVED_ARGS"
append_result_file_3dmark06

if [[ "${DXMT9_3DMARK06_DRY_RUN:-0}" != "0" ]]; then
  echo "[3dmark06-dry-run] binary=$binary"
  echo "[3dmark06-dry-run] workdir=$workdir"
  dxmt_print_3dmark_lane_identity 06
  echo "[3dmark06-dry-run] args=${dxmt_3dmark06_args[*]}"
  printf '[3dmark06-dry-run] command='
  printf ' %q' "${DXMT9_EXPERIMENT_WINE_BIN:-wine}" "$binary" "${dxmt_3dmark06_args[@]}"
  printf '\n'
  exit 0
fi

require_unlocked_session_3dmark06
exp_stage_dxmt9

export DXMT9_EXPERIMENT_WORKDIR="$workdir"
if ! check_3dmark06_result_targets; then
  exit 2
fi

trap cleanup_3dmark06 EXIT
trap 'cleanup_3dmark06; exit 130' INT
trap 'cleanup_3dmark06; exit 143' TERM
if [[ "${DXMT9_3DMARK06_AUTO_ENTER:-0}" != "0" ]]; then
  schedule_3dmark06_enter
fi
if [[ "${DXMT9_3DMARK06_AUTORUN:-0}" != "0" ]]; then
  schedule_3dmark06_autorun
fi

dxmt_print_3dmark_lane_identity 06
echo "[3dmark06] args=${dxmt_3dmark06_args[*]}"
exp_run_wine_binary "$binary" "${dxmt_3dmark06_args[@]}"
