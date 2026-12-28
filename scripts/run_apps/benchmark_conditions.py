"""Read launcher and renderer evidence for the external benchmarks."""

from __future__ import annotations

import re
from pathlib import Path
from typing import Any


TITLES = {
    "app-d3d9-3dmark05": "3dmark05",
    "app-d3d9-3dmark06": "3dmark06",
    "app-d3d9-sfiv-benchmark": "sfiv",
    "app-d3d9-stkcop-bench": "stkcop",
    "app-d3d9-tlr-benchmark": "tlr",
    "app-d3d9-heaven-benchmark": "heaven",
}
_PRESENT_SIZE = re.compile(r"\b(present_src|present_dst|present_source_size)=(\d+x\d+)\b")
_TLR_LAUNCH = re.compile(r"^\[tlr\] launch=(\w+) resolution=(\d+x\d+)\b")
_HEAVEN_LAUNCH = re.compile(r"^\[heaven\] launch=(\w+) quality=(\w+) resolution=(\d+x\d+)\b")
_LUA_TYPES = re.compile(r"\[stkcop\] profiler hook skipped, jit=(\w+), debug=(\w+)")
_COP_COMPILED_SHADER = re.compile(r"^compiling shader (\S+)$")
COP_REQUIRED_SHADERS = (
    "lod",
    "water_soft",
    "waterd_soft",
    "combine_volumetric",
    "accum_volumetric_sun",
    "distort",
)


