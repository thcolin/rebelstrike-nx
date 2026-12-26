#!/usr/bin/env python3
"""Checks src/runtime/vorbis_native.cpp against Rebel Strike's own Vorbis decoder, bit for bit, on an arm64 host.

    python3 switch/tools/vorbis_test.py <GLRE64 disc image> <gen folder> [--all] [--damage]

Cuts the decoder's recompiled functions out of the gen folder (build-switch/gen, see gen-game.sh), builds them with
vorbis_test.cpp and vorbis_native.cpp, and has both decode the disc's music (.vsp), voices (.vdy) and movies (.vid):
a sample of each, or everything (--all), with the flat VM region and with the paged one, the decoder in MEM1, in the VM
region or in both. --damage flips a bit in one packet out of eight.
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from extract_resource_code import disc_files, open_disc  # noqa: E402
from ppcdis import Dol  # noqa: E402

ENTRIES = ["f_7F60513C", "f_7F6051DC", "f_7F6052AC", "f_7F6144A8"]  # create, headers, decode; floor1's qsort comparison
HOOKS = {"f_7F610EC0": "VorbisInverse", "f_7F60B080": "VorbisBlockin", "f_7F6092E0": "VorbisHeaders"}


def u32(d, p):
    return struct.unpack(">I", d[p:p + 4])[0]


def decoder_source(gen):
    """The functions the entries reach, with the two hooks as r2recomp emits them (whether gen has them or not)."""
    bodies = {}
    pattern = re.compile(r"^void (f_[0-9A-F]{8}(?:_orig)?)\(Ctx& (?:__restrict )?c\) \{\n.*?^\}", re.M | re.S)
    for name in sorted(os.listdir(gen)):
        if name.startswith("code_"):
            with open(os.path.join(gen, name)) as f:
                bodies.update((m.group(1), m.group(0)) for m in pattern.finditer(f.read()))
    out, todo, seen = [], list(ENTRIES), set()
    while todo:
        fn = todo.pop()
        if fn in seen:
            continue
        seen.add(fn)
        body = re.sub(r"^void \w+\(", "void %s(" % fn, bodies.get(fn + "_orig") or bodies[fn])  # another hook's: translated
        todo += re.findall(r"\b(f_[0-9A-F]{8})\(c\)", body)
        if fn in HOOKS:
            body = re.sub(r"^void \w+\(", "void %s_orig(" % fn, body)
            body += "\nvoid %s(Ctx& c) { hle_%s(c); }\nvoid orig_%s(Ctx& c) { %s_orig(c); }" % (fn, HOOKS[fn], HOOKS[fn], fn)
        out.append(body)
    names = sorted(seen) + [p + n for p in ("hle_", "orig_") for n in HOOKS.values()]
    return "".join("void %s(Ctx& c);\n" % n for n in names), "\n\n".join(out)


def image(disc, tmp):
    """The sections of main.dol and of the VM image inside it (config/GLRE64/layout.txt): address, size, bytes."""
    def load(data):
        with open(os.path.join(tmp, "dol"), "wb") as f:
            f.write(data)
        return Dol(f.name)
    at = u32(disc.read(0x420, 4), 0)
    head = disc.read(at, 0x100)
    main = load(disc.read(at, max(u32(head, 4 * i) + u32(head, 0x90 + 4 * i) for i in range(18))))
    vm = load(zlib.decompress(main.read(0x80200008, u32(main.read(0x80200000, 4), 0))))
    return b"".join(struct.pack(">II", s[1], s[2]) + d.read(s[1], s[2]) for d in (main, vm) for s in d.sections)


def record(h, vaud, d, p):
    """One stream: the headers in h, from its VAUD to the end of the HEAD around it, as 0x8000C40C hands them over, then
    each FRAM from d[p] on as 0x8000C8D0 does."""
    top = h.rindex(b"HEAD", 0, vaud)
    head = h[vaud + 36:top + u32(h, top + 4)]
    out = [struct.pack(">II", len(head), u32(h, vaud + 16)), head]
    while d[p:p + 4] == b"FRAM":
        end, q = p + u32(d, p + 4), p + 32
        while q < end and d[q:q + 4] != b"AUDD" and u32(d, q + 4):  # in a movie the picture (VIDD) comes first
            q += u32(d, q + 4)
        start = q + 12 + struct.unpack(">H", d[q + 16:q + 18])[0]
        if d[q:q + 4] == b"AUDD" and start < end:
            out += [struct.pack(">I", end - start), d[start:end]]
        p = end
    return b"".join(out) + struct.pack(">I", 0)


def streams(disc, everything):
    files = disc_files(disc)

    def pick(names, step):
        return names if everything else names[::step]

    def named(*suffixes):
        return sorted(n for n in files if n.endswith(suffixes))

    data = disc.read(*files["Rogue3/data.dat"])  # the music's headers, the same for every piece
    for n in pick(named(".vsp"), 12):
        yield record(data, data.index(b"VAUD"), disc.read(*files[n]), 0)
    for n in named("eng_all.vdy", "fre_all.vdy", "com.vdy")[:None if everything else 2]:
        d = disc.read(*files[n])
        for m in pick([m.start() for m in re.finditer(rb"VID1\0\0\0\x20", d)], 60):
            yield record(d, d.index(b"VAUD", m), d, m + 32 + u32(d, m + 36))
    for n in pick(named(".vid"), 12):
        d = disc.read(files[n][0], files[n][1] if everything else min(files[n][1], 8 << 20))
        first = 32 + u32(d, 36)
        vaud = d.find(b"VAUD", 0, first)
        if vaud >= 0:
            yield record(d, vaud, d, first)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("disc")
    ap.add_argument("gen")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--damage", action="store_true")
    args = ap.parse_args()
    disc = open_disc(args.disc)
    with tempfile.TemporaryDirectory(prefix="vorbis_test-") as tmp:
        protos, source = decoder_source(args.gen)
        with open(os.path.join(tmp, "funcs.h"), "w") as f:
            f.write('#pragma once\n#include "ctx.h"\nnamespace rt {\n%s}\n' % protos)
        with open(os.path.join(tmp, "decoder.cpp"), "w") as f:
            f.write('#include "funcs.h"\nnamespace rt {\n%s\n}\n' % source)
        with open(os.path.join(tmp, "image"), "wb") as f:
            f.write(image(disc, tmp))
        with open(os.path.join(tmp, "streams"), "wb") as f:
            for s in streams(disc, args.all):
                f.write(s)
        # the Switch's memory model, and the flags its game and runtime are built with (switch/CMakeLists.txt)
        for vm in (["-DRL_NX_VM_FLAT"], []):
            build = [os.environ.get("CXX", "clang++"), "-D__SWITCH__", "-DR2_GAME_GLRE64=1", *vm, "-std=c++20", "-O3", "-fwrapv",
                     "-fno-math-errno", "-fno-strict-aliasing", "-w", "-I" + tmp, "-I" + os.path.join(ROOT, "src", "runtime"),
                     os.path.join(tmp, "decoder.cpp"), os.path.join(ROOT, "switch", "tools", "vorbis_test.cpp"),
                     os.path.join(ROOT, "src", "runtime", "vorbis_native.cpp"), "-o", os.path.join(tmp, "test")]
            code = subprocess.run(build).returncode or subprocess.run(
                [os.path.join(tmp, n) for n in ("test", "image", "streams")] + ["damage"] * args.damage).returncode
            if code:
                return code
    return 0


if __name__ == "__main__":
    sys.exit(main())
