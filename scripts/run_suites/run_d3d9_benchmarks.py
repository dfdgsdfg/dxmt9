#!/usr/bin/env python3
"""Plan or run selected external D3D9 scenes once each on ARM64 Hadron."""

from __future__ import annotations

import argparse
import configparser
import fcntl
import json
import math
import os
import re
import subprocess
import sys
import time
import zipfile
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from xml.etree import ElementTree

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from scripts.run_apps.sfiv_config import config_path, display_config
from scripts.run_apps import run_experiment as runner
from scripts.run_apps.tracing_harness import binary_architecture, sha256_file
from scripts.wine.bootstrap_prefix import APPS_3RD_ROOT, prefix_for
from scripts.wine.install_wine import HADRON_ENGINE_ID, _validate_hadron_runtime
from scripts.wine.resolve import WineEntry, load_manifest, resolve_wine_id, validate_wsi_spawn

MARK05 = "app-d3d9-3dmark05"
MARK06 = "app-d3d9-3dmark06"
SFIV = "app-d3d9-sfiv-benchmark"
COP = "app-d3d9-stkcop-bench"
TLR = "app-d3d9-tlr-benchmark"
HEAVEN = "app-d3d9-heaven-benchmark"
COP_SCENES = {
    "day": "dayBenchmark.test", "night": "NightBenchmark.test",
    "rain": "RainBenchmark.test", "sunshafts": "SunShaftsBenchmark.test",
}
FEX_L1_CHOICES = tuple(runner.FEX_L1_VALUES)
FEX_L1_ENV = runner.FEX_L1_ENV
FEX_L1_REQUEST_ENV = runner.FEX_L1_REQUEST_ENV


def fex_l1_control(requested: str, *, runtime_id: str = HADRON_ENGINE_ID) -> dict:
    require(runtime_id == HADRON_ENGINE_ID,
            f"FEX DynamicL1Cache control is qualified only for {HADRON_ENGINE_ID}")
    require(requested in FEX_L1_CHOICES, f"invalid --fex-l1 choice: {requested!r}")
    return runner.fex_l1_metadata(requested)


def verify_fex_l1_configuration(wine_root: Path) -> None:
    """Confirm the pinned Hadron FEX PE modules expose this config knob."""
    for relative in (
        "lib/wine/aarch64-windows/libwow64fex.dll",
        "lib/wine/aarch64-windows/xtajit.dll",
    ):
        path = wine_root / relative
        data = path.read_bytes()
        require(FEX_L1_ENV.encode() in data and b"DynamicL1Cache" in data,
                f"Hadron FEX module does not expose {FEX_L1_ENV}: {path}")


def observe_fex_l1_delivery(control: dict, launcher_env: dict) -> dict:
    expected = control["effective_launch_env_value"]
    require(FEX_L1_ENV in launcher_env and launcher_env[FEX_L1_ENV] == expected,
            f"FEX launch environment mismatch: requested {control['requested']}, "
            f"observed {launcher_env.get(FEX_L1_ENV)!r}")
    return {**control, "observed_launcher_env_value": launcher_env[FEX_L1_ENV]}


def qualified_fex_metadata(ready: dict, result: dict) -> dict:
    env = result["launcher_env"]
    if "fex_l1_control" not in ready:
        # Archived runs predate policy capture. Keep their original measurement
        # shape without inferring a default or accepting a partial new record.
        require("fex_l1_control" not in result and FEX_L1_ENV not in env,
                "missing FEX launch-control plan")
        return {}
    control = ready["fex_l1_control"]
    require(isinstance(control, dict) and control == fex_l1_control(control.get("requested")),
            "invalid FEX launch-control plan")
    delivery = observe_fex_l1_delivery(control, env)
    require(result.get("fex_l1_control") == delivery, "missing or mismatched FEX launch-control metadata")
    return {"fex_l1_control": delivery}


