#!/usr/bin/env python3
"""Check native preflight and sample identity for the two frozen V2 workloads."""
import json
from pathlib import Path
import subprocess
import sys
import tomllib

# [ephyra-provenance]
# campaign_id: wire-20261215T224406586892Z
# seed: tests/verification/fuzz/seeds/raw_splits.bin
# seed_sha256: c3a628105aa3b10d74e964a01632699559450d64de8e47ab8330f0f6e4497220
# [ephyra-provenance]
# campaign_id: wire-20261215T224406586892Z
# seed: tests/verification/fuzz/seeds/extra_commits.bin
# seed_sha256: 2ceafd2adeddc5677a564d1f2477c640bde3d5620e8233f8b128517594521d28
ROOT = Path(__file__).resolve().parents[2]
MANIFEST = ROOT / "tests/verification/fuzz/MANIFEST.toml"


def main():
    binary = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT / "build/benchmarks/dxmt9-bench"
    seeds = {s["seed_id"]: s for s in tomllib.loads(MANIFEST.read_text())["seed"] if s["perf_corpus"]}
    for name, raw in (("raw_splits", 3), ("extra_commits", 0)):
        seed = seeds[name]
        data = subprocess.check_output([binary, "--manifest", MANIFEST, "--seed", name,
                                        "--lane", "direct-wire", "--warmup", "1",
                                        "--iters", "1", "--rounds", "1"], text=True)
        sample = json.loads(data)
        expected = dict(seed_id=name, campaign_id=seed["campaign_id"], seed_sha256=seed["sha256"],
                        seed=str((MANIFEST.parent / seed["file"]).resolve()),
                        workload_class=seed["workload_class"], raw_hazard_splits=raw,
                        record_count=int(seed["record_count"]), draw_count=4, post_warmup_allocs=0,
                        committed_sub_cbs=1, counter_scope="separate-direct-fake-precheck")
        for key, value in expected.items():
            if sample.get(key) != value:
                raise ValueError(f"{name}/{key}: expected {value}, got {sample.get(key)}")
        print(f"{name} passed native preflight and sample identity")


if __name__ == "__main__":
    main()
