#!/usr/bin/env bash
set -euo pipefail

exp_repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)

exp_log() {
  printf '[experiment] %s\n' "$*" >&2
}

exp_require_var() {
  local name=$1
  if [[ -z "${!name:-}" ]]; then
    exp_log "missing required environment variable: $name"
    exit 2
  fi
}

exp_wine_unix_dir() {
  local root=${DXMT9_EXPERIMENT_WINE_ROOT:-}
  if [[ -z "$root" ]]; then
    return 0
  fi

  if [[ "${DXMT9_EXPERIMENT_WINE_HOST_ARCH:-}" == arm64 ]]; then
    printf '%s\n' "$root/lib/wine/aarch64-unix"
  elif [[ -d "$root/lib/wine/x86_64-unix" ]]; then
    printf '%s\n' "$root/lib/wine/x86_64-unix"
  elif [[ -d "$root/lib/wine/aarch64-unix" ]]; then
    printf '%s\n' "$root/lib/wine/aarch64-unix"
  fi
}

exp_winctl_binary() {
  local arch=x64
  if [[ "$(exp_wine_unix_dir)" == */aarch64-unix ]]; then
    arch=x86
  fi
  printf '%s\n' "$exp_repo_root/tools/winctl/tool-winctl-$arch.exe"
}

exp_configure_wine() {
  local root=${DXMT9_EXPERIMENT_WINE_ROOT:-}
  if [[ -z "$root" || "$(exp_wine_unix_dir)" != */aarch64-unix ]]; then
    return 0
  fi
  # macOS strips DYLD_* when starting /bin/bash. Restore these here so
  # Wine and the GUI helper both find Hadron's own libraries.
  export DYLD_FALLBACK_LIBRARY_PATH="$root/ext/lib"
  export DYLD_LIBRARY_PATH="$root/lib/wine/aarch64-unix"
  export WINELOADER="${DXMT9_EXPERIMENT_WINE_BIN:-$root/bin/wine}"
  export WINESERVER="$root/bin/wineserver" WINEARCH=win64
  export WINEMSYNC="${WINEMSYNC:-0}" WINEESYNC="${WINEESYNC:-0}"
  export FEX_DISKCACHE="${FEX_DISKCACHE:-1}" FEX_DISKCACHEMAXFILESIZE="${FEX_DISKCACHEMAXFILESIZE:-4294967296}"
  export FEX_X87REDUCEDPRECISION="${FEX_X87REDUCEDPRECISION:-1}"
  if [[ "$root" == "$exp_repo_root/experiments/wine/hadron-0.4.1/dist" && -z "${DXMT9_WINE_MANIFEST_ID:-}" ]]; then
    export DXMT9_WINE_MANIFEST_ID=hadron-0.4.1
    export DXMT9_WINE_METAL_SURFACE_PROTOCOL=legacy-macdrv-symbols:hadron-0.4.1
  fi
}

exp_configure_wine

exp_configure_hud() {
  export MTL_HUD_ENABLED="${MTL_HUD_ENABLED:-1}"
  case "$(printf '%s' "${DXMT9_CONFIG:-}" | tr '[:upper:]' '[:lower:]')" in
    *dxmt9.huddetail=*)
      ;;
    *)
      if [[ -n "${DXMT9_CONFIG:-}" ]]; then
        export DXMT9_CONFIG="${DXMT9_CONFIG}; dxmt9.hudDetail=Full"
      else
        export DXMT9_CONFIG="dxmt9.hudDetail=Full"
      fi
      ;;
  esac
}

exp_configure_hud

# Render one profile-record field. An empty profile default (e.g. the debug
# profile's WINEDEBUG) is reported as the explicit token `unset` so the record
# never has a hole a reader could mistake for "not reported".
exp_profile_record_value() {
  if [[ -z "${1:-}" ]]; then
    printf 'unset'
  else
    printf '%s' "$1"
  fi
}