@dataclass(frozen=True)
class Scene:
    app: str
    lane: str
    resolution: str
    capture: int
    timeout: int

    @property
    def name(self) -> str:
        if self.app == SFIV:
            return "sfiv"
        if self.app == TLR:
            return "tlr"
        if self.app == HEAVEN:
            return "heaven"
        return {MARK05: "05", MARK06: "06", COP: "cop"}[self.app] + "-" + self.lane

    def plan(self, tag: str, fex_l1: str = "fixed") -> dict:
        suffix = f"{tag}-{self.name}"
        fex_control = fex_l1_control(fex_l1)
        env = {
            "DXMT9_EXPERIMENT_PROFILE": "perf", "DXMT9_LOG_LEVEL": "info",
            "WINEDEBUG": "-all", "WINEESYNC": "0", "WINEMSYNC": "1" if self.app == SFIV else "0",
            "DXMT9_PERF_FRAME_SAMPLING": "1" if self.app in (SFIV, TLR, HEAVEN) else "0",
            FEX_L1_REQUEST_ENV: fex_l1,
        }
        if fex_control["effective_launch_env_value"] is not None:
            env[FEX_L1_ENV] = fex_control["effective_launch_env_value"]
        if self.app == MARK05:
            env.update(DXMT9_3DMARK05_AUTO_ENTER="0", DXMT9_3DMARK05_LANE=self.lane,
                       DXMT9_3DMARK05_RESULT_FILE=f"{suffix}.3dr")
        elif self.app == MARK06:
            env.update(DXMT9_3DMARK06_AUTORUN="1", DXMT9_3DMARK06_LANE=self.lane,
                       DXMT9_3DMARK06_RESULT_FILE=rf"C:\{suffix}.3dr",
                       DXMT9_CONFIG="d3d9.forceAspectRatio=16:10")
        elif self.app == SFIV:
            env.update(DXMT9_SFIV_LAUNCH="auto", DXMT9_DISABLE_VSYNC="1")
        elif self.app == TLR:
            width, height = self.resolution.split("x", 1)
            env.update(DXMT9_TLR_LAUNCH="auto", DXMT9_TLR_RES_X=width, DXMT9_TLR_RES_Y=height,
                       DXMT9_DISABLE_VSYNC="1")
        elif self.app == HEAVEN:
            width, height = self.resolution.split("x", 1)
            env.update(DXMT9_HEAVEN_LAUNCH="auto", DXMT9_HEAVEN_QUALITY="high",
                       DXMT9_HEAVEN_RES_X=width, DXMT9_HEAVEN_RES_Y=height,
                       DXMT9_DISABLE_VSYNC="1")
        else:
            env.update(DXMT9_STKCOP_LANE=self.lane, DXMT9_STKCOP_PRESET="high",
                       DXMT9_STKCOP_RENDERER="renderer_r2.5", DXMT9_STKCOP_VID_MODE=self.resolution,
                       DXMT9_STKCOP_SND_TARGETS="32", DXMT9_STKCOP_EXTRA_ARGS="-max-threads 2")
        return {
            "scene": self.name, "resolution": self.resolution, "launcher_flag": "-nojit",
            "env": env, "fex_l1_control": fex_control,
            "output": str(runner.DEFAULT_OUTPUT_ROOT / f"{self.app}-{suffix}"),
            "cmd": [
                "scripts/run_python.sh", "scripts/run_apps/run_experiment.py", "run", self.app,
                "--wine-id", HADRON_ENGINE_ID, "--capture-delay-sec", str(self.capture),
                "--timeout", str(self.timeout), "--output-suffix", suffix,
            ],
        }


SCENES = (
    *(Scene(MARK05, lane, "1024x768", 46, 165) for lane in ("gt1", "gt2", "gt3")),
    *(Scene(MARK06, lane, "1280x800", 58, 300) for lane in ("gt1", "gt2", "hdr1", "hdr2")),
    Scene(SFIV, "auto", "1280x800", 285, 45),
    *(Scene(COP, lane, "1280x720", 105, 420) for lane in COP_SCENES),
    Scene(TLR, "auto", "1280x720", 265, 45),
    Scene(HEAVEN, "auto", "1280x720", 270, 60),
)


def require(condition: object, message: str) -> None:
    if not condition:
        raise ValueError(message)


def checked_binary(path: Path, arch: str) -> str:
    require(binary_architecture(path) == arch, f"missing or non-{arch} binary: {path}")
    return sha256_file(path)


def is_wine_builtin(path: Path) -> bool:
    with path.open("rb") as stream:
        return b"Wine builtin DLL" in stream.read(200)


