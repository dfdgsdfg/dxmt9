#!/bin/sh
set -eu

usage() {
  cat <<'EOF'
Usage:
  install-notproton.sh [options]

Options:
  --notproton-dir <path>  NotProton support directory
                          (default: ~/Library/Application Support/notproton)
  --uninstall             Remove dxmt9 NotProton plugin, variant, and staged binaries
  -h, --help              Show this help
EOF
}

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
NP_DIR="${HOME:-/tmp}/Library/Application Support/notproton"
UNINSTALL=0

while [ $# -gt 0 ]; do
  case "$1" in
    --notproton-dir)
      if [ $# -lt 2 ] || [ -z "${2:-}" ]; then
        printf 'install-notproton.sh: --notproton-dir requires a path value\n' >&2
        usage >&2
        exit 2
      fi
      case "${2:-}" in
        -*)
          printf 'install-notproton.sh: --notproton-dir requires a path value\n' >&2
          usage >&2
          exit 2
          ;;
      esac
      NP_DIR="$2"
      shift 2
      ;;
    --uninstall)
      UNINSTALL=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      printf 'install-notproton.sh: unknown option: %s\n' "$1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

codesign_if_macho() {
  target="$1"
  [ -f "$target" ] || return 0
  command -v codesign >/dev/null 2>&1 || return 0
  magic=$(dd if="$target" bs=1 count=4 2>/dev/null | od -An -tx1 | tr -d ' \n' || true)
  case "$magic" in
    cffaedfe|cefaedfe|cafebabe|bebafeca|fedcfaed|fedccefa)
      codesign --force --sign - "$target" >/dev/null 2>&1 || \
        printf '[dxmt9-notproton] warning: ad-hoc codesign failed for %s\n' "$target" >&2
      ;;
  esac
}

DST_DXMT9="$NP_DIR/dxmt9"
DST_MARKER="$DST_DXMT9/.dxmt9-notproton"
DST_PLUGIN="$NP_DIR/plugins/dxmt9.conf"
DST_VARIANT="$NP_DIR/variants/dxmt9-bridge.conf"

if [ "$UNINSTALL" -eq 1 ]; then
  if [ -e "$DST_DXMT9" ] && [ ! -f "$DST_MARKER" ]; then
    printf 'install-notproton.sh: refusing to remove unmarked directory %s\n' "$DST_DXMT9" >&2
    exit 1
  fi
  rm -f -- "$DST_PLUGIN" "$DST_VARIANT"
  if [ -d "$DST_DXMT9" ]; then
    rm -rf -- "$DST_DXMT9"
  fi
  printf '[dxmt9-notproton] uninstalled dxmt9 plugin from %s\n' "$NP_DIR"
  exit 0
fi

for req in \
  "$SCRIPT_DIR/plugins/dxmt9.conf" \
  "$SCRIPT_DIR/variants/dxmt9-bridge.conf" \
  "$SCRIPT_DIR/dxmt9/bridge"; do
  if [ ! -e "$req" ]; then
    printf 'install-notproton.sh: missing required bundle asset: %s\n' "$req" >&2
    exit 2
  fi
done

if [ -e "$DST_DXMT9" ] && [ ! -f "$DST_MARKER" ]; then
  printf 'install-notproton.sh: refusing to overwrite unmarked directory %s\n' "$DST_DXMT9" >&2
  exit 1
fi

mkdir -p "$NP_DIR/plugins" "$NP_DIR/variants"
rm -rf -- "$DST_DXMT9"
cp -R -- "$SCRIPT_DIR/dxmt9" "$DST_DXMT9"

for so in "$DST_DXMT9"/bridge/*-unix/winemetal_dxmt9.so; do
  [ -f "$so" ] || continue
  codesign_if_macho "$so"
done

printf 'installed_from=%s\n' "$SCRIPT_DIR" > "$DST_MARKER"
cp -f -- "$SCRIPT_DIR/plugins/dxmt9.conf" "$DST_PLUGIN"
cp -f -- "$SCRIPT_DIR/variants/dxmt9-bridge.conf" "$DST_VARIANT"

printf '[dxmt9-notproton] installed dxmt9 plugin into %s\n' "$NP_DIR"
printf "[dxmt9-notproton] restart Steam, then enable 'dxmt9' under Game -> Properties -> Compatibility.\n"
