#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
repo_root=$(cd -- "$script_dir/../.." && pwd)

usage() {
  cat <<'EOF'
Usage:
  bash scripts/install/install_heroic_wine.sh --prefix <wine-prefix> [options]

Options:
  --prefix <path>         Target Wine prefix. Required.
  --wine-root <path>      Heroic Wine runtime root. Auto-detected when omitted.
  --arch auto|x86_64|arm64
                          Target Wine host architecture (default: auto-detected from lib/wine).
  --pe-build-dir <path>   Directory containing d3d9.dll for
                          <prefix>/system32 and
                          <wine-root>/lib/wine/{x86_64,aarch64}-windows.
                          Default: <repo>/build-win32-x64-builtin/src/win32 (or arm64x/arm64ec for arm64)
  --runtime-pe-build-dir <path>
                          Directory containing builtin winemetal_dxmt9.dll for
                          <prefix>/system32 and
                          <wine-root>/lib/wine/x86_64-windows.
                          Default: <repo>/build-win32-x64-builtin/src/winemetal
  --wow64-pe-build-dir <path>
                          Directory containing 32-bit d3d9.dll
                          for <prefix>/syswow64.
  --wow64-d3d8-pe-build-dir <path>
                          Directory containing optional 32-bit builtin d3d8.dll
                          for <prefix>/syswow64 and
                          <wine-root>/lib/wine/i386-windows.
                          Auto-detected from sibling d3d8/ or
                          build-win32-x86-builtin/src/d3d8 when present.
  --wow64-runtime-pe-build-dir <path>
                          Directory containing builtin 32-bit winemetal_dxmt9.dll for
                          <prefix>/syswow64 and
                          <wine-root>/lib/wine/i386-windows.
                          Default: <repo>/build-win32-x86-builtin/src/winemetal
  --unix-build-dir <path> Directory containing winemetal_dxmt9.so.
                          Default: <repo>/build-x86_64-builtin/src
  --mingw-bin-dir <path>  Directory containing libc++.dll and libunwind.dll.
                          Default: ~/llvm-mingw/x86_64-w64-mingw32/bin
  --wow64-mingw-bin-dir <path>
                          Directory containing 32-bit libc++.dll and
                          libunwind.dll. Default: ~/llvm-mingw/i686-w64-mingw32/bin
  --wow64-only            Stage the ARM64 Wine unix provider and x86 WoW64 lane only.
  --allow-stale-builds    Skip staging build version/ABI-hash parity check.
  --help                  Show this message.

This script installs the currently-built dxmt9 binaries into a Heroic Wine
runtime and prefix:
  64-bit lane:
  - d3d9.dll      -> <prefix>/drive_c/windows/system32
  - d3d9.dll      -> <wine-root>/lib/wine/x86_64-windows
  - winemetal_dxmt9.dll -> <prefix>/drive_c/windows/system32
  - winemetal_dxmt9.dll -> <wine-root>/lib/wine/x86_64-windows
  - winemetal_dxmt9.so  -> <wine-root>/lib/wine/x86_64-unix
  - libc++.dll    -> <prefix>/drive_c/windows/system32
  - libunwind.dll -> <prefix>/drive_c/windows/system32

  Optional WoW64 32-bit lane:
  - d3d9.dll      -> <prefix>/drive_c/windows/syswow64
  - d3d9.dll      -> <wine-root>/lib/wine/i386-windows
  - d3d8.dll      -> <prefix>/drive_c/windows/syswow64 (when present)
  - d3d8.dll      -> <wine-root>/lib/wine/i386-windows (when present)
  - winemetal_dxmt9.dll -> <prefix>/drive_c/windows/syswow64
  - winemetal_dxmt9.dll -> <wine-root>/lib/wine/i386-windows
  - libc++.dll    -> <prefix>/drive_c/windows/syswow64
  - libunwind.dll -> <prefix>/drive_c/windows/syswow64

If an existing target file is present, a one-time .dxmt9-backup copy is created
before overwrite.

For 32-bit D3D9 games under Heroic, the game's config must also enable WoW64:
  "enableWoW64": true
EOF
}