exp_resolve_profile_defaults() {
  # `perf` is the default because an experiment run is a measurement first:
  # the debug profile's Metal validation layer and debug-level logging cost
  # roughly 4x throughput (SFIV: 11.3 vs 43.0 sampled fps, 1.0 GB vs 22 MB of
  # log), which has already been misread once as a renderer regression.
  #
  # The trade-off this makes: the previous `debug` default meant every wild run
  # carried the Metal validation layer, so an API misuse was caught by whichever
  # run happened to hit it. That safety net is now opt-in. Anyone diagnosing a
  # wild failure — black screen, GPU fault, suspected API misuse — should set
  # `DXMT9_EXPERIMENT_PROFILE=debug`, which is where the validation layer and
  # debug logging now live. A run that measures anything must not. Concretely,
  # the runner's `scan_log_for_failures` "Metal API Validation" / "validation
  # error" markers can now only fire on a `debug` run.
  local exp_profile_raw
  if [[ -n "${DXMT9_EXPERIMENT_PROFILE:-}" ]]; then
    exp_profile_raw=$DXMT9_EXPERIMENT_PROFILE
    EXP_PROFILE_SOURCE=DXMT9_EXPERIMENT_PROFILE
  elif [[ -n "${DXMT9_PROFILE:-}" ]]; then
    exp_profile_raw=$DXMT9_PROFILE
    EXP_PROFILE_SOURCE=DXMT9_PROFILE
  else
    exp_profile_raw=perf
    EXP_PROFILE_SOURCE=default
  fi
  EXP_PROFILE_NAME=$(printf '%s' "$exp_profile_raw" | tr '[:upper:]' '[:lower:]')

  case "$EXP_PROFILE_NAME" in
    debug)
      EXP_DEFAULT_DXMT9_VALIDATE=1
      EXP_DEFAULT_DXMT9_LOG_LEVEL=debug
      EXP_DEFAULT_DXMT9_PERF_COUNTERS=
      EXP_DEFAULT_DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS=
      EXP_DEFAULT_WINEDEBUG=
      EXP_DEFAULT_DXMT9_OFFLOAD_COMMIT_REPLAY=
      EXP_DEFAULT_DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE=
      ;;
    perf)
      EXP_DEFAULT_DXMT9_VALIDATE=0
      EXP_DEFAULT_DXMT9_LOG_LEVEL=warn
      EXP_DEFAULT_DXMT9_PERF_COUNTERS=1
      EXP_DEFAULT_DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS=60
      EXP_DEFAULT_WINEDEBUG=-all
      # Offload remains promoted. Index reorder is a separate opt-in because
      # dynamic-index workloads can pay its candidate-build cost repeatedly.
      EXP_DEFAULT_DXMT9_OFFLOAD_COMMIT_REPLAY=1
      EXP_DEFAULT_DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE=0
      ;;
    *)
      exp_log "invalid DXMT9_EXPERIMENT_PROFILE: $EXP_PROFILE_NAME (expected debug or perf)"
      exit 2
      ;;
  esac

  # Record the configuration this run resolved, in the run's own output. The
  # runner captures launcher stdout/stderr into the run log, and
  # `run_experiment.py::extract_experiment_profile` parses this line back into
  # `result.json`'s `profile` object. A measurement artifact that does not say
  # what configuration produced it is how a profile mistake becomes a
  # multi-hour regression hunt.
  #
  # Values are the *effective* ones — `exp_run_wine_binary` lets a caller
  # override any single knob (`${DXMT9_LOG_LEVEL:-$EXP_DEFAULT_DXMT9_LOG_LEVEL}`),
  # so reporting the profile default alone could still misdescribe the run.
  exp_log "profile: name=$EXP_PROFILE_NAME source=$EXP_PROFILE_SOURCE"\
" validate=$(exp_profile_record_value "${DXMT9_VALIDATE:-$EXP_DEFAULT_DXMT9_VALIDATE}")"\
" log_level=$(exp_profile_record_value "${DXMT9_LOG_LEVEL:-$EXP_DEFAULT_DXMT9_LOG_LEVEL}")"\
" winedebug=$(exp_profile_record_value "${WINEDEBUG:-$EXP_DEFAULT_WINEDEBUG}")"\
" perf_counters=$(exp_profile_record_value "${DXMT9_PERF_COUNTERS:-$EXP_DEFAULT_DXMT9_PERF_COUNTERS}")"\
" offload_commit_replay=$(exp_profile_record_value "${DXMT9_OFFLOAD_COMMIT_REPLAY:-$EXP_DEFAULT_DXMT9_OFFLOAD_COMMIT_REPLAY}")"\
" optimize_opaque_depth_index_cache=$(exp_profile_record_value "${DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE:-$EXP_DEFAULT_DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE}")"
}

