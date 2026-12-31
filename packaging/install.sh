#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

usage() {
  cat <<'EOF'
Usage:
  ./install.sh <game-dir> [--arch auto|x64|x86|arm64ec|arm64x] [--wine-arch auto|x86_64|arm64] [--d3d8 auto|on|off] [--wine-prefix <dir>] [--retina-mode off|on] [--fex-x87 auto|on|off] [--wine-bin <path>] [--backup] [--cleanup-legacy-dxmt9] [--uninstall]
  ./install.sh --wine-prefix <dir> [--arch auto|x64|x86|arm64ec|arm64x] [--wine-arch auto|x86_64|arm64] [--d3d8 auto|on|off] [--retina-mode off|on] [--fex-x87 auto|on|off] [--wine-bin <path>] [--backup] [--cleanup-legacy-dxmt9] [--uninstall]
  ./install.sh --crossover <bottle> [--crossover-app <path>] [--overlay-root <dir>] [--d3d8 auto|on|off] [--retina-mode off|on] [--fex-x87 auto|on|off] [--backup] [--uninstall]
  ./install.sh --notproton [--notproton-dir <dir>] [--wine-arch auto|x86_64|arm64] [--d3d8 auto|on|off] [--uninstall]
  ./install.sh --clear-cache [--cache-dir <dir>]

Options:
  --arch auto|x64|x86|arm64ec|arm64x
                        Target PE architecture (default: auto, inspects .exe PE headers or prefix layout)
  --wine-arch auto|x86_64|arm64
                        Target Wine host architecture (default: auto)
  --d3d8 auto|on|off    Control 32-bit Direct3D 8.1 shim (d3d8.dll) installation for x86 games, Wine prefixes, and CrossOver i386-windows overlays (default: auto; installs when present in bundle)
  --wine-prefix <dir>   Standalone per-prefix install/uninstall when <game-dir> is omitted (stages native PE DLLs + winemetal_dxmt9.so into system32/syswow64, sets DllOverrides/RetinaMode/FEX x87); with <game-dir>, configures only RetinaMode and FEX x87 in <dir>
  --retina-mode off|on  Override RetinaMode when used with --wine-prefix or --crossover (default: off)
  --fex-x87 auto|on|off Control FEX_X87REDUCEDPRECISION=1 setup with --wine-prefix or --crossover (default: auto; sets only for libwow64fex.dll or FEX-backed xtajit.dll prefixes/overlays if unset)
  --wine-bin <path>     Explicit wine executable for --wine-prefix registry setup
  --crossover <bottle>  Install/uninstall a non-destructive CX_ROOT overlay for a CrossOver bottle name or path
  --crossover-app <path>
                        Path to CrossOver.app (or Contents/SharedSupport/CrossOver)
  --overlay-root <dir>  Base directory for per-bottle CrossOver overlays (default: ~/Library/Application Support/dxmt9/CrossOverBottles)
  --notproton           Install/uninstall dxmt9 as a NotProton per-game Steam plugin + bridge variant
  --notproton-dir <dir> NotProton support directory (default: ~/Library/Application Support/notproton)
  --backup              Back up existing files as <name>.dxmt9-bak before overwriting
  --cleanup-legacy-dxmt9
                        Remove only dxmt9-owned legacy unqualified winemetal.dll/so
                        (never removes upstream DXMT or unknown winemetal binaries)
  --uninstall           Remove dxmt9-owned files from <game-dir> and restore backups
  --clear-cache         Delete only dxmt9-shaders-v*.metallib-archive* cache files
  --cache-dir <dir>     Explicit shader cache directory for --clear-cache
  -h, --help            Show this help message
EOF
}

pe_arch_of_file() {
  exe="$1"
  # Check MZ signature ("4d 5a")
  mz=$(dd if="$exe" bs=1 count=2 2>/dev/null | od -An -tx1 | tr -d ' \n')
  [ "$mz" = "4d5a" ] || return 1

  # e_lfanew at offset 0x3c (60), little-endian uint32
  lfanew_hex=$(dd if="$exe" bs=1 skip=60 count=4 2>/dev/null | od -An -tx1 | tr -d ' \n')
  [ "${#lfanew_hex}" -eq 8 ] || return 1
  b0=$(printf '%s' "$lfanew_hex" | cut -c1-2)
  b1=$(printf '%s' "$lfanew_hex" | cut -c3-4)
  b2=$(printf '%s' "$lfanew_hex" | cut -c5-6)
  b3=$(printf '%s' "$lfanew_hex" | cut -c7-8)
  pe_off=$(printf '%d' "0x${b3}${b2}${b1}${b0}" 2>/dev/null) || return 1

  # Verify PE\0\0 signature ("50 45 00 00")
  pe_sig=$(dd if="$exe" bs=1 skip="$pe_off" count=4 2>/dev/null | od -An -tx1 | tr -d ' \n')
  [ "$pe_sig" = "50450000" ] || return 1

  # COFF Machine field is immediately after the 4-byte PE signature (pe_off + 4)
  mach_off=$((pe_off + 4))
  mach_hex=$(dd if="$exe" bs=1 skip="$mach_off" count=2 2>/dev/null | od -An -tx1 | tr -d ' \n')
  case "$mach_hex" in
    4c01) printf 'x86\n'; return 0 ;;
    6486) printf 'x64\n'; return 0 ;;
    64aa|41a6|4ea6) printf 'arm64_native\n'; return 0 ;;
  esac

  # Synthetic PEs (Machine == 0000) fall back to OptionalHeader.Magic (pe_off + 24)
  magic_off=$((pe_off + 24))
  magic_hex=$(dd if="$exe" bs=1 skip="$magic_off" count=2 2>/dev/null | od -An -tx1 | tr -d ' \n')
  case "$magic_hex" in
    0b01) printf 'x86\n'; return 0 ;;
    0b02) printf 'x64\n'; return 0 ;;
    *) return 1 ;;
  esac
}

preferred_arm64_pe_lane() {
  if [ -d "$SCRIPT_DIR/pe/arm64x" ]; then
    printf 'arm64x\n'
  elif [ -d "$SCRIPT_DIR/pe/arm64ec" ]; then
    printf 'arm64ec\n'
  else
    return 1
  fi
}

detect_game_arch() {
  dir="$1"
  wine_arch="$2"
  found_x86=0
  found_x64=0
  found_arm64=0
  for f in "$dir"/*.exe "$dir"/*.EXE; do
    [ -f "$f" ] || continue
    arch=$(pe_arch_of_file "$f" 2>/dev/null || true)
    case "$arch" in
      x86) found_x86=1 ;;
      x64) found_x64=1 ;;
      arm64_native) found_arm64=1 ;;
    esac
  done
  kinds=$((found_x86 + found_x64 + found_arm64))
  if [ "$kinds" -gt 1 ]; then
    printf 'error: multiple PE architectures found in %s; pass --arch explicitly\n' "$dir" >&2
    return 1
  fi
  if [ "$found_arm64" -eq 1 ]; then
    if ! preferred_arm64_pe_lane; then
      printf 'error: ARM64 PE executable detected in %s, but bundle lacks pe/arm64x or pe/arm64ec\n' "$dir" >&2
      return 1
    fi
    return 0
  fi
  if [ "$found_x64" -eq 1 ]; then
    if [ "$wine_arch" = "arm64" ]; then
      if ! preferred_arm64_pe_lane; then
        printf 'error: --wine-arch arm64 requested for 64-bit executable in %s, but bundle lacks pe/arm64x or pe/arm64ec\n' "$dir" >&2
        return 1
      fi
      return 0
    fi
    printf 'x64\n'
    return 0
  fi
  if [ "$found_x86" -eq 1 ]; then
    printf 'x86\n'
    return 0
  fi
  printf 'error: no PE executable found in %s to auto-detect architecture; pass --arch x64, x86, arm64ec, or arm64x\n' "$dir" >&2
  return 1
}

select_unix_so() {
  arch="$1"
  wine_arch="$2"
  if [ "$wine_arch" = "auto" ] && { [ "$arch" = "arm64ec" ] || [ "$arch" = "arm64x" ]; }; then
    wine_arch="arm64"
  fi
  case "$wine_arch" in
    arm64)
      for cand in \
        "$SCRIPT_DIR/unix/universal/winemetal_dxmt9.so" \
        "$SCRIPT_DIR/unix/aarch64-unix/winemetal_dxmt9.so"
      do
        if [ -f "$cand" ]; then
          printf '%s\n' "$cand"
          return 0
        fi
      done
      ;;
    x86_64)
      for cand in \
        "$SCRIPT_DIR/unix/x86_64-unix/winemetal_dxmt9.so" \
        "$SCRIPT_DIR/unix/universal/winemetal_dxmt9.so"
      do
        if [ -f "$cand" ]; then
          printf '%s\n' "$cand"
          return 0
        fi
      done
      ;;
    auto)
      for cand in \
        "$SCRIPT_DIR/unix/universal/winemetal_dxmt9.so" \
        "$SCRIPT_DIR/unix/x86_64-unix/winemetal_dxmt9.so" \
        "$SCRIPT_DIR/unix/aarch64-unix/winemetal_dxmt9.so"
      do
        if [ -f "$cand" ]; then
          printf '%s\n' "$cand"
          return 0
        fi
      done
      ;;
    *)
      printf 'error: invalid --wine-arch %s (expected auto, x86_64, or arm64)\n' "$wine_arch" >&2
      return 2
      ;;
  esac
  printf '%s/unix/x86_64-unix/winemetal_dxmt9.so\n' "$SCRIPT_DIR"
}

resolve_cache_dir() {
  explicit="$1"
  if [ -n "$explicit" ]; then
    printf '%s\n' "$explicit"
    return 0
  fi
  if [ -n "${DXMT9_CACHE_DIR:-}" ]; then
    printf '%s\n' "$DXMT9_CACHE_DIR"
    return 0
  fi
  if [ -n "${XDG_CACHE_HOME:-}" ]; then
    printf '%s/dxmt9\n' "$XDG_CACHE_HOME"
    return 0
  fi
  printf '%s/Library/Caches/dxmt9\n' "${HOME:-/tmp}"
}

clear_cache() {
  cache_dir=$(resolve_cache_dir "$1")
  if [ ! -d "$cache_dir" ]; then
    printf 'dxmt9 shader cache directory not found (%s); nothing to remove (0 files, 0 bytes).\n' "$cache_dir"
    return 0
  fi
  removed=0
  freed=0
  for item in "$cache_dir"/dxmt9-shaders-v*.metallib-archive*; do
    [ -f "$item" ] || continue
    size=$(wc -c < "$item" | tr -d ' ')
    rm -f -- "$item"
    removed=$((removed + 1))
    freed=$((freed + size))
  done
  printf 'Cleared %d dxmt9 shader cache file(s) (%d bytes) from %s\n' "$removed" "$freed" "$cache_dir"
}

normalize_bool_token() {
  printf '%s' "$1" | tr '[:upper:]' '[:lower:]' | sed 's/^[[:space:]"]*//;s/[[:space:]"]*$//'
}

resolve_retina_mode_for_install() {
  explicit="$1"
  game_dir="$2"
  if [ -n "$explicit" ]; then
    case "$(normalize_bool_token "$explicit")" in
      on|true|1|yes|y) printf 'Y\n'; return 0 ;;
      off|false|0|no|n) printf 'N\n'; return 0 ;;
      *)
        printf 'error: invalid --retina-mode %s (expected off or on)\n' "$explicit" >&2
        return 2
        ;;
    esac
  fi
  if [ -n "${DXMT9_RETINA_MODE:-}" ]; then
    case "$(normalize_bool_token "$DXMT9_RETINA_MODE")" in
      on|true|1|yes|y) printf 'Y\n'; return 0 ;;
      off|false|0|no|n) printf 'N\n'; return 0 ;;
    esac
  fi
  conf_file="$game_dir/dxmt9.conf"
  if [ -f "$conf_file" ]; then
    conf_val=$(awk -F= '
      /^[[:space:]]*#/ || /^[[:space:]]*$/ { next }
      /^[[:space:]]*\[/ { next }
      {
        k = tolower($1)
        gsub(/^[[:space:]]+|[[:space:]]+$/, "", k)
        if (k == "dxmt9.retinamode" || k == "dxmt9.retina") {
          v = $2
          sub(/#.*/, "", v)
          gsub(/^[[:space:]"]+|[[:space:]"\r]+$/, "", v)
          val = tolower(v)
        }
      }
      END { if (val != "") print val }
    ' "$conf_file")
    case "$conf_val" in
      true|1|yes|on|y) printf 'Y\n'; return 0 ;;
      false|0|no|off|n) printf 'N\n'; return 0 ;;
    esac
  fi
  printf 'N\n'
}

