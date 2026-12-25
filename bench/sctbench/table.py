#!/usr/bin/env python3
"""Usage: table.py RESULTS.json... [--save SHORT.json]

Joins results of run.py (files are called SEARCH-SEED.json, or were made by --save) and prints
them as a Markdown table next to the numbers that others have published: the mean number of runs
up to the first failure."""
import argparse, json, pathlib, statistics

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('files', type=pathlib.Path, nargs='+')
parser.add_argument('--save', type=pathlib.Path, help='keep what the table needs in this file')
options = parser.parse_args()
here = pathlib.Path(__file__).parent


def short(run):
    kept = {key: run[key] for key in ('error', 'found', 'schedules', 'schedule', 'switches', 'seconds') if key in run}
    return kept | ({'outcome': run['failure']['outcome']} if run.get('failure') else {})


runs = {}  # search -> program -> list of runs
for file in options.files:
    content = json.loads(file.read_text())
    if not any(search in content for search in ('guided', 'pct', 'random')):
        content = {file.stem.split('-')[0]: content}
    for search, programs in content.items():
        for name, some in programs.items():
            runs.setdefault(search, {}).setdefault(name, []).extend(map(short, some))
if options.save:
    options.save.write_text(json.dumps(runs, separators=(',', ':')).replace('},"', '},\n"') + '\n')

lines = [line.split('\t') for line in (here / 'published.tsv').read_text().splitlines() if line[0] != '#']
published = {line[0]: dict(zip(lines[0][1:], line[1:])) for line in lines[1:]}


def mean(some):
    found = [r['schedule'] + 1 for r in some if r.get('found')]
    if not found:
        return '-'
    star = '' if len(found) == len(some) else f' ({len(found)} of {len(some)})'
    return f'{statistics.mean(found):,.0f}{star}'


searches = [s for s in ('guided', 'pct', 'random') if s in runs]
others = ['RFF', 'PERIOD', 'POS', 'PCT3']
always_fail = {name for name in runs[searches[0]]
               if all(r.get('found') and r['schedule'] == 0 for s in searches for r in runs[s][name])}
print('| Program | ' + ' | '.join(searches) + ' | decisions | ' + ' | '.join(others) + ' |')
print('|---|' + '---:|' * (len(searches) + 1 + len(others)))
for name in runs[searches[0]]:
    if name in always_fail:
        continue
    cells = [mean(runs[s][name]) for s in searches]
    needed = [r['switches'] for s in searches for r in runs[s][name] if r.get('found')]
    cells.append(str(min(needed)) if needed else '')
    cells += [published.get(name, {}).get(o, '') for o in others]
    print(f'| {name} | ' + ' | '.join(cells) + ' |')

print(f'\nThe other {len(always_fail)} programs fail in the first run, whatever the seed: '
      + ', '.join(sorted(name.split('/')[1] for name in always_fail)) + '.\n')
for search in searches:
    programs = runs[search]
    trials = [r for some in programs.values() for r in some]
    always = sum(all(r.get('found') for r in some) for some in programs.values())
    ever = sum(any(r.get('found') for r in some) for some in programs.values())
    errors = sum('error' in r for r in trials)
    print(f'- **{search}**: {always} of {len(programs)} programs fail in every trial, {ever} in at least one; '
          f'{sum(bool(r.get("found")) for r in trials)} of {len(trials)} trials' + (f'; {errors} ERRORS' if errors else ''))
