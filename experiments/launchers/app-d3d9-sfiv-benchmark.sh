#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

# Wine translates common dialogs to the host language. Auto-save finds
# "Save As" by its English title.
export LC_ALL=en_US.UTF-8

run_bounded_sfiv() {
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

# Detect the settled BmResult screen from [dxmt9-perf] snapshots:
# exits 0 when >=3 consecutive snapshots after present_encoded>=5000 average
# ~33.0 draws/frame, 2 when no [dxmt9-perf] lines exist yet, 1 otherwise.
sfiv_detect_result_screen_log() {
  local log_file=$1
  awk '
    /^\[dxmt9-perf\]/ {
      pe = -1; dc = -1
      for (i = 2; i <= NF; ++i) {
        tok = $i
        sub(/\]$/, "", tok)
        if (tok ~ /^present_encoded=[0-9]+$/) {
          sub(/^present_encoded=/, "", tok)
          pe = tok + 0
        } else if (tok ~ /^draw_calls=[0-9]+$/) {
          sub(/^draw_calls=/, "", tok)
          dc = tok + 0
        }
      }
      if (pe >= 0 && dc >= 0) {
        snaps++
        if (has_prev) {
          dp = pe - prev_pe
          if (pe >= 5000 && dp >= 30) {
            dd = (dc - prev_dc) / dp
            if (dd >= 32.5 && dd <= 33.5) {
              streak++
              if (streak >= 3) {
                found = 1
                exit 0
              }
            } else {
              streak = 0
            }
          } else {
            streak = 0
          }
        }
        prev_pe = pe
        prev_dc = dc
        has_prev = 1
      }
    }
    END {
      if (found) exit 0
      if (snaps == 0) exit 2
      exit 1
    }
  ' "$log_file"
}

save_sfiv_result() {
  local wine_bin=$1
  local winctl=$2
  local title=$3
  local save_timeout=${DXMT9_SFIV_SAVE_TIMEOUT_SEC:-600}
  if [[ ! "$save_timeout" =~ ^[0-9]+$ ]] || (( save_timeout < 1 || save_timeout > 7200 )); then
    echo "[sfiv-result] status=fail stage=preflight reason=invalid-timeout seconds=$save_timeout" >&2
    return 1
  fi

  local log_file="$DXMT9_EXPERIMENT_OUTPUT_DIR/dxmt9.log"
  local detected=0
  if [[ -n "${DXMT9_SFIV_SAVE_DELAY_SEC:-}" ]]; then
    if [[ ! "$DXMT9_SFIV_SAVE_DELAY_SEC" =~ ^[1-9][0-9]*$ ]]; then
      echo "[sfiv-result] status=fail stage=preflight reason=invalid-delay seconds=$DXMT9_SFIV_SAVE_DELAY_SEC" >&2
      return 1
    fi
    sleep "$DXMT9_SFIV_SAVE_DELAY_SEC"
    detected=1
  else
    local max_polls=$(( (save_timeout + 1) / 2 ))
    local poll=0
    local rc=0
    while (( poll < max_polls )); do
      if [[ ! -f "$log_file" ]]; then
        if (( poll >= 5 )); then
          return 0
        fi
        sleep 2
        poll=$((poll + 1))
        continue
      fi
      rc=0
      sfiv_detect_result_screen_log "$log_file" || rc=$?
      if (( rc == 0 )); then
        detected=1
        break
      fi
      if (( rc == 2 && poll >= 75 )); then
        detected=1
        break
      fi
      sleep 2
      poll=$((poll + 1))
    done
  fi
  if (( detected == 0 )); then
    return 0
  fi

  echo "[sfiv-result] stage=detected"
  local dialog_open=0
  local sent_any=0
  local attempt=0
  while (( attempt < 5 )); do
    if run_bounded_sfiv 10 "$wine_bin" "$winctl" dump --window "Save As" >/dev/null 2>&1; then
      dialog_open=1
      break
    fi
    if run_bounded_sfiv 10 "$wine_bin" "$winctl" sendkey --window "$title" \
      --exe StreetFighterIV_Benchmark.exe --vk 0x58 >/dev/null 2>&1; then
      sent_any=1
    fi
    if run_bounded_sfiv 10 "$wine_bin" "$winctl" wait --window "Save As" \
      --timeout-ms 5000 >/dev/null 2>&1; then
      dialog_open=1
      break
    fi
    sleep 2
    attempt=$((attempt + 1))
  done
  if (( dialog_open == 0 )); then
    if (( sent_any == 0 )); then
      echo "[sfiv-result] status=skipped reason=window-not-foreground"
      return 0
    fi
    echo "[sfiv-result] status=fail stage=open-save reason=dialog-timeout" >&2
    return 1
  fi

  sleep 0.5
  local save_dump=""
  if ! save_dump=$(run_bounded_sfiv 15 "$wine_bin" "$winctl" dump --window "Save As" 2>&1); then
    echo "[sfiv-result] status=fail stage=save-dialog reason=dump-failed" >&2
    return 1
  fi
  if ! printf '%s\n' "$save_dump" | grep -Eq 'class="Edit" id=1148 .*visible=1'; then
    echo "[sfiv-result] status=fail stage=save-dialog reason=filename-field-missing" >&2
    return 1
  fi

  local result_file="sfiv-result-$$-$(date +%s).txt"
  local target="$DXMT9_EXPERIMENT_PREFIX/drive_c/$result_file"
  if [[ -e "$target" || -L "$target" ]]; then
    echo "[sfiv-result] status=fail stage=save-dialog reason=already-exists file=$result_file" >&2
    return 1
  fi
  if ! run_bounded_sfiv 15 "$wine_bin" "$winctl" settext --window "Save As" \
    --control-id 1148 --text "C:\\$result_file" >/dev/null 2>&1; then
    echo "[sfiv-result] status=fail stage=filename reason=settext-failed" >&2
    return 1
  fi
  if ! run_bounded_sfiv 15 "$wine_bin" "$winctl" command --window "Save As" --id 1 >/dev/null 2>&1; then
    echo "[sfiv-result] status=fail stage=save reason=save-command-failed" >&2
    return 1
  fi

  local save_poll=0
  local tmp_out="$DXMT9_EXPERIMENT_OUTPUT_DIR/.sfiv_result.txt.$$.tmp"
  local dest="$DXMT9_EXPERIMENT_OUTPUT_DIR/sfiv_result.txt"
  while (( save_poll < 20 )); do
    if [[ -s "$target" && ! -L "$target" ]]; then
      mkdir -p "$DXMT9_EXPERIMENT_OUTPUT_DIR"
      if cp "$target" "$tmp_out" && mv "$tmp_out" "$dest"; then
        rm -f "$target"
        echo "[sfiv-result] status=saved file=sfiv_result.txt bytes=$(wc -c < "$dest" | tr -d ' ')"
        if [[ "${DXMT9_SFIV_CLOSE_AFTER_SAVE:-0}" != "0" ]]; then
          sleep 1
          run_bounded_sfiv 10 "$wine_bin" "$winctl" close --window "$title" >/dev/null 2>&1 || true
        fi
        return 0
      fi
      rm -f "$tmp_out"
      echo "[sfiv-result] status=fail stage=save reason=copy-failed file=$result_file" >&2
      return 1
    fi
    sleep 0.5
    save_poll=$((save_poll + 1))
  done
  echo "[sfiv-result] status=fail stage=save reason=result-file-missing file=$result_file" >&2
  return 1
}