detect_heroic_wine_root() {
  local heroic_tools_root latest
  heroic_tools_root="$HOME/Library/Application Support/heroic/tools/wine"
  if [[ ! -d "$heroic_tools_root" ]]; then
    return 1
  fi

  latest=$(
    find "$heroic_tools_root" -maxdepth 1 -type d -name 'Wine-*' -print \
      | rg -v 'DXMT' \
      | sort -V \
      | tail -n 1
  )

  if [[ -z "$latest" ]]; then
    latest=$(
      find "$heroic_tools_root" -maxdepth 1 -type d -name 'Wine-*' -print \
        | sort -V \
        | tail -n 1
    )
  fi

  if [[ -z "$latest" ]]; then
    return 1
  fi

  printf '%s/Contents/Resources/wine\n' "$latest"
}

backup_if_needed() {
  local target backup
  target=$1
  backup="${target}.dxmt9-backup"
  if [[ -e "$target" && ! -e "$backup" ]]; then
    cp -p "$target" "$backup"
  fi
}

install_file() {
  local source target temporary
  source=$1
  target=$2
  if [[ ! -f "$source" ]]; then
    printf 'error: required file not found: %s\n' "$source" >&2
    exit 1
  fi
  mkdir -p -- "$(dirname -- "$target")"
  backup_if_needed "$target"
  if [[ "$wow64_only" == 1 ]]; then
    # Replacing an in-use signed Mach-O in place can invalidate its mapped
    # code pages. Keep the previous inode intact until the copy is complete.
    if [[ -f "$target" && ! -L "$target" ]] && cmp -s "$source" "$target"; then
      return 0
    fi
    temporary=$(mktemp "${target}.stage.XXXXXXXX")
    if ! cp -p "$source" "$temporary" || ! mv -f "$temporary" "$target"; then
      rm -f -- "$temporary"
      return 1
    fi
  else
    cp -f "$source" "$target"
  fi
  printf 'installed %s -> %s\n' "$source" "$target"
}

find_meson_build_root() {
  local artifact build_root parent
  artifact=$1

  build_root=$(dirname -- "$artifact")
  while [[ "$build_root" != "/" ]]; do
    if [[ -f "$build_root/build.ninja" ]]; then
      printf '%s\n' "$build_root"
      return 0
    fi
    parent=$(dirname -- "$build_root")
    if [[ "$parent" == "$build_root" ]]; then
      break
    fi
    build_root=$parent
  done

  return 1
}

