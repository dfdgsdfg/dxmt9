#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMPILE_ONLY=0
if [[ "${1:-}" == "--compile-only" ]]; then
  COMPILE_ONLY=1
fi

HARNESSES=(
  "direct_queue_dekker_ingest.c"
  "direct_queue_admission_wakeup.c"
  "dense_table_seqlock_lookup.c"
  "shared_command_ring_spsc.c"
  "uma_const_ring_waterline.c"
)

if [[ "$COMPILE_ONLY" -eq 0 ]] && command -v genmc >/dev/null 2>&1; then
  for h in "${HARNESSES[@]}"; do
    echo "=== GenMC (SAFE): $h ==="
    genmc "$DIR/$h"
    echo "=== GenMC (MUTANT_BUG expected fail): $h ==="
    if genmc -- -DMUTANT_BUG "$DIR/$h" >/dev/null 2>&1; then
      echo "ERROR: mutant $h unexpectedly passed GenMC!" >&2
      exit 1
    fi
    echo "PASS: mutant $h rejected by GenMC as expected."
  done
  echo "genmc: ALL ${#HARNESSES[@]} harnesses + mutants PASS"
  exit 0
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
