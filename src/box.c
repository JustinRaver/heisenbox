#include "box.h"

#include "circle.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#ifndef __wasm__
#include <sys/wait.h>
#include <unistd.h>
#endif

#define FIRST_LOOK 32000000ull    // instructions after which a run could be going round in circles
#define LEAST_RULE 400000000ull   // instructions for the rule of a plan, however short the program is
#define PATIENCE 10000000000ull   // instructions, as long as nobody knows how many the program needs
#define LEAST_PATIENCE 2000000000ull

void box_init(box_t *b, machine_t *m, int workers) {
  *b = (box_t){.m = m, .workers = workers, .instruction_limit = PATIENCE, .patience = PATIENCE, .time_limit = 60000000000, .rule_limit = NEVER};
  b->start = machine_snapshot(m);
  b->start_count = m->cpu.icount;
  b->start_time = machine_time(m);
  schedule_use_points(&m->schedule, &b->points);
}

static enum stop_reason run_until(box_t *b, const plan_t *plan, uint64_t count) {
  machine_restore(b->m, b->start);
  schedule_follow(&b->m->schedule, plan);
  b->m->schedule.rule_end = b->rule_limit == NEVER ? NEVER : b->start_count + b->rule_limit;
  b->m->deadline = b->start_time + b->time_limit;
  enum stop_reason reason = STOP_LIMIT;
  for (uint64_t look = 2 * b->usual + FIRST_LOOK; reason == STOP_LIMIT && b->m->cpu.icount < count; look *= 2) {
    uint64_t next = b->start_count + look;
    reason = machine_run(b->m, next < count ? next : count);
    if (reason == STOP_LIMIT) reason = circle_look(b->m, count);
  }
  return reason;
}

void box_set_limits(box_t *b, uint64_t instructions, uint64_t time) {
  b->usual = instructions;
  b->rule_limit = 4 * instructions + LEAST_RULE;
  if (!b->impatient) b->patience = 10 * instructions + LEAST_PATIENCE;
  b->instruction_limit = b->rule_limit + instructions + b->patience;
  b->time_limit += time;
}

static void lower_limit(box_t *b, uint64_t enough) {
  if (enough < b->instruction_limit) b->instruction_limit = enough;
}

void box_expect_hang(box_t *b) { lower_limit(b, b->rule_limit + 4 * b->usual + 4 * LEAST_RULE); }

void box_expect_end(box_t *b, uint64_t instructions) { lower_limit(b, 2 * instructions + LEAST_RULE); }

uint64_t box_first_choice(box_t *b) {
  run_until(b, &(plan_t){0}, b->start_count + b->instruction_limit);
  return b->m->schedule.begun_at;
}

void box_skip_to(box_t *b, uint64_t choice) {
  if (!choice || run_until(b, &(plan_t){0}, choice - 1) != STOP_LIMIT) return;
  b->start = machine_snapshot(b->m);
  b->skipped = b->m->cpu.icount - b->start_count;
}

outcome_t box_run(box_t *b, const plan_t *plan) {
  machine_t *m = b->m;
  enum stop_reason reason = run_until(b, plan, b->start_count + b->instruction_limit);
  return (outcome_t){.reason = reason, .exit_code = reason == STOP_EXIT ? m->exit_code : 0, .instructions = m->cpu.icount - b->start_count,
                     .time = machine_time(m) - b->start_time, .path = m->schedule.path, .choices = m->schedule.choices, .quiet = machine_time(m) - m->schedule.last_choice};
}

bool outcome_fails(const outcome_t *o) { return o->reason != STOP_EXIT || o->exit_code != 0; }

bool outcome_same(const outcome_t *a, const outcome_t *b) {
  // Whether a program hangs asleep or busy often depends on details nobody cares about.
  bool a_hangs = a->reason != STOP_EXIT, b_hangs = b->reason != STOP_EXIT;
  return a_hangs == b_hangs && a->exit_code == b->exit_code;
}

departures_t box_record(box_t *b, const plan_t *plan, outcome_t *outcome) {
  schedule_t *s = &b->m->schedule;
  s->record = true;
  *outcome = box_run(b, plan);
  s->record = false;
  departures_t d = {malloc(s->log_count * sizeof(departure_t) + 1), s->log_count};
  if (!d.list) abort();
  if (d.count) memcpy(d.list, s->log, d.count * sizeof *d.list);
  return d;
}

void *shared_memory(size_t size) {
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
  if (p == MAP_FAILED) abort();
  return p;
}

#ifdef __wasm__

// There are no processes in a browser. The jobs clean up behind themselves, so they may run
// in this one, and lead to the same results.
uint64_t box_run_jobs(box_t *b, uint64_t count, job_t *job, void *context) {
  for (uint64_t i = 0; i < count; i++)
    if (job(b, context, i)) return i;
  return count;
}

#else

uint64_t box_run_jobs(box_t *b, uint64_t count, job_t *job, void *context) {
  struct {
    _Atomic uint64_t next, best;
  } *shared = shared_memory(sizeof *shared);
  atomic_store(&shared->best, count);
  uint64_t workers = count < (uint64_t)b->workers ? count : (uint64_t)b->workers;
  pid_t pids[MOST_WORKERS];
  fflush(NULL);
  for (uint64_t w = 0; w < workers; w++) {
    pids[w] = fork();
    if (pids[w] < 0) {
      perror("heisenbox: fork");
      exit(3);
    }
    if (pids[w]) continue;
    for (;;) {
      uint64_t mine = atomic_fetch_add(&shared->next, 1), best = atomic_load(&shared->best);
      if (mine >= best) _exit(0);
      if (!job(b, context, mine)) continue;
      while (mine < best && !atomic_compare_exchange_weak(&shared->best, &best, mine)) {}
    }
  }
  bool broken = false;
  for (uint64_t w = 0; w < workers; w++) {
    int status;
    if (waitpid(pids[w], &status, 0) < 0 || status) broken = true;
  }
  if (broken) {
    fprintf(stderr, "heisenbox: a worker process has died; this is a bug in heisenbox\n");
    exit(3);
  }
  uint64_t best = atomic_load(&shared->best);
  munmap(shared, sizeof *shared);
  return best;
}

#endif
