"""Compares the C++ orbits and satellite decoder with the Python original on synthetic signals.

    <web-sdr>/.venv/bin/python native/tests/compare_sat.py <web-sdr> <folder of sat_cli and sat_orbit_cli> orbit | sstv | modes | apt | lrpt | lrpt2 | robust
"""
import base64
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import numpy as np

sys.path[:0] = [sys.argv[1], sys.argv[1] + "/tests"]
import sat_signals as sig  # noqa: E402
from websdr.apps.sat import catalog, decoders, orbit as ob, synth  # noqa: E402

BIN, PART = Path(sys.argv[2]), sys.argv[3]
FS, CENTER, CHANNEL = 1_024_000, 137_000_000, 137_100_000
tmp = tempfile.TemporaryDirectory()
IQ = Path(tmp.name) / "iq.cu8"
bad = 0


def check(ok, text):
    global bad
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {text}", flush=True)


class Run:
    """Output of sat_cli: the messages, checked, and the images rebuilt from their rows."""

    def __init__(self, mode, *opts, path=IQ, fs=FS, block="51200", doppler=0.0, checked=False, center=CENTER, audio=False):
        args = [BIN / ("sat_cli_checked" if checked else "sat_cli"), path, fs, center, block]
        if audio:
            args.append(Path(tmp.name) / "audio")
        if doppler:                                 # as the application: the value of now, once per second
            t = Path(tmp.name) / "doppler"
            t.write_text("".join(f"{k} {float(sig.shift_at(k, doppler)):.2f}\n" for k in range(200)))
            args.append(f"doppler:{t}")
        text = subprocess.run([*map(str, args), f"mode={mode}", f"channel_hz={CHANNEL}", *opts], check=True, capture_output=True, text=True).stdout
        if audio:
            self.audio = np.fromfile(Path(tmp.name) / "audio", np.float32)
        lines = text.splitlines()
        self.load, self.mem, self.finish = map(float, lines.pop().split()[1:])
        self.text = "\n".join(lines)
        self.biggest = max(map(len, lines), default=0)
        self.msgs = [json.loads(x) for x in lines]
        self.states = [m for m in self.msgs if m["type"] == "state"]
        self.images, self.start, self.done, self.wrong = {}, {}, {}, 0
        for m in self.msgs:
            i = m.get("id")
            if m["type"] == "image_start":
                self.wrong += i in self.start
                self.start[i] = m
                self.images[i] = np.zeros((m["height"] or 0, m["width"], m["channels"]), np.uint8)
            elif m["type"] == "rows":
                px = np.frombuffer(base64.b64decode(m["data"], validate=True), np.uint8).reshape(m["count"], m["width"], m["channels"])
                im = self.images[i]
                if m["y"] + m["count"] > len(im):
                    self.wrong += self.start[i]["height"] is not None
                    im = np.concatenate((im, np.zeros((m["y"] + m["count"] - len(im), *im.shape[1:]), np.uint8)))
                im[m["y"]:m["y"] + m["count"]] = px
                self.images[i] = im
                self.wrong += i in self.done
            elif m["type"] == "image_done":
                self.wrong += i in self.done
                self.done[i] = m
                self.images[i] = self.images[i][:m["height"]]
        self.wrong += self.start.keys() != self.done.keys() or self.msgs[-1]["type"] != "finished" or self.biggest > 65536

    def final(self, title=""):
        """Finished images whose title starts so."""
        return [self.images[i] for i, m in self.done.items() if m["final"] and not m["discard"] and m["title"].startswith(title)]

    def live(self):
        return [self.images[i] for i, m in self.start.items() if m["live"]]


def python(name, *, path=IQ, fs=FS, doppler=0.0, **options):
    """The original decoder, with the exact shift every 50 ms -> images."""
    dec = decoders.create(name, fs, CHANNEL - CENTER, **options)
    ev, n, b = [], os.path.getsize(path) // 2, fs // 20
    for i in range(0, n, b):
        dec.set_offset(CHANNEL - CENTER + float(sig.shift_at((i + b / 2) / fs, doppler)))
        ev += dec.feed(sig.read(path, i, b))
    return [e.data for e in ev + dec.finish() if e.kind == "image"]


