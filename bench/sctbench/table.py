#!/usr/bin/env python3
"""Usage: table.py RESULTS.json... [--save SHORT.json] [--short]

Joins results of run.py and prints them as Markdown tables: how much each search finds, and the mean number of runs up
to the first failure of each program next to the numbers that others have published. The files are called
SEARCH-SEED.json, or million-SEARCH-SEED.json for up to a million runs, or were made by --save."""
import argparse, json, pathlib, re, statistics

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument('files', type=pathlib.Path, nargs='+')
parser.add_argument('--save', type=pathlib.Path, help='keep what the tables need in this file')
parser.add_argument('--short', action='store_true', help='only the first table')
options = parser.parse_args()
here = pathlib.Path(__file__).parent
SEARCHES = ('guided', 'pct', 'random')


def short(run):
    kept = {key: run[key] for key in ('error', 'found', 'schedules', 'schedule', 'switches', 'seconds') if key in run}
    return kept | ({'outcome': run['failure']['outcome']} if run.get('failure') else {})


sets = {'runs': {}, 'million': {}}  # search -> program -> list of runs
for file in options.files:
    content = json.loads(file.read_text())
    if content.keys() != sets.keys():
        search = re.search('|'.join(SEARCHES), file.stem)[0]
        content = {'million' if file.stem.startswith('million') else 'runs': {search: content}}
    for name, searches in content.items():
        for search, programs in searches.items():
            for program, some in programs.items():
                sets[name].setdefault(search, {}).setdefault(program, []).extend(map(short, some))
if options.save:
    options.save.write_text(json.dumps(sets, separators=(',', ':')).replace('},"', '},\n"') + '\n')
runs, million = sets['runs'], sets['million']
searches = [s for s in SEARCHES if s in runs]

lines = [line.split('\t') for line in (here / 'published.tsv').read_text().splitlines() if line[0] != '#']
published = {line[0]: dict(zip(lines[0][1:], line[1:])) for line in lines[1:]}
others = lines[0][1:]


def found(some):
    return [r['schedule'] + 1 for r in some if r.get('found')]


def mean(some):
    if not found(some):
        return '-'
    star = '' if len(found(some)) == len(some) else f' ({len(found(some))} of {len(some)})'
    return f'{statistics.mean(found(some)):,.0f}{star}'


def always_found(cells):
    return sum(cell not in ('', '-') and '*' not in cell for cell in cells)


print('| Search | Fail with every seed | Fail with at least one | All trials |\n|---|---:|---:|---:|')
for search in searches:
    trials = [r for some in runs[search].values() for r in some]
    always = sum(len(found(some)) == len(some) for some in runs[search].values())
    ever = sum(bool(found(some)) for some in runs[search].values())
    errors = sum('error' in r for r in trials)
    print(f'| `{search}` | {always} of {len(runs[search])} | {ever} | {len(found(trials)):,} of {len(trials):,}'
          + (f', {errors} ERRORS' if errors else '') + ' |')

common = [name for name in runs[searches[0]] if name in published]
here_always = [f'`{s}` {sum(len(found(runs[s][name])) == len(runs[s][name]) for name in common)}' for s in searches]
there_always = [f'{other} {always_found(published[name][other] for name in common)}' for other in others]
print(f'\nOf the {len(common)} programs that the RFF paper has as well, these fail in every trial: '
      + ', '.join(here_always) + '; in the paper ' + ', '.join(there_always) + '.')

for search in million:
    for program, some in million[search].items():
        needed = sorted(found(some))
        spread = f', after {needed[0]:,} to {needed[-1]:,} runs (median {statistics.median(needed):,.0f})' if needed else ''
        print(f'\n{program.split("/")[0]} with up to a million runs, `{search}`: {len(needed)} of {len(some)} seeds{spread}.')
if options.short:
    raise SystemExit

always_fail = {name for name in runs[searches[0]]
               if all(r.get('found') and r['schedule'] == 0 for s in searches for r in runs[s][name])}
print('\n| Program | ' + ' | '.join(searches) + ' | Decisions | ' + ' | '.join(others) + ' |')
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
      + ', '.join(sorted(name.split('/')[1] for name in always_fail)) + '.')
