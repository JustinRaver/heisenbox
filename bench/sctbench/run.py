#!/usr/bin/env python3
"""Runs heisenbox on the programs that build.sh has made and counts the schedules it needs."""
import argparse, concurrent.futures, json, pathlib, re, shlex, statistics, subprocess, sys, tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('out', type=pathlib.Path, help='the folder given to build.sh')
parser.add_argument('--schedules', type=int, default=10000, help='give up after so many (10000)')
parser.add_argument('--time', type=float, default=0, help='give up after so many seconds (never)')
parser.add_argument('--seeds', type=int, default=1, help='repeat each program with so many seeds (1)')
parser.add_argument('--first-seed', type=int, default=1, help='the first one of them (1)')
parser.add_argument('--at-once', type=int, default=1, help='programs to test side by side (1)')
parser.add_argument('--workers', type=int, default=0, help='processes for each of them (one per processor)')
parser.add_argument('--search', default='guided', help='guided, pct or random (guided)')
parser.add_argument('--only', default='', help='a regular expression for the names')
parser.add_argument('--json', type=pathlib.Path, help='write all results to this file')
parser.add_argument('--heisenbox', type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[2] / 'heisenbox')
options = parser.parse_args()


def test(folder, seed):
    arguments = shlex.split((folder / 'args').read_text())
    with tempfile.TemporaryDirectory() as temporary:
        command = [options.heisenbox, 'test', '--json', '--save', f'{temporary}/world', '--schedules', str(options.schedules)]
        command += ['--seed', str(seed), '--search', options.search]
        command += ['--time', str(options.time)] if options.time else []
        command += ['--workers', str(options.workers)] if options.workers else []
        for extra in sorted(folder.iterdir()):
            command += ['--add', extra] if extra.name not in ('prog', 'args') else []
        result = subprocess.run([*command, folder / 'prog', *arguments], capture_output=True, text=True)
    if result.returncode not in (0, 1):
        return {'error': f'exit code {result.returncode}: {result.stderr.strip()[-200:]}'}
    return json.loads(result.stdout)


def summary(runs):
    errors = [r['error'] for r in runs if 'error' in r]
    if errors:
        return f'ERROR {errors[0]}'
    found = [r for r in runs if r['found']]
    if not found:
        return f'not found in {runs[0]["schedules"]} schedules, {statistics.median(r["seconds"] for r in runs):.1f} s'
    # A run without success counts with all its schedules, which makes the median a lower bound.
    needed = statistics.median(r['schedule'] if r['found'] else r['schedules'] for r in runs)
    return (f'{len(found)}/{len(runs)} schedule {needed:>7g}  switches {min(r["switches"] for r in found)}  '
            f'{statistics.median(r["seconds_to_failure"] for r in found):6.1f} s  {found[0]["failure"]["outcome"]}')


programs = {f'{p.parent.parent.name}/{p.parent.name}': p.parent for p in sorted(options.out.glob('*/*/prog'))}
programs = {name: folder for name, folder in programs.items() if re.search(options.only, name)}
with concurrent.futures.ThreadPoolExecutor(options.at_once) as pool:
    seeds = range(options.first_seed, options.first_seed + options.seeds)
    jobs = {name: [pool.submit(test, folder, seed) for seed in seeds] for name, folder in programs.items()}
    results = {}
    for name, runs in jobs.items():
        results[name] = [r.result() for r in runs]
        print(f'{name:55} {summary(results[name])}', flush=True)
print(f'found {sum(any(r.get("found") for r in runs) for runs in results.values())} of {len(results)}')
if options.json:
    options.json.parent.mkdir(parents=True, exist_ok=True)
    options.json.write_text(json.dumps(results, indent=1))
errors = sum('error' in r for runs in results.values() for r in runs)
if errors:
    sys.exit(f'{errors} runs ended with an error')
