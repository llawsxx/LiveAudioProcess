"""Build and run the portable recorder checks with production floating-point flags."""

from pathlib import Path
import json
import os
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
NATIVE = ROOT / "app/src/main/cpp"


with tempfile.TemporaryDirectory(prefix="lap-recorder-") as folder:
    output = Path(folder)
    recorder_object = output / "audio_recorder.o"
    executable = output / ("audio_recorder_tests.exe" if os.name == "nt" else "audio_recorder_tests")
    common = ["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread"]
    subprocess.run(
        common + ["-O3", "-ffast-math", "-c", str(NATIVE / "audio_recorder.c"), "-o", str(recorder_object)],
        check=True,
    )
    subprocess.run(
        common + ["-O2", "-I", str(NATIVE), str(ROOT / "tests/audio_recorder_samples.c"),
                  str(recorder_object), "-lm", "-o", str(executable)],
        check=True,
    )
    float_wav = output / "float32.wav"
    pcm_wav = output / "pcm24.wav"
    subprocess.run([str(executable), str(float_wav), str(pcm_wav)], check=True)
    if shutil.which("ffprobe"):
        for filename, codec, sample_format in [(float_wav, "pcm_f32le", "flt"), (pcm_wav, "pcm_s24le", "s32")]:
            result = subprocess.run(
                ["ffprobe", "-v", "error", "-show_entries",
                 "stream=codec_name,sample_fmt,sample_rate,channels", "-of", "json", str(filename)],
                check=True, capture_output=True, text=True,
            )
            stream = json.loads(result.stdout)["streams"][0]
            assert stream["codec_name"] == codec
            assert stream["sample_fmt"] == sample_format
            assert stream["sample_rate"] == "48000"
            assert stream["channels"] == 2
        print("ffprobe recognizes simultaneously recorded DRY Float32 and WET PCM24 WAV files")

native = (NATIVE / "native_audio.c").read_text(encoding="utf-8")
callback = native[native.index("static aaudio_data_callback_result_t input_data_callback("):]
callback = callback[:callback.index("static void input_error_callback(")]
assert callback.index("audio_recorder_push_dry(") < callback.index("g.input_callback_overruns")
assert native.index("audio_recorder_push_wet(output, got, g.rate)") < native.index(
    "usb_host_audio_write(g.usb_audio, output, got)"
)
assert "record_samples(dry,output,got)" not in native
usb = (NATIVE / "usb_host_bridge.cpp").read_text(encoding="utf-8")
callback = usb[usb.index("    void onInput("):usb.index("    void onOutput(")]
assert "audio_recorder_push_dry(captured" in callback
assert "if (!room) inputRingOverruns_.fetch_add(1);" in callback
assert "if (room) inputWrite_.store" in callback
print("Capture taps precede monitor ring overflow; WET enqueue precedes output backpressure")