apply_wine_retina_mode() {
  wine_prefix="$1"
  retina_val="$2"
  wine_bin="$3"
  if [ ! -d "$wine_prefix" ]; then
    printf 'error: Wine prefix does not exist: %s\n' "$wine_prefix" >&2
    return 1
  fi
  if [ -z "$wine_bin" ]; then
    wine_bin="${WINE:-$(command -v wine 2>/dev/null || true)}"
  fi
  if [ -z "$wine_bin" ] || [ ! -x "$wine_bin" ]; then
    printf 'error: wine executable not found; pass --wine-bin <path> or set WINE\n' >&2
    return 1
  fi
  WINEPREFIX="$wine_prefix" WINEDEBUG=-all "$wine_bin" reg add \
    'HKCU\Software\Wine\Mac Driver' /v RetinaMode /t REG_SZ /d "$retina_val" /f >/dev/null
  printf 'Set Wine Mac Driver RetinaMode=%s in %s\n' "$retina_val" "$wine_prefix"
}

detect_wow64_x86_emulator() {
  wine_prefix="$1"
  [ -f "$wine_prefix/system.reg" ] || return 1
  awk '
    /^\[/ {
      sec = tolower($0)
      sub(/^[[:space:]]*\[/, "", sec)
      sub(/\].*$/, "", sec)
      gsub(/\r/, "", sec)
      in_sec = (sec == "software\\\\microsoft\\\\wow64\\\\x86")
      next
    }
    in_sec && /^@="/ {
      val = $0
      sub(/^@="/, "", val)
      sub(/"[[:space:]\r]*$/, "", val)
      print val
      found = 1
      exit
    }
    END { exit (found ? 0 : 1) }
  ' "$wine_prefix/system.reg"
}

file_has_fex_marker() {
  dll_path="$1"
  [ -f "$dll_path" ] && LC_ALL=C grep -a -q "FEX_X87REDUCEDPRECISION" "$dll_path" 2>/dev/null
}

is_fex_wow64_prefix() {
  wine_prefix="$1"
  wine_bin="${2:-}"
  emu=$(detect_wow64_x86_emulator "$wine_prefix" 2>/dev/null || true)
  emu_lower=$(normalize_bool_token "$emu")
  case "$emu_lower" in
    libwow64fex.dll)
      return 0
      ;;
    xtajit.dll)
      if file_has_fex_marker "$wine_prefix/drive_c/windows/system32/xtajit.dll"; then
        return 0
      fi
      if [ -n "$wine_bin" ]; then
        wdir=$(CDPATH= cd -- "$(dirname -- "$wine_bin")" 2>/dev/null && pwd) || wdir=""
        if [ -n "$wdir" ]; then
          for cand in \
            "$wdir/libwow64fex.so" \
            "$wdir/../lib/wine/aarch64-unix/libwow64fex.so" \
            "$wdir/../../../libwow64fex.so" \
            "$wdir/../../../../aarch64-unix/libwow64fex.so"
          do
            [ -f "$cand" ] && return 0
          done
          for cand in \
            "$wdir/../lib/wine/aarch64-windows/xtajit.dll" \
            "$wdir/../../../../aarch64-windows/xtajit.dll"
          do
            file_has_fex_marker "$cand" && return 0
          done
        fi
      fi
      return 1
      ;;
    *)
      return 1
      ;;
  esac
}

is_crossover_fex_root() {
  cx_root="$1"
  [ -f "$cx_root/lib/wine/aarch64-unix/libwow64fex.so" ] && return 0
  file_has_fex_marker "$cx_root/lib/wine/aarch64-windows/xtajit.dll"
}

apply_wine_fex_x87_precision() {
  wine_prefix="$1"
  mode="$2"
  wine_bin="$3"
  [ "$mode" = "off" ] && return 0
  if [ ! -d "$wine_prefix" ]; then
    printf 'error: Wine prefix does not exist: %s\n' "$wine_prefix" >&2
    return 1
  fi
  if [ -z "$wine_bin" ]; then
    wine_bin="${WINE:-$(command -v wine 2>/dev/null || true)}"
  fi
  if [ -z "$wine_bin" ] || [ ! -x "$wine_bin" ]; then
    printf 'error: wine executable not found; pass --wine-bin <path> or set WINE\n' >&2
    return 1
  fi
  if [ "$mode" = "auto" ]; then
    is_fex_wow64_prefix "$wine_prefix" "$wine_bin" || return 0
    if WINEPREFIX="$wine_prefix" WINEDEBUG=-all "$wine_bin" reg query \
      'HKLM\System\CurrentControlSet\Control\Session Manager\Environment' \
      /v FEX_X87REDUCEDPRECISION >/dev/null 2>&1; then
      printf 'Preserving existing FEX_X87REDUCEDPRECISION in %s\n' "$wine_prefix"
      return 0
    fi
  fi
  WINEPREFIX="$wine_prefix" WINEDEBUG=-all "$wine_bin" reg add \
    'HKLM\System\CurrentControlSet\Control\Session Manager\Environment' \
    /v FEX_X87REDUCEDPRECISION /t REG_SZ /d 1 /f >/dev/null
  printf 'Set FEX_X87REDUCEDPRECISION=1 in %s\n' "$wine_prefix"
}

classify_legacy_winemetal() {
  artifact="$1"
  [ -f "$artifact" ] || { printf 'absent\n'; return 0; }
  # Identify dxmt9-owned legacy unqualified winemetal.{dll,so} by explicit
  # dxmt9 ABI markers; anything else (upstream DXMT or unknown) is preserved.
  if LC_ALL=C grep -aqE 'dxmt9_winemetal_unix_call|dxmt9c_factory_create|dxmt9-winemetal-v1|DXMT9_WINEMETAL_SO' "$artifact" 2>/dev/null; then
    printf 'dxmt9-legacy\n'
  else
    printf 'foreign\n'
  fi
}

handle_legacy_unqualified_artifacts() {
  dir="$1"
  cleanup="$2"
  for legacy_name in winemetal.dll winemetal.so; do
    legacy_path="$dir/$legacy_name"
    [ -e "$legacy_path" ] || continue
    owner=$(classify_legacy_winemetal "$legacy_path")
    if [ "$owner" = "dxmt9-legacy" ]; then
      if [ "$cleanup" -eq 1 ]; then
        if [ "$BACKUP" -eq 1 ] && [ ! -e "$legacy_path.dxmt9-bak" ]; then
          mv -- "$legacy_path" "$legacy_path.dxmt9-bak"
        else
          rm -f -- "$legacy_path"
        fi
        printf 'Removed legacy dxmt9-owned %s\n' "$legacy_path"
      else
        printf 'note: legacy dxmt9-owned %s detected (re-run with --cleanup-legacy-dxmt9 to remove)\n' "$legacy_path" >&2
      fi
    else
      printf 'note: preserving non-dxmt9 %s (provenance=%s)\n' "$legacy_path" "$owner" >&2
    fi
  done
}

is_dxmt9_d3d8() {
  artifact="$1"
  [ -f "$artifact" ] || return 1
  LC_ALL=C grep -aqE 'N5dxmt94d3d8|DXMT9_PE_FORCE_RECORDER_LOCK|dxmt9-d3d8' "$artifact" 2>/dev/null
}

GAME_DIR=""
ARCH="auto"
WINE_ARCH="auto"
D3D8_MODE="auto"
WINE_PREFIX=""
RETINA_MODE=""
FEX_X87=""
WINE_BIN=""
CROSSOVER_BOTTLE=""
CROSSOVER_APP=""
OVERLAY_ROOT=""
NOTPROTON_MODE=0
NOTPROTON_DIR=""
BACKUP=0
CLEANUP_LEGACY=0
UNINSTALL=0
CLEAR_CACHE=0
CACHE_DIR=""

codesign_if_macho() {
  target="$1"
  [ -f "$target" ] || return 0
  command -v codesign >/dev/null 2>&1 || return 0
  magic=$(dd if="$target" bs=1 count=4 2>/dev/null | od -An -tx1 | tr -d ' \n')
  case "$magic" in
    cffaedfe|cefaedfe|cafebabe|bebafeca|fedcfaed|fedccefa)
      codesign --force --sign - "$target" >/dev/null 2>&1 || \
        printf 'warning: ad-hoc codesign failed for %s\n' "$target" >&2
      ;;
  esac
}

resolve_crossover_bottle() {
  spec="$1"
  case "$spec" in
    */*)
      bottle_dir="$spec"
      ;;
    *)
      if [ -d "$spec" ] && [ -f "$spec/cxbottle.conf" ]; then
        bottle_dir="$spec"
      else
        bottle_dir="${HOME:-/tmp}/Library/Application Support/CrossOver/Bottles/$spec"
      fi
      ;;
  esac
  if [ ! -d "$bottle_dir" ] || [ ! -f "$bottle_dir/cxbottle.conf" ]; then
    printf 'error: CrossOver bottle not found or missing cxbottle.conf: %s\n' "$bottle_dir" >&2
    return 1
  fi
  (CDPATH= cd -- "$bottle_dir" && pwd -P)
}

resolve_crossover_root() {
  explicit="$1"
  if [ -n "$explicit" ]; then
    if [ -d "$explicit/Contents/SharedSupport/CrossOver" ]; then
      (CDPATH= cd -- "$explicit/Contents/SharedSupport/CrossOver" && pwd -P)
      return 0
    fi
    if [ -d "$explicit/lib/wine" ]; then
      (CDPATH= cd -- "$explicit" && pwd -P)
      return 0
    fi
    printf 'error: invalid --crossover-app path: %s\n' "$explicit" >&2
    return 1
  fi
  for cand in \
    "/Applications/CrossOver.app/Contents/SharedSupport/CrossOver" \
    "${HOME:-/tmp}/Applications/CrossOver.app/Contents/SharedSupport/CrossOver" \
    "/Applications/CrossOver Preview.app/Contents/SharedSupport/CrossOver" \
    "${HOME:-/tmp}/Applications/CrossOver Preview.app/Contents/SharedSupport/CrossOver"
  do
    if [ -d "$cand/lib/wine" ]; then
      (CDPATH= cd -- "$cand" && pwd -P)
      return 0
    fi
  done
  printf 'error: could not locate CrossOver.app; pass --crossover-app <path>\n' >&2
  return 1
}

canonicalize_path() {
  raw="$1"
  if [ -d "$raw" ]; then
    (CDPATH= cd -- "$raw" && pwd -P)
    return 0
  fi
  parent=$(dirname -- "$raw")
  base=$(basename -- "$raw")
  if [ "$parent" = "$raw" ]; then
    printf '%s\n' "$raw"
    return 0
  fi
  canon_parent=$(canonicalize_path "$parent")
  case "$canon_parent" in
    /) printf '/%s\n' "$base" ;;
    *) printf '%s/%s\n' "$canon_parent" "$base" ;;
  esac
}

select_unix_so_exact() {
  unix_subdir="$1"
  for cand in \
    "$SCRIPT_DIR/unix/universal/winemetal_dxmt9.so" \
    "$SCRIPT_DIR/unix/$unix_subdir/winemetal_dxmt9.so"
  do
    if [ -f "$cand" ]; then
      printf '%s\n' "$cand"
      return 0
    fi
  done
  return 1
}

read_cxbottle_wine_arch() {
  conf="$1"
  [ -f "$conf" ] || { printf 'win64\n'; return 0; }
  val=$(awk '
    /^[[:space:]]*\[/ {
      sec = tolower($0)
      sub(/^[[:space:]]*\[/, "", sec)
      sub(/\].*$/, "", sec)
      gsub(/^[[:space:]]+|[[:space:]]+|\r$/, "", sec)
      in_bottle = (sec == "bottle")
      next
    }
    in_bottle && $0 ~ /^[[:space:]]*"WineArch"[[:space:]]*=/ {
      v = $0
      sub(/^[^=]*=/, "", v)
      gsub(/^[[:space:]"]+|[[:space:]"\r]+$/, "", v)
      print tolower(v)
      found = 1
      exit
    }
    END { if (!found) print "win64" }
  ' "$conf")
  printf '%s\n' "${val:-win64}"
}

crossover_overlay_dir() {
  bottle_dir="$1"
  root_override="$2"
  base_root="${root_override:-${HOME:-/tmp}/Library/Application Support/dxmt9/CrossOverBottles}"
  base_root=$(canonicalize_path "$base_root")
  leaf=$(basename "$bottle_dir" | tr -cs 'A-Za-z0-9._-' '_' | sed 's/^_*//;s/_*$//')
  [ -n "$leaf" ] || leaf="bottle"
  hash=$(printf '%s' "$bottle_dir" | cksum | awk '{print $1}')
  printf '%s/%s-%s\n' "$base_root" "$leaf" "$hash"
}

marker_value() {
  marker="$1"
  key="$2"
  [ -f "$marker" ] || return 0
  awk -v k="$key" '
    index($0, k "=") == 1 {
      print substr($0, length(k) + 2)
      exit
    }
  ' "$marker"
}