def check_app(app: runner.ExperimentApp, wine: WineEntry) -> dict:
    prefix = prefix_for(app.name, wine)
    payload = APPS_3RD_ROOT / app.name
    require(app.wine_id == wine.id and app.launcher_path.is_file(), f"check catalogue for {app.name}")
    require((prefix / "dosdevices" / f"{app.install_drive_letter}:").resolve() == payload.resolve(),
            f"wrong app drive in {prefix}")
    windows = prefix / "drive_c/windows"
    wow64 = windows / "syswow64"
    for folder, arch in (("system32", "aarch64"), ("syswow64", "i386")):
        require(sha256_file(windows / folder / "ntdll.dll") ==
                sha256_file(wine.path / "lib/wine" / f"{arch}-windows/ntdll.dll"),
                f"prefix does not match {wine.id}: {prefix}")
    registry = (prefix / "system.reg").read_text(errors="replace")
    require("#arch=win64" in registry and os.access(wow64, os.W_OK), f"invalid prefix: {prefix}")
    native = []
    if app.name in (MARK05, MARK06):
        product = app.binary_path.stem
        section = "Software\\\\Wow6432Node\\\\Futuremark\\\\" + product + "]"
        require(any(part.startswith(section) and re.search(r'^"KeyCode"="[^"]+"', part, re.M)
                    for part in registry.split("\n[")), f"{product} registration missing in {prefix}")
        require(app.binary_path.with_suffix(".dat").is_file(), f"missing {product} data")
        native = ["d3dx9_28.dll", "d3dcompiler_43.dll"]
        if app.name == MARK05:
            native.extend(f"d3dx9_{i}.dll" for i in range(25, 28))
        else:
            native.extend(("OpenAL32.dll", "wrap_oal.dll"))
    elif app.name == SFIV:
        native = ["d3dx9_41.dll", "d3dcompiler_43.dll"]
        data = config_path(prefix).read_bytes()
        settings = configparser.ConfigParser()
        settings.read_string(display_config(data, True).decode("utf-8-sig"))
        require(settings.get("BENCHMARK", "Type") == "BATTLE+DEMO" and
                settings.get("BENCHMARK", "Loop") == "OFF", "SFIV requires one Battle + Demo pass")
    elif app.name == TLR:
        require((payload / "RushGame/CookedPC/BM0/BM0_0000_MP0.tlr").is_file(),
                "missing TLR benchmark map package")
        native = ["d3dx9_35.dll", "xinput1_3.dll"]
    elif app.name == HEAVEN:
        require((payload / "data/heaven.ung").is_file(),
                "missing Unigine Heaven data archive")
        native = ["d3dx9_42.dll", "d3dcompiler_42.dll", "msvcr100.dll", "msvcp100.dll"]
    else:
        root = payload / "app"
        require(not (root / ".dxmt9-experiment-config-lock").exists(), f"busy CoP install: {root}")
        for rel in ("BenchCfg/base.cfg", "BenchCfg/rspec_high.ltx", "bin_test/lua.JIT.1.1.4.dll"):
            require((root / rel).is_file(), f"missing CoP file: {rel}")
        for lane, name in COP_SCENES.items():
            source = root / "_appdata_" / name
            if not source.exists():
                source = payload / "commondocs/CallOfPripyatBench/_appdata_" / name
            data = source.read_bytes()
            command = f"-start server(bench_{lane}/".encode()
            require(data.count(b"-start server(") == 1 and command in data
                    and data.count(b"-nojit") <= 1 and b"-nojit" not in data.partition(command)[2],
                    f"wrong CoP scene: {source}")
        native = ["D3DCompiler_42.dll", *(f"d3dx9_{i}.dll" for i in range(24, 44))]
    for name in native:
        if app.name == COP:
            dll = payload / "redist" / name
        elif app.name == TLR:
            dll = payload / "Binaries" / name
        elif app.name == HEAVEN:
            dll = payload / "bin" / name
        else:
            dll = wow64 / name
        digest = checked_binary(dll, "x86")
        require(not is_wine_builtin(dll), f"expected native DLL: {dll}")
        # CoP stages absent and Wine builtin DLLs, preserving native ones.
        installed = wow64 / name
        if app.name == COP and installed.is_file() and not is_wine_builtin(installed):
            require(sha256_file(installed) == digest, f"CoP DLL differs from redist: {installed}")
    return {"prefix": str(prefix), "binary": str(app.binary_path),
            "sha256": checked_binary(app.binary_path, "x86")}


