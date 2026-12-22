"""Exercise real project diagnostics. Unrelated compile failures cannot pass."""
from __future__ import annotations

import json
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/check"))
import run_clang_tidy_diff as tidy

PROBE = r"""
#include "dxmt9/thread_safety.hpp"
struct Probe {
  std::mutex first;
  std::mutex second DXMT9_ACQUIRED_AFTER(first);
  int value DXMT9_GUARDED_BY(first) = 0;
  void write() DXMT9_REQUIRES(first) { ++value; }
  void check() {
#if CASE == 1
    ++value;
#elif CASE == 2
    write();
#elif CASE == 3
    std::lock_guard b(second);
    std::lock_guard a(first);
#else
    std::lock_guard a(first);
    std::lock_guard b(second);
    write();
#endif
  }
  void fast() noexcept DXMT9_NONBLOCKING {
#if CASE == 4
    std::lock_guard a(first);
#endif
  }
};
"""


def check(command: list[str], expected: str = "", **kwargs) -> None:
    result = subprocess.run(command, capture_output=True, text=True, **kwargs)
    diagnostic = result.stdout + result.stderr
    if bool(result.returncode) != bool(expected) or expected not in diagnostic:
        raise RuntimeError(f"expected {expected or 'success'} from {command}\n{diagnostic}")


def main(build: Path) -> int:
    db = json.loads((build / "compile_commands.json").read_text())
    entry = next(e for e in db if e["file"].endswith("/smoke/smoke.cpp"))
    args = shlex.split(entry["command"])
    # Use the target's real warning policy. Strip dependency, object and input arguments.
    args = args[:args.index("-MD")]
    for case, message in enumerate(("", "writing variable 'value' requires holding",
                                    "calling function 'write' requires holding",
                                    "must be acquired before", "-Wfunction-effects")):
        check([*args, "-fno-color-diagnostics", "-fsyntax-only", "-x", "c++",
               f"-DCASE={case}", "-"], message, cwd=entry["directory"], input=PROBE)
    tool = tidy.find_darwin_clang_tidy()
    if not tool:
        print("clang-tidy unavailable for the move diagnostic")
        return 77
    # Exercise the same header-only path as CI, including a transitive include.
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        directory = Path(tmp)
        header = directory / "probe.hpp"
        (directory / "outer.hpp").write_text('#include "probe.hpp"\n')
        (directory / "probe.cpp").write_text('#include "outer.hpp"\n')
        (directory / "build.ninja").write_text(
            "rule compile\n  command = clang++ -std=c++23 -MMD -MF probe.d -c $in -o $out\n"
            "  depfile = probe.d\n  deps = gcc\nbuild probe.o: compile probe.cpp\n"
        )
        (directory / "compile_commands.json").write_text(subprocess.check_output(
            ["ninja", "-t", "compdb"], cwd=directory, text=True))
        # Ninja emits paths relative to the build directory.
        check_move = [sys.executable, str(Path(tidy.__file__)), "--darwin-build", tmp,
                      "--pe-build", str(directory / "unused"), "--use-after-move",
                      "--files", str(header.relative_to(ROOT))]
        for bad in (False, True):
            header.write_text('#include <string>\nvoid consume(std::string);\n'
                              'void test(std::string s) { consume(std::move(s)); '
                              + ('consume(s);' if bad else '') + '}\n')
            check(["ninja"], cwd=directory)
            check(check_move, "used after it was moved [bugprone-use-after-move" if bad else "")
    return 0


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1]).resolve()))
