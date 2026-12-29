"""Wine prefix bootstrap for dxmt9 experiments.

Spec: specs/experiments/runtime/{requirements,spec}.md §4 (prefix lifecycle,
R-RT-4.x).

Creates a persistent prefix via `wineboot --init`, then symlinks
experiments/apps_3rd/<name>/ into dosdevices/<letter>: as a relative symlink.
Counts `try_map_free_area mmap()` errors during wineboot (a known macOS-ASLR
symptom) and returns a `degraded` flag so the harness can record it in
result.json (R-RT-4.5).
"""

from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

# Support both module and direct script invocations through the project Python
# launcher by ensuring the repo root is on sys.path before the sibling import.
_REPO_ROOT_GUESS = Path(__file__).resolve().parents[2]
if str(_REPO_ROOT_GUESS) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT_GUESS))

from scripts.wine.resolve import (  # noqa: E402
    REPO_ROOT,
    ManifestError,
    WineEntry,
    load_manifest,
    resolve_wine_id,
)

# ---------------------------------------------------------------------------
# Constants (importable by run_experiment.py)
# ---------------------------------------------------------------------------

PREFIXES_ROOT: Path = REPO_ROOT / "experiments" / "prefixs"
APPS_3RD_ROOT: Path = REPO_ROOT / "experiments" / "apps_3rd"
DEFAULT_MANIFEST: Path = REPO_ROOT / "experiments" / "wine" / "manifest.toml"

# Matches the macOS-ASLR symptom logged by Wine when mmap() fails inside
# try_map_free_area. Each hit increments mmap_errors in BootstrapResult.
MMAP_ERROR_RE: re.Pattern[str] = re.compile(
    r"err:virtual:try_map_free_area mmap\(\) error"
)

# Metadata marker stored inside clean per-runtime CoW base template prefixes.
BASE_PREFIX_MARKER: str = ".dxmt9-base-prefix.json"

# Runtime overlay DLLs that wineboot may copy from a pre-staged Wine root;
# strip them from _base templates so templates stay pure Wine.
BASE_STRIPPED_RUNTIME_DLLS: tuple[str, ...] = (
    "winemetal_dxmt9.dll",
    "winemetal_dxmt9.dll.dxmt9-backup",
    "winedxca.dll",
)


# ---------------------------------------------------------------------------
# Result dataclasses
# ---------------------------------------------------------------------------


@dataclass
class BasePrefixResult:
    prefix_path: Path
    wine: WineEntry
    created: bool
    mmap_errors: int
    degraded: bool


@dataclass
class BootstrapResult:
    prefix_path: Path
    wine: WineEntry
    drive_letter: str
    mmap_errors: int
    degraded: bool
    method: str = "wineboot"
    cloned_from: Path | None = None
    base_created: bool = False


# ---------------------------------------------------------------------------
# APFS Copy-on-Write and base-template helpers
# ---------------------------------------------------------------------------


def base_prefix_for(wine: WineEntry) -> Path:
    """Return the canonical clean base-template prefix path for `wine`."""
    if wine.host_arch == "arm64":
        return PREFIXES_ROOT / wine.id / "_base"
    return PREFIXES_ROOT / f"_base-{wine.id}"


def is_base_prefix(prefix_path: Path) -> bool:
    """Return True if `prefix_path` represents a CoW base-template prefix."""
    return (
        prefix_path.name == "_base"
        or prefix_path.name.startswith("_base-")
        or (prefix_path / BASE_PREFIX_MARKER).is_file()
    )


def _nearest_existing_ancestor(path: Path) -> Path:
    probe = path
    while not probe.exists() and probe.parent != probe:
        probe = probe.parent
    return probe


