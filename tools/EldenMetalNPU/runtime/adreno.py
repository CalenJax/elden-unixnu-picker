#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Rebuild only Turnip's command encoder in an existing trusted Darwin Meson build."""
import argparse
import hashlib
import json
from pathlib import Path
import shlex
import shutil
import subprocess

SOURCE = 'c318ad78ea331580426b042337d3505dbe2b35e6eb18ed912b275124129feead'
UNIT = Path('src/freedreno/vulkan/tu_cmd_buffer.cc')


def build(mesa, meson, archive, out, ar):
    src = mesa / UNIT
    if out.exists() or out.is_relative_to(mesa) or out.is_relative_to(meson):
        raise ValueError('use a fresh directory outside the build and source trees')
    if hashlib.sha256(src.read_bytes()).hexdigest() != SOURCE:
        raise ValueError('expected matching Darwin-patched Turnip sources')
    db = json.loads((meson / 'compile_commands.json').read_text())
    entry, = (row for row in db if (meson / row['file']).resolve() == src)
    args = shlex.split(entry['command'])
    if (Path(entry['directory']).resolve() != meson or '-MD' not in args or
            args[-2:] != ['-c', entry['file']] or '-o' in args[:args.index('-MD')]):
        raise ValueError('unexpected compiler command')
    member = src.name + '.o'

    def members(path):
        return subprocess.check_output([ar, 't', path], text=True).splitlines()

    before = members(archive)
    if before.count(member) != 1:
        raise ValueError('expected exactly one command encoder')
    staged = out / UNIT
    staged.parent.mkdir(parents=True)
    shutil.copyfile(src, staged)
    patch = Path(__file__).with_name('adreno.patch').resolve()
    subprocess.run(['git', 'apply', '--no-index', '--whitespace=error', patch], cwd=out, check=True)
    if staged.read_bytes() == src.read_bytes():
        raise ValueError('patch did not reach the staged source')
    obj = out / member
    subprocess.run(args[:args.index('-MD')] + [f'-ffile-prefix-map={out}/=', '-c', staged, '-o', obj], cwd=meson, check=True)
    if str(out).encode() in obj.read_bytes():
        raise ValueError('build path embedded in command encoder')
    lib = out / 'libadreno.a'
    shutil.copyfile(archive, lib)
    subprocess.run([ar, 'rcs', lib, obj], check=True)
    if members(lib) != before or subprocess.check_output([ar, 'p', lib, member]) != obj.read_bytes():
        raise ValueError('archive does not contain the tested object')
    print(hashlib.sha256(lib.read_bytes()).hexdigest(), lib)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('mesa', 'meson', 'archive', 'out'):
        parser.add_argument(key, type=Path)
    parser.add_argument('--ar', default='llvm-ar')
    args = parser.parse_args()
    build(args.mesa.resolve(), args.meson.resolve(), args.archive.resolve(), args.out.resolve(), args.ar)
