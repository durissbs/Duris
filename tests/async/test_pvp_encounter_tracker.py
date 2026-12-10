"""Compile and run the encounter tracker in the standard regression suite."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
with tempfile.TemporaryDirectory() as directory:
    binary = Path(directory) / "pvp_encounter_tracker"
    subprocess.run(shlex.split(os.environ.get("CXX", "g++")) + [
        "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "src"),
        str(ROOT / "tests/async/pvp_encounter_tracker_harness.cpp"), "-o", str(binary)
    ], check=True)
    subprocess.run([str(binary)], check=True)