def preflight(tag: str, scenes: tuple[Scene, ...] = SCENES, fex_l1: str = "fixed") -> dict:
    wine, _ = resolve_wine_id(
        entries=load_manifest(runner.DEFAULT_MANIFEST_PATH), cli_arg=HADRON_ENGINE_ID,
        env_var=None, catalogue_value=None, app_name="D3D9 benchmarks",
    )
    validate_wsi_spawn(wine)
    require(wine.host_arch == "arm64", f"wrong host architecture for {wine.id}")
    _validate_hadron_runtime(wine.path.parent)
    for tool in (wine.wine_bin(), wine.path / "bin/wineserver"):
        checked_binary(tool, "arm64")
        require(os.access(tool, os.X_OK), f"not executable: {tool}")
    windows = wine.path / "lib/wine/aarch64-windows"
    require(checked_binary(windows / "xtajit.dll", "arm64") == sha256_file(windows / "libwow64fex.dll"),
            "Hadron WoW64 is not using FEX")
    verify_fex_l1_configuration(wine.path)
    helper = ROOT / "experiments/apps/tool-winctl/tool-winctl-x86.exe"
    checked_binary(helper, "x86")
    require(helper.stat().st_mtime >= helper.with_name("tool_winctl.cpp").stat().st_mtime,
            "rebuild tool-winctl-x86.exe")
    for dll in ("libc++.dll", "libunwind.dll"):
        checked_binary(runner.DEFAULT_WOW64_MINGW_BIN_DIR / dll, "x86")
    builds = {
        "winemetal_dxmt9.so": runner.ARM64_UNIX_BUILD_DIR / "winemetal/unix",
        "d3d9.dll": runner.DEFAULT_WOW64_PE_BUILD_DIR,
        "winemetal_dxmt9.dll": runner.DEFAULT_WOW64_RUNTIME_PE_BUILD_DIR,
    }
    hashes = {}
    pending = []
    for rel in runner.staged_artifacts(True):
        name = Path(rel).name
        path = builds[name] / name
        hashes[rel] = checked_binary(path, "arm64" if path.suffix == ".so" else "x86")
        target = wine.path / rel
        require(os.access(target.parent, os.W_OK), f"cannot stage into {target.parent}")
        if not target.is_file() or sha256_file(target) != hashes[rel]:
            pending.append(rel)
    apps = {a.name: a for a in runner.load_catalogue(runner.CATALOGUE_PATH)}
    profiles = {name: check_app(apps[name], wine) for name in dict.fromkeys(s.app for s in scenes)}
    for scene in scenes:
        plan = scene.plan(tag, fex_l1)
        targets = [Path(plan["output"])]
        if scene.app in (MARK05, MARK06):
            name = f"{tag}-{scene.name}.3dr"
            targets.extend((apps[scene.app].binary_path.parent / name,
                            prefix_for(scene.app, wine) / "drive_c" / name))
        for target in targets:
            require(not target.exists() and not target.is_symlink(), f"already exists: {target}")
    fex_control = fex_l1_control(fex_l1, runtime_id=wine.id)
    return {"runtime": wine.id, "version": wine.version, "host": wine.host_arch, "guest": "x86",
            "fex_l1_control": fex_control,
            "apps": profiles, "artifacts": hashes, "will_update_on_stage": pending}


def mark_result(scene: Scene, path: Path) -> dict:
    with zipfile.ZipFile(path) as archive:
        xml = ElementTree.fromstring(archive.read("Result.xml").decode("utf-16"))
    settings = {item.findtext("Name/EnumValue/Formatted"): item.findtext("Values/EnumValue/Plain")
                for item in xml.iter("Setting")}
    size = f"{settings.get('Width')}x{settings.get('Height')}"
    require(size == scene.resolution, f"unexpected .3dr resolution {size}")
    scores = []
    for result in xml.iter("Result"):
        value = result.find("ResultValue")
        if value is None or value.get("unit") != "FPS":
            continue
        fps = float(value.text or "0")
        if fps > 0:
            name = result.findtext("Name/EnumValue/Formatted", "")
            require(result.findtext("Status/EnumValue/Plain") == "0" and math.isfinite(fps),
                    f"invalid .3dr score for {name}")
            scores.append((name, fps))
    require(len(scores) == 1 and scores[0][0].startswith(scene.lane.upper() + " - "),
            f"unexpected .3dr scene(s) {scores}")
    return {"source": path.name, "test": scores[0][0], "fps": scores[0][1]}


