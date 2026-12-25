// SPDX-License-Identifier: GPL-2.0
/*
 * The kernel's side of heisenbox, see include/linux/heisenbox.h.
 *
 * Everything goes through one vendor extension of the SBI, the interface between a RISC-V
 * kernel and the machine it runs on. Programs reach it through /dev/heisenbox: what they
 * write is shown to the user, and the first process starts and ends a test with ioctls.
 */
#include <linux/fs.h>
#include <linux/gfp.h>
#include <linux/heisenbox.h>
#include <linux/init.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/preempt.h>
#include <linux/sched.h>
#include <linux/sched/task_stack.h>
#include <linux/uaccess.h>
#include <asm/processor.h>
#include <asm/sbi.h>
#include <vdso/datapage.h>

#define EXTENSION 0x09484258

enum { CALL_CHOOSE, CALL_EVENT, CALL_OUTPUT, CALL_INPUT, CALL_START, CALL_EXIT };
enum { EVENT_FORK, EVENT_EXEC, EVENT_EXIT, EVENT_MMAP, EVENT_WAKE, EVENT_YIELD, EVENT_TIMER, EVENT_CLOCK, EVENT_FREE, EVENT_COPY };
enum { IOCTL_STREAM = 0x4801, IOCTL_START = 0x4802, IOCTL_EXIT = 0x4803 };

static bool present __ro_after_init;
bool heisenbox_active;

static u64 offered[HEISENBOX_CHOICES];
static char path_buffer[PAGE_SIZE];

static void tell(long event, struct task_struct *p, u64 a, u64 b, u64 c, u64 d)
{
	if (present)
		sbi_ecall(EXTENSION, CALL_EVENT, event, (unsigned long)p, a, b, c, d);
}

bool heisenbox_offer(struct task_struct *p, unsigned int n)
{
	if (n >= HEISENBOX_CHOICES)
		return false;
	offered[n] = (unsigned long)p;
	return true;
}

long heisenbox_choose(unsigned int n)
{
	struct sbiret ret = sbi_ecall(EXTENSION, CALL_CHOOSE, __pa(offered), n, 0, 0, 0, 0);

	return ret.error ? -1 : ret.value;
}

void heisenbox_interrupt(void)
{
	set_tsk_need_resched(current);
	set_preempt_need_resched();
}

void heisenbox_wake(struct task_struct *p)
{
	tell(EVENT_WAKE, p, 0, 0, 0, 0);
}

void heisenbox_yield(void)
{
	tell(EVENT_YIELD, current, 0, 0, 0, 0);
}

void heisenbox_fork(struct task_struct *child)
{
	if (!(child->flags & PF_KTHREAD))
		tell(EVENT_FORK, child, task_pid_nr(child), task_tgid_nr(child),
		     (unsigned long)current, __pa(child->comm));
}

void heisenbox_exec(void)
{
	tell(EVENT_EXEC, current, 0, 0, 0, 0);
}

void heisenbox_exit(struct task_struct *p, long code)
{
	tell(EVENT_EXIT, p, code, p->flags & PF_KTHREAD ? 0 : KSTK_EIP(p), 0, 0);
}

/*
 * Reports programs, libraries and shared files as they are mapped, so that addresses can be
 * named. The lowest bit of the offset tells whether there is code.
 */
void heisenbox_mmap(struct vm_area_struct *vma)
{
	char *path;

	if (!present || !vma->vm_file || !(vma->vm_flags & (VM_EXEC | VM_SHARED)))
		return;
	path = file_path(vma->vm_file, path_buffer, sizeof(path_buffer));
	if (!IS_ERR(path))
		tell(EVENT_MMAP, current, vma->vm_start, vma->vm_end,
		     (u64)vma->vm_pgoff << PAGE_SHIFT | !!(vma->vm_flags & VM_EXEC), __pa(path));
}

/* A program starts a timer, or waits with a timeout, that ends in so many nanoseconds. */
void heisenbox_timer(s64 ns)
{
	if (in_task() && !(current->flags & PF_KTHREAD) && ns > 0)
		tell(EVENT_TIMER, current, ns, 0, 0, 0);
}

/* These pages are given back. Whoever gets them next uses them for something else. */
void heisenbox_free(struct page *page, unsigned int order)
{
	if (heisenbox_active)
		tell(EVENT_FREE, current, page_to_phys(page), PAGE_SIZE << order, 0, 0);
}

/* A process has written to a page that it may not change, and goes on with a copy. */
void heisenbox_copy(struct page *from, struct page *to)
{
	if (heisenbox_active)
		tell(EVENT_COPY, current, page_to_phys(from), page_to_phys(to), 0, 0);
}

static int device_open(struct inode *inode, struct file *file)
{
	file->private_data = (void *)1L;
	return stream_open(inode, file);
}

static ssize_t device_write(struct file *file, const char __user *from, size_t len, loff_t *at)
{
	char *page = (char *)__get_free_page(GFP_KERNEL);
	size_t done = 0, part;

	if (!page)
		return -ENOMEM;
	for (; done < len; done += part) {
		part = min_t(size_t, len - done, PAGE_SIZE);
		if (copy_from_user(page, from + done, part))
			break;
		sbi_ecall(EXTENSION, CALL_OUTPUT, (unsigned long)file->private_data, __pa(page), part, 0, 0, 0);
	}
	free_page((unsigned long)page);
	return done || !len ? done : -EFAULT;
}

static ssize_t device_read(struct file *file, char __user *to, size_t len, loff_t *at)
{
	char *page = (char *)__get_free_page(GFP_KERNEL);
	struct sbiret ret;
	ssize_t got;

	if (!page)
		return -ENOMEM;
	ret = sbi_ecall(EXTENSION, CALL_INPUT, __pa(page), min_t(size_t, len, PAGE_SIZE), 0, 0, 0, 0);
	got = ret.error ? -EIO : ret.value;
	if (got > 0 && copy_to_user(to, page, got))
		got = -EFAULT;
	free_page((unsigned long)page);
	return got;
}

static long device_ioctl(struct file *file, unsigned int what, unsigned long arg)
{
	struct sbiret ret;

	switch (what) {
	case IOCTL_STREAM:
		file->private_data = (void *)arg;
		return 0;
	case IOCTL_START:
		if (!is_global_init(current))
			return -EPERM;
		heisenbox_active = true;
		ret = sbi_ecall(EXTENSION, CALL_START, 0, 0, 0, 0, 0, 0);
		return ret.value;
	case IOCTL_EXIT:
		if (!is_global_init(current))
			return -EPERM;
		sbi_ecall(EXTENSION, CALL_EXIT, arg, 0, 0, 0, 0, 0);
		return 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations device_operations = {
	.owner = THIS_MODULE,
	.open = device_open,
	.read = device_read,
	.write = device_write,
	.unlocked_ioctl = device_ioctl,
	.llseek = noop_llseek,
};

static struct miscdevice device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "heisenbox",
	.fops = &device_operations,
	.mode = 0666,
};

static int __init heisenbox_early_init(void)
{
	present = sbi_probe_extension(EXTENSION) > 0;
	heisenbox_fork(current); /* process 1 is older than this hook */
	/* Programs find the time of the last tick in this page, without a system call. */
	tell(EVENT_CLOCK, current, __pa_symbol(vdso_k_time_data), 0, 0, 0);
	return 0;
}
early_initcall(heisenbox_early_init);

static int __init heisenbox_init(void)
{
	return present ? misc_register(&device) : 0;
}
device_initcall(heisenbox_init);