ensure_meson_postprocess() {
  local artifact build_root rel_target
  artifact=$1

  if [[ ! -f "$artifact" ]]; then
    return 0
  fi

  if ! build_root=$(find_meson_build_root "$artifact"); then
    return 0
  fi

  rel_target=${artifact#"$build_root"/}.postproc
  if [[ "$rel_target" == "$artifact.postproc" ]]; then
    return 0
  fi

  if ! rg -q --fixed-strings "build $rel_target:" "$build_root/build.ninja"; then
    return 0
  fi

  if ! command -v ninja >/dev/null 2>&1; then
    printf 'error: ninja is required to run Meson postprocess target: %s\n' "$rel_target" >&2
    exit 1
  fi

  ninja -C "$build_root" "$rel_target"
}

ensure_meson_artifact() {
  local artifact build_root rel_target
  artifact=$1

  if ! build_root=$(find_meson_build_root "$artifact"); then
    return 0
  fi

  rel_target=${artifact#"$build_root"/}
  if [[ "$rel_target" == "$artifact" ]]; then
    return 0
  fi

  if ! rg -q --fixed-strings "build $rel_target:" "$build_root/build.ninja"; then
    return 0
  fi

  if ! command -v ninja >/dev/null 2>&1; then
    printf 'error: ninja is required to build Meson target: %s\n' "$rel_target" >&2
    exit 1
  fi

  ninja -C "$build_root" "$rel_target"
}

ensure_winemetal_unix_fixup() {
  local artifact build_root rel_artifact rel_dir rel_target
  artifact=$1

  if ! build_root=$(find_meson_build_root "$artifact"); then
    return 0
  fi

  rel_artifact=${artifact#"$build_root"/}
  if [[ "$rel_artifact" == "$artifact" ]]; then
    return 0
  fi

  rel_dir=$(dirname -- "$rel_artifact")
  rel_target="$rel_dir/winemetal_unix_install_name_fixup.stamp"
  if ! rg -q --fixed-strings "build $rel_target:" "$build_root/build.ninja"; then
    return 0
  fi

  if ! command -v ninja >/dev/null 2>&1; then
    printf 'error: ninja is required to run Meson fixup target: %s\n' "$rel_target" >&2
    exit 1
  fi

  ninja -C "$build_root" "$rel_target"
}

audit_winemetal_unix_install_names() {
  local artifact bad_deps
  artifact=$1

  if [[ "$(uname -s)" != "Darwin" ]]; then
    return 0
  fi
  if ! command -v otool >/dev/null 2>&1; then
    return 0
  fi

  bad_deps=$(
    otool -arch all -L "$artifact" |
      awk '!/^[[:space:]]/ { next } { print $1 }' |
      grep -E '^(winemac|ntdll)\.so$' || true
  )
  if [[ -n "$bad_deps" ]]; then
    printf 'error: %s still has bare Wine unix deps after fixup:\n%s\n' \
      "$artifact" "$bad_deps" >&2
    printf 'run the Meson target winemetal_unix_install_name_fixup before staging.\n' >&2
    exit 1
  fi
}


prefix=""
wine_root=""
arch="auto"
pe_build_dir=""
runtime_pe_build_dir=""
wow64_pe_build_dir=""
wow64_d3d8_pe_build_dir=""
wow64_d3d8_explicit=0
wow64_runtime_pe_build_dir=""
unix_build_dir=""
mingw_bin_dir=""
wow64_mingw_bin_dir="$HOME/llvm-mingw/i686-w64-mingw32/bin"
wow64_only=0
allow_stale_builds=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --prefix)
      prefix=${2:-}
      shift 2
      ;;
    --wine-root)
      wine_root=${2:-}
      shift 2
      ;;
    --arch)
      arch=${2:-}
      shift 2
      ;;
    --pe-build-dir)
      pe_build_dir=${2:-}
      shift 2
      ;;
    --runtime-pe-build-dir)
      runtime_pe_build_dir=${2:-}
      shift 2
      ;;
    --wow64-pe-build-dir)
      wow64_pe_build_dir=${2:-}
      shift 2
      ;;
    --wow64-d3d8-pe-build-dir)
      wow64_d3d8_pe_build_dir=${2:-}
      wow64_d3d8_explicit=1
      shift 2
      ;;
    --wow64-runtime-pe-build-dir)
      wow64_runtime_pe_build_dir=${2:-}
      shift 2
      ;;
    --unix-build-dir)
      unix_build_dir=${2:-}
      shift 2
      ;;
    --mingw-bin-dir)
      mingw_bin_dir=${2:-}
      shift 2
      ;;
    --wow64-mingw-bin-dir)
      wow64_mingw_bin_dir=${2:-}
      shift 2
      ;;
    --wow64-only)
      wow64_only=1
      shift
      ;;
    --allow-stale-builds)
      allow_stale_builds=1
      shift
      ;;
    --help|-h)
      usage
      exit 0
      ;;
    *)
      printf 'error: unknown argument: %s\n\n' "$1" >&2
      usage >&2
      exit 1
      ;;
  esac
done

if [[ -z "$prefix" ]]; then
  printf 'error: --prefix is required\n\n' >&2
  usage >&2
  exit 1
fi

if [[ -z "$wine_root" ]]; then
  if [[ "$wow64_only" == "1" ]]; then
    printf 'error: --wow64-only requires an explicit --wine-root\n' >&2
    exit 1
  fi
  if ! wine_root=$(detect_heroic_wine_root); then
    printf 'error: could not auto-detect a Heroic Wine runtime; pass --wine-root\n' >&2
    exit 1
  fi
fi

case "$arch" in
  auto)
    if [[ -d "$wine_root/lib/wine/aarch64-unix" && ! -d "$wine_root/lib/wine/x86_64-unix" ]]; then
      arch="arm64"
    else
      arch="x86_64"
    fi
    ;;
  x86_64|arm64)
    ;;
  *)
    printf 'error: invalid --arch %s (expected auto, x86_64, or arm64)\n' "$arch" >&2
    exit 1
    ;;
esac

