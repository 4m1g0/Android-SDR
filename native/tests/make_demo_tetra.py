"""Writes a short TETRA recording that can be played in a loop: build/demo/tetra.cu8 (interleaved unsigned 8-bit IQ, 1.024 MS/s, centre
392.000 MHz, channel 392.100 MHz).  With the ETSI codec (see ../tetra_codec/fetch.py) and a C compiler it carries a clear voice call.

    <web-sdr>/.venv/bin/python native/tests/make_demo_tetra.py <web-sdr> [output]

The helpers are also used by compare_tetra.py.
"""
import io
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

import numpy as np
from scipy import signal

sys.dont_write_bytecode = True                     # fetch.py is imported from a folder that is not ours to fill
HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
FS, CENTER, CHANNEL = 1_024_000, 392_000_000, 392_100_000
MCC, MNC, CC, LA = 214, 9, 17, 4242
CARRIER = (CHANNEL - 300_000_000) // 25_000
USAGE = 5


def speech_like(seconds):
    """Something that sounds like a voice saying vowels (8 kHz, int16): glottal pulses through formant filters."""
    fs, vowels = 8000, [(730, 1090, 2440), (270, 2290, 3010), (300, 870, 2240), (530, 1840, 2480), (570, 840, 2410)]
    n = int(seconds * fs)
    t = np.arange(n) / fs
    pitch = 120 + 18 * np.sin(2 * np.pi * 0.9 * t) + 8 * np.sin(2 * np.pi * 2.3 * t)
    pulses = (np.diff(np.floor(np.cumsum(pitch) / fs), prepend=0) > 0).astype(float)
    out, step = np.zeros(n), int(0.28 * fs)
    for k, a in enumerate(range(0, n, step)):
        x = pulses[a:a + step] + 0.01 * np.random.default_rng(k).standard_normal(len(pulses[a:a + step]))
        for f in vowels[k % len(vowels)]:
            r = np.exp(-np.pi * 90 / fs)
            x = signal.lfilter([1 - r], [1, -2 * r * np.cos(2 * np.pi * f / fs), r * r], x)
        out[a:a + step] = x * np.hanning(len(x)) ** 0.5
    return (out / np.abs(out).max() * 20000).astype(np.int16)


