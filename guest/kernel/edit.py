"""Puts the hooks of heisenbox into a Linux tree. Each edit must match exactly once."""
import sys, pathlib

root = pathlib.Path(sys.argv[1])

EDITS = [
    ("kernel/Makefile", "obj-y += sched/\n", "obj-y += heisenbox.o\nobj-y += sched/\n"),
    ("kernel/sched/features.h", "SCHED_FEAT(DELAY_DEQUEUE, true)", "SCHED_FEAT(DELAY_DEQUEUE, false)"),
    ("kernel/sched/fair.c", '#include "sched.h"\n#include "stats.h"\n', '#include <linux/heisenbox.h>\n\n#include "sched.h"\n#include "stats.h"\n'),
    ("kernel/sched/fair.c", "/*\n * Earliest Eligible Virtual Deadline First\n", """\
/*
 * Lets the machine below choose among all runnable tasks. Kernel threads go first: they are
 * part of the system, not of the program whose threads are being arranged.
 */
static struct sched_entity *heisenbox_pick(struct cfs_rq *cfs_rq)
{
	struct sched_entity *curr = cfs_rq->curr, *se = NULL;
	struct rb_node *node;
	unsigned int n = 0;
	long choice;

	if (curr && curr->on_rq) {
		if (task_of(curr)->flags & PF_KTHREAD)
			return curr;
		heisenbox_offer(task_of(curr), n++);
	} else {
		curr = NULL;
	}
	for (node = rb_first_cached(&cfs_rq->tasks_timeline); node; node = rb_next(node)) {
		se = __node_2_se(node);
		if (task_of(se)->flags & PF_KTHREAD)
			return se;
		if (!heisenbox_offer(task_of(se), n))
			break;
		n++;
	}
	choice = heisenbox_choose(n);
	if (choice < 0 || choice >= n)
		return NULL;
	if (curr && choice-- == 0)
		return curr;
	node = rb_first_cached(&cfs_rq->tasks_timeline);
	while (choice--)
		node = rb_next(node);
	return __node_2_se(node);
}

/*
 * Earliest Eligible Virtual Deadline First
"""),
    ("kernel/sched/fair.c", """\
	struct sched_entity *best = NULL;

	/*
	 * We can safely skip eligibility check if there is only one entity
""", """\
	struct sched_entity *best = NULL;

	if (heisenbox_active) {
		best = heisenbox_pick(cfs_rq);
		if (best)
			return best;
	}

	/*
	 * We can safely skip eligibility check if there is only one entity
"""),
    ("kernel/sched/fair.c", """\
	if (unlikely(se == pse))
		return;

	/*
	 * This is possible from callers such as attach_tasks(), in which we
""", """\
	if (unlikely(se == pse))
		return;

	if (heisenbox_active) {
		heisenbox_wake(p);
		resched_curr(rq);
		return;
	}

	/*
	 * This is possible from callers such as attach_tasks(), in which we
"""),
    ("kernel/sched/fair.c", """\
	struct sched_entity *se = &curr->se;

	/*
	 * Are we the only task in the tree?
	 */
""", """\
	struct sched_entity *se = &curr->se;

	heisenbox_yield();

	/*
	 * Are we the only task in the tree?
	 */
"""),
    ("kernel/sched/syscalls.c", "#include <linux/cpuset.h>\n", "#include <linux/cpuset.h>\n#include <linux/heisenbox.h>\n"),
    # A thread with a real-time policy would run whenever it likes. Here it is one of many, as it is
    # for the threads on the other processors of a real computer.
    ("kernel/sched/syscalls.c", "\telse if (rt_policy(policy))\n\t\tprio = MAX_RT_PRIO - 1 - rt_prio;\n",
     "\telse if (rt_policy(policy) && !heisenbox_active)\n\t\tprio = MAX_RT_PRIO - 1 - rt_prio;\n"),
    ("kernel/fork.c", "#include <linux/init_task.h>\n", "#include <linux/init_task.h>\n#include <linux/heisenbox.h>\n"),
    ("kernel/fork.c", "\tperf_event_fork(p);\n", "\tperf_event_fork(p);\n\theisenbox_fork(p);\n"),
    ("kernel/exit.c", '#include "exit.h"\n', '#include <linux/heisenbox.h>\n\n#include "exit.h"\n'),
    ("kernel/exit.c", "\tperf_event_exit_task(tsk);\n", "\tperf_event_exit_task(tsk);\n\theisenbox_exit(tsk, code);\n"),
    ("fs/exec.c", "#include <linux/file.h>\n", "#include <linux/file.h>\n#include <linux/heisenbox.h>\n"),
    ("fs/exec.c", "\tperf_event_exec();\n", "\tperf_event_exec();\n\theisenbox_exec();\n"),
    ("mm/vma.c", '#include "vma.h"\n', '#include <linux/heisenbox.h>\n\n#include "vma.h"\n'),
    ("mm/vma.c", "\tvm_flags_t vm_flags = vma->vm_flags;\n\n\tperf_event_mmap(vma);\n", "\tvm_flags_t vm_flags = vma->vm_flags;\n\n\tperf_event_mmap(vma);\n\theisenbox_mmap(vma);\n"),
    # Memory that has only been read so far gets a page of its own at once, not one that all share.
    ("include/linux/mm.h", "#define mm_forbids_zeropage(X)\t(0)\n", "#define mm_forbids_zeropage(X)\t(1)\n"),
    ("mm/memory.c", "#include <linux/kernel_stat.h>\n", "#include <linux/heisenbox.h>\n#include <linux/kernel_stat.h>\n"),
    ("mm/memory.c", """\
		if (old_folio) {
			/*
			 * Only after switching the pte to the new page may
""", """\
		if (old_folio) {
			heisenbox_copy(vmf->page, &new_folio->page);
			/*
			 * Only after switching the pte to the new page may
"""),
    ("mm/page_alloc.c", "#include <linux/highmem.h>\n", "#include <linux/heisenbox.h>\n#include <linux/highmem.h>\n"),
    ("mm/page_alloc.c", "\ttrace_mm_page_free(page, order);\n\tkmsan_free_page(page, order);\n", "\ttrace_mm_page_free(page, order);\n\theisenbox_free(page, order);\n\tkmsan_free_page(page, order);\n"),
    ("kernel/time/hrtimer.c", "#include <linux/hrtimer.h>\n", "#include <linux/heisenbox.h>\n#include <linux/hrtimer.h>\n"),
    ("kernel/time/hrtimer.c", """\
	if (__hrtimer_start_range_ns(timer, tim, delta_ns, mode, base))
		hrtimer_reprogram(timer, true);

	unlock_hrtimer_base(timer, &flags);
""", """\
	if (__hrtimer_start_range_ns(timer, tim, delta_ns, mode, base))
		hrtimer_reprogram(timer, true);
	if (!timer->is_hard) /* those of the scheduler are */
		heisenbox_timer(hrtimer_expires_remaining(timer));

	unlock_hrtimer_base(timer, &flags);
"""),
    ("kernel/time/sleep_timeout.c", "#include <linux/delay.h>\n", "#include <linux/delay.h>\n#include <linux/heisenbox.h>\n"),
    ("kernel/time/sleep_timeout.c", "	expire = timeout + jiffies;\n", "	expire = timeout + jiffies;\n	heisenbox_timer(jiffies_to_nsecs(timeout));\n"),
    ("drivers/irqchip/irq-riscv-intc.c", "#include <linux/cpu.h>\n", "#include <linux/cpu.h>\n#include <linux/heisenbox.h>\n"),
    ("drivers/irqchip/irq-riscv-intc.c", """\
	unsigned long cause = regs->cause & ~CAUSE_IRQ_FLAG;

	if (generic""", """\
	unsigned long cause = regs->cause & ~CAUSE_IRQ_FLAG;

	if (cause == HEISENBOX_IRQ) {
		heisenbox_interrupt();
		return;
	}

	if (generic"""),
]

for name, old, new in EDITS:
    path = root / name
    text = path.read_text()
    if text.count(old) != 1:
        sys.exit(f"{name}: found {text.count(old)} places for this edit instead of one:\n{old}")
    path.write_text(text.replace(old, new))