validate_wow64_only_inputs() {
  local so_path pe_path runtime_pe_path libcxx_path unwind_path description source
  local target_dir

  if [[ "$arch" != "arm64" ]]; then
    printf 'error: --wow64-only requires --arch arm64\n' >&2
    exit 1
  fi
  if [[ -z "$wine_root" || -z "$wow64_pe_build_dir" || -z "$wow64_runtime_pe_build_dir" || -z "$unix_build_dir" || -z "$wow64_mingw_bin_dir" ]]; then
    printf 'error: --wow64-only requires --wine-root, --wow64-pe-build-dir, --wow64-runtime-pe-build-dir, --unix-build-dir, and --wow64-mingw-bin-dir\n' >&2
    exit 1
  fi

  for target_dir in \
    "$wine_root/lib/wine/aarch64-unix" \
    "$wine_root/lib/wine/aarch64-windows" \
    "$wine_root/lib/wine/i386-windows" \
    "$prefix/drive_c/windows/system32" \
    "$prefix/drive_c/windows/syswow64"; do
    if [[ ! -d "$target_dir" ]]; then
      printf 'error: wrong or incomplete ARM64 WoW64 Wine layout; missing directory: %s\n' "$target_dir" >&2
      exit 1
    fi
  done

  so_path="$unix_build_dir/winemetal/unix/winemetal_dxmt9.so"
  pe_path="$wow64_pe_build_dir/d3d9.dll"
  runtime_pe_path="$wow64_runtime_pe_build_dir/winemetal_dxmt9.dll"
  libcxx_path="$wow64_mingw_bin_dir/libc++.dll"
  unwind_path="$wow64_mingw_bin_dir/libunwind.dll"
  for source in "$so_path" "$pe_path" "$runtime_pe_path" "$libcxx_path" "$unwind_path"; do
    if [[ ! -f "$source" || -L "$source" ]]; then
      printf 'error: required regular input file not found: %s\n' "$source" >&2
      exit 1
    fi
  done
  if ! command -v file >/dev/null 2>&1; then
    printf 'error: file is required to validate staged binary architectures\n' >&2
    exit 1
  fi
  if [[ -f "$prefix/drive_c/windows/system32/ntdll.dll" ]]; then
    description=$(file -Lb "$prefix/drive_c/windows/system32/ntdll.dll")
    if [[ "$description" != *Aarch64* && "$description" != *ARM64* ]]; then
      printf 'error: refusing to stage ARM64 Wine into an incompatible prefix: %s\n' "$prefix" >&2
      exit 1
    fi
  fi

  description=$(file -b "$so_path")
  if [[ "$description" != *Mach-O* || "$description" == *universal* || "$description" != *arm64* && "$description" != *aarch64* ]]; then
    printf 'error: expected an ARM64 Mach-O unix provider, got: %s (%s)\n' "$so_path" "$description" >&2
    exit 1
  fi
  for source in "$pe_path" "$runtime_pe_path" "$libcxx_path" "$unwind_path"; do
    description=$(file -b "$source")
    if [[ "$description" != *PE32* || "$description" != *Intel\ 80386* && "$description" != *i386* ]]; then
      printf 'error: expected an x86 PE DLL, got: %s (%s)\n' "$source" "$description" >&2
      exit 1
    fi
  done

  if [[ -n "$wow64_d3d8_pe_build_dir" ]]; then
    local d3d8_path="$wow64_d3d8_pe_build_dir/d3d8.dll"
    if [[ ! -f "$d3d8_path" || -L "$d3d8_path" ]]; then
      printf 'error: required regular input file not found: %s\n' "$d3d8_path" >&2
      exit 1
    fi
    description=$(file -b "$d3d8_path")
    if [[ "$description" != *PE32* || "$description" != *Intel\ 80386* && "$description" != *i386* ]]; then
      printf 'error: expected an x86 PE DLL, got: %s (%s)\n' "$d3d8_path" "$description" >&2
      exit 1
    fi
  fi
}