def encode_speech(pcm):
    """8 kHz int16 -> list of 432-bit traffic bursts (60 ms each) with the coders of the reference codec; None if they cannot be built."""
    sys.path.insert(0, str(HERE.parent / "tetra_codec"))
    import fetch
    exe = ROOT / "build" / "host" / "tetra_coder"
    try:
        if not (exe / "ccoder").exists():
            exe.mkdir(parents=True, exist_ok=True)
            zpath = fetch.cached_zip()
            if not zpath.is_file():
                return None
            with tempfile.TemporaryDirectory() as d, zipfile.ZipFile(io.BytesIO(zpath.read_bytes())) as z:
                for name in z.namelist():
                    if name.upper().startswith("C-CODE/") and not name.endswith("/"):
                        text = fetch.port(z.read(name).decode("latin-1"), internal=False)
                        (Path(d) / Path(name).name.lower()).write_text(text, encoding="latin-1")
                for prog, files in (("scoder", "scoder scod_tet sub_sc_d sub_dsp fbas_tet fexp_tet fmat_tet tetra_op"),
                                    ("ccoder", "ccoder ccod_tet sub_cc tetra_op")):
                    subprocess.run(["cc", "-O2", "-w", "-fwrapv", "-o", str(exe / prog)] + [f"{d}/{f}.c" for f in files.split()] + ["-lm"], check=True)
        with tempfile.TemporaryDirectory() as d:
            pcm[:len(pcm) // 480 * 480].astype("<i2").tofile(f"{d}/pcm")
            subprocess.run([str(exe / "scoder"), f"{d}/pcm", f"{d}/bits", f"{d}/syn"], check=True, stdout=subprocess.DEVNULL)
            subprocess.run([str(exe / "ccoder"), f"{d}/bits", f"{d}/chan"], check=True, stdout=subprocess.DEVNULL)
            blocks = np.fromfile(f"{d}/chan", "<i2").reshape(-1, 690)
    except (OSError, subprocess.CalledProcessError) as e:
        print("no speech coder:", e)
        return None
    keep = np.r_[1:115, 116:230, 231:345, 346:436]
    return [((b[keep] & 0x80) != 0).astype(np.uint8) for b in blocks]


def modulate(symbols, fs, offset_hz, cfo_hz=0.0, snr_db=None, seed=1, ppm=0.0, circular=False):
    """Symbols (0 = no carrier) -> IQ.  snr_db: in the whole captured band, like tetra_sdr.synth.  ppm: error of the symbol clock."""
    from fractions import Fraction

    from tetra_sdr import phy
    up = np.zeros(len(symbols) * phy.SPS, complex)
    up[::phy.SPS] = symbols
    taps = phy.rrc_taps()
    if circular:                                   # the end joins the beginning
        up = np.concatenate([up[-4000:], up, up[:4000]])
    tx = signal.lfilter(taps, 1.0, up)
    r = Fraction(fs, phy.FS_WORK)
    x = signal.resample_poly(tx, r.numerator, r.denominator)
    if circular:
        a = 4000 * r.numerator // r.denominator
        x = x[a:a + len(symbols) * phy.SPS * r.numerator // r.denominator]
    if ppm:
        pos = np.arange(int(len(x) * (1 - abs(ppm) * 1e-6)) - 2) * (1 + ppm * 1e-6)
        k = pos.astype(int)
        f = pos - k
        x = x[k] * (1 - f) + x[k + 1] * f
    x = x * np.exp(2j * np.pi * (offset_hz + cfo_hz) / fs * np.arange(len(x)))
    if snr_db is not None:
        rng = np.random.default_rng(seed)
        active = np.abs(x) > 0.1 * np.abs(x).max()
        sigma = np.sqrt(np.mean(np.abs(x[active]) ** 2) / 10 ** (snr_db / 10) / 2)
        x = x + sigma * (rng.standard_normal(len(x)) + 1j * rng.standard_normal(len(x)))
    return x.astype(np.complex64)


def symbols_of(bits):
    from tetra_sdr import phy
    return np.exp(1j * np.cumsum(phy.dibits_to_angles(np.concatenate(bits))))


def cmce(ssi, pdu, usage=None, alloc=None):
    """A full-slot MAC-RESOURCE with an LLC frame; usage: address with usage marker."""
    from tetra_sdr import synth as sy
    chan = alloc if alloc is not None else sy.b(0, 1)
    addr = sy.cat(sy.b(1, 3), sy.b(ssi, 24)) if usage is None else sy.cat(sy.b(6, 3), sy.b(ssi, 24), sy.b(usage, 6))
    n = 13 + len(addr) + 2 + len(chan) + len(pdu)
    octets = -(-n // 8)
    fill = octets * 8 - n
    body = sy.cat(sy.b(0, 2), sy.b(fill > 0, 1), sy.b(0, 1), sy.b(0, 2), sy.b(0, 1), sy.b(octets, 6), addr, sy.b(0, 2), chan, pdu)
    return sy.pad(sy.cat(body, [1] if fill else []), 268)


def cell(calls, slots, carrier=CARRIER, sds=(), cell_encryption=0):
    """Bits of the bursts of a TMO cell on its main carrier.  calls: dicts with tn, start (slot number), frames, group, talker, id,
    usage, encrypted, aie (encrypted air interface: the signalling cannot be read).  sds: (slot number, from, to, text)."""
    from tetra_sdr import coding as cd
    from tetra_sdr import synth as sy
    scr = cd.scrambler_init_tmo(MCC, MNC, CC)
    empty = sy.pad(np.zeros(2, np.uint8), 124)
    queues = {id(c): list(c["frames"]) for c in calls}
    signalling = []                                # (first slot at which it can be sent, bits)
    for c in calls:
        alloc = sy.alloc_bits(carrier, 8 >> (c["tn"] - 1))
        setup = sy.d_setup(c["group"], c["talker"], c["id"], c.get("encrypted", 0))
        signalling += [(c["start"] - 14 + 4 * k, cmce(c["group"], setup, c["usage"], alloc)) for k in range(2)]
        first = len(signalling) - 2
        end = c["start"] + (len(c["frames"]) * 18 // 17 + 2) * 4
        signalling.append((end, cmce(c["group"], sy.cat(sy.b(2, 4), sy.b(2, 3), sy.b(6, 5), sy.b(c["id"], 14), sy.b(13, 5), sy.b(0, 1)))))
        if c.get("aie"):
            for _, bits in signalling[first:]:
                bits[4:6] = 1, 0                   # encryption mode
    for at, src, dst, text in sds:
        signalling.append((at, cmce(dst, sy.d_sds_text(src, text))))
    signalling.sort(key=lambda s: s[0])
    out = []
    for s in range(slots):
        tn, fn, mn = s % 4 + 1, (s // 4) % 18 + 1, (s // 72) % 60 + 1
        busy = next((c for c in calls if c["tn"] == tn and s >= c["start"] and queues[id(c)]), None)
        if fn == 18 and tn == 1:
            out.append(sy.build_burst("SB", scr, sb=sy.sync_pdu(CC, tn - 1, fn, mn, MCC, MNC), aach=sy.aach_bits(0, 0, 0),
                                      bkn2=sy.sysinfo_pdu(carrier % 4096, 3, 0, LA, cell_encryption)))
        elif busy and fn != 18:
            out.append(sy.build_burst("NDB1", scr, aach=sy.aach_bits(1, busy["usage"], busy["usage"]), traffic=queues[id(busy)].pop(0)))
        elif tn == 1 and signalling and signalling[0][0] <= s:
            out.append(sy.build_burst("NDB1", scr, aach=sy.aach_bits(0, 0, 0), sch_f=signalling.pop(0)[1]))
        else:
            out.append(sy.build_burst("NDB2", scr, aach=sy.aach_bits(0, 0, 0), bkn=empty, bkn2=empty))
    return out


def main():
    sys.path.insert(0, sys.argv[1])
    from tetra_sdr import synth
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "build" / "demo" / "tetra.cu8"
    voice = encode_speech(speech_like(5.4))
    slots = 72 * 9                                 # whole multiframes (1.02 s each): the slot numbering survives the loop
    calls = [dict(tn=2, start=101, frames=voice, group=1001, talker=48879, id=77, usage=USAGE)] if voice else []
    if voice is None:
        print("Without the ETSI codec the demo has no voice call")
    rng = np.random.default_rng(2)                 # a second call, encrypted: it is only marked
    calls.append(dict(tn=3, start=302, frames=list(rng.integers(0, 2, (60, 432)).astype(np.uint8)), group=2002, talker=51966, id=78, usage=9, encrypted=1))
    bits = cell(calls, slots, sds=[(84, 0xBEEF, 1001, "ANDROID SDR DEMO")])
    sym = symbols_of(bits)
    iq = modulate(sym, FS, CHANNEL - CENTER, cfo_hz=300.0, snr_db=10, circular=True)
    raw = synth.to_cu8(iq)
    out.parent.mkdir(parents=True, exist_ok=True)
    raw.tofile(out)
    print(f"{out}: {len(raw) / 2 / FS:.2f} s, {len(raw) / 1e6:.1f} MB, voice {'yes' if voice else 'no'}")


if __name__ == "__main__":
    main()