# ---------------------------------------------------------------- orbits

def tle_sum(line):
    line = line.ljust(68)[:68]
    return line + str(sum(int(c) if c.isdigit() else c == "-" for c in line) % 10)


def make_tle(cat, year, day, inc, node, ecc, argp, ma, rev, bstar):
    mant, exp = f"{abs(bstar):.4e}".split("e")
    b = f"{'-' if bstar < 0 else ' '}{mant.replace('.', '')}{int(exp) + 1:+d}"
    return (tle_sum(f"1 {cat:05d}U 98067A   {year % 100:02d}{day:012.8f}  .00000000  00000-0 {b} 0  999"),
            tle_sum(f"2 {cat:05d} {inc:8.4f} {node:8.4f} {round(ecc * 1e7):07d} {argp:8.4f} {ma:8.4f} {rev:11.8f}    1"))


def orbit_cli(*args, text=""):
    return subprocess.run([str(BIN / "sat_orbit_cli"), *map(str, args)], check=True, capture_output=True, text=True, input=text).stdout


def orbits():
    # SGP4-VER (Vallado et al. 2006) of three near-earth satellites: minutes -> km, km/s.  00005 is in the tests of web-sdr.
    sets = """1 00005U 58002B   00179.78495062  .00000023  00000-0  28098-4 0  4753
2 00005  34.2682 348.7242 1859667 331.7664  19.3264 10.82419157413667
1 06251U 62025E   06176.82412014  .00008885  00000-0  12808-3 0  3985
2 06251  58.0579  54.0425 0030035 139.1568 221.1854 15.56387291  6774
1 88888U          80275.98708465  .00073094  13844-3  66816-4 0    87
2 88888  72.8435 115.9689 0086731  52.6988 110.5714 16.05824518  1058
"""
    ref = {(5, 0): (7022.46529266, -1400.08296755, 0.03995155, 1.893841015, 6.405893759, 4.534807250),
           (5, 360): (-7154.03120202, -3783.17682504, -3536.19412294, 4.741887409, -4.151817765, -2.093935425),
           (5, 720): (-7134.59340119, 6531.68641334, 3260.27186483, -4.113793027, -2.911922039, -2.557327851),
           (5, 1080): (5568.53901181, 4492.06992591, 3863.87641983, -4.209106476, 5.159719888, 2.744852980),
           (6251, 0): (3988.31022699, 5498.96657235, 0.90055879, -3.290032738, 2.357652820, 6.496623475),
           (6251, 120): (-3935.69800083, 409.10980837, 5471.33577327, -3.374784183, -6.635211043, -1.942056221),
           (88888, 0): (2328.96975262, -5995.22051338, 1719.97297192, 2.912073281, -0.983417956, -7.090816210),
           (88888, 120): (1020.69234558, 2286.56260634, -6191.55565927, -3.746543902, 6.467532721, 1.827985678)}
    got = {(int(a), int(b)): tuple(map(float, r)) for a, b, *r in (x.split() for x in orbit_cli("state", 0, 120, 360, 720, 1080, text=sets).splitlines())}
    e = max(max(abs(a - b) for a, b in zip(got[k], v)) for k, v in ref.items())
    check(e < 2e-8, f"SGP4: {len(ref)} published vectors of 3 satellites (built with -ffast-math), largest error {e:.1e} km or km/s")

    # random satellites of low orbit, some with a low perigee, against the original
    rng = np.random.default_rng(5)
    tles, named = [], []
    for i in range(60):
        low = i % 6 == 0
        rev = rng.uniform(15.9, 16.3) if low else rng.uniform(11.5, 15.6)
        t = make_tle(10000 + i, 2026, rng.uniform(340, 355), rng.choice([98.7, 51.6, 82.5, rng.uniform(1, 178)]), rng.uniform(0, 360), rng.uniform(0, 0.005 if low else 0.02),
                     rng.uniform(0, 360), rng.uniform(0, 360), rev, rng.uniform(-1e-4, 5e-4))
        tles.append(t)
        named.append(f"SAT {i}\n" + "\n".join(t) if i % 2 else "\n".join(t))
    minutes = [-1500, -30.5, 0, 17.25, 100, 1440, 4320]
    out = {}
    for x in orbit_cli("state", *minutes, text="\n".join(named)).splitlines():
        a, b, *r = x.split()
        out[int(a), float(b)] = None if r == ["error"] else tuple(map(float, r))
    e, errors, simple, differ = 0.0, 0, 0, 0
    for t in tles:
        el = ob.parse_tle(*t)
        p = ob.Sgp4(el)
        simple += p.isimp
        for m in minutes:
            try:
                r, v = p.propagate(m)
            except ob.OrbitError:
                errors += 1
                differ += out[el.catnr, m] is not None
                continue
            differ += out[el.catnr, m] is None
            if out[el.catnr, m]:
                e = max(e, *(abs(a - b) for a, b in zip(out[el.catnr, m], (*r, *v))))
    check(e < 1e-6 and not differ and simple > 3, f"SGP4: 60 random satellites ({simple} with a low perigee, {errors} states refused by both) at 7 times, largest difference {e:.1e} km")

    # texts with errors: only the good sets come out, with the same names
    now = ob.parse_tle(*tles[1]).epoch + 5 * 86400.0
    l1, l2 = tles[1]
    broken = [l1[:-1] + str((int(l1[-1]) + 1) % 10) + "\n" + l2, "NAME ONLY", l1 + "\n" + tles[2][1], tle_sum(l1[:20] + "x" + l1[21:]) + "\n" + l2, l1[:40] + "\n" + l2, l1,
              "1 11801U          80230.29629788  .01431103  00000-0  14311-1        13\n2 11801  46.7916 230.4354 7318036  47.4722  10.4117  2.28537848    13",
              "\n".join(make_tle(70000, 2026, 350, 63.4, 10, 0.7, 270, 0, 2.0, 0)), "2 \n1 \n2 ", "0 NAMED \"Q\"\r\n" + "\r\n".join(tles[3])]
    text = "\n".join(named[:12] + broken + named[12:])
    python_sats = []
    for el in ob.parse_tle_text(text):
        try:
            python_sats.append(ob.Satellite(el))
        except ob.OrbitError:
            pass
    worst = dict(t=0.0, az=0.0, el=0.0, tr=0.0)
    count = missing = 0
    for lat, lon, alt in ((40.4, -3.7, 650), (-33.9, 151.2, 20), (78.2, 15.6, 450), (0.0, -78.5, 2800), (52.0, 359.0, 0)):
        obs = ob.Observer(lat, lon, alt)
        ref = []
        for s in python_sats:
            try:
                ref += [(p, s) for p in ob.predict_passes(s, obs, now, 24, 10.0)]
            except ob.OrbitError:
                pass
        t0 = time.time()
        got = json.loads(orbit_cli("passes", lat, lon, alt, now, 24, 10, text=text))["passes"]
        took = time.time() - t0
        assert all(a["aos"] <= b["aos"] for a, b in zip(got, got[1:]))
        left = {}
        for p in got:
            left.setdefault((p["catnr"], p["name"]), []).append(p)
        for p, s in ref:
            mine = min(left.get((p.catnr, p.name), []), key=lambda x: abs(x["aos"] - p.aos), default=None)
            count += 1
            if mine is None or abs(mine["aos"] - p.aos) > 60:
                missing += 1
                continue
            left[p.catnr, p.name].remove(mine)
            worst["t"] = max(worst["t"], *(abs(mine[k] - getattr(p, k)) for k in ("aos", "los", "tca")))
            worst["el"] = max(worst["el"], abs(mine["max_el"] - p.max_el))
            worst["az"] = max(worst["az"], *(abs((mine[k] - getattr(p, k) + 180) % 360 - 180) for k in ("aos_az", "los_az")))
            for (t, az, el), (t2, az2, el2) in zip(mine["track"], ob.sky_track(s, obs, p.aos, p.los, 48), strict=True):
                near = np.cos(np.radians(el2))        # the azimuth says little near the zenith
                worst["tr"] = max(worst["tr"], abs(t - t2), abs(el - el2), abs((az - az2 + 180) % 360 - 180) * near)
        missing += sum(map(len, left.values()))
    check(count > 200 and not missing and worst["t"] < 1 and max(worst["el"], worst["az"], worst["tr"]) < 0.1,
          f"passes: {count} of {len(python_sats)} satellites from 5 places, broken sets among them, none missing; largest difference {worst['t']:.3f} s, elevation {worst['el']:.3f}, "
          f"azimuth {worst['az']:.3f}, track {worst['tr']:.3f} degrees; 24 h in {took:.2f} s")
    obs, e = ob.Observer(40.4, -3.7, 650), np.zeros(4)
    live = json.loads(orbit_cli("live", 40.4, -3.7, 650, now, text=text))["sats"]
    for m, s in zip(live, python_sats, strict=True):
        az, el, rng_, rr = s.look(obs, now)
        la, lo, al = s.subpoint(now)
        e = np.maximum(e, [max(abs((m["az"] - az + 180) % 360 - 180), abs(m["el"] - el)), abs(m["range_km"] - rng_), abs(m["range_rate"] - rr),
                           max(abs(m["lat"] - la), abs((m["lon"] - lo + 180) % 360 - 180), abs(m["alt_km"] - al))])
    check(e[0] < 1e-3 and e[1] < 1e-2 and e[2] < 1e-5 and e[3] < 6e-3, f"now: {len(live)} satellites, largest difference {e[0]:.4f} degrees, {e[1]:.4f} km, {e[2]:.1e} km/s, sub-satellite point {e[3]:.4f}")
    track = json.loads(orbit_cli("track", 10001, now, now + 6000, 20, text=text))["track"]
    ref = ob.Satellite(ob.parse_tle(*tles[1])).ground_track(now, now + 6000, 20)
    e = max(max(abs(a[0] - b[0]), abs(a[1] - b[1]), abs((a[2] - b[2] + 180) % 360 - 180)) for a, b in zip(track, ref, strict=True))
    check(e < 0.06, f"ground track: {len(track)} points, largest difference {e:.4f}")
    cat = json.loads(orbit_cli("catalog"))["satellites"]
    check(all({k: g[k] for k in r} == r and g["status_text"] == catalog.STATUS_TEXT[r["status"]] for g, r in zip(cat, catalog.SATELLITES, strict=True)), f"catalogue: the {len(cat)} satellites are equal")
    out = [json.loads(orbit_cli("passes", *a, text=t)) for a, t in (((95, 0, 0, now, 24, 0), text), ((40, 0, 0, now, 24, 0), "\0garbage\n1 \n2 \n" * 50), ((40, 0, 0, now, -5, 0), text))]
    check("error" in out[0] and all(o["passes"] == [] for o in out), "impossible position, garbage and an empty window: no passes")


