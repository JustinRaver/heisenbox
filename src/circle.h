// Proves that a busy program hangs, without waiting for it.
//
// A thread goes round in circles if its registers and its own memory come back to what they were,
// and in between nothing has changed that it shares with others, nobody has read the clock, and
// the kernel was only asked for things that leave no trace. It will do the same again and again. If
// that is true for every thread that can run, and no alarm is set that could wake another one,
// none of them ever gets on, in whatever order they run.
#ifndef HEISENBOX_CIRCLE_H
#define HEISENBOX_CIRCLE_H

#include "machine.h"

// Goes on with the run for a while and watches it, which changes nothing about it. Returns
// STOP_CIRCLE if this is a proof that the program hangs, and STOP_LIMIT if it is none. An observer
// that is there already sees everything as well.
enum stop_reason circle_look(machine_t *m, uint64_t limit);

#endif
