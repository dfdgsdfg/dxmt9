#!/usr/bin/env bash
# Shared staging and result-artifact helpers for native Direct3D 8.1 launchers.
# Source after common.sh.

exp_validate_d3d8_mode() {
  local tag=$1
  local mode=$2
  case "$mode" in
    dxmt9|wined3d|dxwrapper) ;;
    *)
      echo "[$tag] DXMT9_D3D8_MODE must be dxmt9|wined3d|dxwrapper" >&2
      exit 2
      ;;
  esac
}

exp_stage_d3d8_runtime() {
  local tag=$1
  local mode=$2
  local extra_overrides=$3
  shift 3

  exp_validate_d3d8_mode "$tag" "$mode"

  local suffix=${extra_overrides:+;$extra_overrides}
  if [[ "$mode" == dxmt9 ]]; then
    local dir stale
    for dir in "$@"; do
      for stale in d3d8.dll dxwrapper.ini dxwrapper.dll; do
        if [[ -f "$dir/$stale" ]]; then
          echo "[$tag] error: $dir/$stale would shadow dxmt9 d3d8.dll; remove it or set DXMT9_D3D8_MODE=dxwrapper" >&2
          exit 2
        fi
      done
    done

    local pe_dir=${DXMT9_D3D8_PE_BUILD_DIR:-"$exp_repo_root/build-win32-x86-builtin"}
    local d3d8_dll="$pe_dir/src/d3d8/d3d8.dll"
    if [[ ! -f "$d3d8_dll" ]]; then
      echo "[$tag] error: missing $d3d8_dll (build build-win32-x86-builtin or use DXMT9_D3D8_MODE=wined3d)" >&2
      exit 2
    fi

    exp_stage_dxmt9
    if [[ -n "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
      mkdir -p "$DXMT9_EXPERIMENT_PREFIX/drive_c/windows/syswow64"
      local staged_d3d8="$DXMT9_EXPERIMENT_PREFIX/drive_c/windows/syswow64/d3d8.dll"
      cp -f "$d3d8_dll" "$staged_d3d8"
      # Clear the 32-byte Wine builtin marker at DOS stub offset 0x40..0x60 so
      # d3d8=n loads dxmt9's PE shim cleanly without touching build outputs.
      bash "$exp_repo_root/scripts/run_python.sh" -c '
import pathlib, sys
p = pathlib.Path(sys.argv[1])
data = bytearray(p.read_bytes())
if len(data) >= 0x60 and data[0x40:0x50] == b"Wine builtin DLL":
    data[0x40:0x60] = b"\x00" * 32
    p.write_bytes(data)
' "$staged_d3d8"
    fi
    export DXMT9_EXPERIMENT_WINE_DLLOVERRIDES="d3d8=n;d3d9,winemetal_dxmt9=n,b${suffix}"
  elif [[ "$mode" == wined3d ]]; then
    export DXMT9_EXPERIMENT_WINE_DLLOVERRIDES="d3d8=b;d3d9=b${suffix}"
  else
    exp_stage_dxmt9
    export DXMT9_EXPERIMENT_WINE_DLLOVERRIDES="d3d9,winemetal_dxmt9=n,b;d3d8=n,b${suffix}"
  fi
}

exp_stage_d3d8_dsound_if_missing() {
  if [[ -z "${DXMT9_EXPERIMENT_PREFIX:-}" ]]; then
    return 0
  fi
  local syswow64_dsound="$DXMT9_EXPERIMENT_PREFIX/drive_c/windows/syswow64/dsound.dll"
  if [[ -f "$syswow64_dsound" ]]; then
    return 0
  fi
  local cand
  for cand in \
    "$exp_repo_root/experiments/wine/hadron-0.4.1/dist/lib/wine/i386-windows/dsound.dll" \
    "$exp_repo_root/experiments/wine/hadron-0.4.1-mtld3d-v0.19.1/dist/lib/wine/i386-windows/dsound.dll"; do
    if [[ -f "$cand" ]]; then
      mkdir -p "$(dirname -- "$syswow64_dsound")"
      cp "$cand" "$syswow64_dsound"
      break
    fi
  done
}

exp_d3d8_output_dir() {
  if [[ -n "${DXMT9_EXPERIMENT_OUTPUT_DIR:-}" ]]; then
    printf '%s\n' "$DXMT9_EXPERIMENT_OUTPUT_DIR"
  elif [[ -n "${DXMT9_EXPERIMENT_LOG:-}" ]]; then
    dirname -- "$DXMT9_EXPERIMENT_LOG"
  fi
}

exp_copy_d3d8_result_artifact() {
  local tag=$1
  local src_path=$2
  local dest_name=${3:-$(basename -- "$src_path")}
  local out_dir
  out_dir=$(exp_d3d8_output_dir || true)
  if [[ -n "$out_dir" && -f "$src_path" ]]; then
    mkdir -p "$out_dir/benchmark-results"
    local dest="$out_dir/benchmark-results/$dest_name"
    cp -f "$src_path" "$dest"
    echo "[$tag] result_artifact=$dest"
  fi
}
