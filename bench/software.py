#!/usr/bin/env python3
"""Usage: bench/software.py PROGRAMS [--seeds N] [--only REGULAR_EXPRESSION]

Runs heisenbox on real software and on the examples, and prints what it needed. PROGRAMS is a
folder with wal-3510200 and wal-3510300 from bench/sqlite/build.sh, and with withdraw-go and
withdraw-rust from examples/try.sh."""
import argparse, json, pathlib, re, subprocess, tempfile

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('programs', type=pathlib.Path)
parser.add_argument('--seeds', type=int, default=1)
parser.add_argument('--first-seed', type=int, default=1)
parser.add_argument('--only', default='')
options = parser.parse_args()
here = pathlib.Path(__file__).resolve().parents[1]
examples = here / 'examples'

commands = {
    'SQLite 3.51.2, WAL-reset bug': ['--schedules', '100000', options.programs / 'wal-3510200'],
    'SQLite 3.51.3, the bug is fixed': ['--schedules', '100000', options.programs / 'wal-3510300'],
    'PostgreSQL 18, two sign-ups': [
        '--image', 'postgres:18-alpine', '--setup', (examples / 'postgres/setup.sh').read_text(),
        '--add', examples / 'postgres/signup.sh', '/box/signup.sh'],
    'Python 3.14, connection pool': ['--image', 'python:3.14-alpine', '--add', examples / 'pool.py', 'python3', '/box/pool.py'],
    'Go, two withdrawals': ['--env', 'GOMAXPROCS=4', options.programs / 'withdraw-go'],
    'Rust, two withdrawals': [options.programs / 'withdraw-rust'],
}


def test(command, seed):
    with tempfile.TemporaryDirectory() as folder:
        search = [here / 'heisenbox', 'test', '--json', '--save', f'{folder}/world', '--seed', str(seed)]
        result = subprocess.run([*search, *command], capture_output=True, text=True)
    if result.returncode not in (0, 1):
        raise SystemExit(f'exit code {result.returncode}: {result.stderr.strip()}')
    return json.loads(result.stdout)


print('| Program | Seed | Schedule | Time | Decisions | Failure |\n|---|---:|---:|---:|---:|---|')
for name, command in commands.items():
    if not re.search(options.only, name):
        continue
    for seed in range(options.first_seed, options.first_seed + options.seeds):
        r = test(command, seed)
        if r['found']:
            cells = f'{r["schedule"]:,} | {r["seconds_to_failure"]:.1f} s | {r["switches"]} | {r["failure"]["outcome"]}'
        else:
            cells = f'none in {r["schedules"]:,} | {r["seconds"]:.1f} s | | '
        print(f'| {name} | {seed} | {cells} |', flush=True)
