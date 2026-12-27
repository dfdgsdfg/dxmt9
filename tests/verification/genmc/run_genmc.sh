#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMPILE_ONLY=0
STRICT=0
for arg in "$@"; do
  case "$arg" in
    --compile-only) COMPILE_ONLY=1 ;;
    --strict) STRICT=1 ;;
    *)
      echo "usage: $0 [--compile-only | --strict]" >&2
      exit 2
      ;;
  esac
done

if [[ "$COMPILE_ONLY" -eq 1 && "$STRICT" -eq 1 ]]; then
  echo "error: --compile-only and --strict are mutually exclusive" >&2
  exit 2
fi

HARNESSES=(
  "direct_queue_dekker_ingest.c"
  "direct_queue_admission_wakeup.c"
  "dense_table_seqlock_lookup.c"
  "shared_command_ring_spsc.c"
  "uma_const_ring_waterline.c"
  "replay_waterline_retire.c"
  "shared_upload_ring_tracker.c"
  "segmented_slot_table_publish.c"
  "flight_recorder_seqlock.c"
  "tracing_batch_transport.c"
)

if [[ "$COMPILE_ONLY" -eq 0 ]] && command -v genmc >/dev/null 2>&1; then
  for h in "${HARNESSES[@]}"; do
    echo "=== GenMC (SAFE): $h ==="
    genmc --disable-estimation "$DIR/$h"
    echo "=== GenMC (MUTANT_BUG expected exit=42): $h ==="
    set +e
    mutant_out="$(genmc --disable-estimation -- -DMUTANT_BUG "$DIR/$h" 2>&1)"
    mutant_rc=$?
    set -e
    if [[ "$mutant_rc" -ne 42 ]]; then
      echo "ERROR: mutant $h exited with code $mutant_rc (expected 42)!" >&2
      printf '%s\n' "$mutant_out" >&2
      exit 1
    fi
    err_line="$(printf '%s\n' "$mutant_out" | grep -m1 '^Error:' || true)"
    echo "PASS: mutant $h rejected by GenMC (exit=42${err_line:+, $err_line})."
  done
  echo "genmc: ALL ${#HARNESSES[@]} harnesses + mutants PASS"
  exit 0
fi

if [[ "$STRICT" -eq 1 ]]; then
  echo "error: genmc binary not found in PATH (--strict requires full RC11 model checking)" >&2
  exit 1
fi

TMPDIR_OUT="$(mktemp -d)"
trap 'rm -rf "$TMPDIR_OUT"' EXIT
CC_BIN="${CC:-clang}"
for h in "${HARNESSES[@]}"; do
  out="$TMPDIR_OUT/${h%.c}"
  "$CC_BIN" -std=c11 -Wall -Wextra -Werror -O2 -pthread "$DIR/$h" -o "$out"
  "$out"
done
echo "genmc(compile+smoke): ${#HARNESSES[@]} harnesses compiled and passed natively (genmc binary not installed)"
