"""Compares the C++ LoRa decoder with the Python original on synthetic signals.

    <web-sdr>/.venv/bin/python native/tests/compare_lora.py <web-sdr> <lora_cli> [part ...]       (<lora_cli>_checked: build with checked indexes)

Parts: coding, parsers, levels1, levels2, rates, channels, debug, noise, fhss, fhss_rates.  All of them by default, one after another; test_lora.sh runs them at the same time.
"""
import json
import math
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.lora import crypto, debug, dsp, gateway, lorawan, meshtastic, phy, synth  # noqa: E402

CLI, CHECKED = sys.argv[2], sys.argv[2] + "_checked"
tmp = tempfile.TemporaryDirectory()
IQ = Path(tmp.name) / "iq"
FC = 868.1e6
bad = 0


def check(ok, text):
    global bad
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {text}", flush=True)


def cli(*args, exe=CLI, lines=None):
    return subprocess.run([exe, *map(str, args)], check=True, capture_output=True, text=True, input=None if lines is None else "\n".join(lines) + "\n").stdout.splitlines()


def run(x, fs, center, *args, block=51200, exe=CLI):
    """-> packets, states, load"""
    if x is not None:
        x.astype(np.complex64).tofile(IQ)
    out = cli(IQ, fs, int(center), block, *args, exe=exe)
    msgs = [json.loads(m) for m in out[:-1]]
    return [m for m in msgs if m["type"] == "packet"], [m for m in msgs if m["type"] == "state"], float(out[-1].split()[1])


def noise(n, power, seed):
    r = np.random.default_rng(seed)
    return ((r.standard_normal(n, np.float32) + 1j * r.standard_normal(n, np.float32)) * np.float32(math.sqrt(power / 2))).astype(np.complex64)


def signal(frames, seconds, fs, center, bw=125000, amp=0.05, seed=1):
    """frames: (start s, frequency, SF, payload, SNR in bw, carrier error, options of modulate).  amp: amplitude of a frame of 0 dB.
    The symbol clock has the same relative error as the carrier; inverted=True: conjugated, as a gateway transmits."""
    x = noise(int(seconds * fs), amp ** 2 * fs / bw, seed)
    for t0, f, sf, pl, snr, cfo, opt in frames:
        opt = dict(opt)
        inv = opt.pop("inverted", False)
        s = synth.modulate(pl, sf, bw, fs, cfo=-cfo if inv else cfo, sfo_ppm=cfo / f * 1e6 or 1e-9, **opt) * np.float32(amp * 10 ** (snr / 20))
        s = np.conj(s) if inv else s
        a = int(t0 * fs)
        s = s[:len(x) - a]
        x[a:a + len(s)] += s * np.exp(2j * np.pi * ((f - center) * np.arange(len(s)) / fs)).astype(np.complex64)
    return x


def detector(x, fs, center, freq=FC, bw=125000, sfs=range(7, 13), step=None):
    """The receiver of web-sdr for one channel."""
    chf = dsp.ChannelFilter(fs, freq - center, bw, 2)
    det = dsp.Detector(bw, float(chf.fs_out), sfs, freq_hz=freq, t0=1e9)
    step = step or int(fs) // 20
    return [e for i in range(0, len(x), step) for e in det.process(chf.process(x[i:i + step]))]


def good_py(evs):
    return [e for e in evs if (e["decoded"] or {}).get("crc_ok")]


def good(pk):
    return [p for p in pk if p["crc_ok"]]