# ---------------------------------------------------------------- images

def same(a, b, text, *, limit=2, psnr=45.0, extra=""):
    """Same size and nearly the same pixels."""
    n = min(len(a), len(b))
    d = np.abs(a[:n].astype(int) - b[:n].astype(int))
    p = sig.psnr(a, b)
    check(a.shape == b.shape and p >= psnr, f"{text}: {a.shape[1]}x{a.shape[0]}, against Python {p:.1f} dB, {np.mean(d <= limit) * 100:.2f} % within {limit}, largest {d.max(initial=0)}{extra}")


def sstv():
    for snr, doppler in ((30, 0), (18, 100), (14, 100)):
        img, audio = sig.sstv_audio("Robot36", 20 if doppler else None)         # with Doppler, a part of it
        sig.write_fm(IQ, audio, 24000, FS, 2500, CHANNEL - CENTER, snr=snr, bandwidth=16000, doppler=doppler, seed=snr)
        r, ref = Run("sstv", doppler=doppler, audio=True), python("sstv", doppler=doppler)
        a = r.final()[0]
        same(a, ref[0]["image"], f"Robot36, C/N {snr} dB in 16 kHz, Doppler {doppler} Hz/s", psnr=40 if snr > 20 else 30,
             extra=f"; against the picture {sig.psnr(a, img):.1f} dB, Python {sig.psnr(ref[0]['image'], img):.1f}; load {r.load:.3f}, {r.mem:.0f} MB")
        assert not r.wrong and len(r.done) == len(ref) == 1
    rows = [m for m in r.msgs if m["type"] == "rows"]
    s = r.states[18]
    check(abs(s["snr_db"] - 14) < 1.5 and s["locked"] and 0.4 < s["progress"] < 0.7 and len(rows) <= 4 * 21, f"state: {json.dumps(s)[:330]}; {len(rows)} messages of rows in 20 s")
    level, tone = np.sqrt(np.mean(r.audio ** 2)), np.abs(np.fft.rfft(r.audio[:8000]))
    check(abs(len(r.audio) / 8000 - os.path.getsize(IQ) / 2 / FS) < 0.1 and 0.05 < level < 0.7 and np.abs(r.audio).max() <= 1 and 1890 < tone.argmax() < 1910,
          f"audio: {len(r.audio) / 8000:.1f} s at 8 kHz, level {level:.2f}, leader at {tone.argmax()} Hz")
    other = Run("sstv", doppler=100, block="1000,77777,3,51200")
    check(other.text == r.text, "blocks of 3 to 77777 samples: the messages are identical")


