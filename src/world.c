#include "world.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "archive.h"

#define FIRST_LINE "heisenbox world 1\n"

bool world_save(const world_t *w, const char *path) {
  FILE *f = fopen(path, "wb");
  if (!f) return false;
  fprintf(f, FIRST_LINE);
  fprintf(f, "guest %016" PRIx64 "\nmemory %" PRIu64 "\nseed %" PRIu64 "\ninstruction-limit %" PRIu64 "\ntime-limit %" PRIu64 "\n",
          w->guest, w->memory, w->seed, w->instruction_limit, w->time_limit);
  for (uint32_t i = 0; i < w->departures.count; i++) {
    const departure_t *d = &w->departures.list[i];
    point_t p = d->why == WHY_POINT ? w->points.list[d->point] : (point_t){0};
    fprintf(f, "switch %08x %08x %u %u %" PRIu64 " %016" PRIx64 " %u\n", d->thread, d->next, d->why, d->count, d->delay, p.page, p.slot);
  }
  fprintf(f, "command %s\n", w->command);
  fprintf(f, "files %zu\n", w->initrd.len);
  fwrite(w->initrd.data, 1, w->initrd.len, f);
  bool ok = !ferror(f);
  return !fclose(f) && ok;
}

static void add_departure(world_t *w, departure_t d) {
  w->departures.list = realloc(w->departures.list, (w->departures.count + 1) * sizeof d);
  if (!w->departures.list) abort();
  w->departures.list[w->departures.count++] = d;
}

const char *world_load(world_t *w, const char *path) {
  text_t all = {0};
  *w = (world_t){0};
  if (!read_whole_file(path, &all)) {
    free(all.data);
    return strerror(errno);
  }
  if (all.len < strlen(FIRST_LINE) || memcmp(all.data, FIRST_LINE, strlen(FIRST_LINE))) {
    free(all.data);
    return "this is not a failure saved by heisenbox";
  }
  bool ok = false;
  for (char *line = all.data + strlen(FIRST_LINE), *end; (end = strchr(line, '\n')); line = end + 1) {
    departure_t d;
    uint64_t page;
    uint32_t slot;
    size_t size;
    *end = 0;
    if (sscanf(line, "switch %x %x %u %u %" SCNu64 " %" SCNx64 " %u", &d.thread, &d.next, &d.why, &d.count, &d.delay, &page, &slot) == 7) {
      if (d.why >= WHY_KINDS || slot >= SLOTS) break;
      d.point = d.why == WHY_POINT ? points_add(&w->points, page, slot) : 0;
      add_departure(w, d);
    } else if (sscanf(line, "guest %" SCNx64, &w->guest) == 1 || sscanf(line, "memory %" SCNu64, &w->memory) == 1 ||
               sscanf(line, "seed %" SCNu64, &w->seed) == 1 ||
               sscanf(line, "instruction-limit %" SCNu64, &w->instruction_limit) == 1 ||
               sscanf(line, "time-limit %" SCNu64, &w->time_limit) == 1) {
    } else if (!strncmp(line, "command ", 8)) {
      free(w->command);
      w->command = strdup(line + 8);
    } else if (sscanf(line, "files %zu", &size) == 1) {
      ok = size == (size_t)(all.data + all.len - (end + 1));
      if (ok) text_append(&w->initrd, end + 1, size);
      break;
    } else {
      break;  // written by a newer version
    }
  }
  free(all.data);
  ok &= w->command && w->memory >= LEAST_MEMORY && w->memory <= MOST_MEMORY && w->memory % PAGE_SIZE == 0;
  return ok ? NULL : "the file is damaged, or another version of heisenbox has saved it";
}
