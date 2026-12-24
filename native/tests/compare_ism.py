"""Tests the ISM decoder (rtl_433 in C) with synthetic signals, against known values and against the Python port of web-sdr.

    <web-sdr>/.venv/bin/python native/tests/compare_ism.py <web-sdr> <ism_cli>          (<ism_cli>_checked: build that traps wrong indexes)

With RTL433_TESTS=<clone of github.com/merbanan/rtl_433_tests> it also decodes one real capture out of every RTL433_STEP (20).
"""
import contextlib
import io
import json
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
CAPTURES = os.environ.pop("RTL433_TESTS", None)         # the tests of web-sdr must not find them: they would decode them all
from websdr.apps.ism import synth  # noqa: E402
from websdr.apps.ism.rtl433 import PulseData, decode_iq, decode_pulses, registry  # noqa: E402

CLI, FS, FC = sys.argv[2], 1_024_000, 433.92e6
# Decoders that changed between rtl_433 25.12 (C) and the revision that web-sdr ported (master, December 2026): there they may disagree
CHANGED = {"acurite_txr", "arexx_ml", "fineoffset_ws90", "gridstream96", "gt_wt_02", "honeywell", "honeywell_wdb", "m_bus_mode_c_t", "nice_flor_s",
           "rainpoint_hcs012arf", "regency_fan", "somfy_rts", "tpms_eezrv", "tpms_ford", "tpms_gm", "tpms_renault_0435r", "vevor_7in1",
           "watts_thermostat", "waveman"}
OOK_MC, OOK_PCM, OOK_PPM, OOK_PWM, FSK_PCM, FSK_PWM, FSK_MC = 3, 4, 5, 6, 16, 17, 18
tmp = tempfile.TemporaryDirectory()
bad = 0


def check(ok, text):
    global bad
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {text}", flush=True)


def run(*args, cli=CLI, stdin=None):
    return subprocess.run([cli, *map(str, args)], check=True, capture_output=True, text=True, input=stdin).stdout.splitlines()


def decode(x, fs=FS, center=FC, block=65536, sets=(), cli=CLI):
    """-> device messages, all messages, load"""
    with tempfile.NamedTemporaryFile(dir=tmp.name) as f:
        x.astype(np.complex64).tofile(f)
        f.flush()
        *lines, load = run(f.name, fs, center, block, *sets, cli=cli)
    msgs = [json.loads(m) for m in lines]
    return [m for m in msgs if m["type"] == "device"], msgs, float(load.split()[1])


def noise(n, sigma, seed):
    rng = np.random.default_rng(seed)
    return (sigma / np.sqrt(2) * (rng.standard_normal(n, np.float32) + 1j * rng.standard_normal(n, np.float32))).astype(np.complex64)


def same(a, b):
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return abs(a - b) <= 1e-3 + 5e-6 * abs(a)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(map(same, a, b))
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(same(a[k], b[k]) for k in a)
    return a == b


def event(m):
    """message -> the dict that rtl_433 prints"""
    return {k: m[k] for k in ("model", "id", "channel") if m[k] is not None} | dict(m["fields"])


IMPERIAL = {"_F": ("_C", lambda v: (v - 32) / 1.8), "_mi_h": ("_km_h", lambda v: v * 1.609344), "_in": ("_mm", lambda v: v * 25.4),
            "_in_h": ("_mm_h", lambda v: v * 25.4), "_PSI": ("_kPa", lambda v: v * 6.89475729), "_inHg": ("_hPa", lambda v: v * 33.8638866667),
            "_gal": ("_m3", lambda v: v * 0.003785411784)}


def metric(e):
    out = {}
    for k, v in e.items():
        for a, (b, f) in IMPERIAL.items():
            if k.endswith(a) and isinstance(v, (int, float)):
                k, v = k.removesuffix(a) + b, round(f(v), 3 if b == "_m3" else 2)
                break
        out[k] = v
    return out


