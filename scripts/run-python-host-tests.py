#!/usr/bin/env python3
# PROJECT:     LoonieWDDM
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Run the host-native Python graphics tests against a source tree, no OS build needed
# COPYRIGHT:   Copyright 2026 LoonieWDDM contributors
#
# Usage: scripts/run-host-tests.py [--root src] [--cc gcc] [--timeout 120] [filter...]
import argparse, concurrent.futures, os, pathlib, subprocess, sys

HERE = pathlib.Path(__file__).resolve().parent.parent
p = argparse.ArgumentParser()
p.add_argument('--root', type=pathlib.Path, default=HERE / 'src')
p.add_argument('--cc', default='gcc')
p.add_argument('--cxx', default='g++')
p.add_argument('--timeout', type=int, default=120)
p.add_argument('-v', action='store_true', help='print the output of failing tests')
p.add_argument('filter', nargs='*')
a = p.parse_args()
root = a.root.resolve()
tests = sorted((root / 'submodules/host-tests').glob('*/*-test.py'))
# system-runtime-test.py reads a finished installation ISO, not a source tree
tests = [t for t in tests if t.name != 'system-runtime-test.py']
tests = [t for t in tests if not a.filter or any(f in str(t.relative_to(root)) for f in a.filter)]


def run(test):
    text = test.read_text(errors='replace')
    cmd = [sys.executable, '-B', str(test)]
    cmd += ['--root', str(root)] if '--root' in text else [str(root)]
    if "'--cc'" in text: cmd += ['--cc', a.cc]
    if "'--cxx'" in text: cmd += ['--cxx', a.cxx]
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', timeout=a.timeout, cwd=root)
        return test, r.returncode, r.stdout + r.stderr
    except subprocess.TimeoutExpired:
        return test, 'timeout', ''


failed = 0
with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
    for test, code, out in pool.map(run, tests):
        ok = code == 0
        failed += not ok
        last = (out.strip().split('\n') or [''])[-1][:150]
        print(f"{'pass' if ok else 'FAIL'}  {test.relative_to(root / 'submodules/host-tests')}" + ('' if ok else f'  [{code}] {last}'))
        if a.v and not ok: print(out)
print(f'{len(tests)} tests, {failed} failed')
sys.exit(1 if failed else 0)
