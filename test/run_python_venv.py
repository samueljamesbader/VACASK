#!/usr/bin/env python3
"""Check that the simulator launches a venv's own interpreter, not the base one.

usage: run_python_venv.py <python> <simulator>
"""
from __future__ import annotations

import contextlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path, PurePath

NETLIST = """Python interpreter venv prefix probe

ground 0

control
  postprocess(PYTHON, "child_prefix.py")
endc

embed "child_prefix.py" <<<FILE
import json
import sys
from pathlib import Path

Path("python_prefix.json").write_text(json.dumps({
    "prefix": sys.prefix,
    "base_prefix": sys.base_prefix,
    "executable": sys.executable,
}))
>>>FILE
"""


@dataclass(frozen=True)
class Setup:
    sim: Path
    root: Path
    venv_dir: Path
    venv_bin: Path
    toml: Path
    netlist: Path


def run_checked(cmd: list[str], **kwargs) -> subprocess.CompletedProcess:
    """Run a command, failing loudly with its output on a nonzero exit."""
    proc = subprocess.run(cmd, capture_output=True, text=True, **kwargs)
    if proc.returncode != 0:
        raise RuntimeError(
            f"command failed ({proc.returncode}): {' '.join(cmd)}\n"
            f"--- stdout ---\n{proc.stdout}--- stderr ---\n{proc.stderr}")
    return proc


def lexical(path: str | Path) -> PurePath:
    """Normalize without resolving symlinks, which is exactly what must not happen."""
    return PurePath(os.path.normpath(os.path.abspath(path)))


def lexical_inside(path: str | Path, directory: str | Path) -> bool:
    p, d = lexical(path), lexical(directory)
    return p == d or d in p.parents


def scenario(label: str, setup: Setup, path_entry: str, failures: list[str]) -> None:
    out_file = setup.root / "python_prefix.json"
    with contextlib.suppress(FileNotFoundError):
        out_file.unlink()

    env = os.environ.copy()
    env.pop("PYTHONHOME", None)
    env.pop("PYTHONPATH", None)
    env["PATH"] = path_entry + os.pathsep + env.get("PATH", "")

    try:
        proc = subprocess.run(
            [str(setup.sim), "--tomlfile", str(setup.toml), str(setup.netlist)],
            cwd=setup.root, env=env, capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        failures.append(f"{label}: simulator timed out after 120s")
        return

    if proc.returncode != 0 or not out_file.is_file():
        failures.append(
            f"{label}: simulator did not run Python postprocessing\n"
            f"  exit code={proc.returncode}\n"
            f"--- stdout ---\n{proc.stdout}--- stderr ---\n{proc.stderr}")
        return

    try:
        info = json.loads(out_file.read_text())
    except (OSError, ValueError) as exc:
        failures.append(f"{label}: could not read python_prefix.json: {exc}")
        return

    prefix, base_prefix, executable = info["prefix"], info["base_prefix"], info["executable"]

    def check(desc: str, ok: bool, detail: str = "") -> None:
        if not ok:
            failures.append(f"{label}: {desc}" + (f" ({detail})" if detail else ""))

    check("sys.prefix is the venv",
          Path(prefix).resolve() == setup.venv_dir.resolve(),
          f"prefix={prefix!r} venv={str(setup.venv_dir)!r}")
    check("sys.prefix differs from sys.base_prefix",
          lexical(prefix) != lexical(base_prefix),
          f"prefix={prefix!r} base_prefix={base_prefix!r}")
    check("sys.executable stays inside the venv",
          lexical_inside(executable, setup.venv_bin),
          f"executable={executable!r} venv_bin={str(setup.venv_bin)!r}")

    print(f"{label}: prefix={prefix} base_prefix={base_prefix} executable={executable}")


def main() -> int:
    python, sim = sys.argv[1], Path(sys.argv[2])

    # macOS temp dirs are /var symlinks, so resolve once to make both path forms agree.
    root = Path(tempfile.mkdtemp(prefix="vacask python venv ")).resolve()
    failures: list[str] = []
    try:
        venv_dir = root / "venv"
        base_env = os.environ.copy()
        base_env.pop("PYTHONHOME", None)
        base_env.pop("PYTHONPATH", None)
        try:
            run_checked([python, "-m", "venv", "--without-pip", str(venv_dir)],
                        timeout=180, env=base_env)
        except (RuntimeError, subprocess.TimeoutExpired) as exc:
            print(f"could not create a venv with {python}:\n{exc}")
            return 1

        venv_bin = venv_dir / ("Scripts" if os.name == "nt" else "bin")
        interp_name = "python.exe" if os.name == "nt" else "python3"
        if not (venv_bin / interp_name).is_file():
            print(f"venv has no {interp_name} under {venv_bin}")
            return 1

        toml = root / "empty.toml"
        toml.write_text("")
        netlist = root / "python venv.sim"
        netlist.write_text(NETLIST)

        setup = Setup(sim=sim, root=root, venv_dir=venv_dir, venv_bin=venv_bin,
                      toml=toml, netlist=netlist)
        scenario("absolute PATH entry", setup, str(venv_bin), failures)
        scenario("relative PATH entry", setup, str(Path(venv_dir.name) / venv_bin.name), failures)
    finally:
        shutil.rmtree(root, ignore_errors=True)

    if failures:
        print("FAILED:")
        for line in failures:
            print("  " + line)
        return 1
    print("all venv interpreter checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
