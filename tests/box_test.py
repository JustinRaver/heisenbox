#!/usr/bin/env python3
"""Drives the command line with small programs whose faults are known.

    tests/box_test.py [--state FILE] [NAME…]

--state writes the hash of the machine at the end of each failure to a file, so that
different computers can be compared.
"""
import concurrent.futures, io, json, os, pathlib, subprocess, sys, tarfile, tempfile

HERE = pathlib.Path(__file__).resolve().parent
HEISENBOX = HERE.parent / 'heisenbox'
states = {}
tests = []


def test(function):
    tests.append(function)
    return function


class Box:
    """A folder with the test programs in it."""

    def __init__(self, folder):
        self.folder = pathlib.Path(folder)
        with tarfile.open(HERE / 'programs' / 'programs.tar') as tar:
            tar.extractall(self.folder, filter='data')

    def call(self, *arguments):
        return subprocess.run([HEISENBOX, *map(str, arguments)], cwd=self.folder, capture_output=True, text=True, timeout=300)

    def refuses(self, *arguments, because=''):
        result = self.call(*arguments)
        assert result.returncode in (2, 3), f'{arguments}: {result}'
        assert result.stderr.startswith('heisenbox: ') and because in result.stderr, f'{arguments}: {result.stderr}'

    def search(self, program, *options, expect=1):
        result = self.call('test', '--json', *options, self.folder / program)
        assert result.returncode == expect, f'exit code {result.returncode}: {result.stderr}{result.stdout[:500]}'
        return json.loads(result.stdout)

    def replay(self, program):
        result = self.call('replay', '--json', self.folder / f'{program}.world')
        assert result.returncode == 1, result.stderr
        return json.loads(result.stdout)


def places(failure, kind):
    """Where the steps of this kind happen: thread, first line of the program's own code."""
    found = []
    for step in failure['steps']:
        if step['step'] == kind:
            own = [f for f in step['stack'] if f['file']]
            found.append((step['thread'], f'{own[0]["file"].rsplit("/", 1)[-1]}:{own[0]["line"]}' if own else None))
    return found


def equal(actual, expected):
    assert actual == expected, f'{actual!r} instead of {expected!r}'


@test
def lost_update(box):
    found = box.search('counter')
    failure = found['failure']
    equal((failure['outcome'], failure['output'], found['switches']), ('exit code 1', 'balance 70\n', 1))
    equal(places(failure, 'stop'), [(2, 'counter.c:9')])
    equal([(s['thread'], s['access'], s['memory'], s['value']) for s in failure['steps'] if s['step'] == 'access'],
          [(2, 'read', 'balance', 100), (3, 'read', 'balance', 100), (3, 'write', 'balance', 50), (2, 'write', 'balance', 70),
           (1, 'read', 'balance', 70)])
    last = failure['steps'][-1]
    equal((last['expected']['value'], last['expected']['written_by']), (20, 3))
    equal([t['name'] for t in failure['threads']], ['main', 'spend', 'spend'])


@test
def deadlock(box):
    found = box.search('deadlock')
    failure = found['failure']
    equal((failure['outcome'], failure['hangs'], found['switches']), ('hangs: every thread waits', True, 1))
    waiting = {t['name']: [f['line'] for f in t['stack'] if f['file']][0] for t in failure['threads'] if t['waits']}
    equal(waiting, {'main': 29, 'move_right': 9, 'move_left': 18})


@test
def use_after_free(box):
    found = box.search('cache')
    failure = found['failure']
    equal((failure['outcome'], found['switches']), ('killed by SIGABRT', 1))
    late = [s for s in failure['steps'] if s['step'] == 'access' and s['after_free']]
    equal([(s['thread'], s['access'], s['memory']) for s in late], [(2, 'read', 'block A')])
    block = failure['blocks'][0]
    equal((block['size'], block['allocated_by'], block['freed_by']), (16, 1, 3))
    equal([f['function'] for f in block['stack'] if f['file']], ['make_entry', 'main'])
    equal([f['function'] for f in block['freed_stack'] if f['file']], ['replace'])


@test
def library_with_debug_information(box):
    failure = box.search('library')['failure']
    equal((failure['outcome'], failure['output']), ('exit code 1', 'balance 70\n'))
    equal([t['name'] for t in failure['threads']], ['main', 'spend', 'spend'])
    shown = box.call('replay', box.folder / 'library.world').stdout
    for line in ('library.c:37 spend, in library_get', 'library.c:38 spend, in library_set', 'reads balance = 100', 'writes balance = 50 (was 100)'):
        assert line in shown, f'{line!r} is missing in\n{shown}'


@test
def lost_wakeup(box):
    failure = box.search('wakeup')['failure']
    equal(failure['outcome'], 'hangs: every thread waits')
    equal([t['name'] for t in failure['threads'] if t['alive']], ['main', 'consume'])