# ------------------------------------------------------------------------------------------------- the sensors of synth.py
def sensors():
    pairs25, pre25 = synth.fineoffset_wh25(0x1D, -4.5, 41, 1002.3, repeats=1, lead_zero_bits=300)
    # rtl_433 wants 440..510 bits (a real frame has 488) with the carrier around the frame, and cuts the row after 20 ms without a 1
    return [
        (synth.nexus(62, 2, -3.4, 46), "ook", 0, "Nexus-TH", 62, 2, {"temperature_C": -3.4, "humidity": 46, "battery_ok": 1}, "-3.40 °C  46 %"),
        (synth.prologue(0x95, 3, 15.2, 66, battery_ok=False), "ook", 0, "Prologue-TH", 0x95, 3, {"temperature_C": 15.2, "humidity": 66, "battery_ok": 0},
         "15.20 °C  66 %  battery low"),
        (synth.acurite609(0x4E, -12.3, 40), "ook", 0, "Acurite-609TXC", 0x4E, None, {"temperature_C": -12.3, "humidity": 40}, "-12.3 °C  40 %"),
        (synth.lacrosse_tx(21, "temp", 18.4), "ook", 0, "LaCrosse-TX", 21, None, {"temperature_C": 18.4}, "18.4 °C"),
        (synth.fineoffset_wh2(0xB3, -6.8, 78), "ook", 0, "Fineoffset-WH2", 0xB3, None, {"temperature_C": -6.8, "humidity": 78}, "-6.8 °C  78 %"),
        (synth.oregon_thgr(0x5A, 2, 23.1, 52), "ook", 0, "Oregon-THGR228N", 0x5A, 2, {"temperature_C": 23.1, "humidity": 52}, "23.10 °C  52 %"),
        (synth.hideki_ts04(7, 1, 12.6, 58), "ook", 0, "Hideki-TS04", 7, 1, {"temperature_C": 12.6, "humidity": 58}, "12.6 °C  58 %"),
        (pairs25, "fsk", pre25, "Fineoffset-WH25", 0x1D, None, {"temperature_C": -4.5, "humidity": 41, "pressure_hPa": 1002.3}, "-4.5 °C  41 %  1002.3 hPa"),
    ]


def scene(fs, spread, amp=0.2, sigma=0.01, gap=0.7):
    """All the sensors one after another, at different frequencies -> IQ, [(start, frequency)]"""
    parts, info, at = [], [], 0.0
    offs = np.linspace(-spread, spread, len(sensors()))
    # the FSK one: far from the centre (more than 90 kHz) the FSK detector of rtl_433 only works in parts of the band, in its own program too
    offs[-1] = min(offs[-1], 250e3 * (1.2e6 if fs == 2_400_000 else FS) / FS)
    for (pairs, kind, pre, *_), off in zip(sensors(), offs):
        x = synth.render_train(pairs, fs, kind=kind, amp=amp, noise=0, f_off=off, pre_s=0.05, post_s=0, pre_gap_us=pre, center=FC)
        x = np.concatenate([x, np.zeros(int(gap * fs), np.complex64)])
        info.append((at + 0.05, FC + off))
        at += len(x) / fs
        parts.append(x)
    x = np.concatenate(parts)
    return x + noise(len(x), sigma, 1), info


def known_values():
    for fs, spread, amp, text in ((FS, 60e3, 0.2, "1.024 MS/s, near the centre"), (FS, 400e3, 0.2, "1.024 MS/s, up to 400 kHz away"),
                                  (2_400_000, 60e3, 0.2, "2.4 MS/s"), (2_400_000, 450e3, 0.2, "2.4 MS/s, up to 450 kHz away"),
                                  (2_048_000, 300e3, 0.2, "2.048 MS/s"), (250_000, 40e3, 0.2, "250 kS/s"), (FS, 60e3, 0.02, "1.024 MS/s, 20 dB weaker")):
        x, info = scene(fs, spread, amp, 0.01 if fs == FS else 0.01 * (fs / FS) ** 0.5)
        dev, _, load = decode(x, fs)
        found, wrong = 0, []
        for (_, kind, _, model, id_, ch, fields, summary), (t, f) in zip(sensors(), info):
            m = [d for d in dev if d["model"] == model and abs(d["t"] - 1e9 - t) < 0.02]
            ok = (len(m) == 1 and m[0]["id"] == id_ and m[0]["channel"] == ch and all(same(v, event(m[0]).get(k)) for k, v in fields.items())
                  and m[0]["summary"] == summary and abs(m[0]["freq_hz"] - f) < (2e3 if amp > 0.1 else 5e3) and m[0]["mod"] == kind.upper()
                  and abs(m[0]["rssi_db"] - 20 * np.log10(amp)) < 2 and m[0]["key"] == f"{model}|{id_}|{'' if ch is None else ch}")
            found += ok
            if not ok:
                wrong.append((model, [{k: v for k, v in d.items() if k not in ("name", "fields")} for d in m]))
        check(found == len(info) and len(dev) == len(info),
              f"{text}: {found}/{len(info)} sensors with the right values, frequency, level and summary, {len(dev)} messages; {load:.3f} of a core {wrong or ''}")


