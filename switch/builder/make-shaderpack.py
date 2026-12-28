#!/usr/bin/env python3
"""Compile the shader pack on this machine: the DKSH of every pipeline the given Aurora caches hold.

  python3 switch/builder/make-shaderpack.py OUTDIR [INPUT...]

Without an INPUT, this repository's list: config/GLRE64/pipelines.db.xz. Each INPUT is one of
  - an Aurora pipeline list: a console's cache/aurora/pipeline_cache.db, or the initial_pipeline_cache.db of a
    Red Three PC release (config version 15, as this port's), or either compressed as .xz;
  - a console's cache/deko/dksh_local.bin: its shaders go into the pack as they are, and every one this machine
    compiled too must have the same bytes (the check of the tool against the console).
Copy files that a running game holds open first.

Writes OUTDIR/initial_dksh_cache.bin and OUTDIR/seed.json (what went in). Copy the first to
sdmc:/switch/RebelStrike-NX/cache/deko/: switch/deko/shader_cache.cpp loads it at start. It holds generated shader
code only, no game data. A change of uam, Tint, the post-pass or GXPipelineConfigVersion changes the compiler id,
and the console then ignores the pack until it is built again.

The compiler is switch/tools/shaderpack, built on first use into build-switch-shaderpack-<system>. It needs the
trees of a Switch build in this worktree: build-switch/aurora-deko, build-switch/_deps and ref/dawn. It runs on
macOS (Xcode's clang) and in the Docker image alike, with the same records out.

A mission is covered once its rows are in one of the lists, and any desktop build of the game writes them, without
a GPU or a window (tools/headless/run.sh, R2_CACHE_DIR). Flown that way, "Ralltiir" gave all 49 shaders the console
compiled on its first visit there; the PC releases' list had 5 of them.
"""
import argparse
import importlib.util
import lzma
import os
import platform
import sqlite3
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / f'build-switch-shaderpack-{platform.system().lower()}'
PIPELINES = ROOT / 'config/GLRE64/pipelines.db.xz'

spec = importlib.util.spec_from_file_location('seed_caches', Path(__file__).with_name('seed-caches.py'))
seeds = importlib.util.module_from_spec(spec)
spec.loader.exec_module(seeds)


def build_tool():
    subprocess.run(['cmake', '-S', ROOT / 'switch/tools/shaderpack', '-B', BUILD, '-G', 'Ninja',
                    '-DCMAKE_C_COMPILER=clang', '-DCMAKE_CXX_COMPILER=clang++',
                    f'-DPython3_EXECUTABLE={sys.executable}'], check=True, stdout=subprocess.DEVNULL)
    subprocess.run(['cmake', '--build', BUILD, '--target', 'shaderpack'], check=True, stdout=sys.stderr)
    return BUILD / 'shaderpack'


def read_rows(path, rows):
    db = sqlite3.connect(f'file:{path.resolve().as_posix()}?mode=ro', uri=True)
    n = 0
    for key in db.execute('SELECT type, config FROM pipeline_cache ORDER BY first_frame_used, rowid'):
        rows[key] = None
        n += 1
    db.close()
    return n


# Every distinct (type, config) of the databases, in the order the games met them.
def write_rows(out, dbs):
    rows = {}
    for path in dbs:
        with tempfile.NamedTemporaryFile(suffix='.db') as plain:
            source = path
            if path.suffix == '.xz':
                plain.write(lzma.decompress(path.read_bytes()))
                plain.flush()
                source = Path(plain.name)
            n = read_rows(source, rows)
        print(f'{path}: {n} rows')
    out.write_bytes(b''.join(struct.pack('<II', t, len(config)) + config for t, config in rows))
    print(f'{len(rows)} distinct rows')


def records(path):
    compiler, found, _ = seeds.read_dksh(path)
    return compiler, {key: payload for key, _, payload in found}


# Shaders by GLSL hash and stages by WGSL key, present on both sides: equal, byte for byte.
def verify(ours, theirs, path):
    mine, my_id = ours[1], ours[0]
    if theirs[0] != my_id:
        print(f'{path}: compiler id {theirs[0]:016x}, not {my_id:016x}: another build, not compared')
        return True
    ok = True
    for kind, what in (('shader', 'compiled shaders'), ('named', 'stage keys')):
        both = [k for k in mine if k[0] == kind and k in theirs[1]]
        same = sum(mine[k] == theirs[1][k] for k in both)
        print(f'{path}: {what}: {len(both)} in common, {same} identical')
        ok = ok and same == len(both)
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('outdir', type=Path)
    ap.add_argument('inputs', type=Path, nargs='*', default=[PIPELINES])
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    args = ap.parse_args()
    consoles = [p for p in args.inputs if p.read_bytes()[:4] == b'SWDK']
    dbs = [p for p in args.inputs if p not in consoles]
    args.outdir.mkdir(parents=True, exist_ok=True)
    rows, compiled = args.outdir / 'rows.tmp', args.outdir / 'compiled.tmp'
    tool = build_tool()
    write_rows(rows, dbs)
    result = subprocess.run([tool, rows, compiled, str(args.jobs)])
    rows.unlink()
    if not compiled.exists():
        sys.exit('shaderpack failed')
    ours = records(compiled)
    known = {k for p in consoles for k in records(p)[1] if k[0] == 'shader'}
    new = sum(k[0] == 'shader' and k not in known for k in ours[1])
    ok = all([verify(ours, records(p), p) for p in consoles])
    pack = args.outdir / 'initial_dksh_cache.bin'
    summary = {'dksh': seeds.pack_dksh(pack, consoles + [compiled])}
    compiled.unlink()
    (args.outdir / 'seed.json').write_text(seeds.json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    print(f"{pack}: {summary['dksh']['shaders']} shaders ({new} the consoles do not have), "
          f"{summary['dksh']['binding_records']} stages, {summary['dksh']['bytes'] / 1048576:.2f} MiB")
    if not ok:
        sys.exit('the console compiled something else from the same input: do not install this pack')
    if result.returncode:
        sys.exit('some rows did not compile (above): the pack holds the rest')


if __name__ == '__main__':
    main()
