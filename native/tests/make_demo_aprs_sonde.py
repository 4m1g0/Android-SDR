"""Writes loopable demo recordings as interleaved unsigned 8-bit IQ (fictional traffic of web-sdr):

    build/demo/aprs.cu8     1.024 MS/s, centre 144.864 MHz, 28 s: sixteen APRS packets of seven stations around Madrid on 144.800 MHz
    build/demo/sonde.cu8    2.400 MS/s, centre 403.000 MHz, 12.32 s: RS41-SGP on 402.700, DFM-09 on 403.410, M20 on 402.200 and iMet-4 on
                            403.900 MHz, in time-lapse; the serial numbers and the calibration are repeated more than by real sondes

    <web-sdr>/.venv/bin/python native/tests/make_demo_aprs_sonde.py <web-sdr>
"""
import math
import struct
import sys
from datetime import datetime, timezone
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.aprs.synth import AprsDemo, demo_script  # noqa: E402
from websdr.apps.sonde import dfm, imet, meteomodem, rs41, synth  # noqa: E402
from websdr.apps.sonde.dsp import gfsk_phase  # noqa: E402
from websdr.apps.sonde.geo import GPS_EPOCH, LEAP, course, geo_to_ecef, neu_to_ecef  # noqa: E402

OUT = Path(__file__).resolve().parents[2] / "build" / "demo"
OUT.mkdir(parents=True, exist_ok=True)
rng = np.random.default_rng(1)


