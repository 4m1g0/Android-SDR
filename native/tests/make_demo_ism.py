"""Writes a loopable demo recording as interleaved unsigned 8-bit IQ (fictional sensors of web-sdr, each one at least once in a pass):

    build/demo/ism.cu8     1.024 MS/s, centre 433.92 MHz, 12 s: eight weather sensors, a remote control and a protocol that nobody knows

    <web-sdr>/.venv/bin/python native/tests/make_demo_ism.py <web-sdr>
"""
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.ism import synth  # noqa: E402

OUT = Path(__file__).resolve().parents[2] / "build" / "demo" / "ism.cu8"
OUT.parent.mkdir(parents=True, exist_ok=True)
FS, SECONDS = 1_024_000, 12

wh25, wh25_gap = synth.fineoffset_wh25(0x1D, 22.6, 41, 1002.3, repeats=1, lead_zero_bits=300)
SENSORS = [         # start (s), offset (Hz), amplitude, pulses
    (0.2, 42e3, 0.20, synth.nexus(62, 1, 21.5, 46)),
    (1.3, -61e3, 0.12, synth.lacrosse_tx(21, "temp", 18.4)),
    (1.9, -61e3, 0.12, synth.lacrosse_tx(21, "hum", 61)),
    (2.5, 9e3, 0.16, synth.oregon_thgr(0x5A, 2, 23.1, 52)),
    (3.3, -18e3, 0.25, synth.fineoffset_wh2(0xB3, 6.8, 78)),
    (4.2, 75e3, 0.10, synth.acurite609(0x4E, 19.7, 40)),
    (5.4, -33e3, 0.14, synth.prologue(0x95, 3, 15.2, 66, battery_ok=False)),
    (6.7, 27e3, 0.18, synth.hideki_ts04(7, 1, 12.6, 58)),
    (7.6, 15e3, 0.15, wh25),
    (8.2, -7e3, 0.30, synth.ev1527(0x6B1A4, 0x8, repeats=6)),
    (9.0, 52e3, 0.15, synth._unknown_pairs(np.random.default_rng(4))),
    (10.3, 42e3, 0.20, synth.nexus(62, 1, 21.6, 46)),
]

rng = np.random.default_rng(1)
n = SECONDS * FS
x = 0.012 * (rng.standard_normal(n, np.float32) + 1j * rng.standard_normal(n, np.float32))
end = 0
for start, offset, amp, pairs in SENSORS:
    fsk = pairs is wh25
    s = synth.render_train(pairs, FS, kind="fsk" if fsk else "ook", amp=amp, noise=0, f_off=offset, pre_s=0, post_s=0, pre_gap_us=wh25_gap if fsk else 0)
    at = int(start * FS)
    assert at >= end and at + len(s) <= n, f"the transmission at {start} s overlaps"
    x[at:at + len(s)] += s
    end = at + len(s)
iq = np.clip(np.round(x.astype(np.complex64).view(np.float32) * 127.5 + 127.5), 0, 255).astype(np.uint8)
iq.tofile(OUT)
print(OUT, f"{iq.nbytes / 1e6:.1f} MB")