def modes():
    fs = 256_000                                    # fewer samples
    for name in ("PD50", "MartinM2", "ScottieS2", "Robot72", "PD120", "ScottieS1", "MartinM1", "PD90", "PD180"):
        long = name in ("PD90", "PD180", "MartinM1", "ScottieS1", "PD120")
        img, audio = sig.sstv_audio(name, 30 if long else None)          # the long ones are cut
        sig.write_fm(IQ, audio, 24000, fs, 2500, CHANNEL - CENTER, snr=20, bandwidth=16000)
        r, ref = Run("sstv", fs=fs), python("sstv", fs=fs)
        a = r.final("SSTV " + name)[0]
        assert not r.wrong and r.done[1]["complete"] == ref[0]["complete"] == (not long)
        same(a, ref[0]["image"], f"{name}{', the first 30 s' if long else ''}", psnr=38, extra=f"; against the picture {sig.psnr(a, img):.1f} dB, Python {sig.psnr(ref[0]['image'], img):.1f}")
    forced = Run("sstv", "sstv_mode=martin m1", fs=fs)
    check(forced.start[1]["extra"]["forced"] and forced.start[1]["title"] == "SSTV MartinM1", "forced mode")


def apt():
    for lines, fs, snr, doppler in ((44, FS, 25, 100), (44, FS, 9, 100), (150, 256_000, 15, 0)):
        a, b = synth.apt_test_images(lines)
        sig.write_fm(IQ, synth.apt_encode(a, b), 20800, fs, 17000, CHANNEL - CENTER, snr=snr, bandwidth=40000, doppler=doppler)
        r, ref = Run("apt", fs=fs, doppler=doppler, audio=True), python("apt", fs=fs, doppler=doppler)[0]
        got, name = r.final("APT A+B")[0], f"APT of {lines} lines, C/N {snr} dB in 40 kHz, Doppler {doppler} Hz/s"
        off = max(range(4), key=lambda k: sig.psnr(got[k:, :909, 0], a))       # the encoder adds two lines before
        same(got[..., 0], ref["image"][..., 0], name, psnr=40 if snr > 10 else 27,
             extra=f"; correlation with the picture {np.corrcoef(got[off:off + lines - 4, :909, 0].ravel(), a[:len(got[off:off + lines - 4])].ravel())[0, 1]:.4f}; load {r.load:.3f}, {r.mem:.0f} MB")
        same(r.final("APT false")[0], ref["extra"]["colour"], "  false colour", psnr=36 if snr > 10 else 24)
        done = [m for m in r.done.values() if m["title"] == "APT A+B"][0]["extra"]
        tel = ref["meta"]["telemetry"]
        check(not r.wrong and done["calibration"] == ref["meta"]["calibration"] and (lines < 140 or (done["channel_a"] == tel["channel"] == 2 and np.allclose(done["wedges"], tel["wedges"], atol=1.5))),
              f"  levels from {done['calibration']}, channel {done['channel_a']}")
    check(Run("apt", fs=fs, block="999,30000").text == r.text and abs(len(r.audio) / 8000 - 76) < 0.2, "another size of block: the messages are identical")
    again = Run("apt", "again:30.2", fs=fs)
    got2 = again.final("APT A+B")
    check(len(got2) == 1 and len(got2[0]) >= 140 and not again.wrong, f"configure() in the middle of a pass: one image of {len(got2[0]) if got2 else 0} lines")
    a, b = synth.apt_test_images(60)
    sig.write_fm(IQ, synth.apt_encode(a, b), 20800, fs, 17000, CHANNEL - CENTER, snr=15, tail=15)
    r, ref = Run("apt", fs=fs), python("apt", fs=fs)[0]
    same(r.final("APT A+B")[0][..., 0], ref["image"][..., 0], "the signal is lost", psnr=38)
    check(not r.done[1]["complete"] and not r.states[-1]["locked"], "  closed as incomplete, without waiting for finish")


