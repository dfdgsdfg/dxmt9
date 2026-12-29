#!/usr/bin/env python3
"""Create, enforce RetinaMode=N on, and audit dxmt9 Wine prefixes.

Usage (from repository root):
  ./scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py init-base [--wine-id <id>] [options]
  ./scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py create --name <app-id> [options]
  ./scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py enforce-retina (--all | --prefix <dir>) [options]
  ./scripts/run_python.sh agents/skills/wine-prefix/scripts/setup_prefix.py audit (--all | --prefix <dir>) [options]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

_REPO_ROOT_GUESS = Path(__file__).resolve().parents[4]
if str(_REPO_ROOT_GUESS) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT_GUESS))

from scripts.wine.bootstrap_prefix import (  # noqa: E402
    APPS_3RD_ROOT,
    BASE_PREFIX_MARKER,
    DEFAULT_MANIFEST,
    PREFIXES_ROOT,
    base_prefix_for,
    bootstrap,
    clone_dir_apfs_cow,
    ensure_base_prefix,
    ensure_mac_driver_retina_mode,
    is_apfs_path,
    is_base_prefix,
    prefix_for,
)
from scripts.wine.resolve import (  # noqa: E402
    REPO_ROOT,
    ManifestError,
    WineEntry,
    load_manifest,
    resolve_wine_id,
    validate_wsi_spawn,
)

DEFAULT_WINE_ID = "hadron-0.4.1"
DEFAULT_DXCA_ROOT = REPO_ROOT.parent / "sg" / "dxca"
DEFAULT_REDIST_DIR = APPS_3RD_ROOT / "app-d3d9-stkcop-bench" / "redist"
DRIVE_LINK_RE = re.compile(r"^[a-z]:$")
DXCA_PE_FILES = (
    ("winedxca/pe/winedxca.dll", "winedxca.dll"),
    ("dsound/dsound.dll", "dsound.dll"),
    ("dsound/dsdmo.dll", "dsdmo.dll"),
    ("avrt/avrt.dll", "avrt.dll"),
)


def read_retina_mode(user_reg: Path) -> str | None:
    """Return the raw value of HKCU\\Software\\Wine\\Mac Driver\\RetinaMode, or None."""
    if not user_reg.is_file():
        return None
    in_section = False
    for raw_line in user_reg.read_text(encoding="utf-8", errors="ignore").splitlines():
        stripped = raw_line.strip()
        if stripped.startswith("["):
            in_section = stripped.startswith("[Software\\\\Wine\\\\Mac Driver]")
            continue
        if in_section and stripped.startswith('"RetinaMode"='):
            val = stripped.split("=", 1)[1].strip()
            if len(val) >= 2 and val.startswith('"') and val.endswith('"'):
                return val[1:-1]
            return val
    return None


def discover_prefixes(root: Path = PREFIXES_ROOT) -> list[Path]:
    """Return sorted prefix directories containing user.reg at depth 1 or 2."""
    if not root.is_dir():
        return []
    found: set[Path] = set()
    for child in root.iterdir():
        if not child.is_dir():
            continue
        if (child / "user.reg").is_file():
            found.add(child)
        for grand in child.iterdir():
            if grand.is_dir() and (grand / "user.reg").is_file():
                found.add(grand)
    return sorted(found)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def _codesign_valid(path: Path) -> bool:
    cp = subprocess.run(
        ["codesign", "-v", str(path)],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )
    return cp.returncode == 0


def audit_prefix(
    prefix_path: Path,
    *,
    wine: WineEntry | None = None,
    expect_retina: str = "N",
    check_dxmt9: bool = False,
    check_dxca: bool = True,
) -> list[str]:
    """Return a list of human-readable issues for `prefix_path` (empty == PASS)."""
    issues: list[str] = []
    user_reg = prefix_path / "user.reg"
    if not user_reg.is_file():
        issues.append(f"missing user.reg: {user_reg}")
    else:
        retina = read_retina_mode(user_reg)
        if retina != expect_retina:
            issues.append(f"RetinaMode={retina!r} (expected {expect_retina!r})")

    dosdevices = prefix_path / "dosdevices"
    if dosdevices.is_dir():
        for entry in sorted(dosdevices.iterdir()):
            if not DRIVE_LINK_RE.match(entry.name.lower()):
                continue
            if entry.is_symlink() and not entry.exists():
                issues.append(f"broken drive symlink: {entry}")

    base_tpl = is_base_prefix(prefix_path)
    if base_tpl:
        marker = prefix_path / BASE_PREFIX_MARKER
        if marker.is_file():
            try:
                data = json.loads(marker.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError) as exc:
                issues.append(f"invalid base template marker {marker}: {exc}")
            else:
                if wine is not None:
                    if data.get("wine_id") != wine.id or data.get("host_arch") != wine.host_arch:
                        issues.append(
                            f"base template marker mismatch in {marker}: "
                            f"got ({data.get('wine_id')!r}, {data.get('host_arch')!r}), "
                            f"expected ({wine.id!r}, {wine.host_arch!r})"
                        )
        syswow64 = prefix_path / "drive_c" / "windows" / "syswow64"
        for forbidden_dll in ("winemetal_dxmt9.dll", "winedxca.dll"):
            if (syswow64 / forbidden_dll).is_file():
                issues.append(
                    f"base template prefix must not contain staged {forbidden_dll}: "
                    f"{syswow64 / forbidden_dll}"
                )
        return issues

    if wine is not None:
        if check_dxmt9:
            unix_so = wine.unix_dir / "winemetal_dxmt9.so"
            if not unix_so.is_file():
                issues.append(f"missing unix provider: {unix_so}")
            elif wine.host_arch == "arm64" and sys.platform == "darwin":
                if not _codesign_valid(unix_so):
                    issues.append(f"invalid codesign: {unix_so}")
            for dll_name in ("d3d9.dll", "winemetal_dxmt9.dll"):
                dist_dll = wine.path / "lib" / "wine" / "i386-windows" / dll_name
                pfx_dll = prefix_path / "drive_c" / "windows" / "syswow64" / dll_name
                if not dist_dll.is_file():
                    issues.append(f"missing dist PE dll: {dist_dll}")
                elif not pfx_dll.is_file():
                    issues.append(f"missing prefix PE dll: {pfx_dll}")
                elif sha256_file(dist_dll) != sha256_file(pfx_dll):
                    issues.append(f"sha256 mismatch for {dll_name}: {pfx_dll} vs {dist_dll}")

        if check_dxca:
            winedxca_dll = prefix_path / "drive_c" / "windows" / "syswow64" / "winedxca.dll"
            if winedxca_dll.is_file():
                winedxca_so = wine.unix_dir / "winedxca.so"
                if not winedxca_so.is_file():
                    issues.append(
                        f"missing dxca unixlib {winedxca_so} (prefix has winedxca.dll; would fail 0xc0000135)"
                    )
                elif wine.host_arch == "arm64" and sys.platform == "darwin":
                    if not _codesign_valid(winedxca_so):
                        issues.append(f"invalid codesign: {winedxca_so}")

    return issues


def build_stage_dxmt9_cmd(
    prefix_path: Path,
    wine: WineEntry,
    repo_root: Path = REPO_ROOT,
) -> list[str]:
    """Build the install_heroic_wine.sh command for `wine` and `prefix_path`."""
    script = repo_root / "scripts" / "install" / "install_heroic_wine.sh"
    cmd = [
        "bash",
        str(script),
        "--prefix",
        str(prefix_path),
        "--wine-root",
        str(wine.path),
    ]
    if wine.host_arch == "arm64":
        cmd.extend(
            [
                "--arch",
                "arm64",
                "--wow64-only",
                "--unix-build-dir",
                str(repo_root / "build-arm64-builtin" / "src"),
                "--wow64-pe-build-dir",
                str(repo_root / "build-win32-x86-builtin" / "src" / "win32"),
                "--wow64-runtime-pe-build-dir",
                str(repo_root / "build-win32-x86-builtin" / "src" / "winemetal"),
            ]
        )
    else:
        cmd.extend(
            [
                "--arch",
                "x86_64",
                "--unix-build-dir",
                str(repo_root / "build-x86_64-builtin" / "src"),
                "--pe-build-dir",
                str(repo_root / "build-win32-x64-builtin" / "src" / "win32"),
                "--runtime-pe-build-dir",
                str(repo_root / "build-win32-x64-builtin" / "src" / "winemetal"),
                "--wow64-pe-build-dir",
                str(repo_root / "build-win32-x86-builtin" / "src" / "win32"),
                "--wow64-runtime-pe-build-dir",
                str(repo_root / "build-win32-x86-builtin" / "src" / "winemetal"),
            ]
        )
    return cmd


def _resolve_wine(manifest: Path, wine_id: str) -> WineEntry:
    entries = load_manifest(manifest)
    wine, _ = resolve_wine_id(
        entries=entries,
        cli_arg=wine_id,
        env_var=None,
        catalogue_value=None,
        app_name="wine-prefix",
    )
    return wine


def _parse_d3dx9(raw: str | None) -> list[str]:
    if not raw:
        return []
    out: list[str] = []
    for item in raw.split(","):
        name = item.strip()
        if not name:
            continue
        if not name.lower().endswith(".dll"):
            name = f"{name}.dll"
        if Path(name).name != name:
            raise ValueError(f"invalid d3dx9 DLL name: {item!r}")
        out.append(name)
    return out


def _ensure_symlink(link_path: Path, target: Path, *, allow_existing_dir_error: bool) -> None:
    if link_path.is_symlink():
        link_path.unlink()
    elif link_path.exists():
        if allow_existing_dir_error:
            if link_path.is_dir() and any(link_path.iterdir()):
                raise RuntimeError(
                    f"refusing to overwrite non-empty directory {link_path} with symlink to {target}"
                )
            if link_path.is_dir():
                link_path.rmdir()
            else:
                raise RuntimeError(f"refusing to overwrite existing file {link_path}")
        else:
            raise RuntimeError(f"refusing to overwrite existing path {link_path}")
    link_path.parent.mkdir(parents=True, exist_ok=True)
    link_path.symlink_to(target)


def _stage_dxca(prefix_path: Path, wine: WineEntry, dxca_root: Path) -> list[str]:
    actions: list[str] = []
    if not dxca_root.is_dir():
        raise RuntimeError(f"dxca root not found: {dxca_root}")
    unix_src_dir = (
        "build-arm64-builtin" if wine.host_arch == "arm64" else "build-x86_64-builtin"
    )
    so_src = dxca_root / unix_src_dir / "src" / "winedxca" / "unix" / "winedxca.so"
    so_dst = wine.unix_dir / "winedxca.so"
    if not so_src.is_file():
        raise RuntimeError(f"missing dxca unixlib: {so_src}")
    so_dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(so_src, so_dst)
    if wine.host_arch == "arm64" and sys.platform == "darwin":
        cp = subprocess.run(
            ["codesign", "--force", "--sign", "-", str(so_dst)],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            check=False,
        )
        if cp.returncode != 0:
            raise RuntimeError(f"codesign failed for {so_dst}: {cp.stderr}")
    actions.append(f"staged {so_dst}")

    pe_src_root = dxca_root / "build-win32-x86-builtin" / "src"
    syswow64 = prefix_path / "drive_c" / "windows" / "syswow64"
    dist_i386 = wine.path / "lib" / "wine" / "i386-windows"
    syswow64.mkdir(parents=True, exist_ok=True)
    for rel, dst_name in DXCA_PE_FILES:
        src = pe_src_root / rel
        if not src.is_file():
            raise RuntimeError(f"missing dxca PE dll: {src}")
        shutil.copy2(src, syswow64 / dst_name)
        if dist_i386.is_dir():
            shutil.copy2(src, dist_i386 / dst_name)
        actions.append(f"staged {dst_name}")
    return actions


def _clone_game_dir(src: Path, dst: Path, *, rebuild: bool) -> str:
    """APFS CoW clone `src` to `dst`, failing closed on non-APFS/cross-volume."""
    old_dir: Path | None = None
    if dst.is_symlink():
        dst.unlink()
    elif dst.exists():
        if not dst.is_dir():
            raise RuntimeError(f"refusing to overwrite existing file {dst} with game clone")
        if any(dst.iterdir()):
            if not rebuild:
                raise RuntimeError(
                    f"refusing to overwrite non-empty directory {dst} with game clone "
                    "(pass --rebuild to replace)"
                )
            old_dir = dst.parent / f".{dst.name}.old.{os.getpid()}"
            if old_dir.exists() or old_dir.is_symlink():
                shutil.rmtree(old_dir, ignore_errors=True)
        else:
            dst.rmdir()

    dst.parent.mkdir(parents=True, exist_ok=True)
    tmp_dir = dst.parent / f".{dst.name}.tmp.{os.getpid()}"
    if tmp_dir.exists() or tmp_dir.is_symlink():
        if tmp_dir.is_symlink():
            tmp_dir.unlink()
        else:
            shutil.rmtree(tmp_dir)
    try:
        method = clone_dir_apfs_cow(src, tmp_dir, allow_copy_fallback=False)
        if old_dir is not None:
            os.rename(dst, old_dir)
        os.rename(tmp_dir, dst)
    except Exception:
        shutil.rmtree(tmp_dir, ignore_errors=True)
        raise
    if old_dir is not None:
        shutil.rmtree(old_dir, ignore_errors=True)
    return method


def _cmd_init_base(args: argparse.Namespace) -> int:
    wine = _resolve_wine(args.manifest, args.wine_id)
    validate_wsi_spawn(wine)
    base_path = base_prefix_for(wine)
    apfs_ok = is_apfs_path(base_path.parent)
    plan = {
        "wine_id": wine.id,
        "wine_path": str(wine.path),
        "host_arch": wine.host_arch,
        "base_prefix": str(base_path),
        "apfs_supported": apfs_ok,
        "exists": base_path.is_dir(),
        "rebuild": bool(args.rebuild),
        "dry_run": bool(args.dry_run),
    }
    if args.dry_run:
        if args.json:
            print(json.dumps(plan, indent=2))
        else:
            print(
                f"[dry-run] base_prefix={base_path} wine={wine.id} ({wine.host_arch}) "
                f"apfs={apfs_ok} exists={plan['exists']} rebuild={plan['rebuild']}"
            )
        return 0

    res = ensure_base_prefix(wine, rebuild=args.rebuild)
    issues = audit_prefix(res.prefix_path, wine=wine, expect_retina="N")
    if args.json:
        print(
            json.dumps(
                {
                    **plan,
                    "created": res.created,
                    "mmap_errors": res.mmap_errors,
                    "degraded": res.degraded,
                    "audit_issues": issues,
                },
                indent=2,
            )
        )
    else:
        print(
            f"base_prefix={res.prefix_path} created={res.created} "
            f"mmap_errors={res.mmap_errors} degraded={res.degraded}"
        )
        if issues:
            for issue in issues:
                print(f"FAIL: {issue}", file=sys.stderr)
        else:
            print("PASS: base template prefix audit clean")
    return 1 if issues else 0


def _cmd_create(args: argparse.Namespace) -> int:
    wine = _resolve_wine(args.manifest, args.wine_id)
    validate_wsi_spawn(wine)

    if len(args.drive_letter) != 1 or not args.drive_letter.isalpha():
        print(f"error: invalid --drive-letter {args.drive_letter!r}", file=sys.stderr)
        return 2
    drive_letter = args.drive_letter.lower()

    if args.clone_game and not args.game_dir:
        print("error: --clone-game requires --game-dir", file=sys.stderr)
        return 2

    d3dx9_dlls = _parse_d3dx9(args.d3dx9)
    prefix_path = prefix_for(args.name, wine)
    base_path = base_prefix_for(wine)
    apps_path = APPS_3RD_ROOT / args.name
    game_dir = Path(args.game_dir).expanduser().resolve() if args.game_dir else None
    subdir_link: Path | None = None
    if args.subdir_link:
        rel = Path(args.subdir_link)
        if rel.is_absolute() or ".." in rel.parts:
            print(f"error: --subdir-link must be relative under drive_c: {args.subdir_link!r}", file=sys.stderr)
            return 2
        subdir_link = prefix_path / "drive_c" / rel

    game_clone_target = (
        (subdir_link if subdir_link is not None else apps_path)
        if args.clone_game
        else None
    )
    stage_cmd = build_stage_dxmt9_cmd(prefix_path, wine) if args.stage_dxmt9 else None
    plan = {
        "name": args.name,
        "wine_id": wine.id,
        "wine_path": str(wine.path),
        "host_arch": wine.host_arch,
        "prefix": str(prefix_path),
        "base_prefix": str(base_path),
        "use_cow": bool(args.use_cow),
        "rebuild_base": bool(args.rebuild_base),
        "apps_path": str(apps_path),
        "game_dir": str(game_dir) if game_dir else None,
        "clone_game": bool(args.clone_game),
        "game_clone_target": str(game_clone_target) if game_clone_target else None,
        "drive_letter": drive_letter,
        "subdir_link": str(subdir_link) if subdir_link else None,
        "rebuild": bool(args.rebuild),
        "retina_mode": "Y" if args.retina_mode else "N",
        "stage_dxmt9": bool(args.stage_dxmt9),
        "stage_dxmt9_cmd": stage_cmd,
        "stage_dxca": bool(args.stage_dxca),
        "dxca_root": str(args.dxca_root) if args.stage_dxca else None,
        "d3dx9": d3dx9_dlls,
        "redist_dir": str(args.redist_dir) if d3dx9_dlls else None,
        "dry_run": bool(args.dry_run),
    }

    if args.dry_run:
        if args.json:
            print(json.dumps(plan, indent=2))
        else:
            print(f"[dry-run] name={args.name} wine={wine.id} ({wine.host_arch})")
            print(f"[dry-run] prefix={prefix_path}")
            print(f"[dry-run] cow_base={base_path} ({'enabled' if args.use_cow else 'disabled'})")
            print(f"[dry-run] retina_mode={plan['retina_mode']} drive={drive_letter}:")
            if game_dir:
                if args.clone_game and subdir_link is None:
                    print(f"[dry-run] game_clone={apps_path} <- {game_dir} (apfs-cow)")
                else:
                    print(f"[dry-run] apps_link={apps_path} -> {game_dir}")
            if subdir_link:
                if args.clone_game:
                    print(f"[dry-run] game_clone={subdir_link} <- {game_dir} (apfs-cow)")
                else:
                    print(f"[dry-run] subdir_link={subdir_link} -> {game_dir or apps_path}")
            if stage_cmd:
                print(f"[dry-run] stage_dxmt9={' '.join(stage_cmd)}")
            if args.stage_dxca:
                print(f"[dry-run] stage_dxca={args.dxca_root}")
            if d3dx9_dlls:
                print(f"[dry-run] d3dx9={','.join(d3dx9_dlls)} from {args.redist_dir}")
        return 0

    game_clone_method: str | None = None
    if game_dir is not None:
        if not game_dir.is_dir():
            print(f"error: --game-dir does not exist: {game_dir}", file=sys.stderr)
            return 1
        if args.clone_game and subdir_link is None:
            game_clone_method = _clone_game_dir(game_dir, apps_path, rebuild=args.rebuild)
            if not args.json:
                print(f"[game] cloned {game_dir} -> {apps_path} ({game_clone_method})")
        else:
            _ensure_symlink(apps_path, game_dir, allow_existing_dir_error=True)

    result = bootstrap(
        name=args.name,
        wine=wine,
        drive_letter=drive_letter,
        rebuild=args.rebuild,
        retina_mode=args.retina_mode,
        use_cow=args.use_cow,
        rebuild_base=args.rebuild_base,
    )

    if subdir_link is not None:
        if args.clone_game:
            assert game_dir is not None
            game_clone_method = _clone_game_dir(game_dir, subdir_link, rebuild=args.rebuild)
            if not args.json:
                print(f"[game] cloned {game_dir} -> {subdir_link} ({game_clone_method})")
        else:
            _ensure_symlink(subdir_link, game_dir or apps_path, allow_existing_dir_error=True)

    if stage_cmd is not None:
        cp = subprocess.run(stage_cmd, check=False)
        if cp.returncode != 0:
            print(f"error: install_heroic_wine.sh failed (rc={cp.returncode})", file=sys.stderr)
            return cp.returncode

    if args.stage_dxca:
        for line in _stage_dxca(result.prefix_path, wine, Path(args.dxca_root)):
            print(f"[dxca] {line}")

    if d3dx9_dlls:
        syswow64 = result.prefix_path / "drive_c" / "windows" / "syswow64"
        syswow64.mkdir(parents=True, exist_ok=True)
        for dll in d3dx9_dlls:
            src = Path(args.redist_dir) / dll
            if not src.is_file():
                print(f"error: missing redist dll: {src}", file=sys.stderr)
                return 1
            shutil.copy2(src, syswow64 / dll)
            print(f"[d3dx9] copied {dll} -> {syswow64 / dll}")

    issues = audit_prefix(
        result.prefix_path,
        wine=wine,
        expect_retina="Y" if args.retina_mode else "N",
        check_dxmt9=bool(args.stage_dxmt9),
        check_dxca=True,
    )
    if args.json:
        print(
            json.dumps(
                {
                    **plan,
                    "bootstrap_method": result.method,
                    "cloned_from": str(result.cloned_from) if result.cloned_from else None,
                    "base_created": result.base_created,
                    "game_clone_method": game_clone_method,
                    "mmap_errors": result.mmap_errors,
                    "degraded": result.degraded,
                    "audit_issues": issues,
                },
                indent=2,
            )
        )
    else:
        clone_info = (
            f" cloned_from={result.cloned_from} base_created={result.base_created}"
            if result.cloned_from
            else ""
        )
        print(
            f"prefix={result.prefix_path} method={result.method}{clone_info} "
            f"mmap_errors={result.mmap_errors} degraded={result.degraded}"
        )
        if issues:
            for issue in issues:
                print(f"FAIL: {issue}", file=sys.stderr)
        else:
            print("PASS: prefix audit clean")
    return 1 if issues else 0


def _target_prefixes(args: argparse.Namespace) -> list[Path]:
    if args.all:
        return discover_prefixes(PREFIXES_ROOT)
    if args.prefix:
        return [Path(args.prefix).expanduser().resolve()]
    raise ValueError("specify either --all or --prefix <dir>")


def _cmd_enforce_retina(args: argparse.Namespace) -> int:
    wine = _resolve_wine(args.manifest, args.wine_id)
    targets = _target_prefixes(args)
    target_val = "Y" if args.retina_mode else "N"
    failed = 0
    for pfx in targets:
        curr = read_retina_mode(pfx / "user.reg")
        if curr == target_val:
            print(f"SKIP {pfx} (RetinaMode={curr})")
            continue
        if args.dry_run:
            print(f"WOULD_SET {pfx} ({curr!r} -> {target_val!r})")
            continue
        ensure_mac_driver_retina_mode(pfx, wine, retina_mode=args.retina_mode)
        after = read_retina_mode(pfx / "user.reg")
        if after != target_val:
            print(f"FAIL {pfx}: RetinaMode={after!r} after update (expected {target_val!r})", file=sys.stderr)
            failed += 1
        else:
            print(f"OK   {pfx} (RetinaMode={after})")
    return 1 if failed else 0


def _cmd_audit(args: argparse.Namespace) -> int:
    wine = _resolve_wine(args.manifest, args.wine_id)
    targets = _target_prefixes(args)
    expect_retina = "Y" if args.expect_retina_on else "N"
    results = []
    failed = 0
    for pfx in targets:
        issues = audit_prefix(
            pfx,
            wine=wine,
            expect_retina=expect_retina,
            check_dxmt9=bool(args.check_dxmt9),
            check_dxca=not args.no_check_dxca,
        )
        ok = not issues
        if not ok:
            failed += 1
        results.append(
            {
                "prefix": str(pfx),
                "is_base": is_base_prefix(pfx),
                "ok": ok,
                "issues": issues,
            }
        )

    if args.json:
        print(json.dumps({"expect_retina": expect_retina, "results": results}, indent=2))
    else:
        for row in results:
            tag = " [base]" if row["is_base"] else ""
            if row["ok"]:
                print(f"PASS {row['prefix']}{tag}")
            else:
                print(f"FAIL {row['prefix']}{tag}: {'; '.join(row['issues'])}")
        print(f"Summary: {len(results) - failed}/{len(results)} passed")
    return 1 if failed else 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Create, configure, and audit dxmt9 Wine prefixes.")
    sub = parser.add_subparsers(dest="command", required=True)

    p_init_base = sub.add_parser(
        "init-base",
        help="Initialize or rebuild the clean per-runtime _base APFS CoW template prefix.",
    )
    p_init_base.add_argument("--wine-id", default=DEFAULT_WINE_ID, help=f"Manifest wine_id (default: {DEFAULT_WINE_ID}).")
    p_init_base.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    p_init_base.add_argument("--rebuild", action="store_true", help="Delete and recreate the _base template prefix.")
    p_init_base.add_argument("--dry-run", action="store_true")
    p_init_base.add_argument("--json", action="store_true")
    p_init_base.set_defaults(func=_cmd_init_base)

    p_create = sub.add_parser("create", help="Create or update a qualified dxmt9 Wine prefix.")
    p_create.add_argument("--name", required=True, help="Logical prefix name (e.g. app-d3d9-flatout2).")
    p_create.add_argument("--wine-id", default=DEFAULT_WINE_ID, help=f"Manifest wine_id (default: {DEFAULT_WINE_ID}).")
    p_create.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    p_create.add_argument("--game-dir", help="Optional target game directory linked from experiments/apps_3rd/<name>.")
    p_create.add_argument(
        "--clone-game",
        action="store_true",
        help="APFS Copy-on-Write clone --game-dir into drive_c/<subdir-link> (or experiments/apps_3rd/<name>) instead of symlinking.",
    )
    p_create.add_argument("--drive-letter", default="d", help="Dosdevices drive letter (default: d).")
    p_create.add_argument("--subdir-link", help="Relative path under drive_c/ (e.g. Games/SupComFA) to avoid bare drive roots.")
    p_create.add_argument("--rebuild", action="store_true", help="Delete and recreate the prefix.")
    p_create.add_argument(
        "--no-cow",
        dest="use_cow",
        action="store_false",
        default=True,
        help="Disable APFS Copy-on-Write cloning from _base and run direct wineboot --init.",
    )
    p_create.add_argument(
        "--rebuild-base",
        action="store_true",
        help="Rebuild the runtime's _base CoW template prefix before cloning.",
    )
    p_create.add_argument("--retina-mode", action="store_true", help="Enable RetinaMode=Y (default: N).")
    p_create.add_argument("--stage-dxmt9", dest="stage_dxmt9", action="store_true", default=True)
    p_create.add_argument("--no-stage-dxmt9", dest="stage_dxmt9", action="store_false")
    p_create.add_argument("--stage-dxca", action="store_true", help="Stage dxca audio unixlib and PE DLLs.")
    p_create.add_argument("--dxca-root", default=str(DEFAULT_DXCA_ROOT))
    p_create.add_argument("--d3dx9", help="Comma-separated d3dx9_*.dll names to copy from --redist-dir into syswow64.")
    p_create.add_argument("--redist-dir", default=str(DEFAULT_REDIST_DIR))
    p_create.add_argument("--dry-run", action="store_true")
    p_create.add_argument("--json", action="store_true")
    p_create.set_defaults(func=_cmd_create)

    p_retina = sub.add_parser("enforce-retina", help="Ensure Mac Driver RetinaMode matches target across prefixes.")
    p_retina.add_argument("--prefix", help="Single prefix directory.")
    p_retina.add_argument("--all", action="store_true", help="Apply to all prefixes under experiments/prefixs/.")
    p_retina.add_argument("--wine-id", default=DEFAULT_WINE_ID)
    p_retina.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    p_retina.add_argument("--retina-mode", action="store_true", help="Set RetinaMode=Y instead of default N.")
    p_retina.add_argument("--dry-run", action="store_true")
    p_retina.set_defaults(func=_cmd_enforce_retina)

    p_audit = sub.add_parser("audit", help="Audit Wine prefixes for RetinaMode, drive links, and staged DLL parity.")
    p_audit.add_argument("--prefix", help="Single prefix directory.")
    p_audit.add_argument("--all", action="store_true", help="Audit all prefixes under experiments/prefixs/.")
    p_audit.add_argument("--wine-id", default=DEFAULT_WINE_ID)
    p_audit.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    p_audit.add_argument("--expect-retina-on", action="store_true")
    p_audit.add_argument("--check-dxmt9", action="store_true", help="Verify d3d9/winemetal_dxmt9 SHA-256 and codesign.")
    p_audit.add_argument("--no-check-dxca", action="store_true", help="Skip checking winedxca.so when winedxca.dll is present.")
    p_audit.add_argument("--json", action="store_true")
    p_audit.set_defaults(func=_cmd_audit)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except (ManifestError, RuntimeError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
