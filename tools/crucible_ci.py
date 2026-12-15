#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
"""Crucible's CI in one command, as three runs side by side, each in its own build tree (RFOUNDRY_CI_OUT):

    checks  tools/ci.sh's steps other than firmware (registry, host, codeplug, python, licenses...), build/ci
    arm     the firmware of the boards built natively, build/ci-arm
    csky    the firmware of the C-SKY boards, in tools/docker/csky-toolchain/run.sh, build/ci-csky

    python3 tools/crucible_ci.py                    the release gate: every step, every board in crucible.toml
    python3 tools/crucible_ci.py --quick            default and maximal builds only
    python3 tools/crucible_ci.py --board a,b --steps host,python,firmware   a fix PR: the boards it touches
    python3 tools/crucible_ci.py --dry-run ...      print the commands, run nothing

Other tools/ci.sh options pass through. The checks and arm runs go through uv with pytest, pyserial and numpy (the
HIL steps need them) unless --no-uv; put the Arm toolchain on PATH first. The run fails unless every run passes AND
each board selected has a "ci: ok <board> <config>:" line: a run whose toolchain is missing skips its boards and still
says "all checks passed". Logs: build/crucible-ci/<run>.log. CRUCIBLE.md "CI" says when to run what.

The runs share one tree, so none may write a file another reads. The board registry the image builds read
(tools/rfoundry/rfoundry/registry.json) is brought up to date once, before the runs start (`make registry`), and no run
backdates or rewrites it: tools/ci.sh checks a variant's registry in its own build tree (u197).
"""
import os
import re
import subprocess
import sys
import tomllib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CSKY_PLATFORM = 'hrc7000'
LOGS = 'build/crucible-ci'
SHARED_REGISTRY = 'tools/rfoundry/rfoundry/registry.json'
PREPARE = ['make', '-s', 'registry']	# before the runs: no run then regenerates the shared registry beside another


def radios(root=ROOT):
    with open(os.path.join(root, 'crucible.toml'), 'rb') as f:
        t = tomllib.load(f)
    return list(t['radios']['boards']) + [h['board'] for h in t.get('hidden', []) if 'board' in h]


def platform(board, root=ROOT, depth=0):
    """The board's PLATFORM from its board.mk, following an include of another board's board.mk."""
    with open(os.path.join(root, 'boards', board, 'board.mk')) as f:
        text = f.read()
    m = re.search(r'^\s*PLATFORM\s*:?=\s*(\S+)', text, re.MULTILINE)
    if m:
        return m.group(1)
    inc = re.search(r'^\s*include\s+boards/([\w-]+)/board\.mk', text, re.MULTILINE)
    return platform(inc.group(1), root, depth + 1) if inc and depth < 4 else ''


def ci_steps(root=ROOT):
    """tools/ci.sh's default steps (its STEPS= line)."""
    with open(os.path.join(root, 'tools', 'ci.sh')) as f:
        return re.search(r'^STEPS="([^"]+)"', f.read(), re.MULTILINE).group(1).split(',')


def split_args(argv):
    """(boards or None, steps or None, the other ci.sh args, dry_run, no_uv) from this tool's arguments."""
    boards = steps = None
    rest, dry, no_uv = [], False, False
    i = 0
    while i < len(argv):
        a = argv[i]
        if a in ('--board', '--steps') and i + 1 < len(argv):
            v = [x for x in argv[i + 1].split(',') if x]
            if a == '--board':
                boards = (boards or []) + v
            else:
                steps = v
            i += 2
            continue
        if a == '--dry-run':
            dry = True
        elif a == '--no-uv':
            no_uv = True
        else:
            rest.append(a)
        i += 1
    return boards, steps, rest, dry, no_uv


