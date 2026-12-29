#!/usr/bin/env python3
# PROJECT:     LoonieDX
# LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
# PURPOSE:     Put the results of the same tests from several runs side by side, as checks/failures
# COPYRIGHT:   Copyright 2026 LoonieDX contributors
#
# Usage: results.py [-d] <result folder>...    -d shows only tests that differ, failed or did not finish
import os, re, sys

args = sys.argv[1:]
only = '-d' in args
runs = [a for a in args if a != '-d']


def summary(path):
    try:
        text = open(path, 'rb').read().decode('latin-1').replace('\r', '')
    except OSError:
        return 'missing'
    parts = re.findall(r'(\d+) tests executed \(\d+ marked as todo, (?:.*?)(\d+) failures?\), (\d+) skipped', text)
    out = '%d/%d' % (sum(int(x[0]) for x in parts), sum(int(x[1]) for x in parts)) if parts else 'none'
    skipped = sum(int(x[2]) for x in parts)
    if skipped: out += ' s%d' % skipped
    end = re.search(r'TRUN (\w+) exit (\w+)', text)
    if not end: out += ' UNFINISHED'
    elif end[1] == 'TIMEOUT': out += ' TIMEOUT'
    elif len(end[2]) == 8: out += ' CRASH ' + end[2]
    return out


names = sorted({f[:-4] for r in runs if os.path.isdir(r) for f in os.listdir(r) if f.endswith('.txt')})
for n in names:
    row = [summary(os.path.join(r, n + '.txt')) for r in runs]
    if only and len(set(row)) == 1 and re.match(r'\d+/0( s\d+)?$', row[0]): continue
    print('%-45s %s' % (n, ' | '.join('%-28s' % x for x in row)))
if not names: sys.exit('no results in ' + ' '.join(runs))