def cop_result(path: Path) -> dict:
    data = configparser.ConfigParser()
    data.read_string(path.read_text())
    general = data["general"]
    low, avg, high = (general.getfloat(key) for key in ("min", "average", "max"))
    frames = len(data["per_frame_stats"])
    require(frames and 0 < low <= avg <= high and math.isfinite(high), f"invalid CoP result: {path}")
    return {"source": path.name, "fps": avg, "min": low, "max": high, "frames": frames}


def sfiv_samples(log: str) -> dict:
    # The title path includes UI frames. Never label this the game's AVERAGE.
    times = [float(t) for t in re.findall(r"\[dxmt9-perf-frame frame=\d+ wall_ms=([\d.]+)", log)
             if float(t) > 0]
    wall = sum(times)
    require(times and math.isfinite(wall), "missing SFIV frame samples")
    return {"source": "dxmt9.log (all positive intervals including UI)",
            "sampled_fps": len(times) * 1000 / wall, "samples": len(times), "wall_ms": wall,
            "score_screen": "inspect actual.png for the game-reported AVERAGE"}


def tlr_samples(log: str) -> dict:
    # Measure post-start frame intervals; still distinct from the game's result screen score.
    _, sep, after = log.partition("[tlr] menu-start=sent")
    require(bool(sep), "missing TLR menu start marker")
    times = [float(t) for t in re.findall(r"\[dxmt9-perf-frame frame=\d+ wall_ms=([\d.]+)", after)
             if float(t) > 0]
    wall = sum(times)
    require(times and math.isfinite(wall), "missing TLR frame samples")
    return {"source": "dxmt9.log (positive intervals after menu-start)",
            "sampled_fps": len(times) * 1000 / wall, "samples": len(times), "wall_ms": wall,
            "score_screen": "inspect actual.png for the game-reported Average FPS"}


def heaven_samples(log: str, heaven_log: Path | None = None) -> dict:
    # Measure post-load frame intervals after Unigine reports "Phoronix running".
    _, sep, after = log.partition("[heaven] phoronix=running")
    require(bool(sep), "missing Heaven phoronix=running marker")
    times = [float(t) for t in re.findall(r"\[dxmt9-perf-frame frame=\d+ wall_ms=([\d.]+)", after)
             if float(t) > 0]
    wall = sum(times)
    require(times and math.isfinite(wall), "missing Heaven frame samples")
    out: dict = {
        "source": "dxmt9.log (positive intervals after phoronix=running)",
        "sampled_fps": len(times) * 1000 / wall, "samples": len(times), "wall_ms": wall,
    }
    if heaven_log is not None and heaven_log.is_file():
        text = heaven_log.read_text(errors="replace")
        fps_match = re.search(r"\bFPS:\s*([\d.]+)", text)
        score_match = re.search(r"\bScore:\s*([\d.]+)", text)
        if fps_match:
            out["official_fps"] = float(fps_match.group(1))
        if score_match:
            out["official_score"] = float(score_match.group(1))
    return out