def plan(boards, steps, rest, all_boards, platform_of, no_uv=False):
    """The runs: [(name, argv, env extra, the boards it must report ok)]."""
    sel = boards if boards is not None else all_boards
    unknown = [b for b in sel if b not in all_boards]
    if unknown:
        raise ValueError('not a Crucible radio: ' + ','.join(unknown))
    steps = steps if steps is not None else ci_steps()
    uv = [] if no_uv else ['uv', 'run', '--no-project', '--with', 'pytest', '--with', 'pyserial', '--with', 'numpy']
    board_arg = ['--board', ','.join(sel)] if boards is not None else []
    runs = []
    other = [s for s in steps if s != 'firmware']
    if other:
        runs.append(('checks', uv + ['tools/ci.sh'] + rest + board_arg + ['--steps', ','.join(other)], {}, []))
    if 'firmware' in steps:
        csky = [b for b in sel if platform_of(b) == CSKY_PLATFORM]
        arm = [b for b in sel if b not in csky]
        fw = ['--steps', 'firmware'] + [a for a in rest if a in ('--quick', '--matrix')]
        if arm:
            runs.append(('arm', uv + ['tools/ci.sh', '--board', ','.join(arm)] + fw,
                         {'RFOUNDRY_CI_OUT': 'build/ci-arm'}, arm))
        if csky:
            inner = ' '.join(['RFOUNDRY_CI_OUT=build/ci-csky', 'tools/ci.sh', '--board', ','.join(csky)] + fw)
            runs.append(('csky', ['tools/docker/csky-toolchain/run.sh', 'sh', '-c', inner], {}, csky))
    return runs


def shared_registry_writes(ci_text):
    """The command lines of tools/ci.sh that name the shared registry, or make its `registry` goal without a
    REGISTRY_JSON= of their own: a run that backdates or rewrites it fails the image builds of the run beside it
    (rfoundry.boards warns on a stale copy, ci.sh fails on the warning)."""
    hits = []
    for n, line in enumerate(ci_text.splitlines(), 1):
        code = re.split(r'(?:^|\s)#', line, maxsplit=1)[0]
        make_registry = re.search(r'\bmake\b.*\sregistry(\s|$)', code) and 'REGISTRY_JSON=' not in code
        if SHARED_REGISTRY in code or make_registry:
            hits.append('%d: %s' % (n, line.strip()))
    return hits


def registry_stale(root=ROOT):
    """rfoundry.boards' stale warning, as every image build's codec_auto.py would print it, or ''."""
    r = subprocess.run([sys.executable, '-c', 'import sys; sys.path.insert(0, "tools/rfoundry"); '
                        'from rfoundry import boards'], cwd=root, capture_output=True, text=True)
    return '\n'.join(x for x in (r.stderr or '').splitlines() if 'warning:' in x or 'Error' in x)


def missing_ok(log_text, boards):
    """The boards with no "ci: ok <board> <config>:" line in the log."""
    return [b for b in boards if not re.search(r'^ci: ok +' + re.escape(b) + r' \S+:', log_text, re.MULTILINE)]


def run(argv):
    boards, steps, rest, dry, no_uv = split_args(argv)
    try:
        runs = plan(boards, steps, rest, radios(), platform, no_uv)
    except ValueError as e:
        print('crucible ci: ' + str(e), file=sys.stderr)
        return 2
    print('crucible ci: prepare: ' + ' '.join(PREPARE))
    for name, cmd, _, _ in runs:
        print(f'crucible ci: {name}: ' + ' '.join(cmd))
    if dry:
        return 0
    os.makedirs(os.path.join(ROOT, LOGS), exist_ok=True)
    if subprocess.run(PREPARE, cwd=ROOT).returncode != 0:
        print('crucible ci: FAILED: ' + ' '.join(PREPARE), file=sys.stderr)
        return 1
    # without a Python 3.11 the make only prints a note, and every image build would then fail on the stale warning
    stale = registry_stale()
    if stale:
        print('crucible ci: FAILED: the board registry is still stale after ' + ' '.join(PREPARE) +
              ' (a Python 3.11 for tools/rfoundry_python.sh?):\n' + stale, file=sys.stderr)
        return 1
    procs = []
    for name, cmd, extra, want in runs:
        log = open(os.path.join(ROOT, LOGS, name + '.log'), 'w')
        procs.append((name, subprocess.Popen(cmd, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT,
                             env={**os.environ, **extra}), log, want))
    bad = False
    for name, p, log, want in procs:
        code = p.wait()
        log.close()
        with open(log.name) as f:
            text = f.read()
        for line in text.splitlines():
            if line.startswith(('ci: FAIL', 'ci: all checks passed')):
                print(f'{name}: {line[:200]}')
        lost = missing_ok(text, want)
        if lost:
            print(f'{name}: FAIL no ok line for ' + ','.join(lost) + ' (toolchain missing?)')
        print(f'crucible ci: {name}: exit {code}, log {LOGS}/{name}.log')
        bad = bad or code != 0 or bool(lost)
    print('crucible ci: ' + ('FAILED' if bad else 'all runs passed'))
    return 1 if bad else 0