get_cxbottle_env_var() {
  conf="$1"
  key="$2"
  [ -f "$conf" ] || return 0
  awk -v k="$key" '
    /^[[:space:]]*\[/ {
      sec = tolower($0)
      sub(/^[[:space:]]*\[/, "", sec)
      sub(/\].*$/, "", sec)
      gsub(/^[[:space:]]+|[[:space:]]+|\r$/, "", sec)
      in_env = (sec == "environmentvariables")
      next
    }
    in_env {
      prefix = "\"" k "\""
      line = $0
      sub(/^[[:space:]]+/, "", line)
      if (index(line, prefix) == 1) {
        rest = substr(line, length(prefix) + 1)
        if (rest ~ /^[[:space:]]*=/) {
          print
          exit
        }
      }
    }
  ' "$conf"
}

update_cxbottle_env_var() {
  conf="$1"
  key="$2"
  val="$3"
  tmp="$conf.dxmt9-tmp.$$"
  awk -v k="$key" -v v="$val" '
    function is_key(line,    prefix, rest) {
      prefix = "\"" k "\""
      sub(/^[[:space:]]+/, "", line)
      if (index(line, prefix) != 1) return 0
      rest = substr(line, length(prefix) + 1)
      return (rest ~ /^[[:space:]]*=/)
    }
    BEGIN {
      in_env = 0
      saw_env = 0
      replaced = 0
    }
    /^[[:space:]]*\[/ {
      if (in_env && !replaced) {
        print "\"" k "\" = \"" v "\""
        replaced = 1
      }
      sec = tolower($0)
      sub(/^[[:space:]]*\[/, "", sec)
      sub(/\].*$/, "", sec)
      gsub(/^[[:space:]]+|[[:space:]]+|\r$/, "", sec)
      in_env = (sec == "environmentvariables")
      if (in_env) saw_env = 1
      print
      next
    }
    in_env && is_key($0) {
      if (!replaced) {
        print "\"" k "\" = \"" v "\""
        replaced = 1
      }
      next
    }
    { print }
    END {
      if (in_env && !replaced) {
        print "\"" k "\" = \"" v "\""
      } else if (!saw_env) {
        print ""
        print "[EnvironmentVariables]"
        print "\"" k "\" = \"" v "\""
      }
    }
  ' "$conf" > "$tmp"
  mv -f -- "$tmp" "$conf"
}

restore_cxbottle_env_var() {
  conf="$1"
  key="$2"
  prev_line="$3"
  tmp="$conf.dxmt9-tmp.$$"
  awk -v k="$key" -v prev="$prev_line" '
    function is_key(line,    prefix, rest) {
      prefix = "\"" k "\""
      sub(/^[[:space:]]+/, "", line)
      if (index(line, prefix) != 1) return 0
      rest = substr(line, length(prefix) + 1)
      return (rest ~ /^[[:space:]]*=/)
    }
    BEGIN { in_env = 0; restored = 0 }
    /^[[:space:]]*\[/ {
      if (in_env && !restored && prev != "") {
        print prev
        restored = 1
      }
      sec = tolower($0)
      sub(/^[[:space:]]*\[/, "", sec)
      sub(/\].*$/, "", sec)
      gsub(/^[[:space:]]+|[[:space:]]+|\r$/, "", sec)
      in_env = (sec == "environmentvariables")
      print
      next
    }
    in_env && is_key($0) {
      if (prev != "" && !restored) {
        print prev
        restored = 1
      }
      next
    }
    { print }
    END {
      if (in_env && !restored && prev != "") {
        print prev
      }
    }
  ' "$conf" > "$tmp"
  mv -f -- "$tmp" "$conf"
}

update_cxbottle_cx_root() {
  update_cxbottle_env_var "$1" "CX_ROOT" "$2"
}

restore_cxbottle_cx_root() {
  restore_cxbottle_env_var "$1" "CX_ROOT" "$2"
}

pe_references_dll() {
  pe_file="$1"
  needle="$2"
  [ -f "$pe_file" ] || return 1
  LC_ALL=C grep -aiFq "$needle" "$pe_file" 2>/dev/null
}

stage_crossover_bottle_dll() {
  dep_src="$1"
  dst_dir="$2"
  marker_file="$3"
  managed_list="$4"
  [ -f "$dep_src" ] || return 0
  dep=$(basename "$dep_src")
  dst="$dst_dir/$dep"
  already_managed=0
  if [ -n "$managed_list" ]; then
    if printf '%s\n' "$managed_list" | grep -Fxq "$dst"; then
      already_managed=1
    fi
  fi
  if [ "$already_managed" -eq 0 ] && [ -e "$dst" ] && [ ! -e "$dst.dxmt9-bak" ]; then
    mv -- "$dst" "$dst.dxmt9-bak"
  fi
  cp -f -- "$dep_src" "$dst"
  printf 'runtime_dll=%s\n' "$dst" >> "$marker_file"
}

install_crossover_overlay() {
  bottle_dir=$(resolve_crossover_bottle "$CROSSOVER_BOTTLE")
  cx_root=$(resolve_crossover_root "$CROSSOVER_APP")
  overlay_dir=$(crossover_overlay_dir "$bottle_dir" "$OVERLAY_ROOT")

  case "$overlay_dir/" in
    "$cx_root"/*)
      printf 'error: refusing to place overlay inside CrossOver.app (%s)\n' "$overlay_dir" >&2
      exit 1
      ;;
  esac

  # Match CrossOver Preview bin/wine host selection (win64 uses x86_64 when lib/x86_64 exists).
  bottle_wine_arch=$(read_cxbottle_wine_arch "$bottle_dir/cxbottle.conf")
  if [ -e "$cx_root/lib/wine/aarch64-unix/ntdll.so" ]; then
    if [ "$bottle_wine_arch" = "win64" ] && [ -e "$cx_root/lib/wine/x86_64-unix/ntdll.so" ] && [ -d "$cx_root/lib/x86_64" ]; then
      cx_host_unix="x86_64-unix"
      cx_active_pe="x86_64-windows"
    else
      cx_host_unix="aarch64-unix"
      cx_active_pe="aarch64-windows"
    fi
  elif [ -e "$cx_root/lib/wine/x86_64-unix/ntdll.so" ]; then
    cx_host_unix="x86_64-unix"
    cx_active_pe="x86_64-windows"
  else
    printf 'error: could not detect host unix directory under %s/lib/wine\n' "$cx_root" >&2
    exit 1
  fi

  active_builtin="$SCRIPT_DIR/builtin/$cx_active_pe"
  x86_builtin="$SCRIPT_DIR/builtin/i386-windows"
  unix_so=$(select_unix_so_exact "$cx_host_unix" 2>/dev/null || true)

  [ -f "$active_builtin/d3d9.dll" ] || { printf 'error: missing %s/d3d9.dll (package with --include-crossover-builtin)\n' "$active_builtin" >&2; exit 1; }
  [ -f "$active_builtin/winemetal_dxmt9.dll" ] || { printf 'error: missing %s/winemetal_dxmt9.dll (package with --include-crossover-builtin)\n' "$active_builtin" >&2; exit 1; }
  if [ -d "$cx_root/lib/wine/i386-windows" ]; then
    [ -f "$x86_builtin/d3d9.dll" ] || { printf 'error: missing %s/d3d9.dll (package with --include-crossover-builtin)\n' "$x86_builtin" >&2; exit 1; }
    [ -f "$x86_builtin/winemetal_dxmt9.dll" ] || { printf 'error: missing %s/winemetal_dxmt9.dll (package with --include-crossover-builtin)\n' "$x86_builtin" >&2; exit 1; }
    if [ "$D3D8_MODE" = "on" ] && [ ! -f "$x86_builtin/d3d8.dll" ]; then
      printf 'error: missing %s/d3d8.dll (requested --d3d8 on; package with --require-d3d8)\n' "$x86_builtin" >&2
      exit 1
    fi
  fi
  [ -n "$unix_so" ] && [ -f "$unix_so" ] || { printf 'error: missing unix/%s/winemetal_dxmt9.so (or unix/universal/winemetal_dxmt9.so)\n' "$cx_host_unix" >&2; exit 1; }

  marker="$overlay_dir/.dxmt9-overlay"
  prev_cx_root=""
  prev_runtime_dlls=""
  prev_fex_x87=""
  prev_fex_x87_managed="0"
  if [ -f "$marker" ]; then
    prev_cx_root=$(marker_value "$marker" "prev_cx_root")
    prev_runtime_dlls=$(awk 'index($0, "runtime_dll=") == 1 { print substr($0, 13) }' "$marker")
    prev_fex_x87=$(marker_value "$marker" "prev_fex_x87")
    prev_fex_x87_managed=$(marker_value "$marker" "fex_x87_managed")
    [ -n "$prev_fex_x87_managed" ] || prev_fex_x87_managed="0"
  else
    prev_cx_root=$(get_cxbottle_env_var "$bottle_dir/cxbottle.conf" "CX_ROOT")
    prev_fex_x87=$(get_cxbottle_env_var "$bottle_dir/cxbottle.conf" "FEX_X87REDUCEDPRECISION")
  fi

  # Refresh overlay cleanly (never write into $cx_root).
  if [ -e "$overlay_dir" ]; then
    if [ ! -f "$marker" ]; then
      printf 'error: overlay directory exists without .dxmt9-overlay marker: %s\n' "$overlay_dir" >&2
      exit 1
    fi
    rm -rf -- "$overlay_dir"
  fi
  mkdir -p "$overlay_dir/lib/wine"

  bin_target=""
  if [ -L "$cx_root/bin" ]; then
    raw_bin_target=$(readlink "$cx_root/bin")
    case "$raw_bin_target" in
      /*|*/*|"") bin_target="" ;;
      *) bin_target="$raw_bin_target" ;;
    esac
  fi

  for item in "$cx_root"/*; do
    [ -e "$item" ] || [ -L "$item" ] || continue
    name=$(basename "$item")
    case "$name" in
      bin|lib) continue ;;
    esac
    if [ -n "$bin_target" ] && [ "$name" = "$bin_target" ]; then
      continue
    fi
    ln -s "$item" "$overlay_dir/$name"
  done

  # Anchor wineloader inside a real bin dir (preserving symlinked bin -> CrossOver-Hosted Application).
  if [ -n "$bin_target" ]; then
    bin_real_src="$cx_root/$bin_target"
    bin_real_dst="$overlay_dir/$bin_target"
    mkdir -p "$bin_real_dst"
    ln -s "$bin_target" "$overlay_dir/bin"
  else
    bin_real_src="$cx_root/bin"
    bin_real_dst="$overlay_dir/bin"
    mkdir -p "$bin_real_dst"
  fi
  for item in "$bin_real_src"/*; do
    [ -e "$item" ] || [ -L "$item" ] || continue
    name=$(basename "$item")
    if [ "$name" = "wineloader" ]; then
      cp -p -- "$item" "$bin_real_dst/$name"
    else
      ln -s "$item" "$bin_real_dst/$name"
    fi
  done

  for item in "$cx_root/lib"/*; do
    [ -e "$item" ] || [ -L "$item" ] || continue
    name=$(basename "$item")
    case "$name" in
      wine|dxvk) continue ;;
    esac
    ln -s "$item" "$overlay_dir/lib/$name"
  done

  # Preserve all entries under lib/wine (including aarch64-windows and secondary unix arches).
  for item in "$cx_root/lib/wine"/*; do
    [ -e "$item" ] || [ -L "$item" ] || continue
    name=$(basename "$item")
    case "$name" in
      aarch64-unix|x86_64-unix)
        so_cand=$(select_unix_so_exact "$name" 2>/dev/null || true)
        if [ "$name" = "$cx_host_unix" ] || [ -n "$so_cand" ]; then
          [ -n "$so_cand" ] || { printf 'error: missing unix provider for %s\n' "$name" >&2; exit 1; }
          mkdir -p "$overlay_dir/lib/wine/$name"
          # Anchor ntdll.so and wine / wine.app as real copies so Wine init_paths()
          # sets dll_paths[0] to this overlay; skip winemetal_dxmt9.so to prevent
          # symlink collision or write-through into $cx_root.
          for uitem in "$item"/*; do
            [ -e "$uitem" ] || [ -L "$uitem" ] || continue
            uname=$(basename "$uitem")
            case "$uname" in
              winemetal_dxmt9.so) continue ;;
              ntdll.so|wine)
                if [ -d "$uitem" ] && [ ! -L "$uitem" ]; then
                  cp -Rp -- "$uitem" "$overlay_dir/lib/wine/$name/$uname"
                else
                  cp -p -- "$uitem" "$overlay_dir/lib/wine/$name/$uname"
                fi
                ;;
              wine.app)
                cp -Rp -- "$uitem" "$overlay_dir/lib/wine/$name/$uname"
                ;;
              *)
                ln -s "$uitem" "$overlay_dir/lib/wine/$name/$uname"
                ;;
            esac
          done
          so_dst="$overlay_dir/lib/wine/$name/winemetal_dxmt9.so"
          so_tmp="$so_dst.tmp.$$"
          cp -f -- "$so_cand" "$so_tmp"
          codesign_if_macho "$so_tmp"
          mv -f -- "$so_tmp" "$so_dst"
        else
          ln -s "$item" "$overlay_dir/lib/wine/$name"
        fi
        ;;
      aarch64-windows|x86_64-windows|i386-windows)
        bdir="$SCRIPT_DIR/builtin/$name"
        if [ -f "$bdir/d3d9.dll" ] && [ -f "$bdir/winemetal_dxmt9.dll" ]; then
          overlay_d3d8=0
          if [ "$name" = "i386-windows" ] && [ "$D3D8_MODE" != "off" ] && [ -f "$bdir/d3d8.dll" ]; then
            overlay_d3d8=1
          fi
          mkdir -p "$overlay_dir/lib/wine/$name"
          for pitem in "$item"/*; do
            [ -e "$pitem" ] || [ -L "$pitem" ] || continue
            pname=$(basename "$pitem")
            case "$pname" in
              d3d9.dll|winemetal_dxmt9.dll) continue ;;
              d3d8.dll) [ "$overlay_d3d8" -eq 1 ] && continue ;;
            esac
            ln -s "$pitem" "$overlay_dir/lib/wine/$name/$pname"
          done
          cp -f -- "$bdir/d3d9.dll" "$overlay_dir/lib/wine/$name/d3d9.dll"
          cp -f -- "$bdir/winemetal_dxmt9.dll" "$overlay_dir/lib/wine/$name/winemetal_dxmt9.dll"
          if [ "$overlay_d3d8" -eq 1 ]; then
            cp -f -- "$bdir/d3d8.dll" "$overlay_dir/lib/wine/$name/d3d8.dll"
          fi
        else
          ln -s "$item" "$overlay_dir/lib/wine/$name"
        fi
        ;;
      *)
        ln -s "$item" "$overlay_dir/lib/wine/$name"
        ;;
    esac
  done

  if [ -d "$cx_root/lib/dxvk" ]; then
    mkdir -p "$overlay_dir/lib/dxvk"
    for item in "$cx_root/lib/dxvk"/*; do
      [ -e "$item" ] || [ -L "$item" ] || continue
      name=$(basename "$item")
      overlaid_d3d9="$overlay_dir/lib/wine/$name/d3d9.dll"
      overlaid_d3d8="$overlay_dir/lib/wine/$name/d3d8.dll"
      has_overlaid_d3d8=0
      if [ "$name" = "i386-windows" ] && [ -f "$overlaid_d3d8" ] && [ ! -L "$overlaid_d3d8" ] && [ -e "$item/d3d8.dll" ]; then
        has_overlaid_d3d8=1
      fi
      if [ -d "$item" ] && [ -f "$overlaid_d3d9" ] && [ ! -L "$overlaid_d3d9" ]; then
        mkdir -p "$overlay_dir/lib/dxvk/$name"
        for ditem in "$item"/*; do
          [ -e "$ditem" ] || [ -L "$ditem" ] || continue
          dname=$(basename "$ditem")
          case "$dname" in
            d3d9.dll) continue ;;
            d3d8.dll) [ "$has_overlaid_d3d8" -eq 1 ] && continue ;;
          esac
          ln -s "$ditem" "$overlay_dir/lib/dxvk/$name/$dname"
        done
        ln -s "$overlaid_d3d9" "$overlay_dir/lib/dxvk/$name/d3d9.dll"
        if [ "$has_overlaid_d3d8" -eq 1 ]; then
          ln -s "$overlaid_d3d8" "$overlay_dir/lib/dxvk/$name/d3d8.dll"
        fi
      else
        ln -s "$item" "$overlay_dir/lib/dxvk/$name"
      fi
    done
  fi

  # Stage non-builtin MinGW runtime DLLs and winemetal_dxmt9.dll into Windows system dirs.
  # Wine's load_dll() searches Windows paths before find_builtin_dll(), so builtin d3d9.dll's
  # static import of winemetal_dxmt9.dll fails with STATUS_DLL_NOT_FOUND unless present here.
  {
    printf 'bottle=%s\n' "$bottle_dir"
    printf 'cx_root=%s\n' "$cx_root"
    printf 'prev_cx_root=%s\n' "$prev_cx_root"
  } > "$marker"

  sys32_dir="$bottle_dir/drive_c/windows/system32"
  if [ -d "$sys32_dir" ]; then
    if [ "$cx_host_unix" = "aarch64-unix" ]; then
      for dep in libc++.dll libunwind.dll; do
        if pe_references_dll "$active_builtin/d3d9.dll" "$dep" || pe_references_dll "$active_builtin/winemetal_dxmt9.dll" "$dep"; then
          stage_crossover_bottle_dll "$SCRIPT_DIR/pe/arm64ec/$dep" "$sys32_dir" "$marker" "$prev_runtime_dlls"
        fi
      done
    else
      stage_crossover_bottle_dll "$SCRIPT_DIR/pe/x64/libc++.dll" "$sys32_dir" "$marker" "$prev_runtime_dlls"
      stage_crossover_bottle_dll "$SCRIPT_DIR/pe/x64/libunwind.dll" "$sys32_dir" "$marker" "$prev_runtime_dlls"
    fi
    stage_crossover_bottle_dll "$active_builtin/winemetal_dxmt9.dll" "$sys32_dir" "$marker" "$prev_runtime_dlls"
  fi

  syswow64_dir="$bottle_dir/drive_c/windows/syswow64"
  if [ -d "$syswow64_dir" ] && [ -f "$x86_builtin/winemetal_dxmt9.dll" ]; then
    stage_crossover_bottle_dll "$SCRIPT_DIR/pe/x86/libc++.dll" "$syswow64_dir" "$marker" "$prev_runtime_dlls"
    stage_crossover_bottle_dll "$SCRIPT_DIR/pe/x86/libunwind.dll" "$syswow64_dir" "$marker" "$prev_runtime_dlls"
    stage_crossover_bottle_dll "$x86_builtin/winemetal_dxmt9.dll" "$syswow64_dir" "$marker" "$prev_runtime_dlls"
  fi

  conf="$bottle_dir/cxbottle.conf"
  if [ "$BACKUP" -eq 1 ] || [ ! -e "$conf.dxmt9-bak" ]; then
    [ -e "$conf.dxmt9-bak" ] || cp -p -- "$conf" "$conf.dxmt9-bak"
  fi
  update_cxbottle_cx_root "$conf" "$overlay_dir"

  fex_mode="${FEX_X87:-auto}"
  fex_x87_managed="$prev_fex_x87_managed"
  case "$fex_mode" in
    off)
      if [ "$prev_fex_x87_managed" = "1" ]; then
        restore_cxbottle_env_var "$conf" "FEX_X87REDUCEDPRECISION" "$prev_fex_x87"
        fex_x87_managed="0"
      fi
      ;;
    on)
      update_cxbottle_env_var "$conf" "FEX_X87REDUCEDPRECISION" "1"
      fex_x87_managed="1"
      printf 'Set FEX_X87REDUCEDPRECISION=1 in %s\n' "$conf"
      ;;
    auto)
      if [ "$cx_host_unix" = "aarch64-unix" ] && { is_crossover_fex_root "$cx_root" || is_fex_wow64_prefix "$bottle_dir" ""; }; then
        if [ "$prev_fex_x87_managed" = "1" ] || [ -z "$prev_fex_x87" ]; then
          update_cxbottle_env_var "$conf" "FEX_X87REDUCEDPRECISION" "1"
          fex_x87_managed="1"
          printf 'Set FEX_X87REDUCEDPRECISION=1 in %s\n' "$conf"
        else
          printf 'Preserving existing FEX_X87REDUCEDPRECISION in %s\n' "$conf"
          fex_x87_managed="0"
        fi
      fi
      ;;
  esac
  {
    printf 'fex_x87_managed=%s\n' "$fex_x87_managed"
    printf 'prev_fex_x87=%s\n' "$prev_fex_x87"
  } >> "$marker"

  if [ -n "$RETINA_MODE" ]; then
    retina_val=$(resolve_retina_mode_for_install "$RETINA_MODE" "$bottle_dir")
    loader_bin=""
    for cand in \
      "$overlay_dir/bin/wineloader" \
      "$overlay_dir/lib/wine/$cx_host_unix/wine.app/Contents/MacOS/wine" \
      "$overlay_dir/lib/wine/$cx_host_unix/wine" \
      "$overlay_dir/bin/wine"
    do
      if [ -x "$cand" ]; then
        loader_bin="$cand"
        break
      fi
    done
    [ -n "$loader_bin" ] || { printf 'error: could not locate wine loader in %s for --retina-mode\n' "$overlay_dir" >&2; exit 1; }
    WINEPREFIX="$bottle_dir" WINEDEBUG=-all "$loader_bin" reg add \
      'HKCU\Software\Wine\Mac Driver' /v RetinaMode /t REG_SZ /d "$retina_val" /f >/dev/null
    printf 'Set Wine Mac Driver RetinaMode=%s in %s\n' "$retina_val" "$bottle_dir"
  fi

  printf 'Installed dxmt9 CrossOver overlay (%s) into %s for bottle %s\n' "$cx_host_unix" "$overlay_dir" "$bottle_dir"
}

uninstall_crossover_overlay() {
  bottle_dir=$(resolve_crossover_bottle "$CROSSOVER_BOTTLE")
  overlay_dir=$(crossover_overlay_dir "$bottle_dir" "$OVERLAY_ROOT")
  marker="$overlay_dir/.dxmt9-overlay"
  if [ ! -f "$marker" ]; then
    printf 'error: refusing to uninstall; missing overlay marker %s\n' "$marker" >&2
    exit 1
  fi
  prev_cx_root=$(marker_value "$marker" "prev_cx_root")
  restore_cxbottle_cx_root "$bottle_dir/cxbottle.conf" "$prev_cx_root"
  if [ "$(marker_value "$marker" "fex_x87_managed")" = "1" ]; then
    prev_fex_x87=$(marker_value "$marker" "prev_fex_x87")
    restore_cxbottle_env_var "$bottle_dir/cxbottle.conf" "FEX_X87REDUCEDPRECISION" "$prev_fex_x87"
  fi

  awk 'index($0, "runtime_dll=") == 1 { print substr($0, 13) }' "$marker" | while IFS= read -r dll_path; do
    [ -n "$dll_path" ] || continue
    if [ -e "$dll_path" ]; then
      rm -f -- "$dll_path"
    fi
    if [ -e "$dll_path.dxmt9-bak" ]; then
      mv -- "$dll_path.dxmt9-bak" "$dll_path"
    fi
  done

  rm -rf -- "$overlay_dir"
  printf 'Uninstalled dxmt9 CrossOver overlay for bottle %s\n' "$bottle_dir"
}

resolve_wine_bin_optional() {
  explicit="$1"
  if [ -n "$explicit" ]; then
    if [ ! -x "$explicit" ]; then
      printf 'error: wine executable not found or not executable: %s\n' "$explicit" >&2
      return 1
    fi
    printf '%s\n' "$explicit"
    return 0
  fi
  cand="${WINE:-$(command -v wine 2>/dev/null || true)}"
  if [ -n "$cand" ] && [ -x "$cand" ]; then
    printf '%s\n' "$cand"
    return 0
  fi
  printf '\n'
  return 0
}

reg_file_get_value() {
  reg_file="$1"
  sec_lower="$2"
  key_lower="$3"
  [ -f "$reg_file" ] || return 1
  DXMT9_REG_SEC="$sec_lower" DXMT9_REG_KEY="$key_lower" awk '
    BEGIN {
      target_sec = ENVIRON["DXMT9_REG_SEC"]
      target_key = ENVIRON["DXMT9_REG_KEY"]
      in_sec = 0
      found = 0
    }
    /^\[/ {
      sec = $0
      sub(/^\[/, "", sec)
      sub(/\].*$/, "", sec)
      sub(/\r$/, "", sec)
      sub(/^[[:space:]]+/, "", sec)
      sub(/[[:space:]]+$/, "", sec)
      in_sec = (tolower(sec) == target_sec)
      next
    }
    in_sec && $0 ~ /^[[:space:]]*"/ {
      line = $0
      sub(/\r$/, "", line)
      sub(/^[[:space:]]*"/, "", line)
      q = index(line, "\"")
      if (q > 0) {
        k = substr(line, 1, q - 1)
        rest = substr(line, q + 1)
        if (tolower(k) == target_key && rest ~ /^[[:space:]]*=/) {
          sub(/^[[:space:]]*=[[:space:]]*/, "", rest)
          if (substr(rest, 1, 1) == "\"" && substr(rest, length(rest), 1) == "\"") {
            rest = substr(rest, 2, length(rest) - 2)
          }
          print rest
          found = 1
          exit
        }
      }
    }
    END { exit (found ? 0 : 1) }
  ' "$reg_file"
}

