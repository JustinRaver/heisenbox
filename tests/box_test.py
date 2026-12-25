#!/usr/bin/env python3
"""Drives the command line with small programs whose faults are known.

    tests/box_test.py [--state FILE] [NAME…]

--state writes the hash of the machine at the end of each failure to a file, so that
different computers can be compared.
"""
import concurrent.futures, io, json, os, pathlib, pty, re, shutil, signal, subprocess, sys, tarfile, tempfile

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

    def make_root(self):
        (self.folder / 'root' / 'bin').mkdir(parents=True)
        (self.folder / 'tiny_shell').rename(self.folder / 'root' / 'bin' / 'sh')

    def call(self, *arguments):
        return subprocess.run([HEISENBOX, *map(str, arguments)], cwd=self.folder, capture_output=True, text=True, timeout=300)

    def refuses(self, *arguments, because=''):
        result = self.call(*arguments)
        assert result.returncode in (2, 3), f'{arguments}: {result}'
        assert result.stderr.startswith('heisenbox: ') and because in result.stderr, f'{arguments}: {result.stderr}'

    def search(self, program, *options, arguments=(), expect=1):
        result = self.call('test', '--json', *options, self.folder / program, *arguments)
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


def decisive(failure):
    """The value that the thread which failed has read, and what a run that passes reads there."""
    steps = [s for s in failure['steps'] if 'expected' in s]
    equal(len(steps), 1)
    read, passing = steps[0], steps[0]['expected']
    return (read['thread'], read['memory'], read['value']), (passing['value'], passing['written_by'], passing.get('place'))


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
def code_and_data_in_one_page_of_the_file(box):
    steps = box.search('packed')['failure']['steps']
    equal({s['memory'] for s in steps if s['step'] == 'access'}, {'balance'})


@test
def library_of_go(box):
    box.search('golang')
    shown = box.call('replay', box.folder / 'golang.world').stdout
    for line in ('shop.go:11 customer, in library_get', 'shop.go:12 customer, in library_set'):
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
def one_instruction_for_many_variables(box):
    failure = box.search('getter')['failure']
    equal(decisive(failure), ((1, 'items', 1), (2, 3, 'getter.c:11 count')))
    equal({s['memory'] for s in failure['steps'] if s['step'] == 'access'}, {'items'})


@test
def neighbouring_fields(box):
    failure = box.search('fields')['failure']
    equal(decisive(failure), ((4, 's.data', 0), (42, 2, 'fields.c:8 put_data')))
    equal([(s['thread'], s['text'], 'place' in s) for s in failure['steps'] if s['step'] == 'stop'], [(2, 'could begin now, but is left waiting', False)])


@test
def neighbours_in_eight_bytes(box):
    failure = box.search('pair')['failure']
    equal([s['memory'] for s in failure['steps'] if s['step'] == 'skipped'], ['queue.head, queue.tail'])


@test
def memory_that_the_kernel_writes(box):
    failure = box.search('receive')['failure']
    equal(decisive(failure), ((3, 'record[0]', 0), (7, 2, 'receive.c:10 receive, in read')))
    failure = box.search('receive', arguments=['torn'])['failure']
    steps = [(s['thread'], s['access'], s['memory'], s['value'], s.get('by_kernel', False)) for s in failure['steps'] if s['step'] == 'access']
    equal(steps, [(3, 'read', 'record[0]', 0, False), (2, 'write', 'record', 7 << 32 | 7, True), (2, 'write', 'record', 8 << 32 | 8, True),
                  (3, 'read', 'record[1]', 8, False)])


@test
def memory_with_a_past(box):
    failure = box.search('stacks')['failure']
    names = {(s['thread'], re.sub('0x[0-9a-f]+', 'ADDRESS', s['memory'])) for s in failure['steps'] if s['step'] == 'access'}
    equal(names, {(3, 'ADDRESS on its own stack'), (4, 'ADDRESS on the stack of thread 3'), (5, 'ADDRESS on the stack of thread 3')})
    equal(failure['blocks'], [])
    failure = box.search('pages')['failure']
    equal({s.get('memory', s.get('call')) for s in failure['steps'] if s['step'] not in ('stop', 'continue')}, {'counter'})