launch=${DXMT9_SFIV_LAUNCH:-auto}
case "$launch" in
  direct|menu) ;;
  auto)
    winctl=$(exp_winctl_binary)
    if [[ ! -f "$winctl" || "$winctl" -ot "${winctl%/*}/tool_winctl.cpp" ]]; then
      echo "[sfiv] build the menu helper with scripts/build_apps/build_tool-winctl.sh" >&2
      exit 2
    fi
    ;;
  *) echo "[sfiv] DXMT9_SFIV_LAUNCH must be direct, menu or auto" >&2; exit 2 ;;
esac
echo "[sfiv] launch=$launch"
sfiv_args=(-nojit)
if [[ "$launch" == direct ]]; then
  sfiv_args+=(-benchmark)
fi
echo "[sfiv] args=${sfiv_args[*]}"

exp_stage_dxmt9

# Default to VSync OFF so SFIV benchmark runs reflect uncapped throughput;
# callers can still opt back in with DXMT9_DISABLE_VSYNC=0.
export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

# The Wine account can differ from the host account and from older CX prefixes.
"$exp_repo_root/scripts/run_python.sh" "$exp_repo_root/scripts/run_apps/sfiv_config.py"

# Set the working directory to the physical install location so relative
# resource lookups inside the game see the correct files.  The harness
# bootstraps a dosdevices/d: symlink that points here, so D:\... paths
# inside Wine resolve to this directory.
export DXMT9_EXPERIMENT_WORKDIR
DXMT9_EXPERIMENT_WORKDIR="$exp_repo_root/experiments/apps_3rd/app-d3d9-sfiv-benchmark"

if [[ "$launch" == direct ]]; then
  exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${sfiv_args[@]}"
  exit
fi

if [[ "$launch" == auto ]]; then
  # Let the normal boot initialize the result UI. Only send one Enter to
  # the game in this prefix, after the title animation has settled.
  (
    export WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" WINEDEBUG=-all
    title="STREET FIGHTER IV Benchmark"
    "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" wait --window "$title" --timeout-ms 30000
    sleep 14
    "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" enter --window "$title" --exe StreetFighterIV_Benchmark.exe
    echo "[sfiv] menu-enter=sent"
    if [[ "${DXMT9_SFIV_SAVE_RESULT:-1}" != "0" &&
          -n "${DXMT9_EXPERIMENT_OUTPUT_DIR:-}" &&
          -n "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
      save_sfiv_result "$DXMT9_EXPERIMENT_WINE_BIN" "$winctl" "$title" || exit 1
    fi
  ) &
  helper=$!
  trap 'kill "$helper" 2>/dev/null || true; wait "$helper" 2>/dev/null || true' EXIT
fi
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${sfiv_args[@]}"