reg_file_set_value() {
  reg_file="$1"
  sec_header_raw="$2"
  sec_lower="$3"
  key_name="$4"
  key_lower="$5"
  val="$6"
  tmp="$reg_file.dxmt9-tmp.$$"
  DXMT9_REG_HEADER="$sec_header_raw" DXMT9_REG_SEC="$sec_lower" \
    DXMT9_REG_KEY_NAME="$key_name" DXMT9_REG_KEY="$key_lower" \
    DXMT9_REG_VAL="$val" awk '
    BEGIN {
      header = ENVIRON["DXMT9_REG_HEADER"]
      target_sec = ENVIRON["DXMT9_REG_SEC"]
      key_name = ENVIRON["DXMT9_REG_KEY_NAME"]
      target_key = ENVIRON["DXMT9_REG_KEY"]
      val = ENVIRON["DXMT9_REG_VAL"]
      in_sec = 0
      saw_sec = 0
      replaced = 0
      has_blank = 0
    }
    function is_target_line(raw,    line, q, k, rest) {
      line = raw
      sub(/\r$/, "", line)
      if (line !~ /^[[:space:]]*"/) return 0
      sub(/^[[:space:]]*"/, "", line)
      q = index(line, "\"")
      if (q <= 0) return 0
      k = substr(line, 1, q - 1)
      rest = substr(line, q + 1)
      return (tolower(k) == target_key && rest ~ /^[[:space:]]*=/)
    }
    function emit_kv() {
      print "\"" key_name "\"=\"" val "\""
      replaced = 1
    }
    function flush_blank() {
      if (has_blank) {
        print ""
        has_blank = 0
      }
    }
    /^\[/ {
      if (in_sec && !replaced) {
        emit_kv()
      }
      flush_blank()
      sec = $0
      sub(/^\[/, "", sec)
      sub(/\].*$/, "", sec)
      sub(/\r$/, "", sec)
      sub(/^[[:space:]]+/, "", sec)
      sub(/[[:space:]]+$/, "", sec)
      in_sec = (tolower(sec) == target_sec)
      if (in_sec) saw_sec = 1
      print
      next
    }
    in_sec && is_target_line($0) {
      flush_blank()
      if (!replaced) {
        emit_kv()
      }
      next
    }
    in_sec && $0 ~ /^[[:space:]\r]*$/ {
      has_blank = 1
      next
    }
    {
      flush_blank()
      print
    }
    END {
      if (in_sec && !replaced) {
        emit_kv()
      }
      flush_blank()
      if (!saw_sec) {
        print ""
        print "[" header "]"
        emit_kv()
      }
    }
  ' "$reg_file" > "$tmp"
  mv -f -- "$tmp" "$reg_file"
}

reg_file_delete_value() {
  reg_file="$1"
  sec_lower="$2"
  key_lower="$3"
  tmp="$reg_file.dxmt9-tmp.$$"
  DXMT9_REG_SEC="$sec_lower" DXMT9_REG_KEY="$key_lower" awk '
    BEGIN {
      target_sec = ENVIRON["DXMT9_REG_SEC"]
      target_key = ENVIRON["DXMT9_REG_KEY"]
      in_sec = 0
    }
    function is_target_line(raw,    line, q, k, rest) {
      line = raw
      sub(/\r$/, "", line)
      if (line !~ /^[[:space:]]*"/) return 0
      sub(/^[[:space:]]*"/, "", line)
      q = index(line, "\"")
      if (q <= 0) return 0
      k = substr(line, 1, q - 1)
      rest = substr(line, q + 1)
      return (tolower(k) == target_key && rest ~ /^[[:space:]]*=/)
    }
    /^\[/ {
      sec = $0
      sub(/^\[/, "", sec)
      sub(/\].*$/, "", sec)
      sub(/\r$/, "", sec)
      sub(/^[[:space:]]+/, "", sec)
      sub(/[[:space:]]+$/, "", sec)
      in_sec = (tolower(sec) == target_sec)
      print
      next
    }
    in_sec && is_target_line($0) { next }
    { print }
  ' "$reg_file" > "$tmp"
  mv -f -- "$tmp" "$reg_file"
}

prefix_reg_read() {
  prefix="$1"
  wine_bin="$2"
  win_key="$3"
  reg_file_rel="$4"
  sec_lower="$5"
  val_name="$6"
  val_lower="$7"
  if [ -n "$wine_bin" ]; then
    if qout=$(WINEPREFIX="$prefix" WINEDEBUG=-all "$wine_bin" reg query "$win_key" /v "$val_name" 2>/dev/null); then
      parsed=$(printf '%s\n' "$qout" | DXMT9_REG_KEY="$val_lower" awk '
        BEGIN { target = ENVIRON["DXMT9_REG_KEY"] }
        {
          line = $0
          sub(/\r$/, "", line)
          sub(/^[[:space:]]+/, "", line)
          if (tolower(line) ~ ("^" target "[[:space:]]+reg_(expand_)?sz[[:space:]]+")) {
            val = line
            sub(/^[^[:space:]]+[[:space:]]+[Rr][Ee][Gg]_([Ee][Xx][Pp][Aa][Nn][Dd]_)?[Ss][Zz][[:space:]]+/, "", val)
            print val
            found = 1
            exit
          }
        }
        END { exit (found ? 0 : 1) }
      ' 2>/dev/null || true)
      if [ -n "$parsed" ]; then
        printf '%s\n' "$parsed"
        return 0
      fi
      if reg_file_get_value "$prefix/$reg_file_rel" "$sec_lower" "$val_lower"; then
        return 0
      fi
      printf '__PRESENT_UNKNOWN__\n'
      return 0
    fi
  fi
  reg_file_get_value "$prefix/$reg_file_rel" "$sec_lower" "$val_lower"
}

prefix_reg_set() {
  prefix="$1"
  wine_bin="$2"
  win_key="$3"
  reg_file_rel="$4"
  sec_header_raw="$5"
  sec_lower="$6"
  val_name="$7"
  val_lower="$8"
  val="$9"
  if [ -n "$wine_bin" ]; then
    WINEPREFIX="$prefix" WINEDEBUG=-all "$wine_bin" reg add \
      "$win_key" /v "$val_name" /t REG_SZ /d "$val" /f >/dev/null
    return 0
  fi
  if [ ! -f "$prefix/$reg_file_rel" ]; then
    printf 'error: %s missing in %s and wine executable not found; pass --wine-bin <path>\n' \
      "$reg_file_rel" "$prefix" >&2
    return 1
  fi
  reg_file_set_value "$prefix/$reg_file_rel" "$sec_header_raw" "$sec_lower" "$val_name" "$val_lower" "$val"
}

prefix_reg_delete() {
  prefix="$1"
  wine_bin="$2"
  win_key="$3"
  reg_file_rel="$4"
  sec_lower="$5"
  val_name="$6"
  val_lower="$7"
  if [ -n "$wine_bin" ]; then
    WINEPREFIX="$prefix" WINEDEBUG=-all "$wine_bin" reg delete \
      "$win_key" /v "$val_name" /f >/dev/null 2>&1 || true
    return 0
  fi
  if [ -f "$prefix/$reg_file_rel" ]; then
    reg_file_delete_value "$prefix/$reg_file_rel" "$sec_lower" "$val_lower"
  fi
}

detect_prefix_kind() {
  prefix="$1"
  explicit_arch="$2"
  if [ -d "$prefix/drive_c/windows/syswow64" ]; then
    printf 'win64_wow64\n'
    return 0
  fi
  if [ "$explicit_arch" = "x86" ]; then
    printf 'win32\n'
    return 0
  fi
  if [ -f "$prefix/system.reg" ] && grep -Eq '^#arch=win32[[:space:]]*$' "$prefix/system.reg"; then
    printf 'win32\n'
    return 0
  fi
  ntdll_arch=$(pe_arch_of_file "$prefix/drive_c/windows/system32/ntdll.dll" 2>/dev/null || true)
  if [ "$ntdll_arch" = "x86" ]; then
    printf 'win32\n'
    return 0
  fi
  printf 'win64_only\n'
}

detect_prefix_wine_arch() {
  prefix="$1"
  explicit_wine_arch="$2"
  explicit_arch="$3"
  case "$explicit_wine_arch" in
    arm64|x86_64)
      printf '%s\n' "$explicit_wine_arch"
      return 0
      ;;
  esac
  case "$explicit_arch" in
    arm64ec|arm64x)
      printf 'arm64\n'
      return 0
      ;;
    x64)
      printf 'x86_64\n'
      return 0
      ;;
  esac
  has_arm64_so=0
  has_x64_so=0
  has_univ_so=0
  [ -f "$SCRIPT_DIR/unix/aarch64-unix/winemetal_dxmt9.so" ] && has_arm64_so=1
  [ -f "$SCRIPT_DIR/unix/x86_64-unix/winemetal_dxmt9.so" ] && has_x64_so=1
  [ -f "$SCRIPT_DIR/unix/universal/winemetal_dxmt9.so" ] && has_univ_so=1
  if [ "$has_arm64_so" -eq 1 ] && [ "$has_x64_so" -eq 0 ] && [ "$has_univ_so" -eq 0 ]; then
    printf 'arm64\n'
    return 0
  fi
  if [ "$has_x64_so" -eq 1 ] && [ "$has_arm64_so" -eq 0 ] && [ "$has_univ_so" -eq 0 ]; then
    printf 'x86_64\n'
    return 0
  fi
  for probe in \
    "$prefix/drive_c/windows/system32/ntdll.dll" \
    "$prefix/drive_c/windows/system32/kernel32.dll"
  do
    [ -f "$probe" ] || continue
    pa=$(pe_arch_of_file "$probe" 2>/dev/null || true)
    case "$pa" in
      arm64_native) printf 'arm64\n'; return 0 ;;
      x64) printf 'x86_64\n'; return 0 ;;
    esac
  done
  emu=$(detect_wow64_x86_emulator "$prefix" 2>/dev/null || true)
  emu_lower=$(normalize_bool_token "$emu")
  case "$emu_lower" in
    libwow64fex.dll|xtajit.dll)
      printf 'arm64\n'
      return 0
      ;;
  esac
  if [ -d "$SCRIPT_DIR/pe/x64" ]; then
    printf 'x86_64\n'
  else
    printf 'arm64\n'
  fi
}

stage_prefix_file() {
  src="$1"
  dst="$2"
  marker_tmp="$3"
  prev_managed_list="$4"
  do_codesign="$5"
  already_managed=0
  if [ -n "$prev_managed_list" ]; then
    if printf '%s\n' "$prev_managed_list" | grep -Fxq "$dst"; then
      already_managed=1
    fi
  fi
  if [ "$already_managed" -eq 0 ] && [ -e "$dst" ] && [ ! -e "$dst.dxmt9-bak" ]; then
    mv -- "$dst" "$dst.dxmt9-bak"
  fi
  tmp="$dst.dxmt9-tmp.$$"
  cp -f -- "$src" "$tmp"
  if [ "$do_codesign" -eq 1 ]; then
    codesign_if_macho "$tmp"
  fi
  mv -f -- "$tmp" "$dst"
  printf 'managed_file=%s\n' "$dst" >> "$marker_tmp"
}

restore_prefix_reg_key() {
  prefix="$1"
  wine_bin="$2"
  managed="$3"
  prev_val="$4"
  win_key="$5"
  reg_file_rel="$6"
  sec_header_raw="$7"
  sec_lower="$8"
  val_name="$9"
  val_lower="${10}"
  [ "$managed" = "1" ] || return 0
  if [ "$prev_val" = "__ABSENT__" ]; then
    prefix_reg_delete "$prefix" "$wine_bin" "$win_key" "$reg_file_rel" "$sec_lower" "$val_name" "$val_lower"
  elif [ "$prev_val" != "__PRESENT_UNKNOWN__" ] && [ -n "$prev_val" ]; then
    prefix_reg_set "$prefix" "$wine_bin" "$win_key" "$reg_file_rel" "$sec_header_raw" "$sec_lower" "$val_name" "$val_lower" "$prev_val"
  fi
}

install_wine_prefix() {
  if [ ! -d "$WINE_PREFIX" ]; then
    printf 'error: Wine prefix does not exist: %s\n' "$WINE_PREFIX" >&2
    exit 1
  fi
  prefix_dir=$(CDPATH= cd -- "$WINE_PREFIX" && pwd -P)
  sys32_dir="$prefix_dir/drive_c/windows/system32"
  syswow64_dir="$prefix_dir/drive_c/windows/syswow64"
  if [ ! -d "$sys32_dir" ]; then
    printf 'error: Wine prefix is missing drive_c/windows/system32: %s\n' "$prefix_dir" >&2
    exit 1
  fi
  if [ -f "$prefix_dir/cxbottle.conf" ]; then
    printf 'note: %s contains cxbottle.conf; for CrossOver 26.x bottles prefer --crossover\n' "$prefix_dir" >&2
  fi

  case "$WINE_ARCH" in
    auto|x86_64|arm64) ;;
    *)
      printf 'error: invalid --wine-arch %s (expected auto, x86_64, or arm64)\n' "$WINE_ARCH" >&2
      exit 2
      ;;
  esac
  case "$ARCH" in
    auto|x64|x86|arm64ec|arm64x) ;;
    *)
      printf 'error: invalid --arch %s (expected auto, x64, x86, arm64ec, or arm64x)\n' "$ARCH" >&2
      exit 2
      ;;
  esac

  wine_bin=$(resolve_wine_bin_optional "$WINE_BIN")
  if [ -z "$wine_bin" ] && [ ! -f "$prefix_dir/user.reg" ]; then
    printf 'error: wine executable not found and user.reg missing in %s; pass --wine-bin <path>\n' "$prefix_dir" >&2
    exit 1
  fi

  prefix_kind=$(detect_prefix_kind "$prefix_dir" "$ARCH")
  resolved_wine_arch=$(detect_prefix_wine_arch "$prefix_dir" "$WINE_ARCH" "$ARCH")

  install_64=0
  install_32=0
  dir32=""
  pe64_arch=""
  case "$prefix_kind" in
    win64_wow64)
      if [ "$ARCH" = "x86" ]; then
        install_32=1
        dir32="$syswow64_dir"
      else
        install_64=1
        install_32=1
        dir32="$syswow64_dir"
      fi
      ;;
    win64_only)
      if [ "$ARCH" = "x86" ]; then
        printf 'error: --arch x86 requested, but %s has no drive_c/windows/syswow64\n' "$prefix_dir" >&2
        exit 2
      fi
      if [ "$D3D8_MODE" = "on" ]; then
        printf 'error: --d3d8 on is only supported for 32-bit x86/WoW64 prefixes (%s is 64-bit only)\n' "$prefix_dir" >&2
        exit 2
      fi
      install_64=1
      ;;
    win32)
      case "$ARCH" in
        x64|arm64ec|arm64x)
          printf 'error: --arch %s is not valid for 32-bit Wine prefix %s\n' "$ARCH" "$prefix_dir" >&2
          exit 2
          ;;
      esac
      install_32=1
      dir32="$sys32_dir"
      ;;
  esac

  if [ "$install_64" -eq 1 ]; then
    if [ "$ARCH" = "auto" ]; then
      if [ "$resolved_wine_arch" = "arm64" ]; then
        pe64_arch=$(preferred_arm64_pe_lane) || {
          printf 'error: ARM64 Wine prefix detected, but bundle lacks pe/arm64x or pe/arm64ec\n' >&2
          exit 1
        }
      else
        pe64_arch="x64"
      fi
    else
      pe64_arch="$ARCH"
    fi
  fi

  install_d3d8=0
  if [ "$install_32" -eq 1 ] && [ "$D3D8_MODE" != "off" ]; then
    if [ -f "$SCRIPT_DIR/pe/x86/d3d8.dll" ]; then
      install_d3d8=1
    elif [ "$D3D8_MODE" = "on" ]; then
      printf 'error: missing %s/pe/x86/d3d8.dll (requested --d3d8 on)\n' "$SCRIPT_DIR" >&2
      exit 1
    fi
  fi

  if [ "$install_64" -eq 1 ]; then
    unix_so=$(select_unix_so "$pe64_arch" "$resolved_wine_arch")
  else
    unix_so=$(select_unix_so "x86" "$resolved_wine_arch")
  fi

  # Pre-flight verify every required bundle artifact before modifying the prefix.
  if [ "$install_64" -eq 1 ]; then
    pe64_dir="$SCRIPT_DIR/pe/$pe64_arch"
    [ -f "$pe64_dir/d3d9.dll" ] || { printf 'error: missing %s/d3d9.dll\n' "$pe64_dir" >&2; exit 1; }
    [ -f "$pe64_dir/winemetal_dxmt9.dll" ] || { printf 'error: missing %s/winemetal_dxmt9.dll\n' "$pe64_dir" >&2; exit 1; }
  fi
  if [ "$install_32" -eq 1 ]; then
    pe32_dir="$SCRIPT_DIR/pe/x86"
    [ -f "$pe32_dir/d3d9.dll" ] || { printf 'error: missing %s/d3d9.dll\n' "$pe32_dir" >&2; exit 1; }
    [ -f "$pe32_dir/winemetal_dxmt9.dll" ] || { printf 'error: missing %s/winemetal_dxmt9.dll\n' "$pe32_dir" >&2; exit 1; }
    if [ "$install_d3d8" -eq 1 ]; then
      [ -f "$pe32_dir/d3d8.dll" ] || { printf 'error: missing %s/d3d8.dll\n' "$pe32_dir" >&2; exit 1; }
    fi
  fi
  [ -f "$unix_so" ] || { printf 'error: missing %s\n' "$unix_so" >&2; exit 1; }

  marker="$prefix_dir/.dxmt9-prefix"
  prev_managed_files=""
  prev_override_d3d9="__ABSENT__"
  prev_override_d3d8="__ABSENT__"
  managed_override_d3d9="0"
  managed_override_d3d8="0"
  prev_retina_mode="__ABSENT__"
  managed_retina_mode="0"
  prev_fex_x87="__ABSENT__"
  managed_fex_x87="0"

  if [ -f "$marker" ]; then
    prev_managed_files=$(awk 'index($0, "managed_file=") == 1 { print substr($0, 14) }' "$marker")
    prev_override_d3d9=$(marker_value "$marker" "prev_override_d3d9")
    prev_override_d3d8=$(marker_value "$marker" "prev_override_d3d8")
    managed_override_d3d9=$(marker_value "$marker" "managed_override_d3d9")
    managed_override_d3d8=$(marker_value "$marker" "managed_override_d3d8")
    prev_retina_mode=$(marker_value "$marker" "prev_retina_mode")
    managed_retina_mode=$(marker_value "$marker" "managed_retina_mode")
    prev_fex_x87=$(marker_value "$marker" "prev_fex_x87")
    managed_fex_x87=$(marker_value "$marker" "managed_fex_x87")
    [ -n "$prev_override_d3d9" ] || prev_override_d3d9="__ABSENT__"
    [ -n "$prev_override_d3d8" ] || prev_override_d3d8="__ABSENT__"
    [ -n "$managed_override_d3d9" ] || managed_override_d3d9="0"
    [ -n "$managed_override_d3d8" ] || managed_override_d3d8="0"
    [ -n "$prev_retina_mode" ] || prev_retina_mode="__ABSENT__"
    [ -n "$managed_retina_mode" ] || managed_retina_mode="0"
    [ -n "$prev_fex_x87" ] || prev_fex_x87="__ABSENT__"
    [ -n "$managed_fex_x87" ] || managed_fex_x87="0"
  else
    prev_override_d3d9=$(prefix_reg_read "$prefix_dir" "$wine_bin" \
      'HKCU\Software\Wine\DllOverrides' 'user.reg' 'software\\wine\\dlloverrides' 'd3d9' 'd3d9') || prev_override_d3d9="__ABSENT__"
    prev_override_d3d8=$(prefix_reg_read "$prefix_dir" "$wine_bin" \
      'HKCU\Software\Wine\DllOverrides' 'user.reg' 'software\\wine\\dlloverrides' 'd3d8' 'd3d8') || prev_override_d3d8="__ABSENT__"
    prev_retina_mode=$(prefix_reg_read "$prefix_dir" "$wine_bin" \
      'HKCU\Software\Wine\Mac Driver' 'user.reg' 'software\\wine\\mac driver' 'RetinaMode' 'retinamode') || prev_retina_mode="__ABSENT__"
    prev_fex_x87=$(prefix_reg_read "$prefix_dir" "$wine_bin" \
      'HKLM\System\CurrentControlSet\Control\Session Manager\Environment' 'system.reg' \
      'system\\controlset001\\control\\session manager\\environment' \
      'FEX_X87REDUCEDPRECISION' 'fex_x87reducedprecision') || prev_fex_x87="__ABSENT__"
  fi

  marker_files_tmp="$marker.files.$$"
  : > "$marker_files_tmp"

  if [ "$install_64" -eq 1 ]; then
    pe64_dir="$SCRIPT_DIR/pe/$pe64_arch"
    stage_prefix_file "$pe64_dir/d3d9.dll" "$sys32_dir/d3d9.dll" "$marker_files_tmp" "$prev_managed_files" 0
    stage_prefix_file "$pe64_dir/winemetal_dxmt9.dll" "$sys32_dir/winemetal_dxmt9.dll" "$marker_files_tmp" "$prev_managed_files" 0
    for dep in libc++.dll libunwind.dll; do
      if [ -f "$pe64_dir/$dep" ]; then
        stage_prefix_file "$pe64_dir/$dep" "$sys32_dir/$dep" "$marker_files_tmp" "$prev_managed_files" 0
      elif [ "$pe64_arch" = "arm64x" ] && [ -f "$SCRIPT_DIR/pe/arm64ec/$dep" ]; then
        if pe_references_dll "$pe64_dir/d3d9.dll" "$dep" || pe_references_dll "$pe64_dir/winemetal_dxmt9.dll" "$dep"; then
          stage_prefix_file "$SCRIPT_DIR/pe/arm64ec/$dep" "$sys32_dir/$dep" "$marker_files_tmp" "$prev_managed_files" 0
        fi
      fi
    done
    stage_prefix_file "$unix_so" "$sys32_dir/winemetal_dxmt9.so" "$marker_files_tmp" "$prev_managed_files" 1
    handle_legacy_unqualified_artifacts "$sys32_dir" "$CLEANUP_LEGACY"
  fi

  if [ "$install_32" -eq 1 ]; then
    pe32_dir="$SCRIPT_DIR/pe/x86"
    stage_prefix_file "$pe32_dir/d3d9.dll" "$dir32/d3d9.dll" "$marker_files_tmp" "$prev_managed_files" 0
    if [ "$install_d3d8" -eq 1 ]; then
      stage_prefix_file "$pe32_dir/d3d8.dll" "$dir32/d3d8.dll" "$marker_files_tmp" "$prev_managed_files" 0
    fi
    stage_prefix_file "$pe32_dir/winemetal_dxmt9.dll" "$dir32/winemetal_dxmt9.dll" "$marker_files_tmp" "$prev_managed_files" 0
    for dep in libc++.dll libunwind.dll; do
      if [ -f "$pe32_dir/$dep" ]; then
        stage_prefix_file "$pe32_dir/$dep" "$dir32/$dep" "$marker_files_tmp" "$prev_managed_files" 0
      fi
    done
    stage_prefix_file "$unix_so" "$dir32/winemetal_dxmt9.so" "$marker_files_tmp" "$prev_managed_files" 1
    handle_legacy_unqualified_artifacts "$dir32" "$CLEANUP_LEGACY"
  fi

  # Reconcile files managed by a prior install that are no longer part of this lane.
  if [ -n "$prev_managed_files" ]; then
    new_managed_files=$(awk 'index($0, "managed_file=") == 1 { print substr($0, 14) }' "$marker_files_tmp")
    printf '%s\n' "$prev_managed_files" | while IFS= read -r old_path; do
      [ -n "$old_path" ] || continue
      if ! printf '%s\n' "$new_managed_files" | grep -Fxq "$old_path"; then
        [ -e "$old_path" ] && rm -f -- "$old_path"
        if [ -e "$old_path.dxmt9-bak" ]; then
          mv -- "$old_path.dxmt9-bak" "$old_path"
        fi
      fi
    done
  fi

  if [ -z "$wine_bin" ]; then
    printf 'note: wine executable not found; updating %s/*.reg offline\n' "$prefix_dir" >&2
  fi

  prefix_reg_set "$prefix_dir" "$wine_bin" \
    'HKCU\Software\Wine\DllOverrides' 'user.reg' 'Software\\Wine\\DllOverrides' 'software\\wine\\dlloverrides' \
    'd3d9' 'd3d9' 'native,builtin'
  managed_override_d3d9="1"

  if [ "$install_d3d8" -eq 1 ]; then
    prefix_reg_set "$prefix_dir" "$wine_bin" \
      'HKCU\Software\Wine\DllOverrides' 'user.reg' 'Software\\Wine\\DllOverrides' 'software\\wine\\dlloverrides' \
      'd3d8' 'd3d8' 'native,builtin'
    managed_override_d3d8="1"
  elif [ "$managed_override_d3d8" = "1" ]; then
    restore_prefix_reg_key "$prefix_dir" "$wine_bin" "1" "$prev_override_d3d8" \
      'HKCU\Software\Wine\DllOverrides' 'user.reg' 'Software\\Wine\\DllOverrides' 'software\\wine\\dlloverrides' \
      'd3d8' 'd3d8'
    managed_override_d3d8="0"
  fi

  retina_val=$(resolve_retina_mode_for_install "$RETINA_MODE" "$prefix_dir")
  prefix_reg_set "$prefix_dir" "$wine_bin" \
    'HKCU\Software\Wine\Mac Driver' 'user.reg' 'Software\\Wine\\Mac Driver' 'software\\wine\\mac driver' \
    'RetinaMode' 'retinamode' "$retina_val"
  managed_retina_mode="1"
  printf 'Set Wine Mac Driver RetinaMode=%s in %s\n' "$retina_val" "$prefix_dir"

  fex_mode="${FEX_X87:-auto}"
  case "$fex_mode" in
    off)
      if [ "$managed_fex_x87" = "1" ]; then
        restore_prefix_reg_key "$prefix_dir" "$wine_bin" "1" "$prev_fex_x87" \
          'HKLM\System\CurrentControlSet\Control\Session Manager\Environment' 'system.reg' \
          'System\\ControlSet001\\Control\\Session Manager\\Environment' \
          'system\\controlset001\\control\\session manager\\environment' \
          'FEX_X87REDUCEDPRECISION' 'fex_x87reducedprecision'
        managed_fex_x87="0"
      fi
      ;;
    on)
      prefix_reg_set "$prefix_dir" "$wine_bin" \
        'HKLM\System\CurrentControlSet\Control\Session Manager\Environment' 'system.reg' \
        'System\\ControlSet001\\Control\\Session Manager\\Environment' \
        'system\\controlset001\\control\\session manager\\environment' \
        'FEX_X87REDUCEDPRECISION' 'fex_x87reducedprecision' '1'
      managed_fex_x87="1"
      printf 'Set FEX_X87REDUCEDPRECISION=1 in %s\n' "$prefix_dir"
      ;;
    auto)
      if is_fex_wow64_prefix "$prefix_dir" "$wine_bin"; then
        if [ "$managed_fex_x87" = "1" ] || [ "$prev_fex_x87" = "__ABSENT__" ]; then
          prefix_reg_set "$prefix_dir" "$wine_bin" \
            'HKLM\System\CurrentControlSet\Control\Session Manager\Environment' 'system.reg' \
            'System\\ControlSet001\\Control\\Session Manager\\Environment' \
            'system\\controlset001\\control\\session manager\\environment' \
            'FEX_X87REDUCEDPRECISION' 'fex_x87reducedprecision' '1'
          managed_fex_x87="1"
          printf 'Set FEX_X87REDUCEDPRECISION=1 in %s\n' "$prefix_dir"
        else
          printf 'Preserving existing FEX_X87REDUCEDPRECISION in %s\n' "$prefix_dir"
          managed_fex_x87="0"
        fi
      fi
      ;;
  esac

  marker_tmp="$marker.tmp.$$"
  {
    printf 'prefix=%s\n' "$prefix_dir"
    printf 'prefix_kind=%s\n' "$prefix_kind"
    printf 'wine_arch=%s\n' "$resolved_wine_arch"
    printf 'managed_override_d3d9=%s\n' "$managed_override_d3d9"
    printf 'prev_override_d3d9=%s\n' "$prev_override_d3d9"
    printf 'managed_override_d3d8=%s\n' "$managed_override_d3d8"
    printf 'prev_override_d3d8=%s\n' "$prev_override_d3d8"
    printf 'managed_retina_mode=%s\n' "$managed_retina_mode"
    printf 'prev_retina_mode=%s\n' "$prev_retina_mode"
    printf 'managed_fex_x87=%s\n' "$managed_fex_x87"
    printf 'prev_fex_x87=%s\n' "$prev_fex_x87"
    cat "$marker_files_tmp"
  } > "$marker_tmp"
  rm -f -- "$marker_files_tmp"
  mv -f -- "$marker_tmp" "$marker"

  printf 'Installed dxmt9 Wine prefix (%s, %s) into %s\n' "$prefix_kind" "$resolved_wine_arch" "$prefix_dir"
}

