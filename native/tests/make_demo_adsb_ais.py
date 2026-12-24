"""Writes loopable demo recordings as interleaved unsigned 8-bit IQ (fictional traffic of web-sdr, every target complete in one pass):

    build/demo/adsb.cu8     2.000 MS/s, centre 1090 MHz, 3.5 s: eight aircraft around 40.4, -3.7
    build/demo/ais.cu8      1.024 MS/s, centre 162.0 MHz, 7 s: vessels, a base station, marks and a beacon under test in the Strait of Gibraltar

    <web-sdr>/.venv/bin/python native/tests/make_demo_adsb_ais.py <web-sdr>
"""
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.adsb import synth as adsb  # noqa: E402
from websdr.apps.ais import modem  # noqa: E402
from websdr.apps.ais import synth as ais  # noqa: E402

OUT = Path(__file__).resolve().parents[2] / "build" / "demo"
OUT.mkdir(parents=True, exist_ok=True)
rng = np.random.default_rng(1)


def write(name, x):
    x = x + 0.008 * (rng.standard_normal(len(x), np.float32) + 1j * rng.standard_normal(len(x), np.float32))
    iq = np.clip(np.round(x.astype(np.complex64).view(np.float32) * 127.5 + 127.5), 0, 255).astype(np.uint8)
    iq.tofile(OUT / name)
    print(OUT / name, f"{iq.nbytes / 1e6:.1f} MB")


# ADS-B: the demo traffic; callsigns and squawks, that are rarer than the length of the recording, are added on purpose
fs, demo, start = 2_000_000, adsb.AdsbDemo(), 20 * 2_000_000
x = demo.render(1090e6, fs, np.arange(start, start + int(3.5 * fs)))
for i, p in enumerate(demo.planes):
    for k, msg in enumerate((adsb.encode_ident(p.icao, p.callsign, p.cat), adsb.encode_df5(p.icao, p.squawk)) * 2):
        at = int((0.3 + 0.1 * i + 0.8 * k) * fs) + 1000
        amp = float(np.clip(25 / max(p.state(20.0)[6], 8), 0.08, 0.8))
        x[at:at + 300] += (amp * adsb.render_message(msg, np.arange(300) / 2 - 4.35) * np.exp(1j * (0.03 * np.arange(300) + i))).astype(np.complex64)
write("adsb.cu8", x)

# AIS: every message of the demo schedule once on each channel, one after another
fs, n = 1_024_000, 7 * 1_024_000
x, entries = np.zeros(n, np.complex64), ais._demo_schedule()
slot = (7 - 0.1) / len(entries)
for i, (_, _, ch, amp, off, fn) in enumerate(entries):
    t0 = 0.02 + i * slot
    k = np.arange(int(t0 * fs), int((t0 + 0.06) * fs))
    f = modem.CHANNELS[ch] - 162e6
    x[k] += (amp * ais.burst(fn(t0), k / fs - t0, off) * np.exp(2j * np.pi * f * (k / fs))).astype(np.complex64)
write("ais.cu8", x)
