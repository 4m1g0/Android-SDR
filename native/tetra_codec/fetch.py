#!/usr/bin/env python3
"""Fetches the ETSI EN 300 395-2 reference speech codec into native/tetra_codec/etsi/ (git-ignored: it must NOT be redistributed).

    python3 native/tetra_codec/fetch.py [--force] [--zip FILE]

Uses the copy that web-sdr keeps in its cache or downloads the official zip from etsi.org, checks its MD5 and applies the
changes needed to build it on a 64-bit system (those of web-sdr's tetra_sdr/codec.py) plus internal linkage for every symbol,
because tetra_codec.c includes all the files.  Python >= 3.10, standard library only.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import os
import re
import shutil
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

URL = "http://www.etsi.org/deliver/etsi_en/300300_300399/30039502/01.03.01_60/en_30039502v010301p0.zip"
MD5 = "a8115fe68ef8f8cc466f4192572a1e3e"
DEST = Path(__file__).resolve().parent / "etsi"
FILES = ["channel.h", "source.h", "const.tab", "arrays.tab", "clsp_334.tab", "ener_qua.tab", "grid.tab", "inv_sqrt.tab", "lag_wind.tab",
         "log2.tab", "pow2.tab", "window.tab", "cdec_tet.c", "sub_cd.c", "sdec_tet.c", "sub_sc_d.c", "sub_dsp.c", "fbas_tet.c", "fexp_tet.c",
         "fmat_tet.c", "tetra_op.c"]             # the decoders only


def cached_zip() -> Path:
    if os.name == "nt":
        base = Path(os.environ.get("LOCALAPPDATA", Path.home() / "AppData" / "Local"))
    else:
        base = Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache"))
    return base / "tetra-sdr" / "etsi-codec" / "codec.zip"


def good(data: bytes) -> bool:
    return hashlib.md5(data).hexdigest() == MD5


def get_zip(given: str | None) -> bytes:
    path = Path(given) if given else cached_zip()
    if given or path.is_file():
        data = path.read_bytes()
        if good(data):
            print(f"Using {path}")
            return data
        if given:
            sys.exit(f"{path}: unexpected MD5")
    print("Downloading the ETSI reference codec from etsi.org ...")
    req = urllib.request.Request(URL, headers={"User-Agent": "codec-setup/1.0"})
    with urllib.request.urlopen(req, timeout=60) as r:
        data = r.read(50_000_000)
    if not good(data):
        sys.exit("The downloaded zip has an unexpected MD5: refusing to use it")
    return data


def port(t: str, internal: bool = True) -> str:
    t = t.replace("\r\n", "\n").replace("\x1a", "")
    t = re.sub(r"typedef\s+short\s+Word16;", "#include <stdint.h>\ntypedef int16_t Word16;", t)
    t = re.sub(r"typedef\s+long\s+Word32;", "typedef int32_t Word32;", t)
    t = re.sub(r"\bround\b", "etsi_round", t)                                               # clashes with C99 round()
    if not internal:
        return t
    t = re.sub(r"^extern Flag\b", "static Flag", t, flags=re.M)
    return re.sub(r"^((?:const\s+)?(?:Word16|Word32|Flag|void|short)\s+\w+\s*[(\[;=,])", r"static \1", t, flags=re.M)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--force", action="store_true", help="fetch again even if etsi/ is complete")
    ap.add_argument("--zip", help="a copy of the official zip")
    a = ap.parse_args()
    if not a.force and all((DEST / f).is_file() for f in FILES):
        print(f"{DEST} is already there")
        return
    with zipfile.ZipFile(io.BytesIO(get_zip(a.zip))) as z:
        src = {Path(n).name.lower(): n for n in z.namelist() if n.upper().startswith("C-CODE/") and not n.endswith("/")}
        if missing := [f for f in FILES if f not in src]:
            sys.exit(f"The zip lacks {missing}")
        texts = {f: port(z.read(src[f]).decode("latin-1")) for f in FILES}
    (DEST.parent / ".gitignore").write_text("etsi/\n.etsi-*/\n")
    tmp = Path(tempfile.mkdtemp(dir=DEST.parent, prefix=".etsi-"))                           # nothing half done if it is interrupted
    try:
        for f, t in texts.items():
            (tmp / f).write_text(t, encoding="latin-1", newline="\n")
        tmp.chmod(0o755)
        shutil.rmtree(DEST, ignore_errors=True)
        tmp.replace(DEST)
    except BaseException:
        shutil.rmtree(tmp, ignore_errors=True)
        raise
    print(f"The codec sources are in {DEST}")


if __name__ == "__main__":
    main()
