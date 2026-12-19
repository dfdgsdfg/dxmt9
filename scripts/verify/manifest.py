#!/usr/bin/env python3
"""Load and locate formal verification manifests (R-VERIF-41.2, R-VERIF-41.6)."""

from __future__ import annotations

from pathlib import Path
import tomllib


DEFAULT_REPO_ROOT = Path(__file__).resolve().parents[2]


def load_formal_manifest(repo_root: Path = DEFAULT_REPO_ROOT) -> dict:
    path = repo_root / "formal/MANIFEST.toml"
    return tomllib.loads(path.read_text(encoding="utf-8"))


def load_tla_manifest(repo_root: Path = DEFAULT_REPO_ROOT) -> dict:
    formal = load_formal_manifest(repo_root)
    path = repo_root / formal["meta"]["tla_manifest"]
    return tomllib.loads(path.read_text(encoding="utf-8"))


def lean_module_to_path(repo_root: Path, lean_dir: str, module: str) -> Path:
    return repo_root / lean_dir / (module.replace(".", "/") + ".lean")
