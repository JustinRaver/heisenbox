/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The kernel's side of heisenbox: the machine below decides which thread runs next, and is
 * told about the threads and programs that exist. Without that machine all of this is idle.
 */
#ifndef _LINUX_HEISENBOX_H
#define _LINUX_HEISENBOX_H

#include <linux/types.h>

struct page;
struct task_struct;
struct vm_area_struct;

/* The interrupt with which the machine takes the processor from the running thread. */
#define HEISENBOX_IRQ 24

#define HEISENBOX_CHOICES 4096 /* as many threads as the machine below knows */

extern bool heisenbox_active;

/* Adds a runnable task to the next question. False if there is no room. */
bool heisenbox_offer(struct task_struct *p, unsigned int n);
/* Which of the n tasks offered shall run? Negative: whichever the kernel likes. */
long heisenbox_choose(unsigned int n);

void heisenbox_interrupt(void);
void heisenbox_wake(struct task_struct *p);
void heisenbox_yield(void);
void heisenbox_fork(struct task_struct *child);
void heisenbox_exec(void);
void heisenbox_exit(struct task_struct *p, long code);
void heisenbox_mmap(struct vm_area_struct *vma);
void heisenbox_timer(s64 ns);
void heisenbox_free(struct page *page, unsigned int order);
void heisenbox_copy(struct page *from, struct page *to);

#endif