def block_sizes():
    x, _ = scene(FS, 300e3)
    ref = decode(x, block=65536, sets=["analyze=1"])[1]
    sizes = (1000, 7777, 262144, len(x))
    ok = [decode(x, block=b, sets=["analyze=1"])[1] == ref for b in sizes]
    check(all(ok), f"the same {len(ref)} messages with blocks of {', '.join(map(str, sizes))} samples")
    check(decode(x, block=65536, sets=["analyze=1"], cli=CLI + "_checked")[1] == ref, "the same with the checked build")


# ------------------------------------------------------------------------------------- the bit vectors of the tests of web-sdr
def vectors():
    """Every bit buffer that the unit tests of the Python port give to a decoder -> [(device, codes, events)]"""
    import pytest
    got, account = [], registry.Device.account

    def spy(self, bb):
        codes, n = "".join(bb.codes()) if not any(bb.syncs_before_row[:bb.num_rows]) else "", len(self.events)       # codes have no syncs
        r = account(self, bb)
        got.append((self, codes, [json.loads(json.dumps(e, default=float)) for e in self.events[n:]]))
        return r

    registry.Device.account = spy
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            pytest.main(["-q", "-p", "no:cacheprovider", *(str(p) for p in sorted(Path(sys.argv[1]).glob("tests/test_rtl433_c*.py")))])
    finally:
        registry.Device.account = account
    return got


def protocols():
    return {name: (int(n), d == "1") for n, d, name in (line.split(" ", 2) for line in run("protocols"))}


def bit_vectors(vec, numbers):
    known = [v for v in vec if v[0].name in numbers and v[1]]
    lines = run("bits", stdin="".join(f"{numbers[d.name][0]} {codes}\n" for d, codes, _ in known))
    in_c = [json.loads(line) for line in lines]
    differ = [(d.key, e, g) for (d, _, e), g in zip(known, in_c) if not same(e, g)]
    names = {d.key for d, _, e in known if e}
    check(len(lines) == len(known), f"{len(known)} bit vectors of {len(names)} protocols decoded by C ({len(vec) - len(known)} are of protocols that this version lacks)")
    check({d[0] for d in differ} <= CHANGED, f"C and Python give the same events in {len(known) - len(differ)}/{len(known)}; the others are of "
          f"decoders that changed since: {sorted({d[0] for d in differ})}")
    if "-v" in sys.argv:
        for d in differ:
            print("    ", *d, sep="\n        ")
    return [(d, codes, e, g) for (d, codes, e), g in zip(known, in_c) if len(e) == 1 and g]


def modulate(d, codes):
    """Rows of bits -> [(pulse, gap)] in us with the timing of the device, or None if this simple modulator cannot do it."""
    rows = []
    for part in codes.split("{")[1:]:
        n, hexa = part.split("}")
        rows.append("".join(f"{int(c, 16):04b}" for c in hexa)[:int(n)])
    rows = [r for r in rows if r]
    s, l, reset, gap = d.short_width, d.long_width, d.reset_limit, d.gap_limit
    between = (gap + reset) / 2 if gap and gap < reset else 0
    if not rows or (len(rows) > 1 and not between):
        return None
    out = []
    for r in rows:
        if d.modulation in (OOK_PPM,):
            p = min(500, s / 2)
            out += [(p, l if b == "1" else s) for b in r] + [(p, between or reset + 500)]
        elif d.modulation in (OOK_PWM, FSK_PWM):
            out += [(s if b == "1" else l, min(s, l)) for b in r]
            out[-1] = (out[-1][0], between or reset + 500)
        else:
            if d.modulation in (OOK_MC, FSK_MC):
                if r[0] != "0":
                    return None
                levels, unit = "1" + "".join("10" if b == "1" else "01" for b in r[1:]), s
            elif s == l:
                levels, unit = r, s
            else:
                levels, unit = None, None
            if levels is None:                  # return to zero: every 1 is a short pulse
                runs = r.split("1")
                out += [(0, len(runs[0]) * l)] if runs[0] else []
                out += [(s, l - s + len(z) * l) for z in runs[1:]]
            else:
                pos = 0
                while pos < len(levels):
                    a = len(levels[pos:]) - len(levels[pos:].lstrip("1"))
                    b = len(levels[pos + a:]) - len(levels[pos + a:].lstrip("0"))
                    out.append((a * unit, b * unit))
                    pos += a + b
            if not out:
                return None
            out[-1] = (out[-1][0], between or out[-1][1] + (4 * l if d.modulation >= 16 else reset + 500))
    return out


