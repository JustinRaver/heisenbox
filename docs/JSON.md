# The output of `--json`

`heisenbox test --json` and `heisenbox replay --json` print one JSON object on standard output.
If heisenbox exits with 2 or 3, there is no object. The reason is in words on standard error.

| Exit code | `test` | `replay` |
|---|---|---|
| 0 | no failure found | the run passes |
| 1 | failure found | the run fails |
| 2 | wrong usage | wrong usage |
| 3 | heisenbox could not work | heisenbox could not work |

## `test`

| Field | Type | Meaning |
|---|---|---|
| `found` | boolean | a schedule fails |
| `command` | string | the program and its arguments |
| `schedules` | number | schedules tried |
| `different` | number | schedules in which the threads really ran in a different order |
| `points` | number | places where threads may meet |
| `pairs` | number | ordered pairs of such places that touch the same memory |
| `unseen_pairs` | number | pairs that could come in this order, but had not yet when the last group of runs began |
| `kept` | number | schedules kept to make variations of |
| `single_switches` | number | possible schedules with a single forced switch |
| `single_switches_tried` | number | how many of those were tried |
| `instructions_per_run` | number | average |
| `seconds` | number | time of the whole command |

These fields exist only if `found` is true.

| Field | Type | Meaning |
|---|---|---|
| `schedule` | number | the number of the failing schedule; 0 is the default order |
| `seconds_to_failure` | number | time until the search found it |
| `switches` | number | decisions that are needed to repeat the failure |
| `world` | string | path of the saved failure |
| `failure` | object | see below |

## `replay`

| Field | Type | Meaning |
|---|---|---|
| `command` | string | the program and its arguments |
| `failure` | object | the run, also if it passes |

## `failure`

| Field | Type | Meaning |
|---|---|---|
| `outcome` | string | `exit code N`, `killed by SIGNAME`, `killed by a real-time signal`, `hangs: ...` or `the guest system has stopped` |
| `signal` | number | the signal that killed the program, else 0 |
| `exit_code` | number | the exit code, else 0 |
| `hangs` | boolean | the program did not end; `signal` and `exit_code` are 0 then |
| `threads` | array | all threads, ordered by number |
| `steps` | array | what happened, in order |
| `blocks` | array | heap blocks that the steps mention |
| `output` | string | what the program wrote, at most 16 MiB; bytes that are not UTF-8 become U+FFFD |
| `state` | string | 16 hex digits, a hash of the whole machine at the end |

A thread number is 1 for the first thread of the test.

### A thread

| Field | Type | Meaning |
|---|---|---|
| `thread` | number | its number |
| `name` | string | the function it started with, or the name it gave itself |
| `process` | number | process id in the box |
| `alive` | boolean | it still existed at the end |
| `waits` | boolean | it was alive and waited in the kernel |
| `ends_the_program` | boolean | it ended the program |
| `stack` | array of frames | where it stood last; may be empty |
| `text` | string | only if there is something to say, such as `waits in pthread_mutex_lock` |
| `place` | string | only with `text`, if the stack is not empty |

### A step

All steps have `step`, `thread` and `text`. `text` says in words what happened.
A step can have `place` (a string such as `counter.c:9 spend`) and `stack` (an array of frames). Both are missing if there is nothing to show.

| `step` | Meaning | More fields |
|---|---|---|
| `access` | the thread read or wrote memory | see below |
| `system-call` | the thread called the kernel | `call`: string with name, arguments and result |
| `stop` | the thread was stopped | `reason`: `forced`, `passed-over`, `woke-another`, `yield` or `tick`; `delay_ns`: time that passes at once |
| `continue` | the thread goes on | none |
| `skipped` | accesses that are not shown | `count`: number; `memory`: string, the names of all the memory that they used, separated by `, ` |
| `line` | the thread begins a line of Python | `script`: which line; `source`: its text, null if the file cannot be read; `passing_run_goes_on`: see below |
| `skipped-lines` | lines of Python that are not shown | `count`: number |

Fields of an `access` step:

