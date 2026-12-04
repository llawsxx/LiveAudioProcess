"""Exercise the independent peak normalization DSP with standard and production float flags."""

from pathlib import Path
import os
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "app/src/main/cpp"


with tempfile.TemporaryDirectory(prefix="lap-peak-normalization-") as folder:
    output = Path(folder)
    for production in (False, True):
        suffix = "production" if production else "standard"
        processor = output / f"peak_normalizer_{suffix}.o"
        executable = output / (f"peak_normalization_{suffix}.exe" if os.name == "nt" else f"peak_normalization_{suffix}")
        common = ["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror"]
        flags = ["-O3", "-ffast-math"] if production else ["-O2"]
        subprocess.run(common + flags + ["-c", str(NATIVE / "peak_normalizer.c"), "-o", str(processor)], check=True)
        subprocess.run(common + ["-O2", "-I", str(NATIVE), str(ROOT / "tests/peak_normalization_samples.c"),
                                 str(processor), "-lm", "-o", str(executable)], check=True)
        subprocess.run([str(executable)], check=True)
        print(f"{suffix} floating-point build passed", flush=True)
