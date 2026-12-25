// A failure in a file: the initial memory of the guest and the schedule. Running it again
// gives the same failure on every computer.
#ifndef HEISENBOX_WORLD_H
#define HEISENBOX_WORLD_H

#include "box.h"

typedef struct {
  char *command;           // for display only
  uint64_t guest;          // hash of the guest image it was found with
  uint64_t memory, seed;
  uint64_t instruction_limit, time_limit;
  text_t initrd;
  points_t points;
  departures_t departures;
} world_t;

bool world_save(const world_t *w, const char *path);

// Returns null, or what is wrong with the file.
const char *world_load(world_t *w, const char *path);

#endif
