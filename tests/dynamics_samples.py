"""Check graphical dynamics vectors against the native DSP with production float flags."""

from pathlib import Path
import os
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "app/src/main/cpp"


with tempfile.TemporaryDirectory(prefix="lap-dynamics-") as folder:
    output = Path(folder)
    for production in (False, True):
        suffix = "production" if production else "standard"
        processor = output / f"dynamics_{suffix}.o"
        executable = output / (f"dynamics_{suffix}.exe" if os.name == "nt" else f"dynamics_{suffix}")
        common = ["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror"]
        flags = ["-O3", "-ffast-math"] if production else ["-O2"]
        subprocess.run(common + flags + ["-c", str(NATIVE / "dynamics_processor.c"), "-o", str(processor)], check=True)
        subprocess.run(common + ["-O2", "-I", str(NATIVE), str(ROOT / "tests/dynamics_samples.c"),
                                 str(processor), "-lm", "-o", str(executable)], check=True)
        subprocess.run([str(executable)], check=True)
        print(f"{suffix} floating-point build passed", flush=True)
