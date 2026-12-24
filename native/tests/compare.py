"""Compares the C++ DSP with the Python original on synthetic signals.

    <web-sdr>/.venv/bin/python native/tests/compare.py <web-sdr> <dsp_cli>
"""
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.fm.dsp import MODES, Demodulator, SpectrumAnalyzer  # noqa: E402

CLI, FS, BLOCK, OFF = sys.argv[2], 2_400_000, 65536, 312_500.0
rng = np.random.default_rng(1)
n = 40 * BLOCK
t = np.arange(n) / FS


def signal_for(mode: str) -> np.ndarray:
    left, right = np.sin(2 * np.pi * 1000 * t), np.sin(2 * np.pi * 2300 * t)
    if mode == "wfm":
        mpx = 0.45 * (left + right) / 2 + 0.1 * np.sin(2 * np.pi * 19000 * t) + 0.45 * (left - right) / 2 * np.sin(2 * np.pi * 38000 * t)
        x = np.exp(2j * np.pi * np.cumsum(75e3 * mpx) / FS)
    elif mode == "nfm":
        x = np.exp(2j * np.pi * np.cumsum(3e3 * left) / FS)
    elif mode == "am":
        x = 1 + 0.7 * left
    else:
        x = np.exp((1 if mode == "usb" else -1) * 2j * np.pi * 1000 * t) + 0.5 * np.exp((-1 if mode == "usb" else 1) * 2j * np.pi * 1500 * t)
    noise = (rng.standard_normal(n) + 1j * rng.standard_normal(n)) * 0.005
    return (0.3 * x * np.exp(2j * np.pi * OFF * t) + noise).astype(np.complex64)


def run(*args):
    with tempfile.TemporaryDirectory() as d:
        iq.tofile(Path(d) / "iq")
        out = subprocess.run([CLI, args[0], f"{d}/iq", f"{d}/out", str(FS), *map(str, args[1:]), str(BLOCK)], check=True, capture_output=True, text=True)
        return np.fromfile(Path(d) / "out", np.float32), out.stdout.split()


bad = 0
for k, mode in enumerate(MODES):
    iq = signal_for(mode)
    for bw in (0,) if mode != "wfm" else (0, 150000):
        d = Demodulator(FS, mode, OFF, bw or None)
        ref = np.concatenate([d.process(iq[a:a + BLOCK]) for a in range(0, n, BLOCK)])
        ref = ref if ref.ndim == 2 else np.stack((ref, ref), axis=1)
        got, (load, level, stereo) = run("demod", k, OFF, bw)
        got = got.reshape(-1, 2)
        same = got.shape == ref.shape
        err = np.sqrt(np.mean((got - ref) ** 2) / np.mean(ref ** 2)) if same else np.inf
        ok = same and err < 1e-3 and abs(float(level) - d.level_db) < 0.05 and bool(int(stereo)) == bool(d.stereo and mode == "wfm")
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {mode} bw={bw or 'default'} samples {got.shape} vs {ref.shape}  rel. error {20 * np.log10(err + 1e-12):.0f} dB  "
              f"level {level} vs {d.level_db:.2f}  stereo {stereo}/{int(d.stereo)}  load {float(load) * 100:.1f} % of a core")

iq = signal_for("wfm")
s = SpectrumAnalyzer(FS, 2048)
for a in range(0, n, BLOCK):
    s.process(iq[a:a + BLOCK])
got, (load, *_) = run("spectrum", 2048)
err = np.abs(got.reshape(-1, 2048)[-1] - s.db).max()
bad += err > 0.05
print(f"{'ok  ' if err <= 0.05 else 'FAIL'} spectrum max difference {err:.4f} dB  load {float(load) * 100:.1f} %")
sys.exit(bool(bad))
