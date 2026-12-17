"""Apply the SFIV catalogue display controls to the active Wine profile."""

import getpass
import os
from pathlib import Path
import re


def config_path(prefix: Path) -> Path:
    # Wine stores a concrete path in Shell Folders and a second, expandable
    # %USERPROFILE% value in User Shell Folders.
    try:
        registry = (prefix / "user.reg").read_text(encoding="utf-8", errors="replace")
    except FileNotFoundError:
        # An explicit fresh prefix can reach the launcher before Wine starts.
        registry = ""
    match = re.search(r'^"Local AppData"="C:\\\\users\\\\([^\\/:"]+)\\\\AppData\\\\Local"$',
                      registry, re.IGNORECASE | re.MULTILINE)
    user = match[1] if match else getpass.getuser()
    users = prefix.resolve() / "drive_c/users"
    path = users / user / "AppData/Local/CAPCOM/STREETFIGHTERIVBENCHMARK/config.ini"
    if not path.resolve().is_relative_to(users) or path.is_symlink():
        raise ValueError(f"SFIV config outside the Wine profile or symlinked: {path}")
    return path


def display_config(data: bytes, disable_vsync: bool) -> bytes:
    # Keep other settings, comments and the prefix's existing line endings.
    newline = b"\r\n" if b"\r\n" in data or not data else b"\n"
    lines = data.splitlines(keepends=True)
    start = next((i for i, line in enumerate(lines) if line.strip().upper() == b"[DISPLAY]"), None)
    if start is None:
        if data and not data.endswith(b"\n"):
            lines[-1] += newline
        start = len(lines)
        lines.append(b"[DISPLAY]" + newline)
    end = next((i for i in range(start + 1, len(lines)) if lines[i].lstrip().startswith(b"[")), len(lines))
    settings = {b"Resolution": b"1280x800"}
    if disable_vsync:
        settings[b"VSync"] = b"OFF"
    for key, value in settings.items():
        for i in range(start + 1, end):
            name, sep, rest = lines[i].partition(b"=")
            if sep and name.strip().lower() == key.lower():
                lines[i] = name + sep + value + rest[len(rest.rstrip(b"\r\n")):]
                break
        else:
            if not lines[end - 1].endswith(b"\n"):
                lines[end - 1] += newline
            lines.insert(end, key + b"=" + value + newline)
            end += 1
    return b"".join(lines)


if __name__ == "__main__":
    config = config_path(Path(os.environ["DXMT9_EXPERIMENT_PREFIX"]))
    original = config.read_bytes() if config.exists() else b""
    data = display_config(original, os.environ["DXMT9_DISABLE_VSYNC"] != "0")
    if original != data:
        config.parent.mkdir(parents=True, exist_ok=True)
        config.write_bytes(data)
    (Path(os.environ["DXMT9_EXPERIMENT_OUTPUT_DIR"]) / "sfiv-requested.ini").write_bytes(data)
    print(f"[sfiv] requested resolution=1280x800 config={config}")