# ---------------------------------------------------------------------------------------------- AES, coding, plans
def coding():
    m = "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710"
    k, k256 = "2b7e151628aed2a6abf7158809cf4f3c", "603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4"
    pt, seq = "00112233445566778899aabbccddeeff", "".join(f"{i:02x}" for i in range(32))
    vectors = [  # FIPS-197 appendices B and C, SP 800-38A F.1 and F.5, RFC 4493
        ("ecb", k, "-", "3243f6a8885a308d313198a2e0370734", "3925841d02dc09fbdc118597196a0b32"),
        ("ecb", seq[:32], "-", pt, "69c4e0d86a7b0430d8cdb78070b4c55a"), ("ecb", seq[:48], "-", pt, "dda97ca4864cdfe06eaf70a0ec0d7191"),
        ("ecb", seq, "-", pt, "8ea2b7ca516745bfeafc49904b496089"),
        ("ecb", k, "-", m[:64], "3ad77bb40d7a3660a89ecaf32466ef97f5d3d58503b9699de785895a96fdbaaf"),
        ("ctr", k, "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", m, "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff"
         "5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee"),
        ("ctr", k256, "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", m[:32], "601ec313775789a5b7a7f504bbf3d228"),
        ("cmac", k, "-", "-", "bb1d6929e95937287fa37d129b756746"), ("cmac", k, "-", m[:32], "070a16b46b4d4144f79bdd9dd04a287c"),
        ("cmac", k, "-", m[:80], "dfa66747de9ae63030ca32611497c827"), ("cmac", k, "-", m, "51f0bebf7e3b9d92fc49741779363cfe")]
    check([v[4] for v in vectors] == cli("aes", exe=CHECKED, lines=[" ".join(v[:4]) for v in vectors]), f"AES: {len(vectors)} published vectors")
    rng = np.random.default_rng(1)
    lines, ref = [], []
    for i in range(600):
        key, iv, data = rng.bytes((16, 24, 32)[i % 3]), rng.bytes(12) + b"\xff\xff\xff" + rng.bytes(1), rng.bytes(int(rng.integers(1, 200)))
        op = ("cmac", "ctr", "ecb")[i // 3 % 3]
        data = data[:len(data) // 16 * 16] or bytes(16) if op == "ecb" else data
        lines.append(f"{op} {key.hex()} {iv.hex()} {data.hex()}")
        ref.append((crypto.aes_cmac(key, data) if op == "cmac" else crypto.aes_ctr(key, iv, data) if op == "ctr" else crypto.aes_ecb(key, data)).hex())
    check(ref == cli("aes", exe=CHECKED, lines=lines), f"AES: {len(lines)} random CMAC, CTR and ECB of 128, 192 and 256 bits")

    lines, ref, valid = [], [], 0
    for i in range(12000):
        sf, cr, crc, ldro, explicit = 7 + i % 6, 1 + i // 6 % 4, i % 5 > 0, bool(rng.integers(2)), i % 4 > 0
        pl = rng.bytes(int(rng.integers(1, 256 if i % 7 == 0 else 40)))
        s = phy.encode_symbols(pl, sf, 125000, cr, crc, explicit, ldro) if i % 8 else list(rng.integers(0, 1 << sf, int(rng.integers(1, 60))))
        for _ in range(int(rng.integers(0, 4)) if i % 3 else 0):                                # symbols one bin away, wrong bits, noise
            j = int(rng.integers(len(s)))
            s[j] = [s[j] ^ (1 << int(rng.integers(sf))), (s[j] + 1) % (1 << sf), int(rng.integers(1 << sf))][int(rng.integers(3))]
        s = s[:int(rng.integers(1, len(s) + 1))] if i % 11 == 0 else s
        imp = None if explicit else {"length": len(pl), "cr": cr, "crc": crc}
        lines.append(f"{sf} {int(ldro)} {'-' if explicit else f'{len(pl)},{cr},{int(crc)}'} {','.join(map(str, s))}")
        d = phy.decode_packet(s, sf, 125000, ldro, imp)
        ref.append(d and {k: d[k] for k in ("header_ok", "length", "cr", "crc_present", "truncated", "crc_ok", "corrected", "uncorrectable", "n_symbols", "payload_hex")})
        valid += bool(d and d["crc_ok"])
    got = [json.loads(v) for v in cli("symbols", exe=CHECKED, lines=lines)]
    wrong = [(g, r) for g, r in zip(got, ref, strict=True) if g != r]
    check(not wrong, f"symbols to bytes: {len(lines)} blocks of every SF and rate, with errors ({valid} with a right CRC), {len(wrong)} different {wrong[:1] or ''}")
    ref = [f"{g['id']}|{g['name']}|" + "".join(f"{f} " for f in g["channels"]) for g in gateway.groups()]
    check(ref == cli("plans"), f"{len(ref)} channel plans")


# ---------------------------------------------------------------------------------------------- LoRaWAN and Meshtastic
def same(a, b, path=""):
    """Differences between parsed frames; numbers with a relative error of 1e-6."""
    if isinstance(a, dict) and isinstance(b, dict):
        return [d for k in {**a, **b} for d in same(a.get(k, "missing"), b.get(k, "missing"), f"{path}.{k}")]
    if isinstance(a, list) and isinstance(b, list) and len(a) == len(b):
        return [d for i, (x, y) in enumerate(zip(a, b)) for d in same(x, y, f"{path}.{i}")]
    if isinstance(a, (int, float)) and isinstance(b, (int, float)) and not isinstance(a, bool) and not isinstance(b, bool):
        return [] if abs(a - b) <= 1.1e-6 + 1e-6 * abs(b) else [(path, a, b)]
    return [] if type(a) is type(b) and a == b else [(path, a, b)]


def parsers():
    rng = np.random.default_rng(2)
    # LoRaWAN: sessions of two devices, one AppKey
    nwk, app, dev = synth.DEMO_NWKSKEY, synth.DEMO_APPSKEY, synth.DEMO_DEVADDR
    app_key, other = rng.bytes(16), rng.bytes(16)
    f_int, s_int, enc = rng.bytes(16), rng.bytes(16), rng.bytes(16)
    keys = lorawan.KeyStore()
    keys.set_session(dev, nwk, app)
    keys.set_session(0x01020304, nwk, app, f_nwk_s_int_key=f_int, s_nwk_s_int_key=s_int, nwk_s_enc_key=enc)
    keys.set_session(0xFC00ABCD, None, app)
    keys.add_app_key(other, "not this one")
    keys.add_app_key(app_key, "test")
    text = (f"# comment\n{dev:08X} {nwk.hex()} {app.hex()}\n0x01020304, {nwk.hex()}, {app.hex()}, {f_int.hex()}, {s_int.hex()}, {enc.hex()}  # 1.1\r\n\n"
            f"FC00ABCD - {app.hex()}\n{other.hex()} not this one\n{app_key.hex()} test")
    tracker, frames = lorawan.FCntTracker(), [bytes.fromhex("40F17DBE4900020001954378762B11FF0D")]
    addrs = [dev, 0x01020304, 0xFC00ABCD, 0x49BE7DF1, 0x9ABCDEF0, 0xC1234567, 0xE1234567, 0xF1234567, 0xF9234567, 0xFD234567, 0xFFFFFFFF]
    fcnt = 0
    for i in range(6000):
        if i % 6 == 0:
            frames.append(rng.bytes(int(rng.integers(1, 40))))                                  # anything
            continue
        if i % 6 == 1:                                                                          # plausible first byte
            frames.append(bytes([int(rng.integers(8)) << 5]) + rng.bytes(int(rng.choice([4, 11, 16, 22, 32, 50]))))
            continue
        mt = int(rng.choice([2, 2, 2, 3, 4, 5]))
        up, addr = mt in (2, 4), int(rng.choice(addrs))
        fcnt = [fcnt + 1, fcnt + int(rng.integers(5000)), fcnt, int(rng.integers(1 << 16))][int(rng.choice(4, p=[0.6, 0.2, 0.1, 0.1]))]
        fo = b""
        while rng.random() < 0.4 and len(fo) < 10:
            cid = int(rng.integers(1, 0x15))
            ln = (lorawan._MAC.get(cid, ("", 0, 0))[1 if up else 2] or 0)
            fo += (bytes([cid]) + rng.bytes(ln))[:15 - len(fo)]
        port, body = int(rng.choice([0, 1, 2, 200])), rng.bytes(int(rng.integers(0, 40))) if rng.random() < 0.7 else b"plain text"
        if port == 0:
            body = b"".join(bytes([c]) + rng.bytes(lorawan._MAC[c][1 if up else 2] or 0) for c in rng.integers(1, 0x14, 3))
        body = lorawan.decrypt_frm_payload((enc if addr == 0x01020304 else nwk) if port == 0 else app, body, addr, fcnt, up)
        msg = bytes([mt << 5]) + addr.to_bytes(4, "little") + bytes([int(rng.integers(16)) << 4 | len(fo)]) + (fcnt & 0xFFFF).to_bytes(2, "little") + fo
        msg += bytes([port]) + body if rng.random() < 0.9 else b""
        kind = rng.random()
        mic = lorawan.data_mic_11(f_int, s_int, msg + bytes(4), addr, fcnt, up, 0, 5, 0) if kind < 0.2 else rng.bytes(4) if kind < 0.3 else \
            lorawan.data_mic_10(nwk, msg + bytes(4), addr, fcnt, up)
        frames.append(msg + mic)
    for i in range(40):                                                                         # join: request, accept, data with the new keys
        euis, nonce, addr = rng.bytes(16), int(rng.integers(1 << 16)), int(rng.integers(1 << 25))
        req = b"\x00" + euis + nonce.to_bytes(2, "little")
        body = rng.bytes(6) + addr.to_bytes(4, "little") + bytes([int(rng.integers(128)), int(rng.integers(16))]) + (rng.bytes(16) if i % 2 else b"")
        plain = body + crypto.aes_cmac(app_key, b"\x20" + body)[:4]
        sess = lorawan.derive_session_keys(app_key, body[:3], body[3:6], nonce)
        data = b"\x40" + addr.to_bytes(4, "little") + b"\x00\x01\x00\x05" + lorawan.decrypt_frm_payload(sess["app_skey"], b"after the join", addr, 1, True)
        if i % 5:
            frames.append(req + crypto.aes_cmac(app_key, req)[:4])
        frames += [b"\x20" + b"".join(crypto.aes_decrypt(app_key, plain[k:k + 16]) for k in range(0, len(plain), 16)),
                   data + lorawan.data_mic_10(sess["nwk_skey"], data + bytes(4), addr, 1, True)]
    lines, ref = [], []
    for i, p in enumerate(frames):
        f, sf, bw = [(868.1e6, 7, 125000), (867.5e6, 12, 125000), (869.525e6, 9, 125000), (904.6e6, 8, 500000), (923.3e6, 10, 500000), (915.4e6, 7, 250000),
                     (433.375e6, 10, 125000), (865.4025e6, 8, 125000), (922.1e6, 7, 125000), (100e6, 7, 125000), (903.9e6, 10, 125000)][i % 11 if i > 0 else 0]
        lines.append(f"{f:.0f} {sf} {bw} {p.hex()}")
        r = lorawan.parse(p, keys=keys, tracker=tracker, freq_hz=f, sf=sf, bw=bw)
        if r:
            plan = r.pop("plans", [])
            for k in ("mhdr", "major", "app_eui", "devaddr_int", "fctrl_byte", "has_fport"):
                r.pop(k, None)
            if plan:
                r["plan"] = {k: plan[0][k] for k in ("plan", "name", "channel", "data_rate")}
        ref.append(r)
    got = [json.loads(v) for v in cli("lorawan", text, exe=CHECKED, lines=lines)]
    diff = [(p.hex(), d) for p, g, r in zip(frames, got, ref, strict=True) for d in [same(g, r)] if d]
    st = [r["mic_status"] for r in ref if r]
    check(not diff, f"LoRaWAN: {len(frames)} frames, {len(st)} valid, MIC {({k: st.count(k) for k in set(st)})}, {len(diff)} different {diff[:2] or ''}")
    joined = [g for g in got if g and g.get("frm_payload_ascii") == "after the join"]
    check(got[0]["devaddr"] == "49BE7DF1" and len(joined) >= 32, f"LoRaWAN: {len(joined)} sessions derived from a join")

    # Meshtastic
    own = [("Friends and family", "3q2+7w=="), ("private", "0x" + rng.bytes(16).hex()), ("k32", rng.bytes(32).hex()), ("open", "AA=="), ("second", "Ag=="), ("LongFast", "AQ==")]
    chans = [meshtastic.Channel(*c) for c in own]
    pb, frames = meshtastic.pb, []
    schemas = {3: meshtastic.S_POSITION, 4: meshtastic.S_USER, 5: meshtastic.S_ROUTING, 67: meshtastic.S_TELEMETRY, 70: meshtastic.S_ROUTEDISC,
               71: meshtastic.S_NEIGHBORINFO, 73: meshtastic.S_MAPREPORT}

    def fill(schema, sloppy):
        out = b""
        for fn, (_name, t) in schema.items():
            rep = isinstance(t, tuple) and t[0] == "rep"
            t = t[1] if rep else t
            for _ in range(int(rng.integers(0, 4)) if rep else int(rng.random() < 0.6)):
                n = int(rng.choice([0, 1, 5, 40, 43, 255, 70000, (1 << 32) - 1, (1 << 64) - 3]))
                if isinstance(t, tuple):
                    out += pb(fn, "bytes", fill(t[1], sloppy))
                elif t == "f32":
                    out += pb(fn, "float", float(rng.choice([0.0, 4.05, -17.25, 1013.2, 1e9, 1e-4, rng.normal()])))
                elif t in ("fx32", "sfx32"):
                    out += pb(fn, "fixed32", int(rng.integers(1 << 32)))
                elif t in ("str", "bytes"):
                    out += pb(fn, "bytes", rng.choice(["Node é €", "", "a \"b\" \\ \n", "\U0001F600"]).encode() if rng.random() < 0.8 else rng.bytes(6))
                elif rep and rng.random() < 0.5:
                    out += pb(fn, "bytes", b"".join(meshtastic.pb_varint(int(v)) for v in rng.integers(0, 300, 4)))
                else:
                    out += pb(fn, "varint", n)
        if sloppy:
            k = rng.random()
            out += pb(int(rng.integers(100, 200)), "varint" if k < 0.15 else "fixed32", 77) if k < 0.3 else \
                pb(150, "bytes", pb(3, "bytes", rng.bytes(5)) + pb(4, "varint", 9)) if k < 0.6 else rng.bytes(5)
        return out

    def add(data, i):
        c = chans[int(rng.integers(len(chans)))] if i % 3 else meshtastic.default_channels()[int(rng.integers(10))]
        frames.append(meshtastic.build_packet(int(rng.choice([0xFFFFFFFF, 0x12345678])), int(rng.integers(1 << 32)), int(rng.integers(1 << 32)), data, c.key, c.hash,
                                              hop_limit=int(rng.integers(8)), hop_start=int(rng.integers(8)), want_ack=bool(rng.integers(2)), relay=7)[:255])
    for i in range(5000):
        port = int(rng.choice([1, 3, 4, 5, 6, 67, 70, 71, 73, 8, 256, 999]))
        pl = rng.choice(["hello", "¡Qué tal! 👋", ""]).encode() if port == 1 and i % 4 else fill(schemas.get(port, meshtastic.S_USER), i % 4 == 0)
        data = pb(1, "varint", port) + pb(2, "bytes", pl)
        for fn in (3, 4, 5, 6, 7, 8, 9):
            if rng.random() < 0.1:
                data += pb(fn, "varint" if fn in (3, 9) else "fixed32", int(rng.integers(1, 100)))
        add(data, i)
    frames += [synth.demo_meshtastic(k, rng) for k in range(24)] + [rng.bytes(int(rng.integers(1, 80))) for _ in range(500)]
    for i in range(3000):                                                                       # right key, damaged protobuf
        c = chans[5]
        b = bytearray(pb(1, "varint", int(rng.choice(list(schemas)))) + pb(2, "bytes", fill(schemas[int(rng.choice(list(schemas)))], False)))
        b[int(rng.integers(len(b)))] ^= 1 << int(rng.integers(8))
        frames.append(meshtastic.build_packet(1, 2, i, bytes(b), c.key, c.hash)[:255])
    got = [json.loads(v) for v in cli("mesh", "\n".join(f"  {n}\t{p} " if n != "LongFast" else n for n, p in own) + "\n# end", exe=CHECKED, lines=[p.hex() for p in frames])]
    wild = [0]
    decode0 = meshtastic._Msg.value

    def value(wt, v, t):                                        # wrong wire type: the original raises any exception or returns the raw value
        want = 2 if isinstance(t, tuple) or t in ("str", "bytes") else 5 if t in ("f32", "fx32", "sfx32") else 0
        if wt != want and not (wt == 2 and (t in ("u32", "u64", "enum", "i32") or t in ("f32", "fx32") and len(v) % 4 == 0)):
            wild[0] = 1
        return decode0(wt, v, t)
    meshtastic._Msg.value = staticmethod(value)
    diff, n, dec, odd = [], 0, 0, 0
    for p, g in zip(frames, got, strict=True):
        wild[0] = 0
        try:
            r = meshtastic.parse(p, chans)
        except Exception:                                       # noqa: BLE001  the original gives up, the port must only survive
            odd += 1
            continue
        if wild[0]:
            odd += 1
            continue
        if r and r.get("data"):
            r["data"].pop("payload", None), r["data"].pop("payload_hex", None)
            g["data"].pop("payload", None) if g.get("data") else None
            dec += 1
        for q in (r, g):
            if q:
                q["status"] = q["status"].split("(s)")[0]
                if "error" in (e := (q.get("data") or {}).get("decoded") or {}):
                    e["error"] = e["error"].split(":")[0]
        r = json.loads(json.dumps(r, default=lambda b: b.hex()))
        n += 1
        if d := same(g, r):
            big = all(isinstance(b, int) and abs(b) >= 1 << 63 for _, _, b in d)
            shown = all(path.endswith((".text", ".fields")) for path, _, _ in d)                # Python knows more characters that cannot be printed
            if not big and not shown:
                diff.append((p.hex(), d))
    check(not diff and dec > 4000, f"Meshtastic: {n} frames, {dec} decrypted, {len(diff)} different {diff[:2] or ''} ({odd} with wrong types not compared)")
    for key, v in (("lorawan_keys", "123"), ("lorawan_keys", "26011BEF 00"), ("mesh_keys", "name !!"), ("sf", "13"), ("bw", "62500"), ("plan", "x"), ("sync", "123"),
                   ("channel_hz", "abc"), ("implicit", "0,1,1"), ("nothing", "1")):
        r = subprocess.run([CLI, "/dev/null", "1024000", "868e6", "1000", f"{key}={v}"], capture_output=True)
        if r.returncode != 4:
            check(False, f"{key}={v} was accepted")


# ---------------------------------------------------------------------------------------------- sensitivity
def levels(sfs):
    """Frames of random contents in noise, at 312.5 kS/s."""
    limit = {7: -5, 8: -8, 9: -10, 10: -13, 11: -16, 12: -18}                                   # what web-sdr guarantees
    fs, total = 312500, [0, 0]
    for sf in sfs:
        rng = np.random.default_rng(sf)
        ts, count = (1 << sf) / 125000, {7: 48, 8: 48, 9: 40, 10: 32, 11: 24, 12: 16}[sf]
        res = []
        for snr in (limit[sf] - 3, limit[sf] - 1.5, limit[sf], 0, 20):
            pls = [rng.bytes(12) for _ in range(count)]
            step = 52 * ts + 0.02
            frames = [(0.05 + step * i + rng.random() * 4 * ts, FC, sf, pl, snr, rng.uniform(-20e3, 20e3), {"cr": 1 + i % 4, "phase": rng.random() * 6}) for i, pl in enumerate(pls)]
            x = signal(frames, 0.1 + step * count + 8 * ts, fs, FC, seed=sf * 100 + int(snr))
            ref, (pk, _, load) = detector(x, fs, FC), run(x, fs, FC, block=15625)
            sent = {pl.hex(): f for pl, f in zip(pls, frames)}
            p, c = {e["decoded"]["payload_hex"]: e for e in good_py(ref)}, {q["payload"]: q for q in good(pk)}
            err = [abs(q["cfo_hz"] - sent[h][5]) for h, q in c.items() if h in sent]
            late = [abs(q["t"] - 1e9 - sent[h][0]) / ts for h, q in c.items() if h in sent and q["preamble"] == 8]
            true = 20 * math.log10(0.05) + snr
            lvl, lvlp = [q["rssi_db"] - true for q in c.values()] or [0], [q["rssi_dbfs"] - true for q in p.values()] or [0]
            off = [q["snr_db"] - snr for h, q in c.items()] or [0]
            offp = [q["snr_db"] - snr for q in p.values()] or [0]
            total[0] += len(c)
            total[1] += len(p)
            slack = 0 if snr >= 0 else count // 8                                              # they differ in which ones
            ok = len(c) >= len(p) - slack and set(c) <= set(sent) and len(good(pk)) == len(c) and all(q["sf"] == sf for q in c.values())
            ok &= max(err or [0]) < 0.6 * 125000 / (1 << sf) and max(late or [0]) < 0.5 and (snr < 0 or len(c) == count) and abs(np.median(off)) < 1 and abs(np.median(lvl)) < 1
            res.append(ok)
            print(f"{'    ' if ok else '  ! '} SF{sf} {snr:5.1f} dB: C++ {len(c):2}, Python {len(p):2} of {count}; carrier within {max(err or [0]):5.1f} Hz, start within "
                  f"{max(late or [0]):.2f} symbols, SNR {np.median(off):+.1f} dB off (Python {np.median(offp):+.1f}), level {np.median(lvl):+.1f} ({np.median(lvlp):+.1f}); "
                  f"others {len(pk) - len(good(pk))}, Python {len(ref) - len(good_py(ref))}", flush=True)
        check(all(res), f"SF{sf}, 125 kHz, all coding rates, carrier up to 20 kHz off")
    check(total[0] >= total[1] - 3, f"in total C++ {total[0]}, Python {total[1]} frames")


# ---------------------------------------------------------------------------------------------- bandwidths, rates, options
def rates():
    rng = np.random.default_rng(4)
    for bw in (125000, 250000, 500000):
        for fs in (1024000, 1920000, 2400000):
            center = FC - (170e3 if bw < 500000 else 130e3)
            frames, t = [], 0.03
            for i, sf in enumerate(range(7, 13)):
                for cr in ((1, 2, 3, 4) if sf < 11 else (1 + i % 4,)) if bw == 125000 else (1 + i % 4,):
                    pl = rng.bytes(int(rng.integers(4, 30)))
                    frames.append((t, FC, sf, pl, 0, rng.uniform(-20e3, 20e3), {"cr": cr, "sync_word": 0x12}))
                    t += phy.airtime_ms(sf, bw, len(pl), cr) / 1000 + 6 * (1 << sf) / bw
            x = signal(frames, t + 0.1, fs, center, bw)
            sent = sorted((f[2], f[6]["cr"], f[3].hex()) for f in frames)
            ref = sorted((e["sf"], e["decoded"]["cr"], e["decoded"]["payload_hex"]) for e in good_py(detector(x, fs, center, bw=bw)))
            pk, _, load = run(x, fs, center, f"channel_hz={FC:.0f}", f"bw={bw}")
            got = sorted((p["sf"], p["cr"], p["payload"]) for p in good(pk))
            air = all(abs(p["airtime_ms"] - phy.airtime_ms(p["sf"], bw, p["length"], p["cr"], p["preamble"])) < 0.01 and p["sync"] == 0x12 and p["bw"] == bw for p in good(pk))
            check(got == sent and air, f"{bw // 1000} kHz at {fs / 1e6} MS/s, SF7..12, 0 dB: C++ {len(got)}, Python {len(ref)} of {len(sent)}, load {100 * load:.1f} %")
    # other block sizes, checked build
    fs, center = 1024000, 868.3e6
    frames = [(0.1, FC, 7, b"one", 0, 3000, {}), (0.3, FC, 9, b"another one", -6, -9000, {"cr": 3}), (0.31, FC, 7, b"at the same time", 5, 500, {}), (0.8, FC, 11, b"slow", 0, 100, {})]
    x = signal(frames, 2.0, fs, center)
    x.tofile(IQ)

    def told(block, exe=CLI):
        msgs = [json.loads(m) for m in cli(IQ, fs, int(center), block, "plan=eu868", exe=exe)[:-1]]
        for m in msgs:                                          # LR-FHSS takes the whole block before LoRa: its noise may be newer
            m.get("fhss", {}).pop("noise_db", None)
        return msgs
    n = told(51200)
    ok = all(told(b, e) == n for b, e in ((1, CLI), (1000, CLI), (65537, CLI), (3000000, CLI), (997, CHECKED)))
    check(ok and len([m for m in n if m["type"] == "packet" and m["crc_ok"]]) == 4 and 2 <= sum(m["type"] == "state" for m in n) <= 3, "the same messages with blocks of 1 to 3000000 samples")
    # inverted IQ, sync word, implicit header, LDRO, one SF
    frames = [(0.1, FC, 8, b"up", 5, 2000, {}), (0.4, FC, 8, b"down", 5, 2000, {"inverted": True}), (0.7, FC, 12, b"down and slow, with a clock error" * 2, 0, 17000, {"inverted": True}),
              (4.2, FC, 9, b"other network", 5, 0, {"sync_word": 0x12})]
    x = signal(frames, 5.0, fs, center)
    for args, want in ((["iq_inverted=0"], [0, 3]), (["iq_inverted=1"], [1, 2]), (["iq_inverted=both"], [0, 1, 2, 3]), (["sync=12"], [3]), (["sync=0x34"], [0]), (["sf=9"], [3])):
        pk = run(x, fs, center, f"channel_hz={FC:.0f}", *args, exe=CHECKED)[0]
        ok = sorted(p["payload"] for p in good(pk)) == sorted(frames[i][3].hex() for i in want) and all(
            abs(p["cfo_hz"] - f[5]) < 60 and p["iq_inverted"] == f[6].get("inverted", False) for p in good(pk) for f in frames if f[3].hex() == p["payload"])
        check(ok, f"{args[0]}: {[bytes.fromhex(p['payload']).decode()[:13] for p in good(pk)]}")
    x = signal([(0.1, FC, 9, b"no header here", 8, 1000, {"explicit": False, "cr": 2})], 0.8, fs, center)
    pk = run(x, fs, center, f"channel_hz={FC:.0f}", "implicit=14,2,1")[0]
    check([p["text"] for p in good(pk)] == ["no header here"], "implicit header")
    x = signal([(0.1, FC, 9, b"optimised by force", 8, 1000, {"ldro": True})], 0.8, fs, center)
    check([p["text"] for p in good(run(x, fs, center, f"channel_hz={FC:.0f}", "ldro=1")[0])] == ["optimised by force"], "forced low data rate optimisation")
    x = signal([(0.1, FC, 10, b"long payload " * 19, 0, -21000, {"cr": 4}), (6.0, FC, 7, b"after a long preamble", 3, 0, {"preamble": 1500})], 8, fs, center)
    pk = good(run(x, fs, center, f"channel_hz={FC:.0f}", exe=CHECKED)[0])
    check(len(pk) == 2 and abs(pk[1]["preamble"] - 1500) <= 1 and abs(pk[1]["t"] - 1e9 - 6) < 0.002, f"247 bytes with a clock error of 24 ppm; preamble of {pk[-1]['preamble']} symbols")


# ---------------------------------------------------------------------------------------------- many channels
def channels():
    f = gateway.groups()[0]["channels"]
    center, fs = gateway.tuning(f, 125000, (1024000, 1920000, 2400000))

    def both(frames, seconds, name, direction="up", exact=True, seed=1):
        x = signal(frames, seconds, fs, center, seed=seed)
        g = gateway.Gateway(fs, center, f, direction=direction)
        ref = [e for i in range(0, len(x), fs // 20) for e in g.process(x[i:i + fs // 20])]
        pk, st, load = run(x, fs, center, "plan=EU868", f"iq_inverted={({'up': '0', 'down': '1', 'both': 'both'})[direction]}")
        key = sorted((fr[1], fr[2], fr[3].hex()) for fr in frames)
        c, p = sorted((q["freq_hz"], q["sf"], q["payload"]) for q in good(pk)), sorted((e["freq_hz"], e["sf"], e["decoded"]["payload_hex"]) for e in good_py(ref))
        ghosts = len(pk) - len(good(pk))
        check((c == key and not ghosts) if exact else (len(set(c) & set(key)) >= len(set(p) & set(key)) - 2 and set(c) <= set(key)),
              f"{name}: C++ {len(c)}, Python {len(p)} of {len(key)}; without CRC: C++ {ghosts}, Python {len(ref) - len(good_py(ref))}; load {100 * load:.1f} %")
        return pk, st
    fr = [(0.1 + 0.01 * i, f[i], 7 + i % 4, b"channel %d" % i, 8, 1500, {}) for i in range(8)]
    pk, st = both(fr + [(0.12, f[0], 10, b"same channel, slower", 8, -900, {}), (0.6, f[0], 7, b"and again", 8, 0, {})], 1.3, "8 channels at once, two SFs in one")
    check(len(st[-1]["channels"]) == 8 and all(c["in_span"] and c["packets"] for c in st[-1]["channels"]) and st[-1]["counters"]["crc_ok"] == 10, "their state")
    both([(0.1 + 0.02 * i, f[i % 8], 7 + i % 6, b"weak node %d" % i, (-5, -8, -10, -13, -16, -18)[i % 6], 4000 - 1000 * i, {}) for i in range(8)], 2.2, "8 frames below the noise")
    both([(0.1, f[2], 7, b"very close " * 4, 45, 700, {}), (0.5, f[5], 9, b"very close too", 45, -5000, {})], 1.3, "strong frames without ghosts", "both")
    both([(0.1, f[1], 8, b"up", 5, 0, {}), (0.3, f[1], 8, b"down", 5, 0, {"inverted": True})], 0.8, "both directions", "both")
    rng = np.random.default_rng(9)
    busy, taken = [], {}
    for i in range(110):                                        # traffic at random, only what overlaps in the same channel and SF is avoided
        sf, ch = int(rng.choice(6, p=[0.35, 0.2, 0.15, 0.14, 0.1, 0.06])) + 7, int(rng.integers(8))
        pl = rng.bytes(int(rng.integers(8, 24)))
        cr = int(rng.integers(1, 5))
        t0, air = rng.uniform(0.05, 6.5), phy.airtime_ms(sf, 125000, len(pl), cr) / 1000
        if t0 + air > 9.5 or any(t0 < b + 0.02 and a < t0 + air + 0.02 for a, b in taken.get((sf, ch), [])):
            continue
        taken.setdefault((sf, ch), []).append((t0, t0 + air))
        busy.append((t0, f[ch], sf, pl, rng.uniform(-3, 12), rng.uniform(-15e3, 15e3), {"cr": cr}))
    both(busy, 10, "random traffic with collisions between SFs", exact=False)
    # part of the plan out of the capture
    x = signal([(0.1, 868.3e6, 7, b"inside", 5, 0, {})], 0.6, 1024000, 868.3e6)
    pk, st, _ = run(x, 1024000, 868.3e6, "plan=eu868")
    check(len(pk) == 1 and st[-1]["out_of_span"] and [c["in_span"] for c in st[-1]["channels"]] == [False] * 4 + [True] * 4, "plan partly outside the capture")
    pk, st, _ = run(x, 1024000, 868.3e6, "channel_hz=869525000")
    check(not pk and st and st[-1]["out_of_span"], "channel outside the capture")
    # the demo traffic of web-sdr, with keys
    demo, fs1, secs = synth.LoraDemo(), 1920000, 9
    x = noise(secs * fs1, 0.004 ** 2, 3)
    for a in range(0, len(x), fs1):
        y = demo.render(867.8e6, fs1, np.arange(a, a + fs1))
        x[a:a + fs1] += 0 if y is None else y
    keys = f"{synth.DEMO_DEVADDR:08X} {synth.DEMO_NWKSKEY.hex()} {synth.DEMO_APPSKEY.hex()}"
    pk = run(x, fs1, 867.8e6, "plan=eu868", f"lorawan_keys={keys}", exe=CHECKED)[0]
    want = {demo.packet(c, k)[4].hex() for c in (0, 1, 2, 3, 5) for k in range(8) if (q := demo.packet(c, k))[0] + q[1].duration < secs - 0.1}
    text = [p["summary"] for p in pk if "MIC ok" in p["summary"]]
    check(want == {p["payload"] for p in good(pk)} and len(text) >= 3, f"demo of web-sdr: {len(want)} frames, {len(text)} decrypted, e.g. {text[0] if text else ''}")
    x = noise(8 * 1024000, 0.004 ** 2, 3)
    x += demo.render(869.4e6, 1024000, np.arange(len(x)))
    pk = run(x, 1024000, 869.4e6, "channel_hz=869525000", "bw=250000", "sf=11")[0]
    check(len(pk) == 1 and pk[0]["network"] == "meshtastic" and pk[0]["text"] == "Hello mesh #0 from ALPH", f"Meshtastic LongFast: {[p['summary'] for p in pk]}")


# ---------------------------------------------------------------------------------------------- noise and nonsense
def noise_part():
    fs, false, loads, secs = 1920000, 0, [], 0
    for i in range(10):
        x = noise(4 * fs, 0.01, 50 + i)
        t = np.arange(len(x)) / fs
        if i % 3 == 1:                                          # carriers, FM voice, pulses
            x += (0.3 * np.exp(2j * np.pi * 300e3 * t) + 0.3 * np.exp(1j * (2 * np.pi * 100e3 * t + 5 * np.sin(2 * np.pi * 900 * t)))).astype(np.complex64)
            x[(np.arange(len(x)) // 9600) % 7 == 0] *= 4
        if i % 3 == 2:                                          # FSK
            bits = np.repeat(np.random.default_rng(i).integers(0, 2, len(x) // 192 + 1) * 2 - 1, 192)[:len(x)]
            x += (0.3 * np.exp(2j * np.pi * np.cumsum(500e3 + bits * 25e3) / fs)).astype(np.complex64)
        pk, _, load = run(x, fs, 867.8e6, "plan=eu868", "iq_inverted=both" if i % 2 else "iq_inverted=0", block=96000)
        false, secs = false + len(pk), secs + 4 * 8
        loads += [load] if i % 2 == 0 else []
    check(not false, f"{secs} s of channel with noise, carriers, voice, pulses and FSK: {false} frames; 8 channels: load {100 * np.median(loads):.1f} %")
    n = 4 * 1024000
    for bw in (125000, 250000, 500000):
        x = noise(n, 0.01, bw)
        pk, _, load = run(x, 1024000, 868.3e6, "channel_hz=868100000", f"bw={bw}")
        both = run(None, 1024000, 868.3e6, "channel_hz=868100000", f"bw={bw}", "iq_inverted=both")[2]
        lora = run(None, 1024000, 868.3e6, "channel_hz=868100000", f"bw={bw}", "fhss=0")[2]
        check(not pk and lora < 0.25 and load < 0.45, f"one channel of {bw // 1000} kHz at 1.024 MS/s: load {100 * lora:.1f} %, with LR-FHSS {100 * load:.1f} %, in both directions {100 * both:.1f} %")
    rng = np.random.default_rng(8)
    junk = rng.integers(0, 1 << 32, 2 * n // 4, np.uint32).view(np.float32).view(np.complex64).copy()                    # NaN, infinities, anything
    x = np.concatenate([junk, np.full(300000, 1 + 1j, np.complex64), np.zeros(300000, np.complex64), noise(300000, 1e-20, 1), noise(300000, 500, 1),
                        signal([(0.1, FC, 7, b"still alive", 10, 0, {})], 0.5, 1024000, 868.3e6)])
    pk, st, _ = run(x, 1024000, 868.3e6, "plan=eu868", "iq_inverted=both", exe=CHECKED)
    check([p["text"] for p in good(pk)] == ["still alive"] and len(pk) == 1, f"nonsense, saturation and silence, then a frame: {[p['summary'] for p in pk]}")
    for fs, c in ((250000, FC), (300000, FC), (1000000, FC), (2048000, FC + 3e5), (3200000, FC + 1e6), (1234567, FC), (100, FC), (0, FC), (1e9, FC)):
        x = signal([(0.05, FC, 7, b"rates", 8, 0, {})], 0.3, fs, c) if 2e5 < fs < 1e7 else np.zeros(5000, np.complex64)
        pk = run(x, fs, c, block=10000, exe=CHECKED)[0]
        check([p["text"] for p in pk] == (["rates"] if 2e5 < fs < 1e7 else []), f"{fs / 1e6} MS/s")
    # endless preamble: the memory has a limit
    up = np.tile(np.exp(1j * np.angle(dsp.upchirp(12, 125000, 250000))), 1200).astype(np.complex64) * 0.1
    up.tofile(IQ)
    r = subprocess.run(["/usr/bin/time", "-f", "%M", CLI, str(IQ), "250000", str(FC), "12500"], capture_output=True, text=True)
    mem = int(r.stderr.split()[-1]) / 1024 if r.returncode == 0 else 1e9
    check(mem < 60, f"preamble of {len(up) / 250000:.0f} s: {mem:.0f} MB")


# ---------------------------------------------------------------------------------------------- the view of a packet
def ask(x, fs, center, settings, questions, exe=CLI):
    """Receives x and then asks: -> messages, [(answer, bytes)]"""
    x.astype(np.complex64).tofile(IQ)
    out = cli("query", IQ, fs, int(center), 51200, *settings, exe=exe, lines=questions)
    k = next(i for i, m in enumerate(out) if m.startswith("#load"))
    return [json.loads(m) for m in out[:k]], [(json.loads(a), bytes.fromhex(b)) for a, b in zip(out[k + 1::2], out[k + 2::2])]


def debug_part():
    lines = [f"slot region={r};preset={p};name={n};slot={k}" for r in meshtastic.REGIONS for p in meshtastic.PRESETS for n, k in (("", 0), ("Montaña", 0), ("x", 3), ("x", 200))]
    got = [json.loads(a) for a in cli("query", "-", exe=CHECKED, lines=lines + ["plans"])[::2]]
    ref = [meshtastic.slot_frequency(r, p, n, k) for r in meshtastic.REGIONS for p in meshtastic.PRESETS for n, k in (("", 0), ("Montaña", 0), ("x", 3), ("x", 200))]
    check(all(g["freq_hz"] == r["freq_hz"] and (g["slot"], g["slots"], g["sf"], g["bw"], g["cr"] + 4) == (r["slot"], r["num_slots"], r["sf"], r["bw"], r["cr"])
              for g, r in zip(got, ref)), f"Meshtastic: {len(ref)} frequency slots of {len(meshtastic.REGIONS)} regions and {len(meshtastic.PRESETS)} presets")
    want = {p["id"]: gateway.tuning(p["channels"], 125000, (1024000, 1920000, 2400000)) for p in got[-1]["plans"]}
    check(all(abs(p["center_hz"] - want[p["id"]][0]) <= 1 and p["rate"] == want[p["id"]][1] for p in got[-1]["plans"]), f"tuning of the {len(want)} plans")

    # explicit, damaged, implicit, low rate and inverted frames
    mesh = synth.demo_meshtastic(0, np.random.default_rng(1))
    cases = [(7, 125000, synth.demo_lorawan_uplink(0, np.random.default_rng(1)), 6, {}), (9, 125000, bytes(range(40)), -8, {"cr": 3}),
             (12, 125000, b"low data rate", 0, {"cr": 4, "inverted": True}), (11, 250000, mesh, 5, {"sync_word": 0x2B, "preamble": 16}),
             (8, 125000, b"no header here", 5, {"explicit": False, "cr": 2}), (10, 500000, b"x" * 200, 10, {"crc": False})]
    for sf, bw, pl, snr, opt in cases:
        what = f"SF{sf} {bw // 1000} kHz"
        fs, center = 1024000, FC - 2e5
        x = signal([(0.2, FC, sf, pl, snr, 1500., opt)], 0.6 + 1.1 * phy.airtime_ms(sf, bw, len(pl), 4, 16, True, True) / 1e3, fs, center, bw)
        raw = Path(tmp.name) / "packet.cu8"
        inv = bool(opt.get("inverted"))
        ask_for = ["inspect id=1", f"iq id=1;path={raw}", "symbols id=1", "symbol id=1;index=3", "chirps id=1;res=1;rows=1024", "chirps id=1;res=0;dechirp=1;rows=1024",
                   "try id=1", "try id=1;iq=1", f"decode id=1;sf={sf};ldro=1", "chirps id=1;res=2;from=2000;to=9000", "inspect id=2", "inspect id=1;ignore_crc=1"]
        msgs, ans = ask(x, fs, center, [f"channel_hz={FC}", f"bw={bw}", "iq_inverted=both"], ask_for)
        chk = ask(x, fs, center, [f"channel_hz={FC}", f"bw={bw}", "iq_inverted=both"], ask_for, CHECKED)[1]
        check([a.get("error") for a, _ in chk] == [a.get("error") for a, _ in ans], f"{what}: the same with checked indexes")
        pk = [m for m in msgs if m["type"] == "packet"]
        ins = ans[0][0]
        if len(pk) != 1 or "error" in ins:
            check(False, f"{what}: {len(pk)} packets, {ins.get('error')}")
            continue
        syms, ldro = ins["symbols"], phy.auto_ldro(sf, bw)
        st, ref = ins["stages"], debug.decode_stages(syms, sf, bw)
        sent = phy.encode_symbols(pl, sf, bw, opt.get("cr", 1), opt.get("crc", True), opt.get("explicit", True), None)
        d = ref["decoded"]
        keys = ("index", "kind", "cr", "reduced_rate", "symbols", "gray", "codewords", "nibbles", "status")
        check([[b[k] for k in keys] for b in st["blocks"]] == [[b[k] for k in keys] for b in ref["blocks"]] and syms[:len(sent)] == [int(v) for v in sent] and len(syms) <= len(sent) + (3 if opt.get("explicit") is False else 0),
              f"{what}: {len(syms)} symbols as sent, {len(st['blocks'])} blocks with the stages of debug.py")
        check((st["header_ok"], st["crc_rx"] if st["header_ok"] else None, st["crc_calc"] if st["header_ok"] else None, st["crc_ok"]) ==
              (d["header_ok"], d.get("crc_rx"), d.get("crc_calc"), d.get("crc_ok")), f"{what}: header {d['header_ok']}, CRC {d.get('crc_rx')} {d.get('crc_calc')}")
        ns = ins["symbol_samples"]
        u = np.fromfile(raw, np.uint8).astype(np.float32) - 127.5
        iq = (u[::2] + 1j * u[1::2]).astype(np.complex64)
        check(len(iq) == ins["samples"] and abs(ins["data"] - ins["sfd"] - 2.25 * ns) < 1 and abs(ins["start"] - ns) <= 1 and
              ins["end"] <= len(iq) + 1 and len(ins["at"]) == len(syms), f"{what}: positions inside the {len(iq)} samples")
        # spectra: the values of the detector of web-sdr on its own samples
        det = detector(np.conj(x) if inv else x, fs, -center if inv else center, -FC if inv else FC, bw, [sf], fs // 10) if inv else None
        if not inv:
            chf = dsp.ChannelFilter(fs, FC - center, bw, 2)
            det = dsp.Detector(bw, float(chf.fs_out), [sf], freq_hz=FC, t0=1e9)
            for i in range(0, len(x), fs // 10):
                det.process(chf.process(x[i:i + fs // 10]))
            m = np.asarray(det.last_packet_spectra, np.float32)
            u8 = np.clip((m - (m.max() - 40)) / 40 * 255, 0, 255).astype(np.uint8)
            mg = debug.symbol_margins(u8)
            k = min(len(mg), len(ins["margins"]))
            off = np.abs(np.array(mg[:k]) - ins["margins"][:k])
            check(k == len(syms) and np.median(off) <= 6 and off.max() <= 40, f"{what}: margins of the symbols, {np.median(off):.0f} of 255 apart, at most {off.max()}")
        head, pic = ans[2]
        pic = np.frombuffer(pic, np.uint8).reshape(head["rows"], head["cols"])
        check([int(v) // (head["bins"] // head["cols"]) for v in syms] == [int(v) for v in pic.argmax(axis=1)], f"{what}: the peaks of the spectra are the symbols")
        one, spec = ans[3]
        check(one["value"] == one["peak"] == syms[3] and np.frombuffer(spec, np.uint8).argmax() == syms[3], f"{what}: spectrum of one symbol, {one['peak_db']} dB")
        for (head, pic), res, dechirp in ((ans[4], "med", False), (ans[5], "low", True)):
            db, win, hop = dsp.chirp_stft(np.conj(iq) if inv and dechirp else iq, sf, bw, 2 * bw, res=res, dechirp=dechirp, grid0=ns)
            join = max(1, len(db) // 1024)
            lo, hi = float(np.median(db.reshape(-1, join, db.shape[1]).max(axis=1))) + 4, float(db.max())
            r = np.clip((db.reshape(-1, join, db.shape[1]).max(axis=1) - lo) / (hi - lo) * 255, 0, 255)
            g = np.frombuffer(pic, np.uint8).reshape(head["rows"], head["cols"]).astype(float)
            cut = int((ins["data"] - win) / hop) if dechirp else g.shape[1]                     # there begins another grid, that web-sdr does not have
            g, r = (g[:, :cut], r[:, :cut]) if g.shape == r.shape else (g, r)
            same_size = g.shape == r.shape and (head["win"], head["hop"]) == (win, hop)
            far = np.abs(g - r)[r > 90].mean() if same_size else 999
            check(far < 4, f"{what}: picture {head['rows']}x{head['cols']}, {'dechirped' if dechirp else 'plain'}: {far:.1f} of 255 from chirp_stft")
        params = lambda t: (t["explicit"], t["ldro"], tuple((t.get("implicit") or {}).get(k) for k in ("length", "cr", "crc")))
        mine = [(params(t), t["score"], t["crc_ok"]) for t in ans[6][0]["results"]]
        ref = [((t["params"]["explicit"], bool(t["params"]["ldro"]), tuple(t["params"].get(k) for k in ("length", "cr", "crc"))), t["score"], t["decoded"].get("crc_ok"))
               for t in debug.auto_try_symbols(syms, sf, bw)]
        found = opt.get("explicit") is False and mine[0] == ((False, ldro, (len(pl), opt["cr"], True)), 110, True)      # web-sdr needs the exact count of symbols
        check(found or sorted(map(repr, mine)) == sorted(map(repr, ref)) or [m[1] for m in mine] == [r[1] for r in ref], f"{what}: {len(mine)} settings tried, the best {mine[0]}")
        tries = ans[7][0]["results"]
        best = tries[0] if tries else {}
        check(best.get("sf") == sf and best.get("inverted") == inv, f"{what}: found again from the samples as SF{best.get('sf')} inverted {best.get('inverted')}, {len(tries)} results")
        ref = debug.decode_with(syms, sf, bw, ldro=True)
        check((ans[8][0]["header_ok"], ans[8][0]["payload"] if ref["header_ok"] else "") == (ref["header_ok"], ref["payload_hex"] or ""), f"{what}: decoded with LDRO on")
        check(ans[9][0]["cols"] > 20 and ans[10][0].get("error") == "no_packet", f"{what}: detail of a stretch, unknown packet refused")
        ana = debug.analyse({"symbols": syms, "sf": sf, "bw": bw, "decoded": phy.decode_packet(syms, sf, bw, ldro, None), "sync_word": ins["sync"], "freq_hz": FC},
                            update=False)
        check(ins["network"] == ana["network"] and ins["fields"] == ana.get("fields", []), f"{what}: {ins['network']}, {len(ins['fields'])} fields")

    # keys that come later; several frames of a device
    dev, nwk, app = 0x26011BEF, bytes(range(16)), bytes(range(16, 32))
    pls = []
    for n in (1, 2, 5):
        body = b"\x40" + struct.pack("<IBHB", dev, 0, n, 1) + lorawan.decrypt_frm_payload(app, b"t=%d" % n, dev, n, True)
        pls.append(body + lorawan.data_mic_10(nwk, body + bytes(4), dev, n, True))
    if pls:
        x = signal([(0.1 + 0.15 * i, FC, 7, p, 10, 0., {}) for i, p in enumerate(pls)], 0.8, 1024000, FC - 2e5)
        _, ans = ask(x, 1024000, FC - 2e5, [f"channel_hz={FC}"], ["packets", f"wan_keys {dev:08X} {nwk.hex()} {app.hex()}", "wan_keys nonsense here", "clear", "packets"])
        a, b = ans[0][0]["packets"], ans[1][0]["packets"]
        check([p["wan"]["mic_status"] for p in a] == ["unknown"] * 3 and [p["text"] for p in b] == ["t=1", "t=2", "t=5"] and b[2]["wan"]["fcnt_track"]["gap"] == 2,
              "keys that come later are applied to the packets that are kept")
        check(ans[2][0].get("error") == "bad_keys" and ans[4][0]["packets"] == [], "wrong keys refused, clear")

    # live view, recording and probe of the bandwidth
    x = signal([(0.3, FC, 11, bytes(60), 5, 0., {})], 0.9, 1024000, FC - 2e5, 250000)
    rec = Path(tmp.name) / "rec.cu8"
    msgs, ans = ask(x, 1024000, FC - 2e5, [f"channel_hz={FC}", "bw=250000", "live=1", f"record=0.8,{rec}"],
                    ["live since=0;run=-1", "chirps id=live;res=1", f"probe path={rec};rate=1024000;center={FC - 2e5};freq={FC}"])
    h, pic = ans[0]
    check(h["sf"] == 11 and h["receiving"] and h["lines"] > 50 and h["symbols"] > 50 and len(pic) == h["lines"] * h["bins"] + h["symbols"] * h["symbol_bins"],
          f"live: {h['lines']} lines, {h['symbols']} symbols")
    d = np.frombuffer(pic, np.uint8)[h["lines"] * h["bins"]:].reshape(h["symbols"], -1)
    check(np.median(d.max(axis=1)[-30:]) > 200, "live: the symbols that arrive are tones")
    check(ans[1][0]["sf"] == 11 and ans[1][0]["cols"] > 1000, f"live: chirps, {ans[1][0]['rows']}x{ans[1][0]['cols']}")
    done = [m for m in msgs if m["type"] == "recorded"]
    check(len(done) == 1 and done[0]["ok"] and rec.stat().st_size == 2 * done[0]["samples"] == 2 * int(0.8 * 1024000), "recording")
    best = max(ans[2][0]["results"], key=lambda r: r["score"])
    check(best["bw"] == 250000 and best["sf"] == 11, f"probe: {[(r['bw'], r['sf'], r['score']) for r in ans[2][0]['results']]}")

    # memory: many long packets
    x = np.tile(signal([(0.02, FC, 7, bytes(200), 10, 0., {})], 0.4, 1024000, FC - 2e5), 1)
    np.tile(x, 60).tofile(IQ)
    r = subprocess.run(["/usr/bin/time", "-f", "%M", CLI, str(IQ), "1024000", str(int(FC - 2e5)), "51200", f"channel_hz={FC}"], capture_output=True, text=True)
    count, mem = r.stdout.count('"type":"packet"'), int(r.stderr.split()[-1]) / 1024
    check(count == 60 and mem < 90, f"{count} packets kept in {mem:.0f} MB")


def hopping(frames, seconds, fs, es, center=0.0, scale=0.02, seed=1):
    from websdr.apps.lora import lrfhss_synth
    x = lrfhss_synth.noise(int(seconds * fs), fs, es, seed)
    for f in frames:
        f.add(x, 0.0, fs, center)
    return (x * np.float32(scale)).astype(np.complex64)


def fhss_run(x, fs, center, freq, *args, exe=CLI, block=51200):
    """-> frames, states, load.  Nothing says where they are: freq is only the channel of LoRa."""
    if x is not None:
        x.astype(np.complex64).tofile(IQ)
    out = cli(IQ, fs, int(center), block, f"channel_hz={freq:.0f}", *args, exe=exe)
    msgs = [json.loads(m) for m in out[:-1]]
    return [m for m in msgs if m.get("modulation") == "lrfhss"], [m for m in msgs if m["type"] == "state"], float(out[-1].split()[1])


def fhss_rates():
    from websdr.apps.lora import lrfhss, lrfhss_synth
    Frame, P, FHZ, R = lrfhss_synth.Frame, lrfhss.Params, 868.1e6, np.random.default_rng(5)

    # every coding rate, grid and bandwidth: the synthetic frames are the ones of the encoder that is compared with Semtech's
    for fs, codes in ((1024000, range(6)), (1920000, range(6, 10))):
        ok, total, load, named = 0, 0, 0.0, 0
        for bw in codes:
            fr, pl = [], []
            for k in range(6):
                grid = int(bw < 6 or k % 2)
                pl.append(R.bytes(int(R.integers(1, 40))))
                fr.append(Frame(pl[-1], P(k % 4, bw, grid, 1 + k % 4, int(R.integers(0, lrfhss.hop_ids(grid, bw))), k != 5), freq_hz=FHZ, t0=0.1 + 0.35 * k, device_offset=k - 2, cfo_hz=40.0 * k, seed=k))
            x = hopping(fr, max(f.t0 + f.duration for f in fr) + 0.4, fs, 20, FHZ - 1e4)
            got, st, l = fhss_run(x, fs, FHZ - 1e4, FHZ)
            load = max(load, l)
            ok += len({g["payload"] for g in got if g["crc_ok"]} & {p.hex() for p in pl})
            total += len(pl)
            named += all(g["freq_hz"] == FHZ for g in got if g["crc_ok"])
        check(ok >= total - 2 and named == len(codes), f"fhss: {ok} of {total} frames, several at once, bandwidths {list(codes)}, load {load:.2f} (with the LoRa receiver)")



def fhss_part():
    from websdr.apps.lora import lrfhss, lrfhss_rx, lrfhss_synth
    Frame, P, FHZ, R = lrfhss_synth.Frame, lrfhss.Params, 868.1e6, np.random.default_rng(6)

    def python(x, fs, center, freq):
        r = lrfhss_rx.Receiver(fs, center, (freq,), t0=0.0)
        return [e for i in range(0, len(x), 51200) for e in r.process(x[i:i + 51200])]

    def close(a, b, snr=0.3):
        d = b["decoded"]
        return (a["payload"] == d["payload_hex"] and a["crc_ok"] == d["crc_ok"] and all(a[k] == b[k] for k in ("cr", "data_rate", "headers", "headers_ok", "hop_id", "hopping", "device_offset", "freq_hz")) and abs(a["center_hz"] - b["center_hz"]) < 1 and
                abs(a["t"] - 1e9 - b["t"]) < 0.002 and abs(a["offset_hz"] - b["offset_hz"]) < 1 and abs(a["snr_db"] - b["snr_db"]) < snr and abs(a["rssi_db"] - b["rssi_dbfs"]) < 0.3 and
                abs(a["airtime_ms"] - b["airtime_ms"]) < 0.1 and len(a["hops"]) == len(b["hops"]) and
                all(abs(p["freq_hz"] - q["freq_hz"]) < 3 and p["errors"] == q["errors"] and abs(p["t_ms"] - q["t_ms"]) < 0.1 for p, q in zip(a["hops"], b["hops"])))

    # the same numbers as the original
    for name, fs, (cr, bw, grid, heads), es in (("DR8", 1024000, lrfhss.DATA_RATES["EU868 DR8"], 5.0), ("DR9", 1024000, lrfhss.DATA_RATES["EU868 DR9"], 6.0),
                                                ("DR9, 1.92 MS/s", 1920000, lrfhss.DATA_RATES["EU868 DR9"], 9.0), ("US DR6", 1920000, lrfhss.DATA_RATES["US915 DR6"], 9.0)):
        f = Frame(R.bytes(20), P(cr, bw, grid, heads, 77), freq_hz=FHZ, t0=0.2, device_offset=-3, cfo_hz=-120.0, clock_ppm=15)
        x = hopping([f], f.duration + 0.6, fs, es, FHZ + 5e4)
        a, b = fhss_run(x, fs, FHZ + 5e4, FHZ)[0], python(x, fs, FHZ + 5e4, FHZ)
        check(len(a) == len(b) == 1 and a[0]["crc_ok"] and close(a[0], b[0]), f"fhss: {name} at {es:.0f} dB like the original, {a[0]['corrected'] if a else None} bits corrected")
    c = fhss_run(None, 1920000, FHZ + 5e4, FHZ, exe=CHECKED, block=7001)[0]
    check(len(c) == 1 and {k: v for k, v in c[0].items() if k not in ("t", "hops")}["payload"] == a[0]["payload"], "fhss: checked indexes and other blocks")

    # near the limit: as many frames as the original, give or take what chance does
    n, mine, theirs = 8, 0, 0
    for k in range(n):
        f = Frame(R.bytes(16), P(*lrfhss.DATA_RATES["EU868 DR8"], 30 * k), freq_hz=FHZ, t0=0.2, cfo_hz=37.0 * k, seed=k)
        x = hopping([f], f.duration + 0.4, 1024000, 1.0, FHZ, seed=100 + k)
        mine += sum(g["crc_ok"] for g in fhss_run(x, 1024000, FHZ, FHZ)[0])
        theirs += sum(e["decoded"]["crc_ok"] for e in python(x, 1024000, FHZ, FHZ))
    check(mine >= theirs - 1 and mine >= n - 2, f"fhss: at 1 dB {mine} of {n} frames, the original {theirs}")

    # lost hops, a signal 20 dB stronger; switched off
    f = Frame(b"three hops lost", P(*lrfhss.DATA_RATES["EU868 DR8"], 200), freq_hz=FHZ, t0=0.1, lost=(0, 2, 6))
    g = Frame(b"much stronger", P(*lrfhss.DATA_RATES["EU868 DR9"], 9), freq_hz=FHZ, t0=0.4, amp=10.0, device_offset=1, seed=3)
    a, st, _ = fhss_run(hopping([f, g], 2.6, 1024000, 15, FHZ), 1024000, FHZ, FHZ)
    check(sorted(x["text"] or "" for x in a if x["crc_ok"]) == ["much stronger", "three hops lost"], f"fhss: hops lost and a strong frame on top: {[(x['summary'], x['headers_ok']) for x in a]}")
    a, st, _ = fhss_run(None, 1024000, FHZ, FHZ, "fhss=0")
    check(not a and "fhss" not in st[-1], "fhss: switched off")
    # two channels far from the one of LoRa; the views of a plan go where the frame is, and stay where they are told to
    f = [Frame(bytes([k] * 12), P(*lrfhss.DATA_RATES["EU868 DR8"], 10 + k), freq_hz=c, t0=0.2 + 2.6 * k, cfo_hz=500.0, seed=k) for k, c in enumerate((867.3e6, 868.5e6))]
    x = hopping(f, 5.6, 1920000, 15, 867.8e6)
    a, st, _ = fhss_run(x, 1920000, 867.8e6, FHZ, "plan=EU868")
    plan = [c["freq_hz"] for c in st[-1]["channels"]]
    seen = [plan[s["shown"]] for s in st]
    check([g["freq_hz"] for g in a] == [867.3e6, 868.5e6] and seen[1] == 867.3e6 and seen[-1] == 868.5e6 and any(s["fhss"]["active"] for s in st), f"fhss: found where they are, the views follow: {seen}")
    st = fhss_run(None, 1920000, 867.8e6, FHZ, "plan=EU868", "focus=2")[1]
    check({s["shown"] for s in st} == {2}, "fhss: the views stay in the channel chosen")
    a = fhss_run(hopping([], 6, 1024000, 0, FHZ), 1024000, FHZ, FHZ)[0]
    check(not a, "fhss: nothing in noise")

    # LoRaWAN, new keys, picture and lines
    f = [Frame(synth.demo_lorawan_uplink(k, R), P(*lrfhss.DATA_RATES["EU868 DR9"], 50 + k), freq_hz=FHZ, t0=0.1 + 1.3 * k, amp=1.0, seed=k) for k in (0, 1)]
    hopping(f, 3.2, 1024000, 25, FHZ).tofile(IQ)
    keys = f"{synth.DEMO_DEVADDR:08X} {synth.DEMO_NWKSKEY.hex()} {synth.DEMO_APPSKEY.hex()}"
    b = python(np.fromfile(IQ, np.complex64), 1024000, FHZ, FHZ)
    out = cli("query", IQ, 1024000, int(FHZ), 51200, f"channel_hz={FHZ:.0f}", lines=["packets", "wan_keys " + keys, "packets", "fhss_map id=2", "fhss_lines since=0",
                                                                                     "fhss_waves id=2", "inspect id=2", "symbols id=2", "try id=2", "decode id=2;sf=8", "clear", "packets"])
    out = out[next(i for i, m in enumerate(out) if m.startswith("#load")) + 1:]
    before, after, pic, lines, waves, bytes_, empty = (json.loads(out[2 * i]) for i in (0, 2, 3, 4, 5, 6, 11))
    check([p["wan"]["mic_status"] for p in before["packets"]] == ["unknown"] * 2 and [p["wan"]["mic_status"] for p in after["packets"]] == ["ok"] * 2 and
          "n=1" in after["packets"][1]["text"] and not empty["packets"], f"fhss: LoRaWAN with keys: {[p['summary'] for p in after['packets']]}")
    u8 = np.frombuffer(bytes.fromhex(out[7]), np.uint8).reshape(pic["rows"], pic["cols"])
    lit = []
    for h in after["packets"][1]["hops"]:
        r = int((h["freq_hz"] - pic["f0_hz"]) / (pic["f1_hz"] - pic["f0_hz"]) * pic["rows"])
        c = int((h["t_ms"] + h["ms"] / 2 - pic["t0_ms"]) / (pic["t1_ms"] - pic["t0_ms"]) * pic["cols"])
        lit.append(u8[max(0, r - 1):r + 2, c].max())
    check(min(lit) > 100 > np.median(u8), f"fhss: the hops are where the picture has them, {min(lit)} over {np.median(u8):.0f}")
    check(len(out[9]) == 2 * lines["lines"] * lines["bins"] and 100 < lines["lines"] < 140, f"fhss: {lines['lines']} lines of {lines['bins']}")

    ours, right = waves["hops"], b[1]["_waves"]
    check(len(ours) == len(right) and [v is None for v in ours] == [w is None for w in right], "fhss: the hops that were not received are the same ones")
    ours, right = [v for v in ours if v], [w for w in right if w]
    turn = max(abs(p - q) for v, w in zip(ours, right) for p, q in zip(v["deg"], w["deg"]))
    check(len(ours) == len(right) and all(v["bits"] == w["bits"] and v["sent"] == w["sent"] and len(v["hz"]) == len(w["hz"]) for v, w in zip(ours, right)) and turn <= 6,
          f"fhss: inside of {len(ours)} hops like the original, phase within {turn} degrees")
    check(bytes_["stages"]["payload"] == after["packets"][1]["payload"] and bytes_["fields"] and all("error" in json.loads(out[2 * i]) for i in (7, 8, 9)), "fhss: contents; what is only of LoRa is refused")

    # a frame sent by a real SX1261
    z = np.load(Path(sys.argv[1]) / "tests" / "data" / "lrfhss_sx1261_dr9.npz")
    s = lambda v: ((v.astype(np.int16) & 15) ^ 8) - 8.0
    x, fs = (s(z["iq"] >> 4) + 1j * s(z["iq"])).astype(np.complex64) / 16, int(z["fs"])
    x = np.concatenate((x, np.zeros(fs // 2, np.complex64))) + noise(len(x) + fs // 2, 1e-5, 20)
    a = fhss_run(x, fs, FHZ, FHZ)[0]
    check(len(a) == 1 and a[0]["payload"] == "360e006b7d44203b29" and a[0]["corrected"] == 0 and a[0]["headers_ok"] == 2, "fhss: recording of a real SX1261")


PARTS = {"fhss": fhss_part, "fhss_rates": fhss_rates, "debug": debug_part, "coding": coding, "parsers": parsers, "levels1": lambda: levels((7, 8, 9, 10)), "levels2": lambda: levels((11, 12)), "rates": rates, "channels": channels,
         "noise": noise_part}
for name in sys.argv[3:] or PARTS:
    PARTS[name]()
sys.exit(bool(bad))