if [[ "$wow64_only" == "1" ]]; then
  if [[ -z "$wow64_d3d8_pe_build_dir" && -n "$wow64_pe_build_dir" ]]; then
    sibling_d3d8_dir="$(dirname -- "$wow64_pe_build_dir")/d3d8"
    if [[ -f "$sibling_d3d8_dir/d3d8.dll" ]]; then
      wow64_d3d8_pe_build_dir="$sibling_d3d8_dir"
    fi
  fi
  validate_wow64_only_inputs
  audit_winemetal_unix_install_names "$unix_build_dir/winemetal/unix/winemetal_dxmt9.so"
  install_file "$unix_build_dir/winemetal/unix/winemetal_dxmt9.so" "$wine_root/lib/wine/aarch64-unix/winemetal_dxmt9.so"
  install_file "$wow64_pe_build_dir/d3d9.dll" "$prefix/drive_c/windows/syswow64/d3d9.dll"
  install_file "$wow64_pe_build_dir/d3d9.dll" "$wine_root/lib/wine/i386-windows/d3d9.dll"
  if [[ -n "$wow64_d3d8_pe_build_dir" ]]; then
    install_file "$wow64_d3d8_pe_build_dir/d3d8.dll" "$prefix/drive_c/windows/syswow64/d3d8.dll"
    install_file "$wow64_d3d8_pe_build_dir/d3d8.dll" "$wine_root/lib/wine/i386-windows/d3d8.dll"
  fi
  install_file "$wow64_runtime_pe_build_dir/winemetal_dxmt9.dll" "$prefix/drive_c/windows/syswow64/winemetal_dxmt9.dll"
  install_file "$wow64_runtime_pe_build_dir/winemetal_dxmt9.dll" "$wine_root/lib/wine/i386-windows/winemetal_dxmt9.dll"
  install_file "$wow64_mingw_bin_dir/libc++.dll" "$prefix/drive_c/windows/syswow64/libc++.dll"
  install_file "$wow64_mingw_bin_dir/libunwind.dll" "$prefix/drive_c/windows/syswow64/libunwind.dll"
  printf '\nARM64 WoW64 dxmt9 staging complete.\n\nPrefix:\n  %s\n\nWine runtime:\n  %s\n' "$prefix" "$wine_root"
  exit 0
fi

if [[ "$arch" == "arm64" ]]; then
  if [[ -z "$pe_build_dir" ]]; then
    if [[ -f "$repo_root/build-win32-arm64x-builtin/src/win32/d3d9.dll" ]]; then
      pe_build_dir="$repo_root/build-win32-arm64x-builtin/src/win32"
    else
      pe_build_dir="$repo_root/build-win32-arm64ec-builtin/src/win32"
    fi
  fi
  if [[ -z "$runtime_pe_build_dir" ]]; then
    if [[ -f "$repo_root/build-win32-arm64x-builtin/src/winemetal/winemetal_dxmt9.dll" ]]; then
      runtime_pe_build_dir="$repo_root/build-win32-arm64x-builtin/src/winemetal"
    else
      runtime_pe_build_dir="$repo_root/build-win32-arm64ec-builtin/src/winemetal"
    fi
  fi
  [[ -n "$unix_build_dir" ]] || unix_build_dir="$repo_root/build-arm64-builtin/src"
  [[ -n "$mingw_bin_dir" ]] || mingw_bin_dir="$HOME/llvm-mingw/arm64ec-w64-mingw32/bin"
  windows_runtime_dir="$wine_root/lib/wine/aarch64-windows"
  unix_runtime_dir="$wine_root/lib/wine/aarch64-unix"
else
  [[ -n "$pe_build_dir" ]] || pe_build_dir="$repo_root/build-win32-x64-builtin/src/win32"
  [[ -n "$runtime_pe_build_dir" ]] || runtime_pe_build_dir="$repo_root/build-win32-x64-builtin/src/winemetal"
  [[ -n "$unix_build_dir" ]] || unix_build_dir="$repo_root/build-x86_64-builtin/src"
  [[ -n "$mingw_bin_dir" ]] || mingw_bin_dir="$HOME/llvm-mingw/x86_64-w64-mingw32/bin"
  windows_runtime_dir="$wine_root/lib/wine/x86_64-windows"
  unix_runtime_dir="$wine_root/lib/wine/x86_64-unix"
fi

system32_dir="$prefix/drive_c/windows/system32"
syswow64_dir="$prefix/drive_c/windows/syswow64"
i386_windows_runtime_dir="$wine_root/lib/wine/i386-windows"

if [[ ! -d "$windows_runtime_dir" ]]; then
  printf 'error: missing Heroic Windows runtime dir: %s\n' "$windows_runtime_dir" >&2
  exit 1
fi

if [[ ! -d "$unix_runtime_dir" ]]; then
  printf 'error: missing Heroic unix runtime dir: %s\n' "$unix_runtime_dir" >&2
  exit 1
