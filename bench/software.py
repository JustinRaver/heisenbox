#!/usr/bin/env python3
"""Usage: bench/software.py PROGRAMS [--seeds N] [--first-seed N] [--only REGULAR_EXPRESSION] [--json FILE]
       bench/software.py --table FILE...

Runs heisenbox on real software and on the examples, and prints what it needed. PROGRAMS is a
folder with wal-3510200 and wal-3510300 from bench/sqlite/build.sh, and with withdraw-go and
withdraw-rust from examples/try.sh. --table joins what --json has saved."""
import argparse, json, pathlib, re, statistics, subprocess, tempfile

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('programs', type=pathlib.Path, nargs='?', default='.')
parser.add_argument('--seeds', type=int, default=1)
parser.add_argument('--first-seed', type=int, default=1)
parser.add_argument('--only', default='')
parser.add_argument('--json', type=pathlib.Path)
parser.add_argument('--table', type=pathlib.Path, nargs='+')
options = parser.parse_args()
here = pathlib.Path(__file__).resolve().parents[1]
examples = here / 'examples'

commands = {
    'SQLite 3.51.2, WAL-reset bug': ['--schedules', '100000', options.programs / 'wal-3510200'],
    'SQLite 3.51.3, the bug is fixed': ['--schedules', '100000', options.programs / 'wal-3510300'],
    'PostgreSQL 18, two sign-ups': [
        '--image', 'postgres:18-alpine', '--setup', (examples / 'postgres/setup.sh').read_text(),
        '--add', examples / 'postgres/signup.sh', '/box/signup.sh'],
    'Python 3.14, connection pool': ['--image', 'python:3.14-alpine', '--setup', 'python3 -c "import traceback"', '--add', examples / 'pool.py', 'python3', '/box/pool.py'],
    'Go, two withdrawals': [options.programs / 'withdraw-go'],
    'Rust, two withdrawals': [options.programs / 'withdraw-rust'],
}


def test(command, seed):
    with tempfile.TemporaryDirectory() as folder:
        search = [here / 'heisenbox', 'test', '--json', '--save', f'{folder}/world', '--seed', str(seed)]
        result = subprocess.run([*search, *command], capture_output=True, text=True)
    if result.returncode not in (0, 1):
        raise SystemExit(f'exit code {result.returncode}: {result.stderr.strip()}')
    result = json.loads(result.stdout)
    kept = {key: result[key] for key in ('found', 'schedules', 'schedule', 'seconds', 'seconds_to_failure', 'switches') if key in result}
    return kept | ({'outcome': result['failure']['outcome']} if result['found'] else {})


def table(files):
    runs = {}
    for file in files:
        for name, some in json.loads(file.read_text()).items():
            runs.setdefault(name, []).extend(some)
    print('| Program | Found | Schedules until then, median | Time, median | Decisions |\n|---|---:|---:|---:|---:|')
    for name, some in runs.items():
        found = [r for r in some if r['found']]
        cells = f'none in {some[0]["schedules"]:,} | {statistics.median(r["seconds"] for r in some):.0f} s | '
        if found:
            numbers = sorted(r['schedule'] + 1 for r in found)
            spread = '' if numbers[0] == numbers[-1] else f' ({numbers[0]:,} to {numbers[-1]:,})'
            decisions = sorted(r['switches'] for r in found)
            cells = (f'{statistics.median(numbers):,.0f}{spread} | {statistics.median(r["seconds_to_failure"] for r in found):.1f} s | '
                     + (f'{decisions[0]} to {decisions[-1]}' if decisions[0] < decisions[-1] else str(decisions[0])))
        print(f'| {name} | {len(found)} of {len(some)} | {cells} |')


if options.table:
    table(options.table)
    raise SystemExit

results = {}
print('| Program | Seed | Schedule | Time | Decisions | Failure |\n|---|---:|---:|---:|---:|---|')
for name, command in commands.items():
    if not re.search(options.only, name):
        continue
    for seed in range(options.first_seed, options.first_seed + options.seeds):
        r = test(command, seed)
        results.setdefault(name, []).append(r)
        if r['found']:
            cells = f'{r["schedule"]:,} | {r["seconds_to_failure"]:.1f} s | {r["switches"]} | {r["outcome"]}'
        else:
            cells = f'none in {r["schedules"]:,} | {r["seconds"]:.1f} s | | '
        print(f'| {name} | {seed} | {cells} |', flush=True)
if options.json:
    options.json.write_text(json.dumps(results, indent=1))