exp_stage_dxmt9() {
  if [[ "${DXMT9_EXPERIMENT_SKIP_STAGE:-}" == "1" ]]; then
    exp_log "skipping dxmt9 staging"
    return 0
  fi

  exp_require_var DXMT9_EXPERIMENT_PREFIX
  exp_require_var DXMT9_EXPERIMENT_UNIX_BUILD_DIR

  local -a cmd
  cmd=(bash "$exp_repo_root/scripts/install/install_heroic_wine.sh"
       --prefix "$DXMT9_EXPERIMENT_PREFIX"
       --unix-build-dir "$DXMT9_EXPERIMENT_UNIX_BUILD_DIR")

  if [[ "$(exp_wine_unix_dir)" == */aarch64-unix ]]; then
    cmd+=(--arch arm64 --wow64-only)
  else
    exp_require_var DXMT9_EXPERIMENT_PE_BUILD_DIR
    cmd+=(--pe-build-dir "$DXMT9_EXPERIMENT_PE_BUILD_DIR")
    if [[ -n "${DXMT9_EXPERIMENT_RUNTIME_PE_BUILD_DIR:-}" ]]; then
      cmd+=(--runtime-pe-build-dir "$DXMT9_EXPERIMENT_RUNTIME_PE_BUILD_DIR")
    fi
  fi

  if [[ -n "${DXMT9_EXPERIMENT_WOW64_PE_BUILD_DIR:-}" ]]; then
    cmd+=(--wow64-pe-build-dir "$DXMT9_EXPERIMENT_WOW64_PE_BUILD_DIR")
  fi

  if [[ -n "${DXMT9_EXPERIMENT_WOW64_RUNTIME_PE_BUILD_DIR:-}" ]]; then
    cmd+=(--wow64-runtime-pe-build-dir "$DXMT9_EXPERIMENT_WOW64_RUNTIME_PE_BUILD_DIR")
  fi

  if [[ -n "${DXMT9_EXPERIMENT_WINE_ROOT:-}" ]]; then
    cmd+=(--wine-root "$DXMT9_EXPERIMENT_WINE_ROOT")
  fi

  exp_log "staging dxmt9 runtime into prefix $DXMT9_EXPERIMENT_PREFIX"
  "${cmd[@]}"
}

exp_stage_dxca() {
  if [[ "${DXMT9_EXPERIMENT_SKIP_DXCA_STAGE:-}" == "1" ]]; then
    exp_log "skipping dxca staging"
    return 0
  fi

  local dxca_root=${DXCA_ROOT:-${exp_repo_root%/*}/sg/dxca}
  local wine_root=${DXMT9_EXPERIMENT_WINE_ROOT:-}
  local prefix_dir=${DXMT9_EXPERIMENT_PREFIX:-${WINEPREFIX:-}}
  if [[ -z "$wine_root" || ! -f "$dxca_root/scripts/wine/stage_dxca.py" || ! -x "$dxca_root/scripts/run_python.sh" ]]; then
    exp_log "skipping dxca staging (check DXCA_ROOT and Wine root)"
    return 0
  fi
  if [[ -z "$prefix_dir" ]]; then
    exp_log "dxca staging requires a Wine prefix"
    return 2
  fi

  local unix_arch unix_build_dir pe_build_dir pe_option
  local wow64_pe_build_dir="$dxca_root/build-win32-x86-builtin"
  if [[ "$(exp_wine_unix_dir)" == */aarch64-unix ]]; then
    unix_arch=aarch64
    unix_build_dir="$dxca_root/build-arm64-builtin"
    pe_build_dir="$dxca_root/build-win32-arm64x"
    pe_option=--pe-arm64x-build-dir
  else
    unix_arch=x86_64
    unix_build_dir="$dxca_root/build-x86_64-builtin"
    pe_build_dir="$dxca_root/build-win32-x64-builtin"
    pe_option=--pe-x64-build-dir
  fi

  if [[ ! -d "$unix_build_dir" || ! -d "$wow64_pe_build_dir" || ! -d "$pe_build_dir" ]]; then
    exp_log "skipping dxca staging (incomplete $unix_arch and WoW64 builds in $dxca_root)"
    return 0
  fi

  env -u VIRTUAL_ENV "$dxca_root/scripts/run_python.sh" "$dxca_root/scripts/wine/stage_dxca.py" \
    --wine-root "$wine_root" \
    --prefix "$prefix_dir" \
    --unix-arch "$unix_arch" \
    --unix-build-dir "$unix_build_dir" \
    --wow64-pe-build-dir "$wow64_pe_build_dir" \
    "$pe_option" "$pe_build_dir" \
    "$@" >/dev/null

  if [[ "$unix_arch" == aarch64 ]]; then
    local provider="$wine_root/lib/wine/aarch64-unix/winedxca.so"
    codesign --force --sign - "$provider"
    codesign -v "$provider"
  fi
  exp_log "staged dxca audio ($unix_arch${*:+ $*}) into $prefix_dir"
}

