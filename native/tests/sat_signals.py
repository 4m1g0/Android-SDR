"""Synthetic satellite signals for compare_sat.py and make_demo_sat.py, written piece by piece as interleaved unsigned 8-bit IQ (little memory).
The signals come from websdr/apps/sat/synth.py (SSTV, APT) and tests/lrpt_synth.py (LRPT) of web-sdr, that must be in sys.path."""
import sys

import numpy as np
from scipy import signal
from websdr.apps.sat import synth


def shift_at(t, doppler):
    """Doppler in Hz: S curve of +-3 kHz around the middle of the signal, at most ``doppler`` Hz/s."""
    return 3000 * np.tanh(-(np.asarray(t) - 15.0) * doppler / 3000) if doppler else 0.0 * np.asarray(t)


def shift_phase(t, doppler):
    if not doppler:
        return 0.0 * t
    k = doppler / 3000
    return -2 * np.pi * 3000 / k * (np.logaddexp((t - 15) * k, -(t - 15) * k) - np.logaddexp(-15 * k, 15 * k))


def followed(t, doppler):
    """Shift that the C++ decoder applies when it is told shift_at() once per second: straight lines, one second late."""
    k = np.floor(t)
    before, now = shift_at(np.maximum(k - 1, 0), doppler), shift_at(k, doppler)
    return before + (now - before) * (t - k)


def quantise(f, x, noise, rng):
    """noise: standard deviation of each component."""
    v = x.astype(np.complex64).view(np.float32)
    v = v + noise * rng.standard_normal(len(v), np.float32)
    np.clip(np.round(v * 127.5 + 127.5), 0, 255).astype(np.uint8).tofile(f)


def levels(bandwidth, snr_db, fs, most):
    """Amplitude and noise per component for that carrier to noise ratio in ``bandwidth`` Hz, without saturating."""
    noise = np.sqrt(fs / bandwidth / 10 ** (snr_db / 10) / 2)
    amplitude = min(most, 1 / (1 + 3 * noise))
    return amplitude, amplitude * noise


def write_fm(path, audio, rate, fs, deviation, offset, *, snr=30.0, bandwidth=40000, doppler=0.0, amplitude=0.4, tail=0.0, seed=1):
    """FM carrier at ``offset`` Hz with ``snr`` dB in ``bandwidth``, then ``tail`` seconds of noise."""
    rng = np.random.default_rng(seed)
    up = 192000 // np.gcd(192000, rate)
    a = signal.resample_poly(np.asarray(audio, np.float32), up, rate * up // 192000)
    phase = np.concatenate(([0.0], 2 * np.pi * deviation / 192000 * np.cumsum(a, dtype=np.float64)))
    del a
    n, total = int((len(phase) - 1) / 192000 * fs), int((len(phase) - 1) / 192000 * fs + tail * fs)
    amplitude, sigma = levels(bandwidth, snr, fs, amplitude)
    with open(path, "wb") as f:
        for i in range(0, total, fs // 2):
            t = np.arange(i, min(i + fs // 2, total)) / fs
            k = t * 192000
            i0 = np.minimum(k.astype(np.int64), len(phase) - 2)
            ph = phase[i0] + (k - i0) * (phase[i0 + 1] - phase[i0]) + 2 * np.pi * np.mod(offset * t, 1) + shift_phase(t, doppler)
            quantise(f, np.where(t * fs < n, amplitude, 0) * np.exp(1j * ph), sigma, rng)
    return total / fs


def write_lrpt(path, images, fs, offset, *, snr=10.0, oqpsk=True, diff="nrzm", doppler=0.0, ppm=0.0, amplitude=0.3, cfo=0.0, lead=0.0, gap=None, seed=1, slots=None,
               rotate=0, swap=False):
    """``snr``: Es/N0.  gap: (start, seconds) without signal.  lead: seconds of noise before."""
    import lrpt_synth as S
    x, _ = S.make_iq(images, fs, oqpsk=oqpsk, diff=diff, ppm=ppm, rotate90=rotate, swap_iq=swap, slots=slots)
    amplitude, sigma = levels(S.SYMBOL_RATE, snr, fs, amplitude)
    x *= amplitude / np.sqrt(np.mean(np.abs(x[:fs]) ** 2))
    rng = np.random.default_rng(seed)
    with open(path, "wb") as f:
        quantise(f, np.zeros(int(lead * fs), np.complex64), sigma, rng)
        for i in range(0, len(x), fs // 2):
            y = x[i:i + fs // 2]
            t = np.arange(i, i + len(y)) / fs + lead
            y = y * np.exp(1j * (2 * np.pi * np.mod((offset + cfo) * t, 1) + shift_phase(t, doppler)))
            if gap:
                y = np.where((t >= gap[0]) & (t < gap[0] + gap[1]), 0, y)
            quantise(f, y, sigma, rng)
    return len(x) / fs + lead


def read(path, start, count):
    raw = np.fromfile(path, np.uint8, 2 * count, offset=2 * start).astype(np.float32)
    return ((raw - 127.5) / 127.5).view(np.complex64)


def sstv_audio(mode, seconds=None, image=None):
    from websdr.apps.sat.sstv import MODES
    m = MODES[mode]
    img = synth.test_image(m.height, m.width) if image is None else image
    a = synth.sstv_encode(img, mode)
    return img, a if seconds is None else a[:int(seconds * 24000)]


def psnr(a, b):
    n = min(len(a), len(b))
    e = float(np.mean((np.asarray(a[:n], np.float64) - np.asarray(b[:n], np.float64)) ** 2)) if n else 1e9
    return 99.0 if e == 0 else 10 * np.log10(255 ** 2 / e)


if __name__ == "__main__":
    sys.exit(__doc__)
