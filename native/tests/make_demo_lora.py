"""Writes a loopable demo recording as interleaved unsigned 8-bit IQ (fictional devices of web-sdr):

    build/demo/lora.cu8     1.024 MS/s, centre 868.3 MHz, 20 s: LoRaWAN uplinks with SF7..10, a join request and a downlink (inverted IQ), text, and
                            Meshtastic frames with 125 kHz (LongModerate, default key) on 868.1, 868.3 and 868.5 MHz; some at the same time, one
                            below the noise; and LR-FHSS uplinks (DR8 and DR9) with the same keys around 867.9 MHz

    build/demo/lora_plan.cu8     with "plan": 1.92 MS/s, centre 867.8 MHz, the same with the sensors in the 8 usual channels of EU868

    <web-sdr>/.venv/bin/python native/tests/make_demo_lora.py <web-sdr> [plan]

Keys that read the LoRaWAN frames (public ones, they protect nothing):
    26011BEF 000102030405060708090a0b0c0d0e0f 101112131415161718191a1b1c1d1e1f
    202122232425262728292a2b2c2d2e2f demo
"""
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.lora import crypto, lorawan, lrfhss, lrfhss_synth, meshtastic, synth  # noqa: E402

PLAN = "plan" in sys.argv[2:]
FS, SECONDS, CENTER = (1_920_000, 20, 867.8e6) if PLAN else (1_024_000, 20, 868.3e6)
SENSOR = (1, -9, 5, -5, 3, -7, -3, -1) if PLAN else (1, 3, 5)          # channels, in steps of 100 kHz from 868 MHz
OUT = Path(__file__).resolve().parents[2] / "build" / "demo"
OUT.mkdir(parents=True, exist_ok=True)
rng = np.random.default_rng(1)
x = 0.008 * (rng.standard_normal(SECONDS * FS, np.float32) + 1j * rng.standard_normal(SECONDS * FS, np.float32))


def add(t0, channel, sf, payload, amp, cfo, sync=0x34, cr=1, preamble=8, inverted=False):
    f = 868e6 + channel * 1e5
    s = synth.modulate(payload, sf, 125000, FS, cr=cr, cfo=-cfo if inverted else cfo, sfo_ppm=cfo / f * 1e6, sync_word=sync, preamble=preamble)
    s = amp * (np.conj(s) if inverted else s)
    a = int(t0 * FS)
    assert a + len(s) < len(x), (t0, len(s) / FS)
    x[a:a + len(s)] += s * np.exp(2j * np.pi * (f - CENTER) * np.arange(len(s)) / FS)


for k in range(12):                                             # a sensor with the demo keys, that changes its data rate
    add(0.2 + 1.6 * k, SENSOR[k % len(SENSOR)], 7 + k // 3 % 4, synth.demo_lorawan_uplink(k, rng), 0.04 + 0.01 * (k % 3), 1200)
for k in range(5):                                              # a sensor of somebody else: its contents cannot be read
    head = b"\x40" + (0x260B1234).to_bytes(4, "little") + b"\x80" + (700 + k).to_bytes(2, "little") + b"\x01"
    add(0.9 + 3.7 * k, (5, 1, 3)[k % 3], 8, head + rng.bytes(16), 0.02, -3100)
app_key = bytes(range(0x20, 0x30))
join = b"\x00" + bytes.fromhex("0100000000000070") + bytes.fromhex("efcdab8967452301") + b"\x07\x2a"
add(2.6, 1, 9, join + crypto.aes_cmac(app_key, join)[:4], 0.05, 2500)
down = b"\x60" + synth.DEMO_DEVADDR.to_bytes(4, "little") + b"\x20\x09\x00\x06"                         # ACK and DevStatusReq
down = down[:5] + b"\x21" + down[6:]
add(1.2, 1, 7, down + lorawan.data_mic_10(synth.DEMO_NWKSKEY, down + bytes(4), synth.DEMO_DEVADDR, 9, False), 0.06, 300, inverted=True)
for i, (t0, channel, k) in enumerate(((3.1, 3, 0), (6.0, 5, 3), (8.8, 3, 6), (11.8, 1, 9), (14.8, 3, 1), (17.2, 5, 5))):  # text, node, position, telemetry, text, node
    p = bytearray(synth.demo_meshtastic(k, rng))
    p[13] = meshtastic.channel_hash("LongModerate", meshtastic.DEFAULT_PSK)
    add(t0, channel, 11, bytes(p), 0.05, 700 * i - 1500, sync=0x2B, cr=4, preamble=16)
add(5.2, 1, 10, b"weak node, below the noise", 0.0014, 900, sync=0x12)
add(13.0, 5, 12, b"slow and far", 0.02, -5000, sync=0x12)
hop_rng = np.random.default_rng(2)
for k in range(5):                                              # DR8 and DR9 in turns
    p = lrfhss.Params(*lrfhss.DATA_RATES["EU868 DR9" if k % 2 else "EU868 DR8"], int(hop_rng.integers(0, 384)))
    f = lrfhss_synth.Frame(synth.demo_lorawan_uplink(100 + k, hop_rng), p, freq_hz=867.9e6, t0=0.5 + 3.8 * k, amp=0.02, device_offset=int(hop_rng.integers(-3, 4)), cfo_hz=-150, seed=k)
    assert f.t0 + f.duration < SECONDS
    f.add(x, 0.0, FS, CENTER)
iq = np.clip(np.round(x.astype(np.complex64).view(np.float32) * 127.5 + 127.5), 0, 255).astype(np.uint8)
name = "lora_plan.cu8" if PLAN else "lora.cu8"
iq.tofile(OUT / name)
print(OUT / name, f"{iq.nbytes / 1e6:.1f} MB")
