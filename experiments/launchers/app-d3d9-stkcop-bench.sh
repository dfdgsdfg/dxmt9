#!/usr/bin/env bash
set -euo pipefail

# S.T.A.L.K.E.R.: Call of Pripyat standalone benchmark (X-Ray 1.6, D3D9).
# Fully headless: the Benchmark.exe GUI is bypassed by invoking
# bin_test/xrEngine.exe directly through the GUI's OpenAutomate/native
# benchmark path. The engine writes <Scene>.result into
# $fs_root$/_appdata_/ (fsgame.ltx maps $app_data_root$ there); this launcher
# regenerates the benchmark config per lane/preset/renderer, runs one scene,
# and copies the .result and engine log into the experiment output dir.
#
# Env knobs:
#   DXMT9_STKCOP_LANE      day | night | rain | sunshafts   (default day)
#   DXMT9_STKCOP_PRESET    minimum|low|default|high|extreme|ultra (default high)
#   DXMT9_STKCOP_RENDERER  engine renderer token (default renderer_r2.5; the
#                         engine clamps to what its HW probe accepts)
#   DXMT9_STKCOP_VID_MODE  WxH (default 1280x720), windowed
#   DXMT9_STKCOP_EXTRA_ARGS extra engine args appended verbatim
#                         (default "-max-threads 2"; set empty to opt out).
#                         The launcher always adds -nojit.
#   DXMT9_STKCOP_SND_TARGETS 4..32 voice cap (default empty = preserve preset
#                         32 voices)
#
# The engine needs native d3dx9 (its runtime-compiled SM1/SM3 shaders break
# Wine's vkd3d-shader HLSL frontend: E5017 "SM1 non-float expression"), so
# native d3dx9_24..43 + D3DCompiler_42 from redist/ are staged into the
# prefix's syswow64 (32-bit engine) when absent or Wine-builtin; the
# catalogue's wine_dll_overrides selects them.

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-stkcop-bench/app"
redist_dir="$exp_repo_root/experiments/apps_3rd/app-d3d9-stkcop-bench/redist"

lane=${DXMT9_STKCOP_LANE:-day}
preset=${DXMT9_STKCOP_PRESET:-high}
renderer=${DXMT9_STKCOP_RENDERER:-renderer_r2.5}
vid_mode=${DXMT9_STKCOP_VID_MODE:-1280x720}
snd_targets=${DXMT9_STKCOP_SND_TARGETS:-}
extra_args_str=${DXMT9_STKCOP_EXTRA_ARGS--max-threads 2}
if [[ -n "$snd_targets" ]] && ! [[ "$snd_targets" =~ ^([4-9]|[12][0-9]|3[0-2])$ ]]; then
  echo "[stkcop] DXMT9_STKCOP_SND_TARGETS must be an integer 4..32, or empty" >&2
  exit 2
fi

case "$lane" in
  day)       test_file="dayBenchmark.test" ;;
  night)     test_file="NightBenchmark.test" ;;
  rain)      test_file="RainBenchmark.test" ;;
  sunshafts) test_file="SunShaftsBenchmark.test" ;;
  *)
    echo "[stkcop] unknown DXMT9_STKCOP_LANE '$lane'; expected day|night|rain|sunshafts" >&2
    exit 2
    ;;
esac
result_file="${lane}benchmark.result"

rspec="$app_root/BenchCfg/rspec_${preset}.ltx"
if [[ ! -f "$rspec" ]]; then
  echo "[stkcop] unknown DXMT9_STKCOP_PRESET '$preset' (missing $rspec)" >&2
  exit 2
fi