def benchmark_conditions(
    app: str, log: Path, env: dict[str, str], artifacts: dict[str, Any] | None,
) -> dict[str, Any] | None:
    title = TITLES.get(app)
    if not title:
        return None

    # The launcher records argv. Only X-Ray can also report its Lua state.
    arguments = []
    lua = []
    sizes: dict[str, list[str]] = {}
    autorun = title == "3dmark06" and env.get("DXMT9_3DMARK06_AUTORUN", "0") != "0"
    resolution_checked = started = saved = False
    tlr_launch = ""
    tlr_resolution = "1280x720"
    tlr_eula = tlr_started = False
    heaven_launch = ""
    heaven_quality = "high"
    heaven_resolution = "1280x720"
    heaven_phoronix = False
    sync = set()
    requested = (artifacts or {}).get("requested", {}).get("value", "")
    gui_target = re.fullmatch(r"[Cc]:\\([A-Za-z0-9][A-Za-z0-9._-]*\.3dr)", requested)
    with log.open(errors="replace") as stream:
        for line in stream:
            if line.startswith((f"[{title}] args=", f"[{title}-direct] args=")):
                arguments.append(line.partition("args=")[2].split())
            if "present_src=" in line or "present_dst=" in line or "present_source_size=" in line:
                for key, value in _PRESENT_SIZE.findall(line):
                    if value != "0x0" and value not in sizes.setdefault(key, []):
                        sizes[key].append(value)
            if "sync: up and running" in line:
                sync.update(re.findall(r"\b([me]sync): up and running", line))
            if title == "stkcop":
                lua.extend(_LUA_TYPES.findall(line))
            if title == "tlr":
                tlr_match = _TLR_LAUNCH.match(line.strip())
                if tlr_match:
                    tlr_launch, tlr_resolution = tlr_match.groups()
                tlr_eula |= line.startswith("[tlr] eula=accepted")
                tlr_started |= line.startswith("[tlr] menu-start=sent")
            if title == "heaven":
                heaven_match = _HEAVEN_LAUNCH.match(line.strip())
                if heaven_match:
                    heaven_launch, heaven_quality, heaven_resolution = heaven_match.groups()
                heaven_phoronix |= line.startswith("[heaven] phoronix=running")
            if autorun:
                resolution_checked |= line.startswith(
                    "[3dmark06-resolution] source=visible-main-window requested=1280x800 "
                    "observed=1280x800 status=pass"
                )
                started |= line.startswith("[3dmark06-autorun] benchmark started")
                if gui_target:
                    saved |= line.startswith(f"[3dmark06-result] status=saved file={gui_target[1]} bytes=")

    errors = []
    nojit = len(arguments) == 1 and arguments[0].count("-nojit") == 1
    conditions = {
        "nojit_arg": nojit, "present_sizes": sizes, "sync_observed": sorted(sync),
        "errors": errors,
    }
    if not nojit:
        errors.append("expected one launch with exactly one -nojit argument")
    # A Futuremark startup error can leave a non-black dialog and exit 0.
    dll_overrides = env.get("DXMT9_EXPERIMENT_WINE_DLLOVERRIDES", "")
    dxmt9_override = any(
        token in dll_overrides
        for token in (
            "d3d9,winemetal_dxmt9=b",
            "d3d9,winemetal_dxmt9=n,b",
            "d3d9,winemetal_dxmt9=n",
        )
    )
    if (title == "3dmark05" and env.get("DXMT9_EXPERIMENT_WINE_HOST_ARCH") == "arm64"
            and env.get("DXMT9_PERF_COUNTERS", "1") == "1"
            and dxmt9_override
            and not sizes and (artifacts or {}).get("missing_requested")):
        errors.append("3DMark05 produced neither a visible frame nor the requested result")
    if title == "stkcop":
        conditions["lua_hooks"] = [{"jit": jit, "debug": debug} for jit, debug in lua]
        if not lua or any(jit != "nil" for jit, _ in lua):
            errors.append("CoP did not consistently report jit=nil")
        xray_log = log.parent / "xray_engine.log"
        if xray_log.is_file():
            compiled_shaders: set[str] = set()
            with xray_log.open(errors="replace") as stream:
                for line in stream:
                    match = _COP_COMPILED_SHADER.match(line.strip())
                    if match:
                        compiled_shaders.add(match.group(1))
            missing_shaders = [s for s in COP_REQUIRED_SHADERS if s not in compiled_shaders]
            conditions["compiled_shader_count"] = len(compiled_shaders)
            conditions["missing_required_shaders"] = missing_shaders
            if missing_shaders:
                errors.append(
                    "CoP missing required shaders in xray_engine.log: "
                    + ", ".join(missing_shaders)
                )
        else:
            conditions["compiled_shader_count"] = 0
            conditions["missing_required_shaders"] = list(COP_REQUIRED_SHADERS)
            errors.append("CoP missing xray_engine.log for required shader verification")
    if autorun:
        conditions.update(resolution_checked=resolution_checked, started=started)
        if not resolution_checked or not started:
            errors.append("3DMark06 autorun did not confirm 1280x800 and start")
        if gui_target:
            conditions["gui_saved"] = saved
            if not saved or artifacts.get("missing_requested", True):
                errors.append("3DMark06 did not save and capture the requested .3dr")
    if autorun or title == "sfiv":
        for key, seen in sizes.items():
            if "1280x800" not in seen:
                errors.append(f"{key} never reached 1280x800")
    if title == "tlr":
        conditions.update(eula_accepted=tlr_eula, menu_started=tlr_started,
                          requested_resolution=tlr_resolution)
        if tlr_launch == "auto" and not tlr_started:
            errors.append("TLR auto run did not confirm menu-start=sent")
        for key, seen in sizes.items():
            if tlr_resolution not in seen:
                errors.append(f"{key} never reached {tlr_resolution}")
    if title == "heaven":
        conditions.update(quality=heaven_quality, phoronix_running=heaven_phoronix,
                          requested_resolution=heaven_resolution)
        if heaven_launch == "auto" and not heaven_phoronix:
            errors.append("Heaven auto run did not confirm phoronix=running")
        for key, seen in sizes.items():
            if heaven_resolution not in seen:
                errors.append(f"{key} never reached {heaven_resolution}")
    return conditions