fi

if [[ -n "$wow64_runtime_pe_build_dir" && ! -d "$i386_windows_runtime_dir" ]]; then
  printf 'error: missing Heroic WoW64 runtime dir: %s\n' "$i386_windows_runtime_dir" >&2
  exit 1
fi

if [[ ! -f "$unix_build_dir/winemetal/unix/winemetal_dxmt9.so" && -f "$repo_root/build/src/winemetal/unix/winemetal_dxmt9.so" ]]; then
  unix_build_dir="$repo_root/build/src"
fi

if [[ ! -f "$runtime_pe_build_dir/winemetal_dxmt9.dll" ]]; then
  printf 'error: could not locate winemetal_dxmt9.dll in runtime PE build dir: %s\n' "$runtime_pe_build_dir" >&2
  exit 1
fi

if [[ -z "$wow64_runtime_pe_build_dir" && -n "$wow64_pe_build_dir" ]]; then
  wow64_runtime_pe_build_dir="$wow64_pe_build_dir"
fi

if [[ -z "$wow64_runtime_pe_build_dir" && -f "$repo_root/build-win32-x86-builtin/src/winemetal/winemetal_dxmt9.dll" ]]; then
  if [[ -z "$wow64_pe_build_dir" ]]; then
    wow64_pe_build_dir="$repo_root/build-win32-x86-builtin/src/win32"
  fi
  wow64_runtime_pe_build_dir="$repo_root/build-win32-x86-builtin/src/winemetal"
fi

if [[ -n "$wow64_runtime_pe_build_dir" ]]; then
  if [[ ! -f "$wow64_runtime_pe_build_dir/winemetal_dxmt9.dll" ]]; then
    printf 'error: could not locate 32-bit winemetal_dxmt9.dll in runtime PE build dir: %s\n' "$wow64_runtime_pe_build_dir" >&2
    exit 1
  fi
fi

if [[ -z "$wow64_d3d8_pe_build_dir" && "$wow64_d3d8_explicit" == "0" ]]; then
  if [[ -n "$wow64_pe_build_dir" && -f "$(dirname -- "$wow64_pe_build_dir")/d3d8/d3d8.dll" ]]; then
    wow64_d3d8_pe_build_dir="$(dirname -- "$wow64_pe_build_dir")/d3d8"
  elif [[ -f "$repo_root/build-win32-x86-builtin/src/d3d8/d3d8.dll" ]]; then
    wow64_d3d8_pe_build_dir="$repo_root/build-win32-x86-builtin/src/d3d8"
  fi
fi

if [[ "$wow64_d3d8_explicit" == "1" && ( -z "$wow64_d3d8_pe_build_dir" || ! -f "$wow64_d3d8_pe_build_dir/d3d8.dll" ) ]]; then
  printf 'error: could not locate 32-bit d3d8.dll in D3D8 PE build dir: %s\n' "$wow64_d3d8_pe_build_dir" >&2
  exit 1
fi

if [[ -n "$wow64_d3d8_pe_build_dir" && ! -d "$i386_windows_runtime_dir" ]]; then
  printf 'error: missing Heroic WoW64 runtime dir: %s\n' "$i386_windows_runtime_dir" >&2
  exit 1
fi

ensure_meson_postprocess "$pe_build_dir/d3d9.dll"
ensure_meson_postprocess "$runtime_pe_build_dir/winemetal_dxmt9.dll"
if [[ -n "$wow64_pe_build_dir" ]]; then
  ensure_meson_postprocess "$wow64_pe_build_dir/d3d9.dll"
fi
if [[ -n "$wow64_d3d8_pe_build_dir" ]]; then
  ensure_meson_postprocess "$wow64_d3d8_pe_build_dir/d3d8.dll"
fi
if [[ -n "$wow64_runtime_pe_build_dir" ]]; then
  ensure_meson_postprocess "$wow64_runtime_pe_build_dir/winemetal_dxmt9.dll"
fi
winemetal_unix_so="$unix_build_dir/winemetal/unix/winemetal_dxmt9.so"
ensure_meson_artifact "$winemetal_unix_so"
ensure_winemetal_unix_fixup "$winemetal_unix_so"
audit_winemetal_unix_install_names "$winemetal_unix_so"