@test
def another_block_at_the_same_address(box):
    failure = box.search('first')['failure']
    step = next(s for s in failure['steps'] if 'expected' in s)
    expected = step['expected']
    equal((step['memory'], step['points_to'], expected['value'] == step['value']), ('box', 'block A', True))
    equal((expected['text'], expected['written_by'], expected['block']['allocated_by'], expected['block']['place']),
          ('a run that passes reads the address of another block here', 2, 2, 'first.c:11 offer, in calloc'))
    equal([(b['size'], b['allocated_by']) for b in failure['blocks']], [(16, 3)])


@test
def threads_that_have_not_begun(box):
    stop = next(s for s in box.search('timeout')['failure']['steps'] if s['step'] == 'stop')
    assert re.fullmatch(r'is stopped for \d+ ms before it begins', stop['text']) and 'place' not in stop, stop


@test
def own_code_first(box):
    # A stop at any place before this line would lead to the same failure, also one inside of the C library.
    stop = next(s for s in box.search('sleep')['failure']['steps'] if s['step'] == 'stop')
    equal(stop['place'], 'sleep.c:11 compute')


@test
def another_program(box):
    for how in ([], ['fork']):
        failure = box.search('launcher', '--add', box.folder / 'counter', arguments=[*how, '/box/counter'])['failure']
        steps = [(s['memory'], s['place'].split(':')[0]) for s in failure['steps'] if s['step'] == 'access']
        equal(set(steps), {('balance', 'counter.c')})
        equal([t['text'] for t in failure['threads'] if 'text' in t],
              ['ends the program with exit code 1'] + ['ends its process with exit code 1'] * len(how))


@test
def order_of_processes(box):
    failure = box.search('children')['failure']
    stops = [s for s in failure['steps'] if s['step'] == 'stop']
    equal([(s['thread'], s['text'], 'place' in s) for s in stops], [(2, 'could begin now, but is left waiting', False)])
    calls = [(s['thread'], s['call'].split('(')[0]) for s in failure['steps'] if s['step'] == 'system-call']
    equal([c for c in calls if c[1] == 'write'], [(3, 'write'), (2, 'write')])


