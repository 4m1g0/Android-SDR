"""Compares the analyzer and scanner kernels with the Python originals.   compare_apps.py <web-sdr> <apps_cli>"""
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.scanner.dsp import ChannelMeter  # noqa: E402
from websdr.apps.scanner.logic import meter_bw, plan_windows  # noqa: E402
from websdr.apps.scanner.presets import PRESET_IDS, preset_channels  # noqa: E402
from websdr.apps.scanner.channels import Channel  # noqa: E402
from websdr.apps.sweep.dsp import ActivityTracker, NoiseFloor, StepAnalyzer, SweepPlan  # noqa: E402

FS, CLI = 2_400_000, sys.argv[2]
rng = np.random.default_rng(2)
tmp = Path(tempfile.mkdtemp())
bad = 0


def cli(*args, stdin=""):
    out = subprocess.run([CLI, *map(str, args)], input=stdin, capture_output=True, text=True, check=True).stdout
    return [[float(v) for v in ln.split()] for ln in out.splitlines()]


def check(name, ok, detail=""):
    global bad
    bad += not ok
    print("ok  " if ok else "FAIL", name, detail)


n = 40000
t = np.arange(n) / FS
iq = ((rng.standard_normal(n) + 1j * rng.standard_normal(n)) * 0.01 + 0.2 * np.exp(2j * np.pi * 3e5 * t) + 0.02 * np.exp(-2j * np.pi * 412345 * t) + 0.05).astype(np.complex64)
iq.tofile(tmp / "iq")
for nfft in (1024, 4096):
    d = np.abs(np.array(cli("spectrum", tmp / "iq", FS, nfft))[:, 0] - StepAnalyzer(nfft, nfft * 3 // 4).process(iq)).max()
    check(f"step spectrum {nfft}", d < 0.05, f"max difference {d:.4f} dB")

for a, b, bin_hz, cover in ((88e6, 108e6, 2500, 1), (24e6, 1766e6, 10000, 0), (433e6, 434.8e6, 2500, 0), (118e6, 137e6, 5000, 1)):
    p = SweepPlan(a, b, bin_hz, FS, dc_cover=bool(cover), max_bins=200000)
    want = [p.fft_size, p.nbins, p.usable_bins, p.hop_bins, p.n_steps, p.centres[-1]]
    check(f"plan {a / 1e6:g}-{b / 1e6:g} MHz", np.allclose(cli("plan", a, b, bin_hz, FS, cover)[0], want, atol=0.01), str(want[:5]))

nb, sweeps, avg = 6000, 40, 8.0
lines = 10 * np.log10(rng.gamma(avg, 1 / avg, (sweeps, nb))) - 95 + 6 * np.sin(np.arange(nb) / 900)
for k0, width, level, every in ((500, 80, 30, 1), (1700, 5, 20, 1), (3000, 6, 25, 5), (4444, 1, 12, 1), (5000, 11, 14, 2)):
    lines[::every, k0:k0 + width] += level
lines = lines.astype(np.float32)
lines.tofile(tmp / "lines")
nf, tr = NoiseFloor(nb, navg=avg), ActivityTracker(100e6, 2343.75, nb)
for s in range(sweeps):
    nf.update(lines[s], tr.active_mask if s else None)
    tr.update(lines[s], nf.floor_db, float(s))
want = sorted([s["freq_hz"], s["bw_hz"], s["peak_db"], s["snr_db"], s["hits"], float(s["active"])] for s in tr.signals())
got = sorted(cli("track", tmp / "lines", nb, 100e6, 2343.75, avg))
check("activity tracker", len(got) == len(want) and np.allclose(got, want, atol=0.15, rtol=1e-6), f"{len(got)} signals vs {len(want)}")

modes = ["wfm", "nfm", "am", "usb", "lsb"]
for pid in PRESET_IDS:
    ch = preset_channels(pid)
    want = [[w.center_hz, len(w.channels)] for w in plan_windows(ch, FS)]
    got = cli("windows", FS, stdin="".join(f"{c.freq_hz} {modes.index(c.mode)} {c.bw_hz}\n" for c in ch))
    check(f"windows {pid}", len(got) == len(want) and np.allclose(got, want, atol=0.1), f"{len(want)} windows")

ch = [Channel(int(f), "nfm", bw, "", False, "") for f, bw in ((300000, 12500), (-412345, 12500), (500000, 25000), (-700000, 12500))]
snr, level, _ = ChannelMeter(FS).measure(iq, [c.freq_hz for c in ch], [meter_bw(c) for c in ch])
got = np.array(cli("meter", tmp / "iq", FS, stdin="".join(f"{c.freq_hz} {c.bw_hz}\n" for c in ch)))
check("channel meter", np.allclose(got, np.stack((snr, level), 1), atol=0.05), np.array2string(got[:, 0], precision=1))
sys.exit(bool(bad))