def write(name, fs, seconds, noise, render):
    """render(sample indexes) -> IQ, called for pieces of a quarter of a second"""
    n = round(fs * seconds)
    with (OUT / name).open("wb") as f:
        for a in range(0, n, fs // 4):
            idx = np.arange(a, min(n, a + fs // 4))
            x = noise * (rng.standard_normal(len(idx), np.float32) + 1j * rng.standard_normal(len(idx), np.float32))
            y = render(idx)
            x = (x if y is None else x + y).astype(np.complex64)
            np.clip(np.round(x.view(np.float32) * 127.5 + 127.5), 0, 255).astype(np.uint8).tofile(f)
    print(OUT / name, f"{(OUT / name).stat().st_size / 1e6:.1f} MB")


# APRS: the packets of the demo closer together, a quarter of a second of silence between them
script = sorted(demo_script(), key=lambda s: s["t"])
aprs = AprsDemo(script=[{**s, "t": 0.5 + 1.7 * i} for i, s in enumerate(script)])
write("aprs.cu8", 1_024_000, 28, 0.008, lambda idx: aprs.render(144.864e6, 1_024_000, idx))

# Radiosondes: every burst as a phase at 48 kS/s that starts at a multiple of its period
RATE, SECONDS, CENTER = 48000, 12.32, 403.0e6
f1, f2 = synth.Flight(40.47, -3.58, 630.0, 30800.0, 5.3, 0.0), synth.Flight(41.65, -4.74, 700.0, 26500.0, 5.0, 40.0)
f3, f4 = synth.Flight(39.95, -4.90, 500.0, 29000.0, 5.5, 80.0), synth.Flight(40.90, -2.60, 900.0, 30000.0, 4.8, 20.0)
CAL = synth.calibration(402.7e6, countdown=30600)
ROWS = [3, 4, 5, 6, 33, 34, 0, 1, 37, 38, 39, 40, 41, 42, 50]       # name, frequency, firmware, temperature and pressure; no room for the humidity


def vaisala(i):
    t = 470 + 50 * 0.56 * i
    lat, lon, h, vn, ve, vu = f1.at(t)
    fr = rs41.make_frame("DEMO0001", int(t), synth.EPOCH + t, geo_to_ecef(lat, lon, h), neu_to_ecef(lat, lon, vn, ve, vu), 9 + i % 3,
                         synth.counts(*synth.weather(h)), 0, CAL, ROWS[i % len(ROWS)], 2.9)
    c = np.unpackbits(np.frombuffer(b"\x55" * 16 + fr, np.uint8), bitorder="little")
    return gfsk_phase(c * 2.0 - 1, RATE / rs41.BAUD, rs41.DEVIATION, RATE, 0.5)


def graw(i):
    def packet(k):
        sec, no = divmod(k, 9)
        t = 3000 + int(40 * sec * 1.008)
        lat, lon, h, vn, ve, vu = f2.at(t)
        return dfm.packets(t, synth.EPOCH + 3600 + t, lat, lon, h, math.hypot(vn, ve), course(vn, ve), vu)[no]
    x, lo, hi = 1 / (synth.weather(f2.at(3000 + 9 * i)[2])[0] + 273.15), 0.0, 20.0
    for _ in range(40):                                     # ln(R) of the thermistor by bisection
        m = (lo + hi) / 2
        lo, hi = (m, hi) if sum(c * m ** k for k, c in enumerate(dfm.NTC)) < x else (lo, m)
    meas = {0: 2 * (math.exp(lo) + 20e3), 1: 5000.0, 2: 5000.0, 3: 40e3, 4: 440e3}
    ch, sn = (10, 10, 0, 1, 2, 3, 4, 5, 6, 7, 8)[i % 11], 990001
    conf = ch << 24 | dfm.to_float24(meas.get(ch, 1000.0 + ch))
    if ch == 10:
        conf = 0xAC << 20 | (sn & 0xFFFF if i % 11 else sn >> 16) << 4 | (i % 11 != 0)
    elif ch in (5, 6):
        conf = ch << 24 | (5900 if ch == 5 else 29500) << 4
    return gfsk_phase(dfm.encode_frame(conf, packet(2 * i), packet(2 * i + 1)) * 2.0 - 1, RATE / dfm.BAUD, dfm.DEVIATION, RATE, None)


def meteomodem_m20(i):
    t = 6400 + 30 * 0.616 * i                               # on the way down
    lat, lon, h, vn, ve, vu = f3.at(t)
    b, unix = bytearray(0x46), synth.EPOCH + int(t)
    tow = int(unix - GPS_EPOCH + LEAP)
    b[0], b[1], b[0x15], b[0x26], b[0x43] = 0x45, 0x20, i, 215, 8
    struct.pack_into("<3H", b, 2, 30000, 1 << 12 | 2300, 1500)
    b[8:11], b[0x0F:0x12] = round(h * 100).to_bytes(3, "big"), (tow % 604800).to_bytes(3, "big")
    struct.pack_into(">2h", b, 0x0B, round(ve * 100), round(vn * 100))
    b[0x12:0x15] = (77 | 1 << 7 | 1234 << 10 | 1 << 23).to_bytes(3, "little")
    struct.pack_into(">hHii", b, 0x18, round(vu * 100), tow // 604800, round(lat * 1e6), round(lon * 1e6))
    p = round(synth.weather(h)[2] * 4096)
    b[0x24], b[0x25], b[0x16], b[0x2F:0x31] = p >> 8 & 255, p >> 16, p & 255, (40000).to_bytes(2, "little")
    c = np.concatenate(([1, 0] * 60, meteomodem.chips(bytes(b)), [1, 0] * 10))
    return gfsk_phase(c * 2.0 - 1, RATE / 9600, meteomodem.DEVIATION, RATE, 1.0)


def intermet(i):
    t = 1500 + 5 * 1.12 * i
    lat, lon, h, *_ = f4.at(t)
    temp, hum, p = synth.weather(h)
    d = datetime.fromtimestamp(synth.EPOCH + t, timezone.utc)
    a = imet.modulating(imet.make_ptu(i + 1, p, temp, hum, 5.8) + imet.make_gps(lat, lon, h, 9, d.hour, d.minute, d.second), RATE)
    return 2 * np.pi * imet.DEVIATION * np.cumsum(a) / RATE


SONDES = [(freq, amp, period, [make(i) for i in range(round(SECONDS / period))]) for freq, amp, period, make in
          ((402.7e6, 0.12, 0.56, vaisala), (403.41e6, 0.08, 0.224, graw), (402.2e6, 0.12, 0.616, meteomodem_m20), (403.9e6, 0.08, 1.12, intermet))]


def sondes(idx, fs=2_400_000):
    out = np.zeros(len(idx), np.complex64)
    for freq, amp, period, phases in SONDES:
        k = np.minimum(idx * RATE // round(period * RATE * fs), len(phases) - 1)
        for i in np.unique(k):
            at = np.flatnonzero(k == i)
            pos = idx[at] * (RATE / fs) - i * round(period * RATE)
            at, pos = at[pos < len(phases[i])], pos[pos < len(phases[i])]
            out[at] += (amp * np.exp(1j * (np.interp(pos, np.arange(len(phases[i])), phases[i]) + 2 * np.pi * np.mod(idx[at] * ((freq - CENTER) / fs), 1)))).astype(np.complex64)
    return out


write("sonde.cu8", 2_400_000, SECONDS, 0.012, sondes)