@test
def memory_that_is_taken_away(box):
    failure = box.search('unmapped')['failure']
    equal(failure['outcome'], 'killed by SIGSEGV')
    equal([(t['thread'], t['text']) for t in failure['threads'] if 'text' in t], [(2, 'is killed by SIGSEGV: it reads block A+4000, which is freed already')])
    equal([(b['size'], b['allocated_by'], b['freed_by']) for b in failure['blocks']], [(1 << 20, 1, 3)])
    equal([(s['thread'], s['place']) for s in failure['steps'] if s.get('call', '').startswith('munmap')], [(3, 'unmapped.c:22 finish, in free')])
    failure = box.search('unmapped', arguments=['protect'])['failure']
    ends = [re.sub('0x[0-9a-f]+', 'ADDRESS', t['text']) for t in failure['threads'] if 'text' in t]
    equal(ends, ['is killed by SIGSEGV: it writes ADDRESS, where that is not allowed'])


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
    worlds = {'empty': b'', 'cut': good[:len(good) // 2], 'other': b'#!/bin/sh\n' + good, 'guest': good.replace(b'guest ', b'guest 1', 1)}
    for memory in (0, 4096, (1 << 28) + 1, 1 << 50, (1 << 64) - 4096):
        worlds[f'memory {memory}'] = re.sub(rb'memory \d+', f'memory {memory}'.encode(), good, count=1)
    for name, bad in worlds.items():
        (box.folder / f'{name}.world').write_bytes(bad)
        box.refuses('replay', f'{name}.world')
    box.refuses('replay', 'missing.world', because='missing.world: No such file')
    assert str(box.folder).encode() not in good.split(b'\nfiles ')[0], 'the folder is in the file'


@test
def what_the_program_gets(box):
    (box.folder / 'note').write_text('hello\n')
    show = box.folder / 'show'
    result = box.call('run', '--add', f'{box.folder / "note"}:/data/note', '--env', 'GREETING=hi', '--dir', '/data', '--user', '1000', show, 'note', 'x y')
    equal((result.returncode, result.stdout), (0, 'note: hello\nx y\nGREETING=hi dir=/data uid=1000\n'))
    box.make_root()
    result = box.call('run', '--setup', 'prepare something', '--root', 'root', './show', '/made')
    equal((result.returncode, result.stdout.splitlines()[0]), (0, '/made: prepare something'))


@test
def a_server_that_is_not_ready(box):
    box.make_root()
    for server in ('server that sleeps', 'server with a timer'):
        result = box.call('run', '--setup', server, '--root', 'root', './client')
        equal((server, result.returncode, result.stderr.split(',')[0]), (server, 0, 'heisenbox: exit code 0'))


@test
def processes_of_the_setup(box):
    box.make_root()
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
    equal(box.search('show', arguments=['raise', 31])['failure']['outcome'], 'killed by SIGSYS')
    equal(box.search('show', '--time', 0.001, arguments=['wait'])['failure']['outcome'], 'hangs: every thread waits')


@test
def what_a_program_writes(box):
    result = box.call('run', box.folder / 'show', 'loud')
    equal((result.returncode, len(result.stdout)), (0, 110000))
    failure = box.search('show', arguments=['bytes'])['failure']
    equal(failure['output'], 'zero \0 half \ufffd\ufffd none \ufffd euro \u20ac\n')


@test
def links_to_files(box):
    (box.folder / 'root').mkdir()
    (box.folder / 'show').rename(box.folder / 'root' / 'tool')
    (box.folder / 'link').symlink_to('root/tool')
    (box.folder / 'link to root').symlink_to('root')
    equal(box.call('run', './link', 'exit', 5).returncode, 5)
    equal(box.call('run', '--root', 'link to root', '/tool', 'exit', 6).returncode, 6)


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


def tar_entry(name, kind, body=b'', size=None, link=''):
    entry = tarfile.TarInfo(name)
    entry.type, entry.linkname, entry.mode = kind, link, 0o755
    entry.size = len(body) if size is None else size
    return entry.tobuf(tarfile.USTAR_FORMAT) + body + bytes(-len(body) % 512)


@test
def strange_tar_files(box):
    text = b'x' * 700 + b'\n'
    size = b'12 size=701\n'
    good = tar_entry('pax', tarfile.XHDTYPE, size) + tar_entry('text', tarfile.REGTYPE, text, size=0) + tar_entry('hard', tarfile.LNKTYPE, link='text')
    show = tar_entry('show', tarfile.REGTYPE, (box.folder / 'show').read_bytes())
    (box.folder / 'root.tar').write_bytes(show + good + bytes(1024))
    result = box.call('run', '--root', 'root.tar', '/show', '/hard')
    equal((result.returncode, result.stdout[:20]), (0, '/hard: ' + 'x' * 13))
    for record in (b'9' * 512, b'99999999999999999999 path=y\n', b'18446744073709551615 path=y\n', b'600 path=y\n', b'3 =', b'7 path\n', b'0 path=y\n'):
        (box.folder / 'root.tar').write_bytes(tar_entry('pax', tarfile.XHDTYPE, record) + show + bytes(1024))
        result = box.call('run', '--root', 'root.tar', '/show', 'exit', 4)
        equal((record[:30], result.returncode), (record[:30], 4))


@test
def wrong_use(box):
    equal(box.call().returncode, 2)
    for arguments in (['test'], ['dance'], ['test', '--schedules'], ['test', '--schedules', 'many', 'counter'], ['test', 'missing'],
                      ['test', '--unknown', 'counter'], ['replay', 'missing.world'], ['run', HERE / 'box_test.py'],
                      ['test', '--timeout', 'nan', 'counter'], ['test', '--time', 'inf', 'counter'], ['test', '--memory', '1e30', 'counter']):
        box.refuses(*arguments)
    box.refuses('run', './show', *range(17000), because='too many arguments')
    (box.folder / 'root').mkdir()
    for command in ('test', 'run'):
        box.refuses(command, '--root', 'root', '/bin/nothing', because='does not exist in the box')
        box.refuses(command, '--dir', '/nowhere', './show', because='working directory does not exist')
        box.refuses(command, '--setup', 'true', './show', because='shell it needs, does not exist')


@test
def waits_in_a_loop(box):
    found = box.search('spin')
    failure = found['failure']
    equal((failure['outcome'], failure['hangs'], found['switches']), ('hangs: goes round in circles', True, 1))
    equal([(s['thread'], s['access'], s['memory'], s['value']) for s in failure['steps'] if s['step'] == 'access'],
          [(3, 'read', 'asked', 0), (2, 'write', 'asked', 1)])
    equal(box.replay('spin')['failure']['outcome'], 'hangs: goes round in circles')


@test
def takes_long_to_fail(box):
    found = box.search('report')
    equal((found['failure']['outcome'], found['switches']), ('exit code 1', 1))


@test
def loops(box):
    end = '''counts_in_memory counts_in_registers counts_in_floats asks_for_the_time reads_the_clock reads_the_last_tick
             waits_for_processor_time waits_for_the_limit waits_with_a_clock_set_back waits_urgently waits_for_a_period waits_for_an_alarm
             waits_for_many_alarms waits_for_a_sleeper waits_for_a_timeout waits_for_silence takes_the_results_away
             waits_for_glimpses waits_for_the_network waits_for_a_process waits_for_a_signal waits_for_a_byte reads_a_file'''.split()
    do_not = '''does_nothing follows_a_ring calls_functions waits_for_a_spinlock two_wait one_is_urgent did_not_need_the_time looks_under_a_lock
                reads_an_empty_pipe polls_an_empty_pipe'''.split()

    def run_loop(name):
        result = box.call('run', './loops', name)
        return name, result.returncode, result.stderr.split(',')[0]

    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        equal(list(pool.map(run_loop, end + do_not)),
              [(name, 0, 'heisenbox: exit code 0') for name in end] + [(name, 3, 'heisenbox: hangs: goes round in circles') for name in do_not])


@test
def python_lines(box):
    def scripts(items):
        return [s and (s['file'], s['line'], s['function']) for s in (item['script'] for item in items)]

    def line(number, function='Pool.take'):
        return ('/app/pool.py', number, function)

    source = {26: 'before = self.balance  # µ', 27: 'self.balance = before - amount', 38: 'start()', 40: 'print(pool.balance)'}
    root = box.folder / 'python'
    (root / 'app').mkdir(parents=True)
    (box.folder / 'snake').rename(root / 'snake')
    (root / 'app/pool.py').write_text(''.join(f'\t  {source.get(number, "")}\r\n' for number in range(1, 41)))

    for version, main in (('3.13', 'vérifier'), ('3.14', 'vérλ')):
        result = box.call('test', '--json', '--save', f'{version}.world', '--root', 'python', '/snake', version)
        equal((result.returncode, result.stderr), (1, ''))
        failure = json.loads(result.stdout)['failure']
        accesses = [(s['thread'], s['access'], s['script']['line']) for s in failure['steps'] if s['step'] == 'access']
        equal(accesses, [(2, 'read', 26), (3, 'read', 26), (3, 'write', 27), (2, 'write', 27)] + ([(1, 'read', 40)] if version == '3.13' else []))
        equal(scripts(s for s in failure['steps'] if s['step'] == 'stop'), [line(27)])
        equal(scripts(s for s in failure['steps'] if s['step'] == 'continue'), [None])
        lines = [(s['thread'], s['script']['line'], s['source']) for s in failure['steps'] if s['step'] == 'line']
        equal(lines, [(thread, number, source[number]) for thread, number in ((1, 38), (2, 26), (2, 27), (3, 26), (3, 27), (1, 40))])
        shown = box.call('replay', f'{version}.world').stdout
        for text in ('pool.py:26 Pool.take', 'pool.py:27 Pool.take', f'pool.py:40 {main}'):
            assert text in shown, f'{text!r} is missing in\n{shown}'
        assert 'snake.c:2' not in shown.split('a run that passes')[0], shown
    # The 3.14 program hangs, so its main thread lives at the end.
    equal(scripts(failure['threads']), [line(40, 'vérλ'), None, None])
    assert 'thread 1 (main) waits at\n    pool.py:40 vérλ\n' in shown, shown


@test
def many_python_lines(box):
    result = box.call('test', '--json', '--save', 'long.world', './snake', '3.13', 'long')
    equal((result.returncode, result.stderr), (1, ''))
    steps = json.loads(result.stdout)['failure']['steps']
    lines = [(s['thread'], s['script']['line'], s['source']) for s in steps if s['step'] == 'line']
    # Two threads with four lines, the last line of the main thread, and some of its 201 lines before.
    others = [(2, 26, None), (2, 27, None), (3, 26, None), (3, 27, None), (3, 38, None), (2, 38, None), (1, 40, None)]
    equal([line for line in lines if line in others], others)
    before = [line for line in lines if line not in others]
    skipped = [s['count'] for s in steps if s['step'] == 'skipped-lines']
    assert len(lines) <= 48 and set(before) <= {(1, 26, None), (1, 27, None)}, lines
    equal(skipped, [])
    expected = {'file': '/app/pool.py', 'line': 40, 'function': 'Pool.take'}
    equal([(s['thread'], s['script']['line'], s['passing_run_goes_on']) for s in steps if 'passing_run_goes_on' in s], [(3, 27, expected)])
    assert '\n        a run that passes goes on with pool.py:40 here\n' in box.call('replay', 'long.world').stdout


@test
def python_memory_that_makes_no_sense(box):
    for damage in ('cycle', 'pointer', 'frames', 'code', 'text', 'table', 'offsets', 'version', 'threaded'):
        result = box.call('test', '--json', './snake', '3.14', damage)
        equal((damage, result.returncode, result.stderr), (damage, 1, ''))
        failure = json.loads(result.stdout)['failure']
        traced = [step['script'] for step in failure['steps'] if step['step'] == 'line']
        assert all(s['file'] == '/app/pool.py' and s['line'] in (26, 27, 38, 40) for s in traced), (damage, traced)
        others = [item['script'] for item in failure['steps'] + failure['threads'] if item.get('step') != 'line']
        equal((damage, others), (damage, [None] * len(others)))


@test
def no_python_no_script(box):
    failure = box.search('counter')['failure']
    assert not [item for item in failure['steps'] + failure['threads'] if 'script' in item], failure


@test
def assert_that_is_not_there(box):
    # zig is not at hand here: a program of GCC gets the names that zig's compiler and linker leave.
    program = (box.folder / 'queue').read_bytes()
    names = re.search(rb'GCC: \([^\0]*\0', program)[0]

    def says(comment, ending=b''):
        assert len(comment) <= len(names), comment
        (box.folder / 'other').write_bytes(program.replace(names, comment.ljust(len(names), b'\0')) + ending)
        (box.folder / 'other').chmod(0o755)
        result = box.call('test', '--schedules', 20, './other')
        equal(result.returncode, 0)
        line = 'The program contains no assert(): zig removes them from -O1 on. Compile with -UNDEBUG to keep them.'
        return line in ' '.join(result.stdout.split())

    zig = b'clang version 22.1.8\0'
    equal(says(zig), True)
    equal(says(b'clang version (zig-bootstrap)\0'), True)
    equal(says(names), False)
    equal(says(b'clang version 1 (llvm)\0'), False)
    equal(says(zig + b'rustc 1\0'), False)
    for ending in (b'\xff Go buildinf:', b'Assertion failed: %s (%s: %s: %d)', b'__assert_fail'):
        equal((ending, says(zig, ending)), (ending, False))


@test
def a_go_program_gets_processors(box):
    with open(box.folder / 'counter', 'ab') as program:
        program.write(b'\xff Go buildinf:')

    def world(*options):
        box.search('counter', *options)
        return (box.folder / 'counter.world').read_bytes()

    by_itself = world()
    assert b'env=HEISENBOX=1\0env=GOMAXPROCS=4\0dir=' in by_itself
    equal(world('--env', 'GOMAXPROCS=4') == by_itself, True)
    chosen = world('--env', 'GOMAXPROCS=2')
    equal((b'env=GOMAXPROCS=2\0' in chosen, b'GOMAXPROCS=4' in chosen), (True, False))
    assert b'env=HEISENBOX=1\0env=GOMAXPROCS=4\0env=A=b\0' in world('--env', 'A=b')


@test
def time_is_over_before_the_search(box):
    box.refuses('test', '--time', 0.001, './queue', because='the time was over after the default order')
    result = box.call('test', '--time', 0.001, '--schedules', 1, './queue')
    equal((result.returncode, result.stdout.split(',')[0]), (0, 'No failure in 1 schedule (1 of them different)'))


@test
def nothing_to_rearrange(box):
    alone = 'never had two threads that could run at the same time'
    result = box.call('test', '--schedules', 50, './show')
    assert result.returncode == 0 and alone in ' '.join(result.stdout.split()), result
    assert 'No failure in 50 schedules (1 of them different)' in result.stdout, result.stdout
    assert alone not in ' '.join(box.call('test', '--schedules', 50, './queue').stdout.split())


@test
def lines_fit_and_a_large_file_says_so(box):
    shown = box.call('test', './counter').stdout
    headline = shown.split('\n\n')[0].split('\n')
    assert len(headline) == 2 and all(len(line) <= 100 and not line.startswith(' ') for line in headline), headline
    assert shown.endswith('Run it again: heisenbox replay counter.world\n'), shown
    (box.folder / 'large').write_bytes(bytes(3 << 20))
    shown = box.call('test', '--add', 'large', './counter').stdout
    size = round((box.folder / 'counter.world').stat().st_size / (1 << 20))
    assert shown.endswith(f'Run it again: heisenbox replay counter.world ({size} MB, the whole box is in it)\n'), shown


@test
def says_what_is_wrong(box):
    box.refuses('test', '.', because='. is a directory, not a program')
    box.refuses('./counter', because="there is no command './counter'. Try 'heisenbox test ./counter'.")
    box.refuses('dance', because="there is no command 'dance'. Try 'heisenbox --help'.")
    shutil.copy(HEISENBOX, box.folder / 'alone')
    result = subprocess.run([box.folder / 'alone', 'run', './show'], cwd=box.folder, capture_output=True, text=True, timeout=300)
    assert result.returncode == 3 and "A release contains it; 'make guest' builds it." in result.stderr, result


def with_docker(box, script, **variables):
    (box.folder / 'fake').mkdir(exist_ok=True)
    (box.folder / 'fake' / 'docker').write_text(f'#!/bin/sh\necho "$1" >> "$LOG"\n{script}\n')
    (box.folder / 'fake' / 'docker').chmod(0o755)
    (box.folder / 'log').write_text('')
    environment = dict(os.environ, PATH=f'{box.folder / "fake"}:{os.environ["PATH"]}', LOG=str(box.folder / 'log'), **variables)
    result = subprocess.run([HEISENBOX, 'run', '--image', 'some', 'true'], env=environment, capture_output=True, text=True, timeout=60,
                            preexec_fn=lambda: signal.signal(signal.SIGINT, signal.SIG_DFL))
    return result, (box.folder / 'log').read_text().split()


@test
def docker_cannot_create(box):
    result, calls = with_docker(box, 'exit 1')
    equal((result.returncode, result.stderr, calls), (3, 'heisenbox: docker cannot create a container from the image some for linux/riscv64\n', ['create']))


@test
def a_signal_while_the_image_is_read(box):
    os.mkfifo(box.folder / 'never')
    # Reading a pipe that nobody writes to lasts until the signal ends it.
    script = 'case $1 in\ncreate) echo 0123 ;;\nexport) kill -$SIGNAL $PPID; exec cat "$NEVER" ;;\nesac'
    for number in (signal.SIGINT, signal.SIGTERM):
        result, calls = with_docker(box, script, SIGNAL=str(int(number)), NEVER=str(box.folder / 'never'))
        equal((result.returncode, calls), (-number, ['create', 'export', 'rm']))


def on_a_terminal(box, *arguments):
    screen, end = pty.openpty()
    with subprocess.Popen([HEISENBOX, *arguments], cwd=box.folder, stdout=subprocess.DEVNULL, stderr=end) as process:
        os.close(end)
        shown = b''
        try:
            while part := os.read(screen, 4096):
                shown += part
        except OSError:  # Linux reports the closed terminal as an error
            pass
    os.close(screen)
    return shown.decode()


@test
def says_what_it_is_doing(box):
    assert 'explaining the failure' in on_a_terminal(box, 'test', './counter')
    assert 'running the failure again under observation' in on_a_terminal(box, 'replay', 'counter.world')
    equal(box.call('replay', 'counter.world').stderr, '')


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