def read_result(scene: Scene, path: Path, ready: dict) -> dict:
    result = json.loads((path / "result.json").read_text())
    require(result["status"] == "pass" and not result["failures"], str(result["failures"]))
    require(result["name"] == scene.app and result["prefix"] == ready["apps"][scene.app]["prefix"],
            "unexpected application or prefix")
    wine = result["wine"]
    require((wine["id"], wine["host_arch"], wine["guest_arch"]) == (HADRON_ENGINE_ID, "arm64", "x86"),
            "unexpected Wine identity")
    require(result["profile"]["name"] == "perf" and result["profile"]["validate"] == "0",
            "expected the perf profile without validation")
    staged = result["staged_build"]["artifacts"]
    for rel, digest in ready["artifacts"].items():
        require(staged.get(rel) and staged[rel]["sha256"] == digest[:16], f"build changed: {rel}")
    conditions = result["benchmark_conditions"]
    require(conditions["nojit_arg"] and not conditions["errors"], "invalid launch conditions")
    for key in ("present_src", "present_dst"):
        require(conditions["present_sizes"].get(key) == [scene.resolution],
                f"missing or inconsistent {key}: {conditions['present_sizes']}")
    sync = result["launcher_env"]
    require(sync["WINEESYNC"] == "0" and sync["WINEMSYNC"] == ("1" if scene.app == SFIV else "0"),
            "unexpected Wine sync request")
    fex_metadata = qualified_fex_metadata(ready, result)
    log = (path / "dxmt9.log").read_text(errors="replace")
    require(result["wsi"]["layer_acquisition"] == "legacy-macdrv-symbols" and
            "abi-hash handshake OK" in log, "missing WSI or ABI evidence")
    counters = result["dxmt9_perf_counters"]
    for key in ("gpu_command_buffer_errors", "pipeline_build_fail_draw", "pipeline_build_fail_pso",
                "pipeline_build_fail_function", "pipeline_build_fail_library"):
        require(counters.get(key) == 0, f"missing or non-zero {key}")
    require(not re.search(r"\b(?:command_chunk_rejects|draw_skipped_no_pipeline|gpu_command_buffer_errors"
                          r"|pipeline_build_fail_\w+)=[1-9]", log), "render errors during scene")
    if scene.app in (MARK05, MARK06):
        require(result["benchmark_lane"]["name"] == scene.lane, "unexpected launcher lane")
        capture = result["benchmark_result_files"]
        files = [f for f in capture["files"] if f["source"] == capture["requested"]["resolved_source"]]
        require(len(files) == 1 and files[0]["change"] == "created", "missing fresh requested .3dr")
        artifact = path / files[0]["artifact"]
        require(sha256_file(artifact) == files[0]["sha256"], "changed .3dr archive")
        measurement = mark_result(scene, artifact)
    elif scene.app == COP:
        require(conditions.get("lua_hooks") and all(h["jit"] == "nil" for h in conditions["lua_hooks"]),
                "missing CoP jit=nil evidence")
        engine = (path / "xray_engine.log").read_text(errors="replace")
        commands = [line for line in engine.splitlines() if line.startswith("command line ") or
                    f"-start server(bench_{scene.lane}/" in line]
        require(len(commands) == 2 and "-openautomate " + COP_SCENES[scene.lane] in commands[0]
                and all(line.split().count("-nojit") == 1 for line in commands),
                "missing X-Ray process or scene -nojit")
        measurement = cop_result(path / f"{scene.lane}benchmark.result")
    elif scene.app == TLR:
        require("[tlr] launch=auto" in log and "[tlr] eula=accepted" in log and
                "[tlr] menu-start=sent" in log, "missing TLR EULA or menu start")
        measurement = tlr_samples(log)
    elif scene.app == HEAVEN:
        require("[heaven] launch=auto" in log and "[heaven] phoronix=running" in log,
                "missing Heaven auto launch or phoronix=running marker")
        measurement = heaven_samples(log, path / "heaven_log.html")
    else:
        require("[sfiv] launch=auto" in log and "[sfiv] menu-enter=sent" in log, "missing SFIV menu start")
        measurement = sfiv_samples(log)
    return {
        **measurement,
        "timed_out": result["timed_out"],
        "sync_observed": conditions["sync_observed"],
        **fex_metadata,
    }


def launch_environment(overrides: dict[str, str]) -> dict[str, str]:
    # An inherited custom lane, dry-run switch or loader could change a scene.
    excluded = ("DXMT", "WINE", "FEX_", "DYLD_", "MTL_", "METAL_", "Sikarugir", "VK_", "DXVK_")
    return {k: v for k, v in os.environ.items() if not k.startswith(excluded)} | overrides


