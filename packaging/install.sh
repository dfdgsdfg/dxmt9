#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

usage() {
  cat <<'EOF'
Usage:
  ./install.sh <game-dir> [--arch auto|x64|x86|arm64ec|arm64x] [--wine-arch auto|x86_64|arm64] [--d3d8 auto|on|off] [--wine-prefix <dir>] [--retina-mode off|on] [--fex-x87 auto|on|off] [--wine-bin <path>] [--backup] [--cleanup-legacy-dxmt9] [--uninstall]
  ./install.sh --crossover <bottle> [--crossover-app <path>] [--overlay-root <dir>] [--d3d8 auto|on|off] [--retina-mode off|on] [--fex-x87 auto|on|off] [--backup] [--uninstall]
  ./install.sh --clear-cache [--cache-dir <dir>]

Options:
  --arch auto|x64|x86|arm64ec|arm64x
                        Target PE architecture (default: auto, inspects .exe PE headers)
  --wine-arch auto|x86_64|arm64
                        Target Wine host architecture (default: auto)
  --d3d8 auto|on|off    Control 32-bit Direct3D 8.1 shim (d3d8.dll) installation for x86 games and CrossOver i386-windows overlays (default: auto; installs when present in bundle)
  --wine-prefix <dir>   Configure Wine Mac Driver RetinaMode in <dir> (default: off -> N, or reads dxmt9.retinaMode from <game-dir>/dxmt9.conf)
  --retina-mode off|on  Override RetinaMode when used with --wine-prefix or --crossover (default: off)
  --fex-x87 auto|on|off Control FEX_X87REDUCEDPRECISION=1 setup with --wine-prefix or --crossover (default: auto; sets only for libwow64fex.dll or FEX-backed xtajit.dll prefixes/overlays if unset)
  --wine-bin <path>     Explicit wine executable for --wine-prefix registry setup
  --crossover <bottle>  Install/uninstall a non-destructive CX_ROOT overlay for a CrossOver bottle name or path
  --crossover-app <path>
                        Path to CrossOver.app (or Contents/SharedSupport/CrossOver)
  --overlay-root <dir>  Base directory for per-bottle CrossOver overlays (default: ~/Library/Application Support/dxmt9/CrossOverBottles)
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