exp_run_wine_binary() {
  exp_require_var DXMT9_EXPERIMENT_WINE_BIN
  exp_require_var DXMT9_EXPERIMENT_PREFIX
  exp_require_var DXMT9_EXPERIMENT_BINARY
  exp_require_var DXMT9_EXPERIMENT_LOG

  local binary=${1:-"$DXMT9_EXPERIMENT_BINARY"}
  shift || true
  local dll_overrides=${DXMT9_EXPERIMENT_WINE_DLLOVERRIDES:-d3d9,winemetal_dxmt9=n,b}
  local workdir=${DXMT9_EXPERIMENT_WORKDIR:-$exp_repo_root}
  local log_dir
  log_dir=$(dirname -- "$DXMT9_EXPERIMENT_LOG")
  local wine_unix_dir
  wine_unix_dir=$(exp_wine_unix_dir)
  local dyld_library_path=${DYLD_LIBRARY_PATH:-}
  if [[ -n "$wine_unix_dir" && "$dyld_library_path" != "$wine_unix_dir" ]]; then
    dyld_library_path="$wine_unix_dir${dyld_library_path:+:$dyld_library_path}"
  fi
  local winemetal_so=${DXMT9_WINEMETAL_SO:-}
  if [[ -z "$winemetal_so" && -f "${DXMT9_EXPERIMENT_UNIX_BUILD_DIR:-}/winemetal/unix/winemetal_dxmt9.so" ]]; then
    winemetal_so="$DXMT9_EXPERIMENT_UNIX_BUILD_DIR/winemetal/unix/winemetal_dxmt9.so"
  fi
  exp_resolve_profile_defaults

  exp_log "running $binary profile=$EXP_PROFILE_NAME"
  if [[ -n "${DXMT9_EXPERIMENT_CX_BOTTLE:-}" ]]; then
    (
      cd "$workdir"
      CX_ROOT="${DXMT9_EXPERIMENT_WINE_ROOT:-}" \
      CX_BOTTLE="$DXMT9_EXPERIMENT_CX_BOTTLE" \
      WINEDEBUG="${WINEDEBUG:-$EXP_DEFAULT_WINEDEBUG}" \
      DYLD_LIBRARY_PATH="$dyld_library_path" \
      DXMT9_VALIDATE="${DXMT9_VALIDATE:-$EXP_DEFAULT_DXMT9_VALIDATE}" \
      DXMT9_PERF_COUNTERS="${DXMT9_PERF_COUNTERS:-$EXP_DEFAULT_DXMT9_PERF_COUNTERS}" \
      DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS="${DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS:-$EXP_DEFAULT_DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS}" \
      DXMT9_OFFLOAD_COMMIT_REPLAY="${DXMT9_OFFLOAD_COMMIT_REPLAY:-$EXP_DEFAULT_DXMT9_OFFLOAD_COMMIT_REPLAY}" \
      DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE="${DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE:-$EXP_DEFAULT_DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE}" \
      DXMT9_WINEMETAL_SO="$winemetal_so" \
      DXMT9_LOG_LEVEL="${DXMT9_LOG_LEVEL:-$EXP_DEFAULT_DXMT9_LOG_LEVEL}" \
      DXMT9_LOG_PATH="$log_dir" \
      "$DXMT9_EXPERIMENT_WINE_BIN" --bottle "$DXMT9_EXPERIMENT_CX_BOTTLE" --wait-all --dll "$dll_overrides" "$binary" "$@"
    )
  else
    (
      cd "$workdir"
      WINEPREFIX="$DXMT9_EXPERIMENT_PREFIX" \
      WINEDLLOVERRIDES="$dll_overrides" \
      WINEDEBUG="${WINEDEBUG:-$EXP_DEFAULT_WINEDEBUG}" \
      DYLD_LIBRARY_PATH="$dyld_library_path" \
      DXMT9_VALIDATE="${DXMT9_VALIDATE:-$EXP_DEFAULT_DXMT9_VALIDATE}" \
      DXMT9_PERF_COUNTERS="${DXMT9_PERF_COUNTERS:-$EXP_DEFAULT_DXMT9_PERF_COUNTERS}" \
      DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS="${DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS:-$EXP_DEFAULT_DXMT9_PERF_COUNTERS_PERIODIC_PRESENTS}" \
      DXMT9_OFFLOAD_COMMIT_REPLAY="${DXMT9_OFFLOAD_COMMIT_REPLAY:-$EXP_DEFAULT_DXMT9_OFFLOAD_COMMIT_REPLAY}" \
      DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE="${DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE:-$EXP_DEFAULT_DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE}" \
      DXMT9_WINEMETAL_SO="$winemetal_so" \
      DXMT9_LOG_LEVEL="${DXMT9_LOG_LEVEL:-$EXP_DEFAULT_DXMT9_LOG_LEVEL}" \
      DXMT9_LOG_PATH="$log_dir" \
      "$DXMT9_EXPERIMENT_WINE_BIN" "$binary" "$@"
    )
  fi
}
