"""Writes build/demo/dmr.cu8: 9.6 s of a DMR repeater with calls on both slots, to be played in a loop.

    <web-sdr>/.venv/bin/python native/tests/make_demo_dmr.py [web-sdr] [output]

Raw interleaved unsigned 8-bit IQ, 1.024 MS/s, centre 446.220250 MHz, channel 446.156250 MHz.  The "voice" is synthetic babble made of random
vowels: there is no AMBE encoder here, and no recording of anybody.
"""
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve()
sys.path.insert(0, sys.argv[1] if len(sys.argv) > 1 else str(HERE.parents[3] / "Lizard-SDR"))
from websdr.apps.dmr import coding as C  # noqa: E402
from websdr.apps.dmr import synth as S  # noqa: E402
from websdr.apps.dmr.voice import frame_bits  # noqa: E402

FS, CENTER, CHANNEL, FRAMES = 1_024_000, 446_220_250, 446_156_250, 160      # frames of 60 ms: whole CACH cycles and whole periods of the offset


def ambe_frame(d: np.ndarray) -> np.ndarray:
    """49 parameter bits -> the 4 x 24 frame that mbelib takes: two Golay words, the second one scrambled, and unprotected bits."""
    f = np.zeros((4, 24), np.uint8)
    f[0, :0:-1] = C.GOLAY_23_12.encode(d[:12])
    pr, seed = [], 16 * C.to_int(d[:12])
    for _ in range(23):
        seed = (173 * seed + 13849) % 65536
        pr.append(seed >> 15)
    f[1, 22::-1] = C.GOLAY_23_12.encode(d[12:24]) ^ np.array(pr, np.uint8)
    f[2, 10::-1], f[3, 13::-1] = d[24:35], d[35:49]
    return f


def babble(seconds: float, pitch: int, seed: int):
    """Function burst number -> its 216 voice bits, for synth.call(frames=...)."""
    rng = np.random.default_rng(seed)
    n = round(seconds / 0.02)
    out = np.zeros((n, 4, 24), np.uint8)
    i = 0
    while i < n:
        vowel, long = rng.integers(0, 2, 49, dtype=np.uint8), int(rng.integers(6, 14))
        vuv = 16 if rng.random() < 0.8 else int(rng.integers(0, 32))         # 16: all bands voiced
        for k in range(min(long, n - i)):
            d = vowel.copy()
            b0 = int(np.clip(pitch + 4 * np.sin((i + k) / 9), 0, 119))
            gain = int(np.clip(11 * np.sin(np.pi * (k + 1) / (long + 1)) ** 0.5, 0, 31))
            d[[0, 1, 2, 3, 37, 38, 39]] = C.from_int(b0, 7)
            d[[4, 5, 6, 7, 35]] = C.from_int(vuv, 5)
            d[[8, 9, 10, 11, 36]] = C.from_int(gain, 5)
            out[i + k] = ambe_frame(d)
        i += long
    return lambda b: frame_bits(out[np.arange(3 * b, 3 * b + 3) % n])


def main() -> None:
    at = lambda t: round(t / 0.06)
    one = {at(0.3): S.call(214, 1001, 3.6, extra=S.lc_alias("Ana, workshop", 0) + [S.lc_gps(40.4168, -3.7038)], frames=babble(3.6, 45, 1)),
           at(5.1): S.call(1001, 1004, 2.5, group=False, extra=S.lc_alias("Unit 12 Muñoz", 1), frames=babble(2.5, 70, 2)),
           at(8.4): S.packet(S.udp(S.tms("Gate 3 at 18:00"), 4007), 1001, 1004)}
    two = {at(1.8): S.call(8, 1011, 4.3, extra=S.lc_alias("Señal Ñ2", 3), frames=babble(4.3, 58, 3)),
           at(7.2): S.call(77, 1010, 1.4, so=0x40, frames=babble(1.4, 50, 4))}
    ph, on = S.phase48(S.repeater(one, two, FRAMES))
    n = FRAMES * 6 * FS // 100
    pos = np.arange(n) * (S.FS48 / FS)
    ph = np.interp(pos, np.arange(len(ph)), ph) + 2 * np.pi * np.mod((CHANNEL - CENTER) * np.arange(n), FS) / FS
    ph -= (ph[-1] - ph[0] - 2 * np.pi * round((ph[-1] - ph[0]) / (2 * np.pi))) * np.arange(n) / n       # no phase step where the loop closes
    rng = np.random.default_rng(1)
    x = 0.25 * np.exp(1j * ph) + 0.02 * (rng.standard_normal(n) + 1j * rng.standard_normal(n))
    raw = np.empty(2 * n, np.uint8)
    raw[0::2], raw[1::2] = (np.clip(np.round(v * 127.5 + 127.5), 0, 255) for v in (x.real, x.imag))
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else HERE.parents[2] / "build" / "demo" / "dmr.cu8"
    out.parent.mkdir(parents=True, exist_ok=True)
    raw.tofile(out)
    print(f"{out}: {len(raw) / 1e6:.1f} MB, {n / FS:.2f} s")


if __name__ == "__main__":
    main()