def render(pairs, fsk, amp=0.25, off=15e3, dev=35e3):
    t = np.concatenate([[0.0], np.cumsum(np.array(pairs, float).ravel())]) * 1e-6
    n = int(t[-1] * FS)
    level = np.searchsorted(t, np.arange(n) / FS, side="right") % 2         # 1 = pulse
    if not fsk:
        return (amp * level * np.exp(2j * np.pi * off / FS * np.arange(n))).astype(np.complex64)
    return (amp * np.exp(2j * np.pi * np.cumsum(off + np.where(level == 1, dev, -dev)) / FS)).astype(np.complex64)


def signal_vectors(vec, numbers):
    """The same vectors as radio signals: what the Python port decodes from the signal, C must decode with the values of the bit vector."""
    plain = lambda e: json.loads(json.dumps(e, default=float))
    signals, seen = [], set()
    for d, codes, event_py, events_c in vec:
        pairs = modulate(d, codes) if d.key not in seen else None
        if pairs is None or sum(map(sum, pairs)) > 0.4e6 or min(d.short_width or 1e9, d.long_width or 1e9) < 20 or len(pairs) < 17:
            continue
        # the pulses must be right before asking for the signal: some vectors start in the middle of a frame or need what this modulator lacks
        fsk = d.modulation >= 16
        if any(same(event_py[0], plain(e)) for e in decode_pulses(PulseData.from_us(pairs, FS), devices=[d], fsk=fsk, report_meta=False)):
            seen.add(d.key)
            silence = np.zeros(int(0.15 * FS), np.complex64)
            x = np.concatenate([silence, render(pairs, fsk), silence])
            signals.append((d, x + noise(len(x), 0.005, len(signals)), event_py[0], events_c))
    with ThreadPoolExecutor(2) as pool:
        in_python = list(pool.map(lambda s: any(same(s[2], {k: v for k, v in plain(g).items() if k in s[2]}) for g in decode_iq(s[1], FS, FC, devices=[s[0]])), signals))
    jobs = [s for s, ok in zip(signals, in_python) if ok]
    dev, _, _ = decode(np.concatenate([x for _, x, _, _ in jobs]), sets=["protocols=" + ",".join(str(numbers[d.name][0]) for d, *_ in jobs)])
    at, lost, hidden = 0.0, [], []
    for d, x, _, want in jobs:
        end = at + len(x) / FS
        right = lambda msgs: any(same(metric(e), event(m)) for e in want for m in msgs)
        if not right([m for m in dev if at <= m["t"] - 1e9 < end]):         # another protocol may take the train first: alone it must work
            alone = decode(np.concatenate([x, np.zeros(FS // 4, np.complex64)]), sets=[f"protocols={numbers[d.name][0]}"])[0]
            (hidden if right(alone) else lost).append(d.key)
        at = end
    kinds = {OOK_MC: "OOK Manchester", OOK_PCM: "OOK PCM", OOK_PPM: "OOK PPM", OOK_PWM: "OOK PWM", FSK_PCM: "FSK PCM", FSK_PWM: "FSK PWM", FSK_MC: "FSK Manchester"}
    count = {}
    for d, *_ in jobs:
        count[kinds[d.modulation]] = count.get(kinds[d.modulation], 0) + 1
    check(len(jobs) >= 80 and not lost, f"as radio signals: {len(jobs)} protocols ({', '.join(f'{v} {k}' for k, v in count.items())}); C misses {lost}, "
          f"decodes only when they are alone {hidden}")


# ----------------------------------------------------------------------------------------------------------------- the rest
def false_positives():
    x = noise(20 * FS, 1.0, 3)
    n = p = 0
    for sigma in (0.002, 0.02, 0.2):
        for center in (433.92e6, 868.3e6):
            dev, msgs, load = decode(x * sigma, center=center)
            n += len(dev)
            p += msgs[-1]["packages"]
    check(n == 0, f"noise alone, 3 levels x 2 bands x 20 s: {n} messages, {p} trains; {load:.3f} of a core")


def behaviour():
    pairs = synth.nexus(62, 2, 20.0, 46)
    one = synth.render_train(pairs, FS, amp=0.2, noise=0, post_s=0)
    x = np.zeros(int(10.5 * FS), np.complex64)
    for t in (0.5, 1.2, 1.9, 8.0):
        x[int(t * FS):int(t * FS) + len(one)] += one
    x += noise(len(x), 0.01, 2)
    dev, msgs, _ = decode(x)
    st = [m for m in msgs if m["type"] == "state"]
    check(len(dev) == 2 and abs(dev[0]["t"] - 1e9 - 0.5) < 0.1 and abs(dev[1]["t"] - 1e9 - 8) < 0.1 and st[-1]["decoded"] == 2 and st[-1]["repeats"] == 2,
          f"four bursts, three of them within 2 s: {len(dev)} messages, {st[-1]['repeats']} repeats counted")
    check(len(st) == 10 and abs(st[0]["noise_db"] + 41) < 1.5, f"{len(st)} states in 10.5 s, noise {st[0]['noise_db']} dB")
    dev, _, _ = decode(x, sets=["protocols=1"])
    check(not dev, "protocols=1: the Nexus is not decoded")
    dev, _, _ = decode(x, sets=["protocols=19, 40"])
    check(len(dev) == 2, "protocols=19, 40: it is")
    for wrong in ("protocols=abc", "protocols=0", "protocols=99999", "protocols=12;13", "analyze=2", "gain=3"):
        try:
            decode(x[:1000], sets=[wrong])
            check(False, f"{wrong} was accepted")
        except subprocess.CalledProcessError as e:
            if e.returncode != 4:
                check(False, f"{wrong}: exit code {e.returncode}")
    u = np.concatenate([synth.render_train(synth._unknown_pairs(np.random.default_rng(4)), FS, amp=0.2, noise=0.01, post_s=1.5)])
    dev, msgs, _ = decode(u, sets=["analyze=1"])
    unknown = [m for m in msgs if m["type"] == "unknown"]
    ok = not dev and len(unknown) == 1 and unknown[0]["guess"] == "PPM" and abs(unknown[0]["short_us"] - 750) < 20 and abs(unknown[0]["long_us"] - 1500) < 20
    check(ok and len(unknown[0]["rows"]) == 3 and len(set(unknown[0]["rows"])) == 1, f"unknown protocol: {unknown}")
    for name, y in (("NaN and infinities", np.full(FS, complex(np.nan, np.inf), np.complex64)), ("saturated noise", noise(5 * FS, 50, 7)),
                    ("silence", np.zeros(2 * FS, np.complex64)), ("full scale carrier", np.ones(2 * FS, np.complex64))):
        dev, _, _ = decode(y, sets=["analyze=1"], cli=CLI + "_checked")
        check(True, f"{name}: no crash, {len(dev)} messages")


def lifetime():
    x, _ = scene(FS, 300e3, gap=0.1)
    f = Path(tmp.name) / "cycles"
    x[:2 * FS].tofile(f)
    n, differ, heap, rss = map(int, run("cycles", f, FS, FC, 100)[0].split())
    check(n > 3 and differ == 0 and heap < 2000 and rss < 4000, f"100 create/destroy cycles, each on its own thread: {n} messages, {differ} differ, "
          f"heap +{heap} B and RSS +{rss} kB from the 10th to the 100th")


def captures(root):
    from tests import rtl433_harness as harness
    files = [f for f in sorted(Path(root).rglob("*.cu8")) if f.stat().st_size < 12e6][::int(os.environ.get("RTL433_STEP", "20"))]
    models = set()
    names = "".join(p.read_text(errors="replace") for p in (Path(__file__).parents[1] / "third_party/rtl_433/src/devices").glob("*.c"))

    def one(f):
        fs, center = harness.capture_params(f)
        want = {(e["model"], str(e.get("id"))) for e in harness.load_expected(f) if f'"{e.get("model")}"' in names}
        x = np.fromfile(f, np.uint8).astype(np.float32)
        x = (x[:len(x) // 2 * 2].view(np.complex64) - (127.5 + 127.5j)) / 127.5
        dev, _, _ = decode(np.concatenate([x, np.zeros(fs // 4, np.complex64)]), fs, center if center > 1e6 else FC)
        return want, {(m["model"], str(m["id"])) for m in dev}

    n = ok = 0
    with ThreadPoolExecutor(3) as pool:
        for want, got in pool.map(one, files):
            n, ok = n + len(want), ok + len(want & got)
            models |= {m for m, _ in want & got}
    # Part of the captures need decoders that are off by default: with one of every 20, the rtl_433 program itself finds 113 of the 125
    check(ok >= 0.85 * n, f"real captures of rtl_433_tests: {len(files)} files, {ok}/{n} expected devices, {len(models)} models")


numbers = protocols()
check(len(numbers) > 250, f"{len(numbers)} protocols, {sum(d for _, d in numbers.values())} enabled by default")
known_values()
block_sizes()
vec = bit_vectors(vectors(), numbers)
signal_vectors(vec, numbers)
false_positives()
behaviour()
lifetime()
if CAPTURES:
    captures(CAPTURES)
print("ALL OK" if not bad else f"{bad} FAILURES")
sys.exit(bad > 0)