uninstall_wine_prefix() {
  if [ ! -d "$WINE_PREFIX" ]; then
    printf 'error: Wine prefix does not exist: %s\n' "$WINE_PREFIX" >&2
    exit 1
  fi
  prefix_dir=$(CDPATH= cd -- "$WINE_PREFIX" && pwd -P)
  marker="$prefix_dir/.dxmt9-prefix"
  if [ ! -f "$marker" ]; then
    printf 'error: refusing to uninstall; missing prefix marker %s\n' "$marker" >&2
    exit 1
  fi
  wine_bin=$(resolve_wine_bin_optional "$WINE_BIN")

  awk 'index($0, "managed_file=") == 1 { print substr($0, 14) }' "$marker" | while IFS= read -r file_path; do
    [ -n "$file_path" ] || continue
    if [ -e "$file_path" ]; then
      rm -f -- "$file_path"
    fi
    if [ -e "$file_path.dxmt9-bak" ]; then
      mv -- "$file_path.dxmt9-bak" "$file_path"
    fi
  done

  restore_prefix_reg_key "$prefix_dir" "$wine_bin" \
    "$(marker_value "$marker" "managed_override_d3d9")" \
    "$(marker_value "$marker" "prev_override_d3d9")" \
    'HKCU\Software\Wine\DllOverrides' 'user.reg' 'Software\\Wine\\DllOverrides' 'software\\wine\\dlloverrides' \
    'd3d9' 'd3d9'
  restore_prefix_reg_key "$prefix_dir" "$wine_bin" \
    "$(marker_value "$marker" "managed_override_d3d8")" \
    "$(marker_value "$marker" "prev_override_d3d8")" \
    'HKCU\Software\Wine\DllOverrides' 'user.reg' 'Software\\Wine\\DllOverrides' 'software\\wine\\dlloverrides' \
    'd3d8' 'd3d8'
  restore_prefix_reg_key "$prefix_dir" "$wine_bin" \
    "$(marker_value "$marker" "managed_retina_mode")" \
    "$(marker_value "$marker" "prev_retina_mode")" \
    'HKCU\Software\Wine\Mac Driver' 'user.reg' 'Software\\Wine\\Mac Driver' 'software\\wine\\mac driver' \
    'RetinaMode' 'retinamode'
  restore_prefix_reg_key "$prefix_dir" "$wine_bin" \
    "$(marker_value "$marker" "managed_fex_x87")" \
    "$(marker_value "$marker" "prev_fex_x87")" \
    'HKLM\System\CurrentControlSet\Control\Session Manager\Environment' 'system.reg' \
    'System\\ControlSet001\\Control\\Session Manager\\Environment' \
    'system\\controlset001\\control\\session manager\\environment' \
    'FEX_X87REDUCEDPRECISION' 'fex_x87reducedprecision'

  rm -f -- "$marker"
  printf 'Uninstalled dxmt9 from Wine prefix %s\n' "$prefix_dir"
}

