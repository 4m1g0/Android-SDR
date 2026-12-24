"""Writes loopable demo recordings of synthetic satellites as interleaved unsigned 8-bit IQ at 1.024 MS/s, the channel 100 kHz over the centre:

    build/demo/apt.cu8      centre 137.520 MHz, channel 137.620 MHz, 28 s: 56 lines; the repetitions join and the image goes on
    build/demo/sstv.cu8     centre 145.700 MHz, channel 145.800 MHz, 29 s: Robot36, the first 172 of 240 lines, and 2.5 s of noise
    build/demo/lrpt.cu8     centre 137.800 MHz, channel 137.900 MHz, 11 s: OQPSK with NRZ-M as Meteor-M2-3, 3 channels of 240 rows

There is no Doppler: leave doppler_hz at 0.

    <web-sdr>/.venv/bin/python native/tests/make_demo_sat.py <web-sdr>
"""
import sys
from pathlib import Path

import numpy as np

sys.path[:0] = [sys.argv[1], sys.argv[1] + "/tests"]
import lrpt_synth  # noqa: E402
import sat_signals as sig  # noqa: E402
from websdr.apps.sat import synth  # noqa: E402

OUT = Path(__file__).resolve().parents[2] / "build" / "demo"
OUT.mkdir(parents=True, exist_ok=True)
FS, OFFSET = 1_024_000, 100_000

sig.write_fm(OUT / "apt.cu8", synth.apt_encode(*synth.apt_test_images(56), lead_lines=0), 20800, FS, 17000, OFFSET, snr=20)
_, audio = sig.sstv_audio("Robot36", 26.5)
sig.write_fm(OUT / "sstv.cu8", audio, 24000, FS, 2500, OFFSET, snr=20, bandwidth=16000, tail=2.5)
sig.write_lrpt(OUT / "lrpt.cu8", {a: lrpt_synth.test_image(30, a, a - 64) for a in (64, 65, 66)}, FS, OFFSET, snr=9)
for name in ("apt", "sstv", "lrpt"):
    size = (OUT / f"{name}.cu8").stat().st_size
    print(OUT / f"{name}.cu8", f"{size / 1e6:.1f} MB, {size / 2 / FS:.1f} s")
    assert size < 60e6