@test
def sleep_is_no_synchronization(box):
    found = box.search('sleep')
    failure = found['failure']
    equal((failure['output'], found['switches']), ('answer 0\n', 1))
    assert [s for s in failure['steps'] if s['step'] == 'stop' and s['delay_ns'] > 50e6], 'no delay in the story'


@test
def late_answer(box):
    found = box.search('timeout')
    failure = found['failure']
    equal((failure['output'], found['switches']), ('-1 4\n', 1))
    assert [s for s in failure['steps'] if s['step'] == 'stop' and s['delay_ns'] >= 200e6], 'no delay in the story'
    calls = [(s['thread'], s['call']) for s in failure['steps'] if s['step'] == 'system-call']
    equal([call for thread, call in calls if thread == 1], ['read(3) = -1 EAGAIN', 'write(3) = 4', 'read(3) = 4'])
    equal((calls[-2][0], calls[-1]), (2, (1, 'read(3) = 4')))


@test
def two_processes(box):
    failure = box.search('processes')['failure']
    equal((failure['outcome'], failure['output']), ('exit code 1', 'done 2 times\n'))
    calls = [(s['thread'], s['call'].split(' = ')[0]) for s in failure['steps'] if s['step'] == 'system-call']
    equal(calls, [(2, 'faccessat("/tmp/done")'), (3, 'faccessat("/tmp/done")'), (3, 'openat("/tmp/done")'), (2, 'openat("/tmp/done")')])


@test
def correct_program(box):
    found = box.search('queue', '--schedules', 3000, expect=0)
    equal((found['found'], found['schedules']), (False, 3000))
    assert found['different'] > 1000, f'only {found["different"]} different schedules'


@test
def same_result_for_any_number_of_workers(box):
    results = []
    for workers in (1, 2, 5):
        found = box.search('cache', '--workers', workers, '--seed', 7)
        results.append((found['schedule'], found['different'], found['switches'], found['failure']))
    equal(results[1], results[0])
    equal(results[2], results[0])


@test
def replay_repeats_the_failure(box):
    for program in ('counter', 'deadlock', 'cache', 'wakeup', 'sleep', 'timeout', 'processes'):
        found = box.search(program)
        first, second = box.replay(program), box.replay(program)
        equal(first['failure'], found['failure'])
        equal(second, first)
        states[program] = first['failure']['state']