copy_pe_unstamped() {
  src="$1"
  dst="$2"
  mkdir -p "$(dirname "$dst")"
  cp -f -- "$src" "$dst"
  mz=$(dd if="$dst" bs=1 count=2 2>/dev/null | od -An -tx1 | tr -d ' \n' || true)
  sig=$(dd if="$dst" bs=1 skip=64 count=16 2>/dev/null || true)
  if [ "$mz" = "4d5a" ] && [ "$sig" = "Wine builtin DLL" ]; then
    dd if=/dev/zero of="$dst" bs=1 seek=64 count=32 conv=notrunc 2>/dev/null
  fi
}

install_notproton_plugin() {
  np_base="${NOTPROTON_DIR:-${HOME:-/tmp}/Library/Application Support/notproton}"
  np_dxmt9="$np_base/dxmt9"
  np_marker="$np_dxmt9/.dxmt9-notproton"
  np_plugin="$np_base/plugins/dxmt9.conf"
  np_variant="$np_base/variants/dxmt9-bridge.conf"

  if [ -e "$np_dxmt9" ] && [ ! -f "$np_marker" ]; then
    printf 'error: refusing to overwrite unmarked directory %s\n' "$np_dxmt9" >&2
    exit 1
  fi

  np_conf_src="$SCRIPT_DIR/notproton/dxmt9.conf"
  np_var_src="$SCRIPT_DIR/notproton/dxmt9-bridge.conf"
  if [ ! -f "$np_conf_src" ] || [ ! -f "$np_var_src" ]; then
    printf 'error: missing NotProton manifests under %s/notproton/\n' "$SCRIPT_DIR" >&2
    exit 1
  fi

  np_unix_arches=""
  case "$WINE_ARCH" in
    auto)
      for cand in aarch64 x86_64; do
        if [ -f "$SCRIPT_DIR/unix/${cand}-unix/winemetal_dxmt9.so" ]; then
          np_unix_arches="${np_unix_arches:+$np_unix_arches }$cand"
        fi
      done
      ;;
    arm64)
      if [ ! -f "$SCRIPT_DIR/unix/aarch64-unix/winemetal_dxmt9.so" ]; then
        printf 'error: missing %s/unix/aarch64-unix/winemetal_dxmt9.so\n' "$SCRIPT_DIR" >&2
        exit 1
      fi
      np_unix_arches="aarch64"
      ;;
    x86_64)
      if [ ! -f "$SCRIPT_DIR/unix/x86_64-unix/winemetal_dxmt9.so" ]; then
        printf 'error: missing %s/unix/x86_64-unix/winemetal_dxmt9.so\n' "$SCRIPT_DIR" >&2
        exit 1
      fi
      np_unix_arches="x86_64"
      ;;
    *)
      printf 'error: invalid --wine-arch %s (expected auto, x86_64, or arm64)\n' "$WINE_ARCH" >&2
      exit 2
      ;;
  esac
  if [ -z "$np_unix_arches" ]; then
    printf 'error: no unix/*/winemetal_dxmt9.so found in bundle %s\n' "$SCRIPT_DIR" >&2
    exit 1
  fi

  np_bridge_pe=""
  for barch in i386-windows x86_64-windows aarch64-windows; do
    if [ -f "$SCRIPT_DIR/builtin/$barch/winemetal_dxmt9.dll" ]; then
      np_bridge_pe="${np_bridge_pe:+$np_bridge_pe }$barch"
    fi
  done
  if [ -z "$np_bridge_pe" ]; then
    printf 'error: no builtin/*/winemetal_dxmt9.dll found in bundle %s\n' "$SCRIPT_DIR" >&2
    exit 1
  fi

  d3d9_x86_src="$SCRIPT_DIR/builtin/i386-windows/d3d9.dll"
  d3d9_x64_src="$SCRIPT_DIR/builtin/x86_64-windows/d3d9.dll"
  d3d9_x64_fallback=0
  if [ ! -f "$d3d9_x64_src" ] && [ -f "$SCRIPT_DIR/builtin/aarch64-windows/d3d9.dll" ]; then
    d3d9_x64_src="$SCRIPT_DIR/builtin/aarch64-windows/d3d9.dll"
    d3d9_x64_fallback=1
  fi
  if [ ! -f "$d3d9_x86_src" ] && [ ! -f "$d3d9_x64_src" ]; then
    printf 'error: no builtin/{i386,x86_64,aarch64}-windows/d3d9.dll found in bundle %s\n' "$SCRIPT_DIR" >&2
    exit 1
  fi

  d3d8_src=""
  if [ "$D3D8_MODE" != "off" ]; then
    if [ -f "$SCRIPT_DIR/builtin/i386-windows/d3d8.dll" ]; then
      d3d8_src="$SCRIPT_DIR/builtin/i386-windows/d3d8.dll"
    elif [ -f "$SCRIPT_DIR/pe/x86/d3d8.dll" ]; then
      d3d8_src="$SCRIPT_DIR/pe/x86/d3d8.dll"
    elif [ "$D3D8_MODE" = "on" ]; then
      printf 'error: missing i386-windows d3d8.dll in bundle %s (requested --d3d8 on)\n' "$SCRIPT_DIR" >&2
      exit 1
    fi
  fi

  mkdir -p "$np_base/plugins" "$np_base/variants"
  rm -rf -- "$np_dxmt9"
  mkdir -p "$np_dxmt9/bridge"

  for uarch in $np_unix_arches; do
    udst="$np_dxmt9/bridge/${uarch}-unix"
    mkdir -p "$udst"
    so_tmp="$udst/winemetal_dxmt9.so.dxmt9_tmp.$$"
    cp -f -- "$SCRIPT_DIR/unix/${uarch}-unix/winemetal_dxmt9.so" "$so_tmp"
    codesign_if_macho "$so_tmp"
    mv -f -- "$so_tmp" "$udst/winemetal_dxmt9.so"
  done

  for barch in $np_bridge_pe; do
    mkdir -p "$np_dxmt9/bridge/$barch"
    cp -f -- "$SCRIPT_DIR/builtin/$barch/winemetal_dxmt9.dll" "$np_dxmt9/bridge/$barch/winemetal_dxmt9.dll"
  done

  np_stage_pe=""
  if [ -f "$d3d9_x86_src" ]; then
    copy_pe_unstamped "$d3d9_x86_src" "$np_dxmt9/d3d9/i386-windows/d3d9.dll"
    for dep in libc++.dll libunwind.dll; do
      if [ -f "$SCRIPT_DIR/pe/x86/$dep" ]; then
        cp -f -- "$SCRIPT_DIR/pe/x86/$dep" "$np_dxmt9/d3d9/i386-windows/$dep"
      fi
    done
    np_stage_pe="${np_stage_pe:+$np_stage_pe }i386-windows"
  fi
  if [ -f "$d3d9_x64_src" ]; then
    copy_pe_unstamped "$d3d9_x64_src" "$np_dxmt9/d3d9/x86_64-windows/d3d9.dll"
    if [ "$d3d9_x64_fallback" -eq 0 ]; then
      for dep in libc++.dll libunwind.dll; do
        if [ -f "$SCRIPT_DIR/pe/x64/$dep" ]; then
          cp -f -- "$SCRIPT_DIR/pe/x64/$dep" "$np_dxmt9/d3d9/x86_64-windows/$dep"
        fi
      done
    fi
    np_stage_pe="${np_stage_pe:+$np_stage_pe }x86_64-windows"
  fi
  if [ -n "$d3d8_src" ]; then
    copy_pe_unstamped "$d3d8_src" "$np_dxmt9/d3d8/i386-windows/d3d8.dll"
  fi

  {
    printf 'installed_from=%s\n' "$SCRIPT_DIR"
    printf 'unix_arches=%s\n' "$np_unix_arches"
    printf 'bridge_pe=%s\n' "$np_bridge_pe"
    printf 'stage_pe=%s\n' "$np_stage_pe"
  } > "$np_marker"
  cp -f -- "$np_conf_src" "$np_plugin"
  cp -f -- "$np_var_src" "$np_variant"
  printf 'Installed dxmt9 NotProton plugin into %s (unix=%s bridge_pe=%s stage_pe=%s)\n' \
    "$np_base" "$np_unix_arches" "$np_bridge_pe" "$np_stage_pe"
  printf "Restart Steam, then enable 'dxmt9' under Game -> Properties -> Compatibility.\n"
}