def scene(stripes, apids=(64, 65, 66)):
    import lrpt_synth as S
    return {a: S.test_image(stripes, i + 1, i) for i, a in enumerate(apids)}


def lrpt_case(stripes, name, *, opts=(), signal=None, py=None, least=1.0, reference=True, images=None):
    import lrpt_synth as S
    from websdr.apps.sat.lrpt import LrptDecoder, composite
    signal = dict(signal or {})
    images = images or scene(stripes)
    seconds = sig.write_lrpt(IQ, images, FS, CHANNEL - CENTER, **signal)
    r = Run("lrpt", *opts, doppler=signal.get("doppler", 0))
    text = f"{name}: "
    if py is not None:                              # LrptDecoder itself, without the plug-in, for its state
        dec, b, ph = LrptDecoder(FS, **py), FS // 20, 0.0
        for i in range(0, os.path.getsize(IQ) // 2, b):
            x = sig.read(IQ, i, b)
            t = np.arange(i, i + len(x)) / FS
            p = ph + 2 * np.pi / FS * np.cumsum(CHANNEL - CENTER + sig.followed(t, signal.get("doppler", 0)))
            ph = p[-1] % (2 * np.pi)
            dec.feed((x * np.exp(-1j * p)).astype(np.complex64))
        dec.flush()
        st, theirs = dec.status(), dec.images()
        text += f"Python {st['frames_ok']} frames, {st['frames_bad']} bad; "
    live = [m for m in r.done.values() if m["title"].startswith("Meteor LRPT RGB")]
    if not live:
        check(False, text + "nothing decoded")
        return r
    x = live[0]["extra"]
    mine = {int(m["title"].split()[-1]): r.images[i][..., 0] for i, m in r.done.items() if "APID" in m["title"]}
    right = []
    for a, im in mine.items():
        ref = S.reference_image(images[a]) if reference else None
        n = min(len(im), 8 * stripes)
        d = np.abs(im[:n].astype(int) - ref[:n].astype(int)).max(axis=1) <= 1
        right.append(d.sum() / (8 * stripes))
    ok = sorted(mine) == sorted(images) and min(right) >= least and not r.wrong
    text += f"C++ {x['frames_ok']} frames, {x['frames_bad']} bad, {x['rs_corrected']} bytes corrected; rows equal to the lossless image {min(right) * 100:.1f} %"
    if py is not None:
        both = [np.mean([np.abs(mine[a][y].astype(int) - theirs[a][y].astype(int)).max() <= 1 for y in range(min(len(mine[a]), len(theirs[a])))]) for a in mine if a in theirs]
        text += f", to Python {min(both) * 100:.1f} %"
        ok = ok and x["frames_ok"] >= st["frames_ok"] - 1 and (least < 1 or min(both) == 1)
        rgb = r.final("Meteor LRPT RGB")[0]
        if least == 1.0 and py is not None and tuple(x["rgb"]) == (66, 65, 64):
            raw = composite(theirs, 66, 65, 64, equalize=False)
            ok = ok and np.abs(r.live()[0].astype(int) - raw.astype(int)).max() <= 1
            # a pixel that rounds the other way goes to the next step of the equaliser, that can be several levels away
            d = np.abs(rgb.astype(int) - composite(theirs, 66, 65, 64).astype(int))
            ok = ok and np.mean(d > 1) < 0.01 and d.max() < 24
            text += f", equalised colour image {np.mean(d <= 1) * 100:.2f} % (largest {d.max()})"
    check(ok, text + f"; {seconds:.1f} s, load {r.load:.3f}, {r.mem:.0f} MB")
    return r


def lrpt():
    r = lrpt_case(6, "OQPSK NRZ-M, Es/N0 10 dB, Doppler 80 Hz/s, 20 ppm", signal=dict(snr=10, doppler=80, ppm=20), py={})
    s = r.states[-1]
    check(s["modulation"] == "oqpsk" and s["diff"] == "nrzm" and abs(s["snr_db"] - 10) < 1 and s["apids"] == [64, 65, 66] and s["onboard_ms"], f"state: {json.dumps(s)[:620]}")
    check(Run("lrpt", doppler=80, block="1000,200001,17").text == r.text, "blocks of 17 to 200001 samples: the messages are identical")
    lrpt_case(4, "QPSK, Es/N0 5 dB, carrier error 3 kHz", signal=dict(snr=5, oqpsk=False, diff=False, cfo=3000), py={})
    lrpt_case(6, "OQPSK NRZ-M, Es/N0 2.5 dB, Doppler 80 Hz/s", signal=dict(snr=2.5, doppler=80, seed=4), py={}, least=0.7)


def lrpt2():
    lrpt_case(4, "OQPSK, differential per rail, Es/N0 8 dB", signal=dict(snr=8, diff="symbol"), py={})
    lrpt_case(3, "QPSK turned and with I and Q swapped", signal=dict(snr=9, oqpsk=False, diff=False, rotate=1, swap=True), opts=("lrpt_modulation=qpsk", "lrpt_diff=none"))
    lrpt_case(3, "OQPSK turned and with I and Q swapped", signal=dict(snr=9, diff=False, rotate=3, swap=True), opts=("lrpt_modulation=oqpsk", "lrpt_diff=none"))
    lrpt_case(8, "1.5 s of noise before and a hole of 0.6 s", signal=dict(snr=9, lead=1.5, gap=(5.0, 0.6)), least=0.6)
    r = lrpt_case(3, "APIDs 64, 65 and 68", signal=dict(snr=9, slots={64: 0, 65: 1, 68: 2}), images=scene(3, (64, 65, 68)))
    check([m["extra"]["rgb"] for m in r.done.values() if m["title"].startswith("Meteor LRPT RGB")] == [[68, 65, 64]], "  68 takes the place of 66 in the colour image")
    r = Run("lrpt", "again:2.5", "lrpt_apids=0")
    check(len(r.final()) == 1 and not r.wrong and len(r.final()[0]) == 24, "configure() in the middle of a pass: one image; lrpt_apids=0: only the colour one")


# ---------------------------------------------------------------- what is not a signal

def robust():
    rng = np.random.default_rng(3)
    n = 12 * FS
    for name in ("noise", "random bytes", "silence", "full scale", "bursts"):
        if name == "noise":
            x = np.clip(np.round(rng.standard_normal(2 * n, np.float32) * 12 + 127.5), 0, 255).astype(np.uint8)
        elif name == "random bytes":
            x = rng.integers(0, 256, 2 * n, np.uint8)
        elif name == "silence":
            x = np.full(2 * n, 127, np.uint8)
        elif name == "full scale":
            x = np.repeat(rng.integers(0, 2, 2 * n // 64 + 1, np.uint8) * 255, 64)[:2 * n]
        else:
            x = np.where(np.repeat(rng.integers(0, 2, n // 5000 + 1), 10000)[:2 * n] == 1, rng.integers(0, 256, 2 * n), 127).astype(np.uint8)
        x.tofile(IQ)
        out = {m: Run(m) for m in ("apt", "sstv", "lrpt")}
        check(not any(r.final() or r.wrong for r in out.values()) and all(len(r.states) >= 12 for r in out.values()),
              f"{name}: no images; load {', '.join(f'{m} {r.load:.3f}' for m, r in out.items())}; {max(r.mem for r in out.values()):.0f} MB")
    r = Run("lrpt", center=CENTER - 400_000)
    check("outside" in r.states[0]["text"] and not r.states[0]["locked"], "channel out of the capture: it is said in the state")
    codes = [subprocess.run([str(BIN / "sat_cli"), str(IQ), str(FS), str(CENTER), "99999", o], capture_output=True).returncode for o in
             ("mode=x", "channel_hz=nan", "doppler_hz=1e9", "sstv_mode=foo", "lrpt_diff=1", "lrpt_symbol_rate=1", "finish=0", "other=1", "channel_hz=")]
    check(codes == [4] * 9, "bad settings are rejected")
    for m, w in (("sstv", lambda: sig.write_fm(IQ, sig.sstv_audio("Robot36", 8)[1], 24000, FS, 2500, CHANNEL - CENTER, bandwidth=16000)),
                 ("apt", lambda: sig.write_fm(IQ, synth.apt_encode(*synth.apt_test_images(30)), 20800, FS, 17000, CHANNEL - CENTER)),
                 ("lrpt", lambda: sig.write_lrpt(IQ, scene(6), FS, CHANNEL - CENTER, gap=(1.5, 0.3)))):
        w()
        r = Run(m, "again:3", checked=True, block="70000,33")
        check(len(r.done) > 0 and not r.wrong, f"{m} with checked indexes: {len(r.done)} images, {len(r.msgs)} messages")
        x = np.fromfile(IQ, np.uint8)               # the same signal, broken
        size = min(4 * FS, len(x) // 3)             # samples of a piece
        pieces = [p for a in rng.integers(0, len(x) // 2 - size, 6) for p in (x[2 * a:2 * a + 2 * size], rng.integers(0, 256, FS // 2, np.uint8))]
        np.concatenate(pieces).tofile(IQ)
        r = Run(m, checked=True)
        check(not r.wrong, f"  its pieces in disorder: {len(r.done)} images, {len(r.msgs)} messages")


t0 = time.time()
{"orbit": orbits, "sstv": sstv, "modes": modes, "apt": apt, "lrpt": lrpt, "lrpt2": lrpt2, "robust": robust}[PART]()
print(f"---- {PART}: {time.time() - t0:.0f} s", flush=True)
sys.exit(bad > 0)
