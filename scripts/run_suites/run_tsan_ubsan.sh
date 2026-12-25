#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$repo_root"
build_dir="$repo_root/build-tsan-ubsan"
mode="default"
reconfigure=0

usage() {
  cat <<'EOF'
Usage: scripts/run_suites/run_tsan_ubsan.sh [options]

Configures (if needed), builds, and runs the host-only TSan+UBSan test lane
under build-tsan-ubsan/ (-Db_sanitize=thread,undefined with
-fno-sanitize-recover=all applied by meson.build).

Options:
  --mode default   Run native CPU suites plus targeted GPU specs (default).
  --cpu-only       Run native CPU suites only (for headless CI runners).
  --quick          Run high-signal concurrency, ring, core, PE, pipeline, and present specs.
  --all-cpu        Alias for --cpu-only.
  --gpu            Run only the targeted Metal GPU concurrency/oracle specs.
  --reconfigure    Re-run `meson setup --reconfigure` on build-tsan-ubsan/.
  -h, --help       Show this help text.
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --mode)
      [[ $# -ge 2 ]] || { usage >&2; exit 2; }
      mode="${2:-}"
      shift 2
      ;;
    --cpu-only|--all-cpu)
      mode="cpu-only"
      shift
      ;;
    --quick)
      mode="quick"
      shift
      ;;
    --gpu)
      mode="gpu"
      shift
      ;;
    --reconfigure)
      reconfigure=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

case "$mode" in
  default|cpu-only|quick|gpu) ;;
  *)
    echo "Unsupported mode: $mode" >&2
    usage >&2
    exit 2
    ;;
esac

if [[ ! -f "$build_dir/build.ninja" ]]; then
  meson setup "$build_dir" -Db_sanitize=thread,undefined
elif [[ $reconfigure -eq 1 ]] || ! meson introspect "$build_dir" --buildoptions |
  scripts/run_python.sh -c 'import json, sys
options = {opt["name"]: opt["value"] for opt in json.load(sys.stdin)}
sys.exit(set(options["b_sanitize"]) != {"thread", "undefined"})'; then
  meson setup --reconfigure "$build_dir" -Db_sanitize=thread,undefined
fi

case "$mode" in
  default|cpu-only)
    (cd formal/lean && lake build dxmt9-ring-lean-oracle dxmt9-state-lean-oracle \
      dxmt9-formal-lean-oracle dxmt9-semantics-lean-oracle dxmt9-shader-air-validator \
      dxmt9-shader-msl-validator dxmt9-shader-d3dbc-validator dxmt9-tbdr-validator \
      dxmt9-cross-validator)
    ;;
  quick)
    (cd formal/lean && lake build dxmt9-ring-lean-oracle)
    ;;
  gpu)
    (cd formal/lean && lake build dxmt9-tbdr-validator dxmt9-cross-validator)
    ;;
esac

meson compile -C "$build_dir"

export TSAN_OPTIONS="${TSAN_OPTIONS:-halt_on_error=1:abort_on_error=1}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:abort_on_error=1:print_stacktrace=1}"

targeted_gpu_specs=(
  dxmt9-direct-wire-metal-oracle-spec
  dxmt9-pass-lowering-certified-gpu-oracle-spec
  dxmt9-direct-wire-routing-spec
)

quick_specs=(
  dxmt9-subsystem-concurrency-stress-spec
  dxmt9-ring-concurrency-stress-spec
  dxmt9-shared-command-ring-prop-spec
  dxmt9-dense-resource-id-spsc-prop-spec
  dxmt9-archive-prewarm-spec
  dxmt9-direct-wire-queue-spec
  dxmt9-direct-wire-ingress-spec
  dxmt9-core-device-coverage-spec
  dxmt9-core-device-lifecycle-spec
  dxmt9-pe-stateblock-category-spec
  dxmt9-ring-lean-differential-spec
)

run_cpu_suites() {
  meson test -C "$build_dir" --print-errorlogs --num-processes 2 --timeout-multiplier 3 \
    --suite cpu \
    --no-suite scripts \
    --no-suite audits \
    --no-suite gpu
}

case "$mode" in
  cpu-only)
    run_cpu_suites
    ;;
  gpu)
    meson test -C "$build_dir" --print-errorlogs "${targeted_gpu_specs[@]}"
    ;;
  quick)
    meson test -C "$build_dir" --print-errorlogs "${quick_specs[@]}"
    ;;
  default)
    run_cpu_suites
    meson test -C "$build_dir" --print-errorlogs "${targeted_gpu_specs[@]}"
    ;;
esac