def is_apfs_path(path: Path) -> bool:
    """Return True when `path` resides on an APFS volume on macOS."""
    if sys.platform != "darwin":
        return False
    probe = _nearest_existing_ancestor(path)
    if not probe.exists():
        return False
    cp = subprocess.run(
        ["df", "-T", "apfs", str(probe)],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    return cp.returncode == 0 and len(cp.stdout.splitlines()) >= 2


def supports_apfs_cow(src: Path, dst_parent: Path) -> bool:
    """Return True when `src` and `dst_parent` share the same macOS APFS volume."""
    if sys.platform != "darwin":
        return False
    if not src.exists():
        return False
    dst_probe = _nearest_existing_ancestor(dst_parent)
    if not dst_probe.exists():
        return False
    return os.stat(src).st_dev == os.stat(dst_probe).st_dev and is_apfs_path(src)


def clone_dir_apfs_cow(
    src: Path,
    dst: Path,
    *,
    allow_copy_fallback: bool = False,
) -> str:
    """Clone directory `src` to `dst` using APFS Copy-on-Write (`cp -c -R -P -p`).

    Returns `"apfs-cow"` when macOS clonefile-backed cloning is used, or
    `"copy-fallback"` when `allow_copy_fallback=True` on non-APFS or
    cross-volume destinations.
    """
    src_dir = src.resolve()
    if not src_dir.is_dir():
        raise ValueError(f"clone source directory does not exist: {src_dir}")
    if dst.exists() or dst.is_symlink():
        raise FileExistsError(f"clone destination already exists: {dst}")

    dst.parent.mkdir(parents=True, exist_ok=True)
    if supports_apfs_cow(src_dir, dst.parent):
        cp = subprocess.run(
            ["/bin/cp", "-c", "-R", "-P", "-p", str(src_dir), str(dst)],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
        if cp.returncode != 0:
            shutil.rmtree(dst, ignore_errors=True)
            raise RuntimeError(
                f"APFS CoW clone failed ({src_dir} -> {dst}, rc={cp.returncode}): "
                f"{cp.stdout}{cp.stderr}"
            )
        return "apfs-cow"

    if not allow_copy_fallback:
        raise RuntimeError(
            f"APFS Copy-on-Write unavailable between {src_dir} and {dst.parent} "
            "(requires macOS same-volume APFS)"
        )
    shutil.copytree(src_dir, dst, symlinks=True)
    return "copy-fallback"


def _remove_path(path: Path) -> None:
    if path.is_symlink() or path.is_file():
        path.unlink()
    elif path.exists():
        shutil.rmtree(path)


def _atomic_swap_dir(src_tmp: Path, dst: Path) -> None:
    old_dir: Path | None = None
    if dst.exists() or dst.is_symlink():
        old_dir = dst.parent / f".{dst.name}.old.{os.getpid()}"
        if old_dir.exists() or old_dir.is_symlink():
            _remove_path(old_dir)
        os.rename(dst, old_dir)
    os.rename(src_tmp, dst)
    if old_dir is not None:
        if old_dir.is_symlink():
            old_dir.unlink()
        else:
            shutil.rmtree(old_dir, ignore_errors=True)


def _wait_wineserver(prefix_path: Path, wine: WineEntry) -> None:
    wineserver = wine.path / "bin" / "wineserver"
    if wineserver.is_file() and os.access(wineserver, os.X_OK):
        env = wine.runtime_env(os.environ.copy())
        env["WINEPREFIX"] = str(prefix_path)
        env["WINEDEBUG"] = "-all"
        subprocess.run(
            [str(wineserver), "-w"],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
            env=env,
        )


def _wire_drive_symlink(
    target_dir: Path,
    final_prefix_path: Path,
    apps_path: Path,
    drive_letter: str,
) -> None:
    apps_path.mkdir(parents=True, exist_ok=True)
    dosdev = target_dir / "dosdevices"
    dosdev.mkdir(parents=True, exist_ok=True)

    link_path = dosdev / f"{drive_letter}:"
    rel_target = os.path.relpath(apps_path, final_prefix_path / "dosdevices")
    if link_path.exists() or link_path.is_symlink():
        link_path.unlink()
    link_path.symlink_to(rel_target)


def _is_valid_base_prefix(base_path: Path, wine: WineEntry) -> bool:
    if not (base_path / "system.reg").is_file():
        return False
    if not (base_path / "user.reg").is_file():
        return False
    marker = base_path / BASE_PREFIX_MARKER
    if not marker.is_file():
        return False
    try:
        data = json.loads(marker.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError):
        return False
    return (
        data.get("wine_id") == wine.id
        and data.get("host_arch") == wine.host_arch
        and data.get("wine_version", "") == (wine.version or "")
    )


# ---------------------------------------------------------------------------
# Bootstrap function
# ---------------------------------------------------------------------------


def prefix_for(name: str, wine: WineEntry) -> Path:
    """Keep ARM64 Wine away from prefixes initialized by x86_64 Wine."""
    if not name or name in (".", "..") or Path(name).name != name:
        raise ValueError(f"invalid experiment prefix name: {name!r}")
    if wine.host_arch == "arm64":
        return PREFIXES_ROOT / wine.id / name
    return PREFIXES_ROOT / name


def ensure_mac_driver_retina_mode(
    prefix_path: Path,
    wine: WineEntry,
    *,
    retina_mode: bool = False,
) -> bool:
    """Ensure HKCU\\Software\\Wine\\Mac Driver\\RetinaMode matches `retina_mode`.

    Returns True if `wine reg add` was executed, False if user.reg already has
    the target value.
    """
    target = "Y" if retina_mode else "N"
    user_reg = prefix_path / "user.reg"
    if user_reg.is_file():
        in_section = False
        for raw_line in user_reg.read_text(encoding="utf-8", errors="ignore").splitlines():
            stripped = raw_line.strip()
            if stripped.startswith("["):
                in_section = stripped.startswith("[Software\\\\Wine\\\\Mac Driver]")
                continue
            if in_section and stripped.startswith('"RetinaMode"='):
                if stripped == f'"RetinaMode"="{target}"':
                    return False
                break

    env = wine.runtime_env(os.environ.copy())
    env["WINEPREFIX"] = str(prefix_path)
    env["WINEDEBUG"] = "-all"
    env.setdefault("WINEDLLOVERRIDES", "mscoree,mshtml,winemenubuilder.exe=d")
    cp = subprocess.run(
        [
            str(wine.wine_bin()),
            "reg",
            "add",
            r"HKCU\Software\Wine\Mac Driver",
            "/v",
            "RetinaMode",
            "/t",
            "REG_SZ",
            "/d",
            target,
            "/f",
        ],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
        env=env,
    )
    if cp.returncode != 0:
        raise RuntimeError(
            f"failed to set Mac Driver RetinaMode={target} in {prefix_path} "
            f"(returncode={cp.returncode}): {cp.stdout}{cp.stderr}"
        )
    _wait_wineserver(prefix_path, wine)
    return True


def _init_wine_prefix(
    target_dir: Path,
    wine: WineEntry,
    *,
    retina_mode: bool,
) -> tuple[int, bool]:
    target_dir.mkdir(parents=True, exist_ok=True)
    wine_bin = wine.wine_bin()
    env = wine.runtime_env(os.environ.copy())
    env["WINEPREFIX"] = str(target_dir)
    env.setdefault("WINEDLLOVERRIDES", "mscoree,mshtml,winemenubuilder.exe=d")

    cp = subprocess.run(
        [str(wine_bin), "wineboot", "--init"],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
        env=env,
    )

    combined_output = cp.stdout + cp.stderr
    mmap_errors = len(MMAP_ERROR_RE.findall(combined_output))
    degraded = mmap_errors > 0

    # Non-zero returncode is only a real failure if wineboot never wrote
    # system.reg (Wine sometimes exits 1 after a successful init).
    system_reg = target_dir / "system.reg"
    if cp.returncode != 0 and not system_reg.exists():
        sys.stderr.write(combined_output)
        raise RuntimeError(
            f"wineboot --init failed (returncode={cp.returncode}); see stderr above"
        )

    _wait_wineserver(target_dir, wine)
    # Default RetinaMode=N unless explicitly opted in so apps render at 1x
    # logical point dimensions instead of half-size Retina physical pixels.
    ensure_mac_driver_retina_mode(target_dir, wine, retina_mode=retina_mode)
    return mmap_errors, degraded


def _strip_runtime_overlay_dlls(target_dir: Path) -> None:
    windows_dir = target_dir / "drive_c" / "windows"
    for subdir in ("syswow64", "system32"):
        dll_dir = windows_dir / subdir
        for name in BASE_STRIPPED_RUNTIME_DLLS:
            (dll_dir / name).unlink(missing_ok=True)


def ensure_base_prefix(
    wine: WineEntry,
    *,
    rebuild: bool = False,
) -> BasePrefixResult:
    """Ensure a clean, quiescent per-runtime base-template prefix exists."""
    base_path = base_prefix_for(wine)
    if not rebuild and _is_valid_base_prefix(base_path, wine):
        ensure_mac_driver_retina_mode(base_path, wine, retina_mode=False)
        return BasePrefixResult(
            prefix_path=base_path,
            wine=wine,
            created=False,
            mmap_errors=0,
            degraded=False,
        )

    base_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_dir = base_path.parent / f".{base_path.name}.tmp.{os.getpid()}"
    if tmp_dir.exists() or tmp_dir.is_symlink():
        _remove_path(tmp_dir)

    try:
        mmap_errors, degraded = _init_wine_prefix(tmp_dir, wine, retina_mode=False)
        _strip_runtime_overlay_dlls(tmp_dir)
        marker_payload = {
            "schema_version": 1,
            "wine_id": wine.id,
            "host_arch": wine.host_arch,
            "wine_version": wine.version or "",
            "wine_path": str(wine.path),
            "retina_mode": "N",
        }
        (tmp_dir / BASE_PREFIX_MARKER).write_text(
            json.dumps(marker_payload, indent=2) + "\n",
            encoding="utf-8",
        )
        _atomic_swap_dir(tmp_dir, base_path)
    except Exception:
        shutil.rmtree(tmp_dir, ignore_errors=True)
        raise

    return BasePrefixResult(
        prefix_path=base_path,
        wine=wine,
        created=True,
        mmap_errors=mmap_errors,
        degraded=degraded,
    )


def bootstrap(
    *,
    name: str,
    wine: WineEntry,
    drive_letter: str = "d",
    rebuild: bool = False,
    retina_mode: bool = False,
    use_cow: bool = True,
    rebuild_base: bool = False,
) -> BootstrapResult:
    """Create or re-create a Wine prefix and wire apps_3rd as a drive letter.

    Defaults to APFS Copy-on-Write cloning from a clean per-runtime `_base`
    template prefix on macOS APFS volumes, falling back to direct
    `wineboot --init` when `use_cow=False` or on non-APFS filesystems.

    Args:
        name:         Logical name for the prefix (becomes the directory name).
        wine:         Resolved WineEntry providing the wine binary.
        drive_letter: Single alpha character for the dosdevices junction.
                      Defaults to "d". Must be exactly one alpha character.
        rebuild:      If True, delete and re-create the prefix directory.
        retina_mode:  If True, set Mac Driver RetinaMode=Y (default: N).
        use_cow:      If True (default), clone from the runtime's `_base`
                      template on APFS volumes.
        rebuild_base: If True, rebuild the runtime's `_base` template first.

    Returns:
        BootstrapResult with paths, mmap error count, degraded flag, and CoW
        provenance metadata.

    Raises:
        ValueError:   If drive_letter is not a single alpha character.
        RuntimeError: If wineboot exits non-zero and system.reg is absent
                      (indicating a genuine wineboot failure, not the benign
                      non-zero-but-still-initialized quirk) or APFS cloning
                      fails.
    """
    # Validate and normalise the drive letter.
    if len(drive_letter) != 1 or not drive_letter.isalpha():
        raise ValueError(
            f"drive_letter must be exactly one alpha character, got {drive_letter!r}"
        )
    drive_letter = drive_letter.lower()

    prefix_path = prefix_for(name, wine)
    apps_path = APPS_3RD_ROOT / name

    # Preserve existing initialized prefix when rebuild is not requested.
    if not rebuild and (prefix_path / "system.reg").is_file():
        base_created = False
        if rebuild_base and use_cow and is_apfs_path(prefix_path.parent):
            base_res = ensure_base_prefix(wine, rebuild=True)
            base_created = base_res.created
        _wire_drive_symlink(prefix_path, prefix_path, apps_path, drive_letter)
        ensure_mac_driver_retina_mode(prefix_path, wine, retina_mode=retina_mode)
        return BootstrapResult(
            prefix_path=prefix_path,
            wine=wine,
            drive_letter=drive_letter,
            mmap_errors=0,
            degraded=False,
            method="existing",
            cloned_from=None,
            base_created=base_created,
        )

    prefix_path.parent.mkdir(parents=True, exist_ok=True)
    can_cow = use_cow and is_apfs_path(prefix_path.parent)
    if can_cow:
        base_res = ensure_base_prefix(wine, rebuild=rebuild_base)
        tmp_dir = prefix_path.parent / f".{prefix_path.name}.tmp.{os.getpid()}"
        if tmp_dir.exists() or tmp_dir.is_symlink():
            _remove_path(tmp_dir)
        try:
            clone_dir_apfs_cow(
                base_res.prefix_path,
                tmp_dir,
                allow_copy_fallback=False,
            )
            (tmp_dir / BASE_PREFIX_MARKER).unlink(missing_ok=True)
            _wire_drive_symlink(tmp_dir, prefix_path, apps_path, drive_letter)
            ensure_mac_driver_retina_mode(tmp_dir, wine, retina_mode=retina_mode)
            _atomic_swap_dir(tmp_dir, prefix_path)
        except Exception:
            shutil.rmtree(tmp_dir, ignore_errors=True)
            raise
        return BootstrapResult(
            prefix_path=prefix_path,
            wine=wine,
            drive_letter=drive_letter,
            mmap_errors=base_res.mmap_errors,
            degraded=base_res.degraded,
            method="apfs-cow",
            cloned_from=base_res.prefix_path,
            base_created=base_res.created,
        )

    if rebuild and prefix_path.exists():
        shutil.rmtree(prefix_path)
    mmap_errors, degraded = _init_wine_prefix(
        prefix_path,
        wine,
        retina_mode=retina_mode,
    )
    _wire_drive_symlink(prefix_path, prefix_path, apps_path, drive_letter)
    return BootstrapResult(
        prefix_path=prefix_path,
        wine=wine,
        drive_letter=drive_letter,
        mmap_errors=mmap_errors,
        degraded=degraded,
        method="wineboot",
        cloned_from=None,
        base_created=False,
    )


# ---------------------------------------------------------------------------
# CLI entry point
# ---------------------------------------------------------------------------


def _cli() -> int:
    import argparse

    parser = argparse.ArgumentParser(
        description="Bootstrap a Wine prefix for a dxmt9 experiment."
    )
    parser.add_argument(
        "--name",
        help="Logical name for the prefix (directory name under experiments/prefixs/).",
    )
    parser.add_argument(
        "--wine-id",
        required=True,
        help="Wine manifest id to use (e.g. heroic-11.7).",
    )
    parser.add_argument(
        "--drive-letter",
        default="d",
        help="Dosdevices drive letter for apps_3rd junction (default: d).",
    )
    parser.add_argument(
        "--rebuild",
        action="store_true",
        help="Delete and recreate the prefix if it already exists.",
    )
    parser.add_argument(
        "--no-cow",
        dest="use_cow",
        action="store_false",
        default=True,
        help="Disable APFS Copy-on-Write cloning from _base and run direct wineboot --init.",
    )
    parser.add_argument(
        "--rebuild-base",
        action="store_true",
        help="Rebuild the runtime's _base CoW template prefix before cloning.",
    )
    parser.add_argument(
        "--init-base-only",
        action="store_true",
        help="Initialize or refresh only the runtime's _base CoW template prefix.",
    )
    parser.add_argument(
        "--retina-mode",
        action="store_true",
        help="Enable Wine Mac Driver RetinaMode=Y (default: N for 1x logical window sizing).",
    )
    parser.add_argument(
        "--manifest",
        type=Path,
        default=DEFAULT_MANIFEST,
        help="Path to manifest.toml (default: experiments/wine/manifest.toml).",
    )

    args = parser.parse_args()

    if not args.init_base_only and not args.name:
        parser.error("--name is required unless --init-base-only is set")

    try:
        entries = load_manifest(args.manifest)
        wine, source = resolve_wine_id(
            entries=entries,
            cli_arg=args.wine_id,
            env_var=None,
            catalogue_value=None,
            app_name="<cli>",
        )
    except ManifestError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1

    print(f"resolved wine via {source}: id={wine.id} path={wine.path}")

    if args.init_base_only:
        base_res = ensure_base_prefix(wine, rebuild=args.rebuild or args.rebuild_base)
        degraded_note = " (DEGRADED)" if base_res.degraded else ""
        print(f"base_prefix: {base_res.prefix_path}")
        print(f"base_created: {base_res.created}")
        print(f"mmap_errors: {base_res.mmap_errors}{degraded_note}")
        return 0

    result = bootstrap(
        name=args.name,
        wine=wine,
        drive_letter=args.drive_letter,
        rebuild=args.rebuild,
        retina_mode=args.retina_mode,
        use_cow=args.use_cow,
        rebuild_base=args.rebuild_base,
    )

    degraded_note = " (DEGRADED)" if result.degraded else ""
    print(f"prefix: {result.prefix_path}")
    print(f"method: {result.method}")
    if result.cloned_from is not None:
        print(f"cloned_from: {result.cloned_from}")
        print(f"base_created: {result.base_created}")
    print(f"junction: {result.drive_letter}: -> {APPS_3RD_ROOT / args.name}")
    print(f"mmap_errors: {result.mmap_errors}{degraded_note}")

    return 0


if __name__ == "__main__":
    sys.exit(_cli())
