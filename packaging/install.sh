#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

usage() {
  cat <<'EOF'
Usage:
  ./install.sh <game-dir> [--arch auto|x64|x86|arm64ec|arm64x] [--wine-arch auto|x86_64|arm64] [--wine-prefix <dir>] [--retina-mode off|on] [--fex-x87 auto|on|off] [--wine-bin <path>] [--backup] [--cleanup-legacy-dxmt9] [--uninstall]
  ./install.sh --clear-cache [--cache-dir <dir>]

Options:
  --arch auto|x64|x86|arm64ec|arm64x
                        Target PE architecture (default: auto, inspects .exe PE headers)
  --wine-arch auto|x86_64|arm64
                        Target Wine host architecture (default: auto)
  --wine-prefix <dir>   Configure Wine Mac Driver RetinaMode in <dir> (default: off -> N, or reads dxmt9.retinaMode from <game-dir>/dxmt9.conf)
  --retina-mode off|on  Override RetinaMode when used with --wine-prefix (default: off)
  --fex-x87 auto|on|off Control FEX_X87REDUCEDPRECISION=1 setup with --wine-prefix (default: auto; sets only for libwow64fex.dll prefixes if unset)
  --wine-bin <path>     Explicit wine executable for --wine-prefix registry setup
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
    emu=$(detect_wow64_x86_emulator "$wine_prefix" 2>/dev/null || true)
    emu_lower=$(normalize_bool_token "$emu")
    [ "$emu_lower" = "libwow64fex.dll" ] || return 0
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

GAME_DIR=""
ARCH="auto"
WINE_ARCH="auto"
WINE_PREFIX=""
RETINA_MODE=""
FEX_X87=""
WINE_BIN=""
BACKUP=0
CLEANUP_LEGACY=0
UNINSTALL=0
CLEAR_CACHE=0
CACHE_DIR=""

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

[ -f "$PE_DIR/d3d9.dll" ] || { printf 'error: missing %s/d3d9.dll\n' "$PE_DIR" >&2; exit 1; }
[ -f "$PE_DIR/winemetal_dxmt9.dll" ] || { printf 'error: missing %s/winemetal_dxmt9.dll\n' "$PE_DIR" >&2; exit 1; }
[ -f "$UNIX_SO" ] || { printf 'error: missing %s\n' "$UNIX_SO" >&2; exit 1; }

# Pre-flight overwrite check before modifying anything.
for name in d3d9.dll winemetal_dxmt9.dll winemetal_dxmt9.so libc++.dll libunwind.dll; do
  if [ "$name" = "winemetal_dxmt9.so" ]; then
    src="$UNIX_SO"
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

if [ -n "$FEX_X87" ]; then
  if [ -z "$WINE_PREFIX" ]; then
    printf 'error: --fex-x87 requires --wine-prefix <dir>\n' >&2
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

if [ -n "$WINE_PREFIX" ]; then
  RETINA_VAL=$(resolve_retina_mode_for_install "$RETINA_MODE" "$GAME_DIR")
  apply_wine_retina_mode "$WINE_PREFIX" "$RETINA_VAL" "$WINE_BIN"
  apply_wine_fex_x87_precision "$WINE_PREFIX" "${FEX_X87:-auto}" "$WINE_BIN"
fi

printf 'Installed dxmt9 (%s) into %s\n' "$ARCH" "$GAME_DIR"