| Field | Type | Meaning |
|---|---|---|
| `access` | string | `read`, `write`, `atomic-read` or `atomic` |
| `memory` | string | a name for the memory, such as `balance`, `box.is_closed` or `queue.items[2].id`: the member or element that has all the bytes, as far as debug information tells. `+4` behind it is an offset in bytes |
| `address` | number, unsigned 64-bit | virtual address |
| `size` | number | bytes |
| `value` | number, unsigned 64-bit | what was read or written |
| `old` | number, unsigned 64-bit | what was there before; for a read, the same as `value` |
| `after_free` | boolean | the block was freed already |
| `by_kernel` | boolean | only if true: the kernel did it for the thread |
| `points_to` | string | only if `value` is an address: of what, such as `queue.items[2]` or `block A` |
| `old_pointed_to` | string | the same for `old` |
| `expected` | object | only at the read where this run differs from a run that passes |

`value` and `old` are the `size` bytes of the access as an unsigned number. A signed -1 of 4 bytes is 4294967295. `text` has the signed reading.

Fields of `expected`:

| Field | Type | Meaning |
|---|---|---|
| `value` | number, unsigned 64-bit | what a run that passes reads here |
| `written_by` | number | the thread that wrote it; 0 if not known |
| `stack` | array of frames | where it was written; may be empty |
| `text` | string | the same in words |
| `place` | string | only if `stack` is not empty |
| `block` | object | only if `value` is an address in a heap block: `size`, `allocated_by`, `stack`, `place` |

### A block

| Field | Type | Meaning |
|---|---|---|
| `name` | string | `A`, `B`, ...; the steps call it `block A` |
| `size` | number | bytes |
| `allocated_by` | number | thread |
| `stack`, `place` | array, string | where it was allocated |
| `freed_by` | number | thread; only if it was freed |
| `freed_stack`, `freed_place` | array, string | only with `freed_by` |

### A frame

The innermost frame comes first.

| Field | Type | Meaning |
|---|---|---|
| `function` | string or null | |
| `file` | string or null | source file as the compiler recorded it |
| `line` | number | 0 if not known |
| `object` | string or null | the program or library file in the box |
| `offset` | number | offset in `object` |

### `script`

If a Python interpreter ran, each thread and each step also has `script`. It is null, or `{"file": string, "line": number, "function": string}`: where the thread stood in its Python code.

That is a line of your own scripts, if one of them has called what runs there. `called` is then the function of Python's library that it has called. A `line` step always has a `script`. If a run that passes goes on with another line there, `passing_run_goes_on` says with which one, in the same form.

Lines are known for CPython 3.13 to 3.15 with its global lock.

## Large numbers

`address`, `value` and `old` are unsigned 64-bit numbers. JavaScript's `JSON.parse` turns every number into a double, so above 2^53 it silently rounds them. Use a parser that keeps integers, or read the digits from the source text (Node 22, current browsers):

```js
JSON.parse(text, (key, value, context) =>
  ['address', 'value', 'old'].includes(key) ? BigInt(context.source) : value);
```

Python's `json` keeps them exact.

## Example

`heisenbox test --json ./counter`, shortened: the arrays have more elements.

```json
{"found":true,"command":"counter","schedules":14,"different":13,"points":88,"pairs":199,"unseen_pairs":69,"kept":11,
 "single_switches":212,"single_switches_tried":33,"instructions_per_run":113214,"seconds":0.314,
 "schedule":13,"seconds_to_failure":0.102,"switches":1,"world":"counter.world",
 "failure":{"outcome":"exit code 1","signal":0,"exit_code":1,"hangs":false,
  "threads":[
   {"thread":2,"name":"spend","process":22,"alive":false,"waits":false,"ends_the_program":false,
    "stack":[{"function":"pthread_exit","file":null,"line":0,"object":"/box/counter","offset":9614}]}],
  "steps":[
   {"step":"stop","thread":2,"text":"is stopped before","place":"counter.c:9 spend","reason":"forced","delay_ns":0,
    "stack":[{"function":"spend","file":"/w/counter.c","line":9,"object":"/box/counter","offset":550}]},
   {"step":"access","thread":1,"text":"reads balance = 70","place":"counter.c:19 main","access":"read","memory":"balance",
    "address":102400,"size":4,"value":70,"old":70,"after_free":false,
    "expected":{"value":20,"written_by":3,
     "stack":[{"function":"spend","file":"/w/counter.c","line":9,"object":"/box/counter","offset":550}],
     "text":"a run that passes reads 20 here","place":"counter.c:9 spend"},
    "stack":[{"function":"main","file":"/w/counter.c","line":19,"object":"/box/counter","offset":464}]}],
  "blocks":[],"output":"balance 70\n","state":"980791b0dcfe6e5c"}}
```
