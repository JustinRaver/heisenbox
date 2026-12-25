// A schedule must run in exactly the same way every time, no matter what the machine has done
// before: with everything still decoded from other runs, and with nothing decoded at all. And
// the list of departures that a run has written down must lead to the same state again.
//
//   build/repeat_test build/guest.img tests/programs/programs.tar
#include <stdio.h>
#include <stdlib.h>

#include "../src/archive.h"
#include "../src/search.h"

static machine_t *start(const text_t *guest, const text_t *programs, const char *name) {
  archive_t a = {0};
  char config[200];
  int length = snprintf(config, sizeof config, "arg=/%s%cdir=/%c", name, 0, 0);
  archive_add_tar(&a, programs->data, programs->len);
  archive_add(&a, ".heisenbox/config", (file_info_t){.mode = 0100644}, config, (size_t)length);
  archive_finish(&a);
  machine_t *m = machine_create(128ull << 20);
  machine_config_t c = {.kernel = guest->data, .kernel_size = guest->len, .initrd = a.bytes.data, .initrd_size = a.bytes.len, .seed = 1,
                        .cmdline = "earlycon=sbi keep_bootcon rdinit=/.heisenbox/init norandmaps loglevel=3"};
  if (!m || !machine_boot(m, &c) || machine_run(m, 100000000000ull) != STOP_START) {
    printf("the box does not start\n");
    exit(1);
  }
  free(a.bytes.data);
  return m;
}

static plan_t random_plan(uint64_t number) {
  if (number % 4 == 0) return (plan_t){.rule = RULE_PRIORITY, .seed = number + 1};
  return (plan_t){.rule = RULE_WALK, .seed = number + 1, .walk = 1u << number % 8, .pause = number % 3 ? 0 : 1000 << number % 20};
}

static bool same_from_list(box_t *b, const plan_t *plan) {
  outcome_t first, second;
  departures_t list = box_record(b, plan, &first);
  uint64_t state = machine_hash(b->m);
  second = box_run(b, &(plan_t){.list = list.list, .count = list.count});
  free(list.list);
  return state == machine_hash(b->m) && first.path == second.path;
}

static int check(const text_t *guest, const text_t *programs, const char *name, uint64_t runs) {
  box_t b;
  search_t s;
  failure_t failure;
  int different = 0, list_different = 0;
  box_init(&b, start(guest, programs, name), 1);
  search_init(&s, &b, SEARCH_GUIDED, 1000000000, 1);
  for (int i = 0; i < 4; i++)
    if (search_step(&s, UINT64_MAX, &failure)) break;
  for (uint64_t i = 0; i < runs; i++) {
    if (i % 2) b.rule_limit = b.skipped + 5000 * i;  // the rule ends in the middle of the run
    else b.rule_limit = NEVER;
    plan_t plan = random_plan(i), other = random_plan(i + 1000);
    box_run(&b, &other);
    outcome_t warm = box_run(&b, &plan);
    uint64_t state = machine_hash(b.m), random = b.m->schedule.random;
    cpu_flush_code(&b.m->cpu);
    outcome_t cold = box_run(&b, &plan);
    different += state != machine_hash(b.m) || random != b.m->schedule.random || warm.path != cold.path;
    list_different += !same_from_list(&b, &plan);
  }
  printf("%s: %u points, %llu schedules, %d of them ran differently the second time, %d when written down as a list\n", name, b.points.count,
         (unsigned long long)runs, different, list_different);
  return different + list_different;
}

int main(int argc, char **argv) {
  static const char *const names[] = {"queue", "cache", "processes", "sleep", "timeout", "crossing"};
  text_t guest = {0}, programs = {0};
  int different = 0;
  if (argc < 3 || !read_whole_file(argv[1], &guest) || !read_whole_file(argv[2], &programs)) {
    printf("usage: %s guest.img programs.tar\n", argv[0]);
    return 2;
  }
  for (size_t i = 0; i < sizeof names / sizeof *names; i++) different += check(&guest, &programs, names[i], 24);
  return different != 0;
}
