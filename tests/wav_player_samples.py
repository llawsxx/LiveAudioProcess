"""Exercise WAV decoding, seeking and resource release with production float flags."""

from pathlib import Path
import math
import os
import struct
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "app/src/main/cpp"


def chunk(kind, payload):
    return kind + struct.pack("<I", len(payload)) + payload + (b"\0" if len(payload) % 2 else b"")


def fixture(folder, name, bits=16, channels=1, rate=8000, frames=8000, floating=False,
            extensible=False, data_first=False):
    encoding = 3 if floating else 1
    alignment = channels * bits // 8
    header = struct.pack("<HHIIHH", 0xFFFE if extensible else encoding, channels,
                         rate, rate * alignment, alignment, bits)
    if extensible:
        header += struct.pack("<HHII", 22, bits, 3 if channels == 2 else 4, encoding)
        header += bytes.fromhex("00001000800000aa00389b71")
    payload = bytearray()
    for frame in range(frames):
        value = ((frame % 128) - 64) / 128
        if floating and 100 <= frame <= 103:
            value = [1.5, -2.0, math.nan, math.inf][frame - 100]
        for channel in range(channels):
            sample = value if channel == 0 else -value
            if floating:
                payload.extend(struct.pack("<f", sample))
            elif bits == 8:
                payload.append(round(sample * 128) + 128)
            else:
                payload.extend(round(sample * (1 << (bits - 1))).to_bytes(bits // 8, "little", signed=True))
    chunks = [chunk(b"fmt ", header), chunk(b"data", payload)]
    if data_first:
        chunks.reverse()
    contents = b"WAVE" + chunk(b"JUNK", b"abc") + b"".join(chunks)
    (folder / name).write_bytes(b"RIFF" + struct.pack("<I", len(contents)) + contents)


with tempfile.TemporaryDirectory(prefix="lap-wav-player-") as temporary:
    output = Path(temporary)
    for bits in (8, 16, 24, 32):
        for channels in (1, 2):
            fixture(output, f"pcm{bits}-{channels}.wav", bits=bits, channels=channels)
    fixture(output, "float.wav", bits=32, channels=2, floating=True)
    fixture(output, "extensible.wav", bits=24, channels=2, extensible=True)
    fixture(output, "extensible-float.wav", bits=32, floating=True, extensible=True)
    fixture(output, "data-first.wav", data_first=True)
    fixture(output, "long.wav", channels=2, frames=160000)
    fixture(output, "44100.wav", channels=2, rate=44100, frames=44100)
    fixture(output, "96000.wav", channels=2, rate=96000, frames=96000)
    fixture(output, "unsupported.wav", channels=3)
    fixture(output, "single.wav", frames=1)
    contents = (output / "pcm16-1.wav").read_bytes()
    (output / "truncated.wav").write_bytes(contents[:-5])
    (output / "invalid.wav").write_bytes(b"This is not a WAV file")
    bad_guid = bytearray((output / "extensible.wav").read_bytes())
    bad_guid[bad_guid.index(b"fmt ") + 8 + 28] = 1
    (output / "bad-guid.wav").write_bytes(bad_guid)
    for production in (False, True):
        suffix = "production" if production else "standard"
        processor = output / f"wav_player_{suffix}.o"
        executable = output / (f"wav_player_{suffix}.exe" if os.name == "nt" else f"wav_player_{suffix}")
        common = ["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread"]
        flags = ["-O3", "-ffast-math"] if production else ["-O2"]
        subprocess.run(common + flags + ["-c", str(NATIVE / "wav_player.c"), "-o", str(processor)], check=True)
        subprocess.run(common + ["-O2", "-I", str(NATIVE), str(ROOT / "tests/wav_player_samples.c"),
                                 str(processor), "-lm", "-o", str(executable)], check=True)
        subprocess.run([str(executable), str(output)], check=True)
        print(f"{suffix} WAV playback build passed", flush=True)