def self_test():
    plat = {'c1': CSKY_PLATFORM, 'c2': CSKY_PLATFORM, 'a1': 'stm32f4', 'a2': 'stm32f4'}.get
    allb = ['c1', 'a1', 'c2', 'a2']
    every = ci_steps()
    r = plan(None, None, [], allb, plat, no_uv=True)
    assert [x[0] for x in r] == ['checks', 'arm', 'csky'], r
    assert r[0][1] == ['tools/ci.sh', '--steps', ','.join(s for s in every if s != 'firmware')] and r[0][3] == [], r[0]
    assert r[1][1] == ['tools/ci.sh', '--board', 'a1,a2', '--steps', 'firmware'] and r[1][3] == ['a1', 'a2'], r[1]
    assert r[1][2] == {'RFOUNDRY_CI_OUT': 'build/ci-arm'}
    assert r[2][1][-1] == 'RFOUNDRY_CI_OUT=build/ci-csky tools/ci.sh --board c1,c2 --steps firmware' and \
        r[2][3] == ['c1', 'c2'], r[2]
    r = plan(['a2'], ['firmware'], ['--quick'], allb, plat, no_uv=True)
    assert len(r) == 1 and r[0][1] == ['tools/ci.sh', '--board', 'a2', '--steps', 'firmware', '--quick'], r
    r = plan(['c2'], ['host', 'firmware'], ['--quick'], allb, plat, no_uv=True)
    assert [x[0] for x in r] == ['checks', 'csky'] and r[0][1][-2:] == ['--steps', 'host'], r
    assert r[0][1][:4] == ['tools/ci.sh', '--quick', '--board', 'c2'] and r[1][1][-1].endswith('--quick'), r
    r = plan(None, ['host', 'python'], [], allb, plat, no_uv=True)
    assert len(r) == 1 and r[0][1] == ['tools/ci.sh', '--steps', 'host,python'], r
    assert plan(None, None, [], allb, plat)[0][1][:2] == ['uv', 'run']
    try:
        plan(['x9'], None, [], allb, plat)
        raise AssertionError('unknown board accepted')
    except ValueError:
        pass
    assert split_args(['--board', 'a,b', '--quick', '--dry-run', '--steps', 'firmware']) == \
        (['a', 'b'], ['firmware'], ['--quick'], True, False)
    log = 'ci: ok    c1 default: 1 bytes\nci: skip  c2: no csky-elf-gcc\n'
    assert missing_ok(log, ['c1', 'c2']) == ['c2']
    assert all(platform(b) for b in radios())
    # u197: the runs share one tree; tools/ci.sh's commands must not touch the registry the image builds read
    assert shared_registry_writes('# ' + SHARED_REGISTRY + '\n\tfoo  # ' + SHARED_REGISTRY + '\n') == []
    assert shared_registry_writes('\ttouch -t 200001010000 ' + SHARED_REGISTRY + '\n') != []
    assert shared_registry_writes('\tmake -s BOARD="$b" VARIANT="$v" registry > x.log\n') != []
    assert shared_registry_writes('\tmake -s BOARD="$b" REGISTRY_JSON="$OUT/r.json" registry > x.log\n') == []
    assert shared_registry_writes('\tmake -s registry\n') != []
    with open(os.path.join(ROOT, 'tools', 'ci.sh')) as f:
        hits = shared_registry_writes(f.read())
    assert not hits, 'tools/ci.sh names the shared registry, which a parallel run reads:\n  ' + '\n  '.join(hits)
    print('crucible ci: plan, arguments, ok-line and shared registry checks passed')
    return 0


if __name__ == '__main__':
    sys.exit(self_test() if sys.argv[1:] == ['--self-test'] else run(sys.argv[1:]))
