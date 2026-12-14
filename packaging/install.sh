#!/bin/sh
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

usage() {
  cat <<'EOF'
Usage:
  ./install.sh <game-dir> [--arch auto|x64|x86] [--backup] [--uninstall]
  ./install.sh --clear-cache [--cache-dir <dir>]

Options:
  --arch auto|x64|x86   Target PE architecture (default: auto, inspects .exe PE headers)
  --backup              Back up existing files as <name>.dxmt9-bak before overwriting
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

  # OptionalHeader.Magic is 24 bytes after PE signature (4 sig + 20 COFF header)
  magic_off=$((pe_off + 24))
  magic_hex=$(dd if="$exe" bs=1 skip="$magic_off" count=2 2>/dev/null | od -An -tx1 | tr -d ' \n')
  case "$magic_hex" in
    0b01) printf 'x86\n'; return 0 ;;
    0b02) printf 'x64\n'; return 0 ;;
    *) return 1 ;;
  esac
}

detect_game_arch() {
  dir="$1"
  found_x86=0
  found_x64=0
  for f in "$dir"/*.exe "$dir"/*.EXE; do
    [ -f "$f" ] || continue
    arch=$(pe_arch_of_file "$f" 2>/dev/null || true)
    case "$arch" in
      x86) found_x86=1 ;;
      x64) found_x64=1 ;;
    esac
  done
  if [ "$found_x86" -eq 1 ] && [ "$found_x64" -eq 1 ]; then
    printf 'error: both 32-bit and 64-bit executables found in %s; pass --arch x64 or --arch x86\n' "$dir" >&2
    return 1
  fi
  if [ "$found_x64" -eq 1 ]; then
    printf 'x64\n'
    return 0
  fi
  if [ "$found_x86" -eq 1 ]; then
    printf 'x86\n'
    return 0
  fi
  printf 'error: no PE executable found in %s to auto-detect architecture; pass --arch x64 or --arch x86\n' "$dir" >&2
  return 1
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

GAME_DIR=""
ARCH="auto"
BACKUP=0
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
    --backup)
      BACKUP=1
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

case "$ARCH" in
  auto)
    ARCH=$(detect_game_arch "$GAME_DIR")
    ;;
  x64|x86)
    ;;
  *)
    printf 'error: invalid --arch %s (expected auto, x64, or x86)\n' "$ARCH" >&2
    exit 2
    ;;
esac

PE_DIR="$SCRIPT_DIR/pe/$ARCH"
UNIX_SO="$SCRIPT_DIR/unix/x86_64-unix/winemetal_dxmt9.so"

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

printf 'Installed dxmt9 (%s) into %s\n' "$ARCH" "$GAME_DIR"