uninstall_notproton_plugin() {
  np_base="${NOTPROTON_DIR:-${HOME:-/tmp}/Library/Application Support/notproton}"
  np_dxmt9="$np_base/dxmt9"
  np_marker="$np_dxmt9/.dxmt9-notproton"
  np_plugin="$np_base/plugins/dxmt9.conf"
  np_variant="$np_base/variants/dxmt9-bridge.conf"

  if [ -e "$np_dxmt9" ] && [ ! -f "$np_marker" ]; then
    printf 'error: refusing to remove unmarked directory %s\n' "$np_dxmt9" >&2
    exit 1
  fi
  rm -f -- "$np_plugin" "$np_variant"
  if [ -d "$np_dxmt9" ]; then
    rm -rf -- "$np_dxmt9"
  fi
  printf 'Uninstalled dxmt9 NotProton plugin from %s\n' "$np_base"
}

while [ $# -gt 0 ]; do
  case "$1" in
    --arch)
      [ $# -ge 2 ] || { printf 'error: --arch requires an argument\n' >&2; exit 2; }
      ARCH="$2"
      shift 2
      ;;
    --wine-arch)
      [ $# -ge 2 ] || { printf 'error: --wine-arch requires an argument\n' >&2; exit 2; }
      WINE_ARCH="$2"
      shift 2
      ;;
    --d3d8)
      [ $# -ge 2 ] || { printf 'error: --d3d8 requires an argument\n' >&2; exit 2; }
      D3D8_MODE="$2"
      shift 2
      ;;
    --wine-prefix)
      [ $# -ge 2 ] || { printf 'error: --wine-prefix requires an argument\n' >&2; exit 2; }
      WINE_PREFIX="$2"
      shift 2
      ;;
    --retina-mode)
      [ $# -ge 2 ] || { printf 'error: --retina-mode requires an argument\n' >&2; exit 2; }
      RETINA_MODE="$2"
      shift 2
      ;;
    --fex-x87)
      [ $# -ge 2 ] || { printf 'error: --fex-x87 requires an argument\n' >&2; exit 2; }
      FEX_X87="$2"
      shift 2
      ;;
    --wine-bin)
      [ $# -ge 2 ] || { printf 'error: --wine-bin requires an argument\n' >&2; exit 2; }
      WINE_BIN="$2"
      shift 2
      ;;
    --crossover)
      [ $# -ge 2 ] || { printf 'error: --crossover requires an argument\n' >&2; exit 2; }
      CROSSOVER_BOTTLE="$2"
      shift 2
      ;;
    --crossover-app)
      [ $# -ge 2 ] || { printf 'error: --crossover-app requires an argument\n' >&2; exit 2; }
      CROSSOVER_APP="$2"
      shift 2
      ;;
    --overlay-root)
      [ $# -ge 2 ] || { printf 'error: --overlay-root requires an argument\n' >&2; exit 2; }
      OVERLAY_ROOT="$2"
      shift 2
      ;;
    --notproton)
      NOTPROTON_MODE=1
      shift
      ;;
    --notproton-dir)
      [ $# -ge 2 ] || { printf 'error: --notproton-dir requires an argument\n' >&2; exit 2; }
      NOTPROTON_DIR="$2"
      shift 2
      ;;
    --backup)
      BACKUP=1
      shift
      ;;
    --cleanup-legacy-dxmt9)
      CLEANUP_LEGACY=1
      shift
      ;;
    --uninstall)
      UNINSTALL=1
      shift
      ;;
    --clear-cache)
      CLEAR_CACHE=1
      shift
      ;;
    --cache-dir)
      [ $# -ge 2 ] || { printf 'error: --cache-dir requires an argument\n' >&2; exit 2; }
      CACHE_DIR="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    -*)
      printf 'error: unknown option %s\n' "$1" >&2
      usage >&2
      exit 2
      ;;
    *)
      if [ -n "$GAME_DIR" ]; then
        printf 'error: unexpected positional argument %s\n' "$1" >&2
        exit 2
      fi
      GAME_DIR="$1"
      shift
      ;;
  esac