stage_stkcop_redist() {
  exp_require_var DXMT9_EXPERIMENT_PREFIX
  local syswow64="$DXMT9_EXPERIMENT_PREFIX/drive_c/windows/syswow64"
  if [[ ! -d "$syswow64" ]]; then
    echo "[stkcop] prefix syswow64 missing: $syswow64" >&2
    exit 2
  fi
  local staged=0
  local dll base
  for dll in "$redist_dir"/*.dll; do
    base=$(basename -- "$dll")
    if [[ ! -f "$syswow64/$base" ]] ||
       head -c 200 "$syswow64/$base" | grep -aq "Wine builtin DLL"; then
      cp "$dll" "$syswow64/$base"
      staged=$((staged + 1))
    fi
  done
  echo "[stkcop] native redist staged: $staged updated (of $(ls "$redist_dir"/*.dll | wc -l | tr -d ' '))"
}

generate_stkcop_config() {
  local appdata="$app_root/_appdata_"
  mkdir -p "$appdata"
  if [[ ! -e "$appdata/$test_file" && ! -L "$appdata/$test_file" ]]; then
    cp "$app_root/../commondocs/CallOfPripyatBench/_appdata_/$test_file" "$appdata/$test_file"
  fi
  {
    cat "$app_root/BenchCfg/base.cfg"
    echo
    cat "$rspec"
    printf 'renderer %s\nrs_fullscreen off\nvid_mode %s\nsnd_efx off\n' "$renderer" "$vid_mode"
    if [[ -n "$snd_targets" ]]; then printf 'snd_targets %s\n' "$snd_targets"; fi
  } > "$appdata/test.ltx"
  # The engine reads $app_data_root$/user.ltx earlier than the -ltx config;
  # keep both in sync so the renderer request is visible at every read point.
  cp "$appdata/test.ltx" "$appdata/user.ltx"
  if [[ -n "${DXMT9_EXPERIMENT_OUTPUT_DIR:-}" ]]; then
    mkdir -p "$DXMT9_EXPERIMENT_OUTPUT_DIR"
    cp "$appdata/test.ltx" "$DXMT9_EXPERIMENT_OUTPUT_DIR/stkcop-requested.ltx"
    printf 'lane=%s\nscene_test=%s\nprocess_nojit=true\nscene_nojit=true\nprofiler_hook=setup_hook skipped; see engine log for [stkcop] jit/debug marker\nsnd_targets_override=%s\nextra_args=%s\nqualification=%s\n' \
      "$lane" "$test_file" "${snd_targets:-unset}" "${extra_args_str}" \
      "snd_efx off, DLL overrides=${DXMT9_EXPERIMENT_WINE_DLLOVERRIDES:-default}" \
      > "$DXMT9_EXPERIMENT_OUTPUT_DIR/stkcop-controls.txt"
  fi
  echo "[stkcop] config: lane=$lane preset=$preset renderer=$renderer vid_mode=$vid_mode"
}

collect_stkcop_results() {
  local appdata="$app_root/_appdata_"
  local out_dir="${DXMT9_EXPERIMENT_OUTPUT_DIR:-}"
  if [[ -z "$out_dir" ]]; then
    return 0
  fi
  mkdir -p "$out_dir" || return 1
  if [[ -f "$appdata/user.ltx" ]]; then
    cp "$appdata/user.ltx" "$out_dir/stkcop-after-run.ltx" || return 1
  fi
  local f="$appdata/$result_file"
  if [[ -s "$f" && ! -L "$f" ]]; then
    cp "$f" "$out_dir/" || return 1
    echo "[stkcop] result: $result_file"
    sed 's/^/[stkcop-result] /' "$f" || return 1
  else
    echo "[stkcop] no .result produced (run killed early, crash, or benchmark did not finish)" >&2
  fi
  for f in "$appdata"/logs/xray_*.log; do
    if [[ -s "$f" && ! -L "$f" && "$f" -nt "$config_lock/started" ]]; then
      cp "$f" "$out_dir/xray_engine.log" || return 1
    fi
  done
}

# Config files belong to the shared app tree, not to a Wine prefix. Serialize
# every lane and restore exact prior bytes, including prior absence.
config_lock="$app_root/.dxmt9-experiment-config-lock"
if ! mkdir "$config_lock"; then
  echo "[stkcop] shared app is locked; do not remove the lock until its run has stopped" >&2
  exit 2
fi
config_ready=0
app_files=(_appdata_/test.ltx _appdata_/user.ltx gamedata/scripts/profiler.script
           gamedata/shaders/r2/_00_dxmt9_nojit.s
           "_appdata_/$test_file" "_appdata_/$result_file")
scripts_dir_preexisting=0
[[ -d "$app_root/gamedata/scripts" ]] && scripts_dir_preexisting=1
shaders_dir_preexisting=0
[[ -d "$app_root/gamedata/shaders" ]] && shaders_dir_preexisting=1
shaders_r2_dir_preexisting=0
[[ -d "$app_root/gamedata/shaders/r2" ]] && shaders_r2_dir_preexisting=1
backup_app_file() {
  local source="$app_root/$1" backup="$config_lock/$1"
  if [[ -e "$source" || -L "$source" ]]; then
    mkdir -p "$(dirname -- "$backup")"
    cp -pP -- "$source" "$backup"
  fi
}
restore_app_file() {
  local source="$app_root/$1" backup="$config_lock/$1"
  rm -f -- "$source" || return 1
  if [[ -e "$backup" || -L "$backup" ]]; then
    mkdir -p "$(dirname -- "$source")" || return 1
    cp -pP -- "$backup" "$source" || return 1
  fi
}
finish_stkcop() {
  local status=$?
  local restore_failed=0
  trap - EXIT
  if (( config_ready )); then
    if [[ -f "$config_lock/started" ]] && ! collect_stkcop_results; then
      (( status != 0 )) || status=1
    fi
    local name
    for name in "${app_files[@]}"; do
      if ! restore_app_file "$name"; then
        status=1 # Preserve the backup and lock if restoration fails.
        restore_failed=1
      fi
    done
    if (( scripts_dir_preexisting == 0 )); then
      rmdir "$app_root/gamedata/scripts" 2>/dev/null || true
    fi
    if (( shaders_r2_dir_preexisting == 0 )); then
      rmdir "$app_root/gamedata/shaders/r2" 2>/dev/null || true
    fi
    if (( shaders_dir_preexisting == 0 )); then
      rmdir "$app_root/gamedata/shaders" 2>/dev/null || true
    fi
    if (( restore_failed == 0 )); then
      rm -rf -- "$config_lock/_appdata_" "$config_lock/gamedata" "$config_lock/started" "$config_lock/scene.test"
    fi
  fi
  rmdir "$config_lock" || status=1
  exit "$status"
}
trap finish_stkcop EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -p "$app_root/_appdata_"
for config_name in "${app_files[@]}"; do
  backup_app_file "$config_name"
done
config_ready=1

exp_stage_dxmt9
if [[ "${DXMT9_STKCOP_USE_DXCA:-1}" == "1" ]]; then
  exp_stage_dxca
fi
stage_stkcop_redist
mkdir -p "$app_root/gamedata/scripts"
rm -f -- "$app_root/gamedata/scripts/profiler.script"
cat > "$app_root/gamedata/scripts/profiler.script" <<'EOF'
function setup_hook()
    pcall(function()
        local globals = getfenv(0)
        print("[stkcop] profiler hook skipped, jit=" .. type(rawget(globals, "jit")) .. ", debug=" .. type(rawget(globals, "debug")))
    end)
end
EOF
# xrRender_R2.dll calls luaopen_jit unconditionally without checking -nojit.
# Under Hadron/FEX (Broyojo/hadron#278, FEX-Emu/FEX#6243), LuaJIT 1.1.4 code
# reuse runs stale translations and corrupts .s shader loading (dropping lod,
# water_soft, combine_volumetric, accum_volumetric_sun, distort).
# Disable LuaJIT in xrRender_R2's Lua state before any shader script runs.
mkdir -p "$app_root/gamedata/shaders/r2"
rm -f -- "$app_root/gamedata/shaders/r2/_00_dxmt9_nojit.s"
cat > "$app_root/gamedata/shaders/r2/_00_dxmt9_nojit.s" <<'EOF'
local g = getfenv and getfenv(0) or _G
local j = g and rawget(g, "jit") or jit
if j and j.off then j.off() end
EOF
rm -f -- "$app_root/_appdata_/test.ltx" "$app_root/_appdata_/user.ltx"
generate_stkcop_config
scene_test="$app_root/_appdata_/$test_file"
tmp_test="$config_lock/scene.test"
# X-Ray reloads the scene command. A switch after -start may become
# part of the server arguments, so require it on the command's left.
if ! scene_nojit_count=$(awk '
  function flags(s, a, n, i, count) {
    n = split(s, a, /[[:space:]"]+/)
    for (i = 1; i <= n; i++) if (a[i] == "-nojit") count++
    return count + 0
  }
  {
    total += flags($0)
    pos = index($0, "-start server(")
    if (pos) before = flags(substr($0, 1, pos - 1))
    starts += gsub(/-start server\(/, "")
  }
  END {
    if (starts != 1 || total > 1 || total != before + 0) exit 1
    print total
  }' "$scene_test"); then
  echo "[stkcop] expected one '-start server(' with at most one preceding -nojit in $test_file" >&2
  exit 2
fi
if (( scene_nojit_count == 0 )); then
  sed 's/-start server(/-nojit -start server(/' "$scene_test" > "$tmp_test"
else
  cp -- "$scene_test" "$tmp_test"
fi
mv -f -- "$tmp_test" "$scene_test"
rm -f -- "$app_root/_appdata_/$result_file"

export DXMT9_EXPERIMENT_WORKDIR="$app_root"

read -r -a extra_args <<< "${extra_args_str}"
deduplicated_args=()
for arg in ${extra_args[@]+"${extra_args[@]}"}; do
  [[ "$arg" == -nojit ]] || deduplicated_args+=("$arg")
done
extra_args=(${deduplicated_args[@]+"${deduplicated_args[@]}"} -nojit)
echo "[stkcop] running lane=$lane via $test_file (-nojit)"
echo "[stkcop] args=${extra_args[*]}"
touch "$config_lock/started"
exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" \
  -ltx test.ltx -silent_error_mode -openautomate "$test_file" \
  ${extra_args[@]+"${extra_args[@]}"}

if [[ ! -s "$app_root/_appdata_/$result_file" || -L "$app_root/_appdata_/$result_file" ]]; then
  echo "[stkcop] engine exited successfully without producing a benchmark result" >&2
  exit 1
fi