@test
def damaged_worlds(box):
    box.search('counter')
    good = (box.folder / 'counter.world').read_bytes()
    for name, bad in {'empty': b'', 'cut': good[:len(good) // 2], 'other': b'#!/bin/sh\n' + good, 'guest': good.replace(b'guest ', b'guest 1', 1)}.items():
        (box.folder / f'{name}.world').write_bytes(bad)
        box.refuses('replay', f'{name}.world')


@test
def what_the_program_gets(box):
    (box.folder / 'note').write_text('hello\n')
    show = box.folder / 'show'
    result = box.call('run', '--add', f'{box.folder / "note"}:/data/note', '--env', 'GREETING=hi', '--dir', '/data', '--user', '1000', show, 'note', 'x y')
    equal((result.returncode, result.stdout), (0, 'note: hello\nx y\nGREETING=hi dir=/data uid=1000\n'))
    (box.folder / 'root' / 'bin').mkdir(parents=True)
    (box.folder / 'tiny_shell').rename(box.folder / 'root' / 'bin' / 'sh')
    result = box.call('run', '--setup', 'prepare something', '--root', 'root', './show', '/made')
    equal((result.returncode, result.stdout.splitlines()[0]), (0, '/made: prepare something'))


@test
def processes_of_the_setup(box):
    (box.folder / 'root' / 'bin').mkdir(parents=True)
    (box.folder / 'tiny_shell').rename(box.folder / 'root' / 'bin' / 'sh')
    result = box.call('test', '--json', '--setup', 'start a server', '--root', 'root', './counter')
    equal(result.returncode, 1)
    failure = json.loads(result.stdout)['failure']
    equal([(t['thread'], t['name'], t['alive'], t['ends_the_program']) for t in failure['threads']],
          [(1, 'main', False, True), (2, 'spend', False, False), (3, 'spend', False, False), (4, 'sh', True, False)])


@test
def how_a_program_ends(box):
    show = box.folder / 'show'
    equal(box.call('run', show, 'exit', 7).returncode, 7)
    equal(box.call('run', show, 'raise', 9).returncode, 137)
    equal(box.call('run', '--timeout', 5, show, 'wait').returncode, 3)


@test
def root_from_a_tar(box):
    long_name = 'a' * 120 + '/' + 'b' * 90
    for format in (tarfile.USTAR_FORMAT, tarfile.GNU_FORMAT, tarfile.PAX_FORMAT):
        with tarfile.open(box.folder / 'root.tar', 'w', format=format) as tar:
            tar.add(box.folder / 'show', 'bin/show')
            for name, text in {'etc/motd': 'welcome\n', long_name: 'far away\n'}.items():
                entry = tarfile.TarInfo(name)
                entry.size = len(text)
                tar.addfile(entry, io.BytesIO(text.encode()))
            link = tarfile.TarInfo('link')
            link.type, link.linkname = tarfile.SYMTYPE, 'etc/motd'
            tar.addfile(link)
            hard = tarfile.TarInfo('hard')
            hard.type, hard.linkname = tarfile.LNKTYPE, 'etc/motd'
            tar.addfile(hard)
        result = box.call('run', '--root', 'root.tar', '/bin/show', '/link', '/hard', f'/{long_name}')
        equal((result.returncode, result.stdout.splitlines()[:3]), (0, ['/link: welcome', '/hard: welcome', f'/{long_name}: far away']))


@test
def wrong_use(box):
    equal(box.call().returncode, 2)
    for arguments in (['test'], ['dance'], ['test', '--schedules'], ['test', '--schedules', 'many', 'counter'], ['test', 'missing'],
                      ['test', '--unknown', 'counter'], ['replay', 'missing.world'], ['run', HERE / 'box_test.py']):
        box.refuses(*arguments)
    (box.folder / 'root').mkdir()
    for command in ('test', 'run'):
        box.refuses(command, '--root', 'root', '/bin/nothing', because='does not exist in the box')
        box.refuses(command, '--dir', '/nowhere', './show', because='working directory does not exist')
        box.refuses(command, '--setup', 'true', './show', because='shell it needs, does not exist')


@test
def python_lines(box):
    def scripts(items):
        return [s and (s['file'], s['line'], s['function']) for s in (item['script'] for item in items)]

    def line(number, function='Pool.take'):
        return ('/app/pool.py', number, function)

    for version, main in (('3.13', 'vérifier'), ('3.14', 'vérλ')):
        result = box.call('test', '--json', '--save', f'{version}.world', './snake', version)
        equal((result.returncode, result.stderr), (1, ''))
        failure = json.loads(result.stdout)['failure']
        accesses = [(s['thread'], s['access'], s['script']['line']) for s in failure['steps'] if s['step'] == 'access']
        equal(accesses, [(2, 'read', 26), (3, 'read', 26), (3, 'write', 27), (2, 'write', 27)] + ([(1, 'read', 40)] if version == '3.13' else []))
        equal(scripts(s for s in failure['steps'] if s['step'] == 'stop'), [line(27)])
        equal(scripts(s for s in failure['steps'] if s['step'] == 'continue'), [None])
        shown = box.call('replay', f'{version}.world').stdout
        for text in ('pool.py:26 Pool.take', 'pool.py:27 Pool.take', f'pool.py:40 {main}'):
            assert text in shown, f'{text!r} is missing in\n{shown}'
        assert 'snake.c:2' not in shown.split('a run that passes')[0], shown
    # The 3.14 program hangs, so its main thread lives at the end.
    equal(scripts(failure['threads']), [line(40, 'vérλ'), None, None])
    assert 'thread 1 (main) waits at\n    pool.py:40 vérλ\n' in shown, shown


@test
def python_memory_that_makes_no_sense(box):
    for damage in ('cycle', 'pointer', 'frames', 'code', 'text', 'table', 'offsets', 'version', 'threaded'):
        result = box.call('test', '--json', './snake', '3.14', damage)
        equal((damage, result.returncode, result.stderr), (damage, 1, ''))
        failure = json.loads(result.stdout)['failure']
        equal((damage, {item['script'] for item in failure['steps'] + failure['threads']}), (damage, {None}))


@test
def no_python_no_script(box):
    failure = box.search('counter')['failure']
    assert not [item for item in failure['steps'] + failure['threads'] if 'script' in item], failure


def run(function):
    with tempfile.TemporaryDirectory() as folder:
        try:
            function(Box(folder))
        except Exception as error:
            return f'{type(error).__name__}: {error}'


def main():
    arguments, state_file = sys.argv[1:], None
    if '--state' in arguments:
        at = arguments.index('--state')
        state_file = arguments[at + 1]
        del arguments[at:at + 2]
    chosen = [t for t in tests if not arguments or t.__name__ in arguments]
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
        for function, error in zip(chosen, pool.map(run, chosen)):
            print(f'{"FAIL" if error else "ok  "} {function.__name__}{": " + error if error else ""}', flush=True)
            failed += error is not None
    print(f'box: {len(chosen)} tests, {failed} failed')
    if state_file:
        pathlib.Path(state_file).write_text(''.join(f'{name} {states[name]}\n' for name in sorted(states)))
    sys.exit(failed != 0)


if __name__ == '__main__':
    main()