done

if [ "$CLEAR_CACHE" -eq 1 ]; then
  clear_cache "$CACHE_DIR"
  exit 0
fi

D3D8_MODE=$(normalize_bool_token "$D3D8_MODE")
case "$D3D8_MODE" in
  auto|on|off)
    ;;
  *)
    printf 'error: invalid --d3d8 %s (expected auto, on, or off)\n' "$D3D8_MODE" >&2
    exit 2
    ;;
esac

if [ -n "$FEX_X87" ]; then
  if [ -z "$WINE_PREFIX" ] && [ -z "$CROSSOVER_BOTTLE" ]; then
    printf 'error: --fex-x87 requires --wine-prefix <dir> or --crossover <bottle>\n' >&2
    exit 2
  fi
  FEX_X87=$(normalize_bool_token "$FEX_X87")
  case "$FEX_X87" in
    auto|on|off)
      ;;
    *)
      printf 'error: invalid --fex-x87 %s (expected auto, on, or off)\n' "$FEX_X87" >&2
      exit 2
      ;;
  esac
fi

if [ -n "$NOTPROTON_DIR" ] && [ "$NOTPROTON_MODE" -eq 0 ]; then
  printf 'error: --notproton-dir requires --notproton\n' >&2
  exit 2
fi

if [ "$NOTPROTON_MODE" -eq 1 ]; then
  if [ -n "$GAME_DIR" ] || [ -n "$CROSSOVER_BOTTLE" ] || [ -n "$WINE_PREFIX" ]; then
    printf 'error: --notproton cannot be combined with <game-dir>, --crossover, or --wine-prefix\n' >&2
    exit 2
  fi
  if [ "$UNINSTALL" -eq 1 ]; then
    uninstall_notproton_plugin
  else
    install_notproton_plugin
  fi
  exit 0
fi

if [ -n "$CROSSOVER_BOTTLE" ] && [ -n "$WINE_PREFIX" ]; then
  printf 'error: do not combine --wine-prefix with --crossover\n' >&2
  exit 2
fi

if [ -n "$CROSSOVER_BOTTLE" ]; then
  if [ -n "$GAME_DIR" ]; then
    printf 'error: do not combine <game-dir> with --crossover\n' >&2
    exit 2
  fi
  if [ "$UNINSTALL" -eq 1 ]; then
    uninstall_crossover_overlay
  else
    install_crossover_overlay
  fi
  exit 0
fi

if [ -z "$GAME_DIR" ] && [ -n "$WINE_PREFIX" ]; then
  if [ "$UNINSTALL" -eq 1 ]; then
    uninstall_wine_prefix
  else
    install_wine_prefix
  fi
  exit 0
fi

if [ -z "$GAME_DIR" ]; then
  usage >&2
  exit 2
fi

if [ ! -d "$GAME_DIR" ]; then
  printf 'error: game directory does not exist: %s\n' "$GAME_DIR" >&2
  exit 1
fi

DXMT9_FILES="d3d9.dll winemetal_dxmt9.dll winemetal_dxmt9.so libc++.dll libunwind.dll"

if [ "$UNINSTALL" -eq 1 ]; then
  for name in $DXMT9_FILES; do
    target="$GAME_DIR/$name"
    backup="$target.dxmt9-bak"
    if [ -e "$target" ]; then
      rm -f -- "$target"
    fi
    if [ -e "$backup" ]; then
      mv -- "$backup" "$target"
    fi
  done
  d3d8_target="$GAME_DIR/d3d8.dll"
  d3d8_backup="$d3d8_target.dxmt9-bak"
  if [ -e "$d3d8_backup" ]; then
    [ -e "$d3d8_target" ] && rm -f -- "$d3d8_target"
    mv -- "$d3d8_backup" "$d3d8_target"
  elif [ -e "$d3d8_target" ]; then
    if is_dxmt9_d3d8 "$d3d8_target"; then
      rm -f -- "$d3d8_target"
    else
      printf 'note: preserving non-dxmt9 %s\n' "$d3d8_target" >&2
    fi
  fi
  printf 'Uninstalled dxmt9 app-local files from %s\n' "$GAME_DIR"
  exit 0
fi

case "$WINE_ARCH" in
  auto|x86_64|arm64)
    ;;
  *)
    printf 'error: invalid --wine-arch %s (expected auto, x86_64, or arm64)\n' "$WINE_ARCH" >&2
    exit 2
    ;;
esac

case "$ARCH" in
  auto)
    ARCH=$(detect_game_arch "$GAME_DIR" "$WINE_ARCH")
    ;;
  x64|x86|arm64ec|arm64x)
    ;;
  *)
    printf 'error: invalid --arch %s (expected auto, x64, x86, arm64ec, or arm64x)\n' "$ARCH" >&2
    exit 2
    ;;
esac

PE_DIR="$SCRIPT_DIR/pe/$ARCH"
UNIX_SO=$(select_unix_so "$ARCH" "$WINE_ARCH")

INSTALL_D3D8=0
if [ "$D3D8_MODE" = "on" ] && [ "$ARCH" != "x86" ]; then
  printf 'error: --d3d8 on is only supported for 32-bit x86 games (resolved --arch %s)\n' "$ARCH" >&2
  exit 2
fi
if [ "$ARCH" = "x86" ] && [ "$D3D8_MODE" != "off" ]; then
  if [ -f "$PE_DIR/d3d8.dll" ]; then
    INSTALL_D3D8=1
  elif [ "$D3D8_MODE" = "on" ]; then
    printf 'error: missing %s/d3d8.dll (requested --d3d8 on)\n' "$PE_DIR" >&2
    exit 1
  fi
fi

[ -f "$PE_DIR/d3d9.dll" ] || { printf 'error: missing %s/d3d9.dll\n' "$PE_DIR" >&2; exit 1; }
[ -f "$PE_DIR/winemetal_dxmt9.dll" ] || { printf 'error: missing %s/winemetal_dxmt9.dll\n' "$PE_DIR" >&2; exit 1; }
[ -f "$UNIX_SO" ] || { printf 'error: missing %s\n' "$UNIX_SO" >&2; exit 1; }

# Pre-flight overwrite check before modifying anything.
for name in d3d9.dll winemetal_dxmt9.dll winemetal_dxmt9.so libc++.dll libunwind.dll d3d8.dll; do
  if [ "$name" = "winemetal_dxmt9.so" ]; then
    src="$UNIX_SO"
  elif [ "$name" = "d3d8.dll" ]; then
    [ "$INSTALL_D3D8" -eq 1 ] || continue
    src="$PE_DIR/d3d8.dll"
  else
    src="$PE_DIR/$name"
    [ -f "$src" ] || continue
  fi
  dst="$GAME_DIR/$name"
  if [ -e "$dst" ] && [ "$BACKUP" -eq 0 ]; then
    printf 'error: %s already exists (re-run with --backup to preserve existing files)\n' "$dst" >&2
    exit 1
  fi
done

install_one() {
  src="$1"
  dst="$2"
  if [ -e "$dst" ] && [ ! -e "$dst.dxmt9-bak" ]; then
    mv -- "$dst" "$dst.dxmt9-bak"
  fi
  cp -f -- "$src" "$dst"
}

install_one "$PE_DIR/d3d9.dll" "$GAME_DIR/d3d9.dll"
if [ "$INSTALL_D3D8" -eq 1 ]; then
  install_one "$PE_DIR/d3d8.dll" "$GAME_DIR/d3d8.dll"
fi
install_one "$PE_DIR/winemetal_dxmt9.dll" "$GAME_DIR/winemetal_dxmt9.dll"
for dep in libc++.dll libunwind.dll; do
  if [ -f "$PE_DIR/$dep" ]; then
    install_one "$PE_DIR/$dep" "$GAME_DIR/$dep"
  fi
done
install_one "$UNIX_SO" "$GAME_DIR/winemetal_dxmt9.so"
handle_legacy_unqualified_artifacts "$GAME_DIR" "$CLEANUP_LEGACY"

if [ -n "$RETINA_MODE" ] && [ -z "$WINE_PREFIX" ]; then
  printf 'error: --retina-mode requires --wine-prefix <dir>\n' >&2
  exit 2
fi

if [ -n "$WINE_PREFIX" ]; then
  RETINA_VAL=$(resolve_retina_mode_for_install "$RETINA_MODE" "$GAME_DIR")
  apply_wine_retina_mode "$WINE_PREFIX" "$RETINA_VAL" "$WINE_BIN"
  apply_wine_fex_x87_precision "$WINE_PREFIX" "${FEX_X87:-auto}" "$WINE_BIN"
fi

printf 'Installed dxmt9 (%s) into %s\n' "$ARCH" "$GAME_DIR"
