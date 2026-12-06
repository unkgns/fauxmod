#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate synthetic PCM .wav tones for the FMOD Studio 1.10 test bank fixture.

Generated sine-wave assets (CC0-1.0):
  - oneshot_tone.wav : 250 ms, 440 Hz, 48 kHz mono PCM16 (5 ms fade-in/out)
  - loop_tone.wav    : 500 ms, 330 Hz, 48 kHz mono PCM16 (165 exact cycles, seamless loop)

Usage:
  tools/gen_test_wavs.py [--out DIR]
"""
import argparse
import math
from pathlib import Path
import struct
import wave

RATE = 48000
AMP = 0.5 * 32767.0


def write_sine_wav(path: Path, freq_hz: float, duration_ms: int, fade_ms: int) -> tuple[int, float]:
    nframes = RATE * duration_ms // 1000
    fade_frames = RATE * fade_ms // 1000
    omega = 2.0 * math.pi * freq_hz / RATE
    samples = []
    for i in range(nframes):
        env = 1.0
        if fade_frames > 0:
            if i < fade_frames:
                env = i / fade_frames
            elif i >= nframes - fade_frames:
                env = (nframes - 1 - i) / fade_frames
        samples.append(int(round(AMP * env * math.sin(omega * i))))

    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(RATE)
        wf.writeframes(struct.pack(f"<{nframes}h", *samples))
    return path.stat().st_size, nframes * freq_hz / RATE


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", type=Path, default=Path("test_wavs"),
                    help="output directory for generated .wav files (default: ./test_wavs)")
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)

    specs = (
        ("oneshot_tone.wav", 440.0, 250, 5),
        ("loop_tone.wav",    330.0, 500, 0),
    )
    for name, freq, dur_ms, fade_ms in specs:
        out_path = args.out / name
        nbytes, cycles = write_sine_wav(out_path, freq, dur_ms, fade_ms)
        print(f"wrote {out_path} ({nbytes} bytes, {RATE} Hz mono PCM16, "
              f"{dur_ms} ms @ {freq:g} Hz = {cycles:g} cycles)")


if __name__ == "__main__":
    main()