if [[ "$allow_stale_builds" != "1" ]]; then
  parity_dirs=()
  for candidate in \
    "$(cd -- "$pe_build_dir/../.." 2>/dev/null && pwd || true)" \
    "$(cd -- "$runtime_pe_build_dir/../.." 2>/dev/null && pwd || true)" \
    "$(cd -- "$unix_build_dir/.." 2>/dev/null && pwd || true)"; do
    if [[ -n "$candidate" && -f "$candidate/dxmt9_version.generated.h" ]]; then
      parity_dirs+=("$candidate")
    fi
  done
  if [[ -n "$wow64_pe_build_dir" ]]; then
    wow64_root=$(cd -- "$wow64_pe_build_dir/../.." 2>/dev/null && pwd || true)
    if [[ -n "$wow64_root" && -f "$wow64_root/dxmt9_version.generated.h" ]]; then
      parity_dirs+=("$wow64_root")
    fi
  fi
  if [[ "${#parity_dirs[@]}" -gt 1 ]]; then
    "$repo_root/scripts/run_python.sh" "$repo_root/scripts/check/check_staging_build_parity.py" \
      --dirs "${parity_dirs[@]}"
  fi
fi

install_file "$pe_build_dir/d3d9.dll" "$system32_dir/d3d9.dll"
install_file "$pe_build_dir/d3d9.dll" "$windows_runtime_dir/d3d9.dll"
install_file "$runtime_pe_build_dir/winemetal_dxmt9.dll" "$system32_dir/winemetal_dxmt9.dll"
install_file "$runtime_pe_build_dir/winemetal_dxmt9.dll" "$windows_runtime_dir/winemetal_dxmt9.dll"
install_file "$winemetal_unix_so" "$unix_runtime_dir/winemetal_dxmt9.so"
if [[ -f "$mingw_bin_dir/libc++.dll" && -f "$mingw_bin_dir/libunwind.dll" ]]; then
  install_file "$mingw_bin_dir/libc++.dll" "$system32_dir/libc++.dll"
  install_file "$mingw_bin_dir/libunwind.dll" "$system32_dir/libunwind.dll"
elif [[ "$arch" != "arm64" ]]; then
  install_file "$mingw_bin_dir/libc++.dll" "$system32_dir/libc++.dll"
  install_file "$mingw_bin_dir/libunwind.dll" "$system32_dir/libunwind.dll"
fi

if [[ -n "$wow64_pe_build_dir" ]]; then
  install_file "$wow64_pe_build_dir/d3d9.dll" "$syswow64_dir/d3d9.dll"
  install_file "$wow64_pe_build_dir/d3d9.dll" "$i386_windows_runtime_dir/d3d9.dll"
  install_file "$wow64_mingw_bin_dir/libc++.dll" "$syswow64_dir/libc++.dll"
  install_file "$wow64_mingw_bin_dir/libunwind.dll" "$syswow64_dir/libunwind.dll"
fi

if [[ -n "$wow64_d3d8_pe_build_dir" ]]; then
  install_file "$wow64_d3d8_pe_build_dir/d3d8.dll" "$syswow64_dir/d3d8.dll"
  install_file "$wow64_d3d8_pe_build_dir/d3d8.dll" "$i386_windows_runtime_dir/d3d8.dll"
fi

if [[ -n "$wow64_runtime_pe_build_dir" ]]; then
  install_file "$wow64_runtime_pe_build_dir/winemetal_dxmt9.dll" "$syswow64_dir/winemetal_dxmt9.dll"
  install_file "$wow64_runtime_pe_build_dir/winemetal_dxmt9.dll" "$i386_windows_runtime_dir/winemetal_dxmt9.dll"
fi

wine_bin="$wine_root/bin/wine"
if [[ ! -x "$wine_bin" && -x "$wine_root/bin/wine64" ]]; then
  wine_bin="$wine_root/bin/wine64"
fi

override_hint="d3d9,winemetal_dxmt9=n,b"
if [[ -n "$wow64_d3d8_pe_build_dir" ]]; then
  override_hint="d3d8,d3d9,winemetal_dxmt9=n,b"
fi

cat <<EOF

dxmt9 install complete.

Prefix:
  $prefix

Wine runtime:
  $wine_root

Run with:
  WINEPREFIX="$prefix" WINEDLLOVERRIDES="$override_hint" "$wine_bin" game.exe
EOF