def run_suite(tag: str, ready: dict, sensors: Path | None, scenes: tuple[Scene, ...] = SCENES) -> int:
    root = runner.DEFAULT_OUTPUT_ROOT
    root.mkdir(parents=True, exist_ok=True)
    with (root / ".d3d9-benchmarks.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        out = root / f"benchmarks-{tag}"
        out.mkdir()
        (out / "inputs.json").write_text(json.dumps(ready, indent=2) + "\n")
        failed = []
        for index, scene in enumerate(scenes):
            requested_fex_l1 = ready.get("fex_l1_control", {}).get("requested", "fixed")
            plan = scene.plan(tag, requested_fex_l1)
            path = Path(plan["output"])
            if index:
                time.sleep(60)
            if sensors:
                plan["temperature"] = wait_for_cooldown(sensors)
            session = subprocess.check_output(["ioreg", "-n", "Root", "-d1"])
            require(b'"CGSSessionScreenIsLocked"=Yes' not in session, "macOS desktop locked")
            require(not path.exists() and not path.is_symlink(), f"refusing to overwrite {path}")
            print(f"[{index + 1}/{len(scenes)}] {scene.name} {scene.resolution}", flush=True)
            record = out / f"{scene.name}.json"
            plan["started"] = datetime.now().astimezone().isoformat()
            record.write_text(json.dumps(plan, indent=2) + "\n")
            with (out / f"{scene.name}.log").open("xb") as stream:
                rc = subprocess.run(plan["cmd"], cwd=ROOT, env=launch_environment(plan["env"]),
                                    stdout=stream, stderr=subprocess.STDOUT).returncode
            plan.update(returncode=rc, finished=datetime.now().astimezone().isoformat())
            try:
                require(rc == 0, f"runner exited {rc}, see {path}/result.json")
                plan["measurement"] = read_result(scene, path, ready)
                print(json.dumps(plan["measurement"]), flush=True)
            except (OSError, ValueError, KeyError, TypeError, configparser.Error,
                    ElementTree.ParseError, zipfile.BadZipFile) as exc:
                failed.append(scene.name)
                plan["error"] = str(exc)
                print(f"{scene.name} failed: {exc}", file=sys.stderr, flush=True)
            record.write_text(json.dumps(plan, indent=2) + "\n")
        print(f"results: {out}, failed: {failed}")
        return int(bool(failed))


def read_sensors(sensors: Path) -> tuple[dict, float]:
    values = json.loads(subprocess.check_output([sensors], timeout=10))
    require(isinstance(values, dict) and type(values.get("thermal_state")) is int
            and values["thermal_state"] in range(4), "invalid thermal_state")
    temperatures = [v for k, v in values.items() if "Sensor" in k]
    require(temperatures and all(type(t) in (int, float) and 0 < t < 120 for t in temperatures),
            "invalid temperature readings")
    return values, max(temperatures)


def wait_for_cooldown(sensors: Path) -> dict:
    deadline = time.monotonic() + 900
    while True:
        values, peak = read_sensors(sensors)
        if peak <= 50 and values["thermal_state"] == 0:
            return values
        require(time.monotonic() < deadline, "thermal cooldown exceeded 15 minutes")
        time.sleep(8)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--dry-run", action="store_true", help="print the plan only (default)")
    mode.add_argument("--check", action="store_true", help="verify local inputs without launching Wine")
    mode.add_argument("--run", action="store_true", help="check inputs and run each scene once")
    parser.add_argument("--tag", default=datetime.now().strftime("hadron-%Y%m%d-%H%M%S"))
    names = [s.name for s in SCENES]
    subset = parser.add_mutually_exclusive_group()
    subset.add_argument("--start-at", choices=names,
                        help="start a fresh tag at this scene, omitting earlier scenes")
    subset.add_argument("--scene", action="append", choices=names,
                        help="select one scene, repeat for more scenes in suite order")
    parser.add_argument("--sensors", type=Path, help="optional temperature JSON helper, wait for <=50 C")
    parser.add_argument("--fex-l1", choices=FEX_L1_CHOICES, default="fixed",
                        help="FEX DynamicL1Cache: fixed=0 (default), adaptive=1, default=unset")
    args = parser.parse_args()
    if args.scene:
        if len(set(args.scene)) != len(args.scene):
            parser.error("each --scene can appear only once")
        scenes = tuple(scene for scene in SCENES if scene.name in args.scene)
    else:
        scenes = SCENES[names.index(args.start_at):] if args.start_at else SCENES
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,63}", args.tag):
        parser.error("use a short alphanumeric tag with optional periods, dashes and underscores")
    if not args.run and not args.check:
        print(json.dumps([scene.plan(args.tag, args.fex_l1) for scene in scenes], indent=2))
        return 0
    try:
        ready = preflight(args.tag, scenes, args.fex_l1)
        if args.sensors:
            args.sensors = args.sensors.expanduser().resolve()
            require(args.sensors.is_file() and os.access(args.sensors, os.X_OK),
                    f"missing executable: {args.sensors}")
            if args.check:
                sample, peak = read_sensors(args.sensors)
                ready["sensors"] = {"peak_celsius": peak, "thermal_state": sample["thermal_state"]}
        if args.check:
            print(json.dumps(ready, indent=2))
            return 0
        return run_suite(args.tag, ready, args.sensors, scenes)
    except (OSError, ValueError, RuntimeError, KeyError, subprocess.SubprocessError,
            configparser.Error) as exc:
        print(f"benchmark preflight or launch failed: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
