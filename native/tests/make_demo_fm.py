"""An FM station with RDS -> build/demo/fm.cu8 (2.4 MS/s, centre 99.5 MHz, station 100.1 MHz).   make_demo_fm.py <web-sdr>"""
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.fm.rds_synth import RdsStream  # noqa: E402

FS, SECONDS, BLOCK = 2_400_000, 10, 1_200_000
out = Path(__file__).resolve().parents[2] / "build/demo/fm.cu8"
out.parent.mkdir(parents=True, exist_ok=True)
rds = RdsStream(pi=0xE2A7, ps="DEMO FM ", rt="Android SDR: señal de prueba con RDS", pty=10, tp=True, amplitude=0.03)
rng = np.random.default_rng(1)
phase = 0.0
with open(out, "wb") as f:
    for a in range(0, FS * SECONDS, BLOCK):
        i = np.arange(a, a + BLOCK)
        t = i / FS
        mpx = 0.35 * np.sin(2 * np.pi * 440 * t) + 0.2 * np.sin(2 * np.pi * 660 * t) * np.sin(4 * np.pi * 19000 * t) + 0.1 * np.sin(2 * np.pi * 19000 * t) + rds.baseband(i, FS)
        ph = phase + 2 * np.pi * np.cumsum(75e3 * mpx + 600e3) / FS
        phase = ph[-1] % (2 * np.pi)
        x = 0.4 * np.exp(1j * ph) + 0.01 * (rng.standard_normal(BLOCK) + 1j * rng.standard_normal(BLOCK))
        np.clip(np.round(127.5 + 127.5 * x.view(np.float64)), 0, 255).astype(np.uint8).tofile(f)
print(out)
