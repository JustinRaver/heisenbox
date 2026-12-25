#include "machine.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "fdt.h"
#include "fp.h"

// ---- small helpers ----

void text_append(text_t *t, const char *data, size_t len) {
  if (t->len + len + 1 > t->cap) {
    t->cap = (t->len + len + 1) * 2;
    t->data = realloc(t->data, t->cap);
    if (!t->data) abort();
  }
  if (len) memcpy(t->data + t->len, data, len);
  t->len += len;
  t->data[t->len] = 0;
}

static uint64_t hash_bytes(uint64_t h, const void *data, size_t len) {
  const uint8_t *p = data;
  for (; len >= 8; p += 8, len -= 8) {
    uint64_t w;
    memcpy(&w, p, 8);
    h = (h ^ w) * 0xff51afd7ed558ccdull;
    h ^= h >> 32;
  }
  for (; len; p++, len--) h = (h ^ *p) * 0x100000001b3ull;
  return h;
}

// Two machines with the same hash have the same registers, memory, clock and output.
uint64_t machine_hash(const machine_t *m) {
  const cpu_t *c = &m->cpu;
  uint64_t rest[] = {c->pc, c->icount, c->prv, cpu_sstatus(c), c->sie, c->sip, c->stvec, c->sscratch, c->sepc,
                     c->scause, c->stval, c->satp, c->fflags, c->frm, m->warp, m->timer};
  uint64_t h = hash_bytes(14695981039346656037ull, c->x, 32 * 8);
  h = hash_bytes(h, c->f, 32 * 8);
  h = hash_bytes(h, rest, sizeof rest);
  for (int i = 0; i < TEXTS; i++) h = hash_bytes(h, m->text[i].data, m->text[i].len);
  return hash_bytes(h, c->ram, c->ram_size);
}

// ---- programs of the guest ----

static void add_mapping(machine_t *m, mapping_t mapping) {
  if (m->mapping_count == m->mapping_cap) {
    m->mapping_cap = m->mapping_cap ? m->mapping_cap * 2 : 256;
    m->mappings = realloc(m->mappings, m->mapping_cap * sizeof *m->mappings);
    if (!m->mappings) abort();
  }
  m->mappings[m->mapping_count++] = mapping;
}

static uint32_t path_index(machine_t *m, const char *path) {
  for (uint32_t i = 0; i < m->path_count; i++)
    if (!strcmp(m->paths[i], path)) return i;
  m->paths = realloc(m->paths, (m->path_count + 1) * sizeof *m->paths);
  if (!m->paths || !(m->paths[m->path_count] = strdup(path))) abort();
  return m->path_count++;
}

void machine_program_started(machine_t *m, const thread_t *t) {
  if (t) add_mapping(m, (mapping_t){.process = t->process, .path = NO_PATH});
}

void machine_program_mapped(machine_t *m, const thread_t *t, uint64_t start, uint64_t end, uint64_t offset, uint64_t path) {
  char name[4096];
  uint64_t room = PAGE_SIZE - (path & (PAGE_SIZE - 1));
  if (!t || !cpu_read_physical(&m->cpu, path, name, room)) return;
  name[room - 1] = 0;
  add_mapping(m, (mapping_t){t->process, path_index(m, name), start, end, offset & PAGE_MASK, offset & 1});
}

// ---- calls from the guest kernel ----

enum {
  SBI_BASE = 0x10,
  SBI_TIME = 0x54494d45,
  SBI_RESET = 0x53525354,
  SBI_CONSOLE = 0x4442434e,
  SBI_HEISENBOX = 0x09484258,
};
enum { SBI_OK = 0, SBI_NOT_SUPPORTED = -2, SBI_BAD_PARAMETER = -3 };
enum { CALL_CHOOSE, CALL_EVENT, CALL_OUTPUT, CALL_INPUT, CALL_START, CALL_EXIT };

static const char *guest_bytes(machine_t *m, uint64_t pa, uint64_t len) {
  return pa_in_ram(&m->cpu, pa, len) ? (const char *)m->cpu.ram + (pa - RAM_BASE) : NULL;
}

// A program that never stops writing must not take all memory of this computer.
static void keep_output(text_t *t, const char *data, size_t len) {
  static const char note[] = "\n(the rest of the output is not kept)\n";
  enum { MOST_OUTPUT = 16 << 20 };
  if (t->len > MOST_OUTPUT) return;
  bool fits = len <= MOST_OUTPUT - t->len;
  text_append(t, data, fits ? len : MOST_OUTPUT - t->len);
  if (!fits) text_append(t, note, sizeof note - 1);
}

static void console(machine_t *m, const char *data, size_t len) {
  keep_output(&m->text[TEXT_CONSOLE], data, len);
  if (m->echo_fd >= 0 && write(m->echo_fd, data, len) < 0) m->echo_fd = -1;
}

static bool sbi_known(uint64_t extension) {
  return extension == SBI_BASE || extension == SBI_TIME || extension == SBI_RESET || extension == SBI_CONSOLE ||
         extension == SBI_HEISENBOX;
}

static int64_t sbi_base(uint64_t function, uint64_t arg, uint64_t *value) {
  switch (function) {
    case 0: *value = 2u << 24; break;
    case 1: *value = 0x484258; break;
    case 2: *value = 1; break;
    case 3: *value = sbi_known(arg); break;
    default: *value = 0; break;
  }
  return SBI_OK;
}

static int64_t sbi_console(machine_t *m, uint64_t function, const uint64_t *a, uint64_t *value) {
  if (function == 0) {
    const char *data = guest_bytes(m, a[1], a[0]);
    if (!data) return SBI_BAD_PARAMETER;
    console(m, data, a[0]);
    *value = a[0];
  } else if (function == 2) {
    char ch = (char)a[0];
    console(m, &ch, 1);
  }
  return SBI_OK;  // function 1 reads the keyboard: nothing was typed
}

static int64_t sbi_heisenbox(machine_t *m, uint64_t function, const uint64_t *a, uint64_t *value) {
  switch (function) {
    case CALL_CHOOSE: {
      int64_t choice = a[1] <= MAX_THREADS ? schedule_choose(m, a[0], a[1]) : -1;
      *value = (uint64_t)choice;
      return choice < 0 ? SBI_NOT_SUPPORTED : SBI_OK;
    }
    case CALL_EVENT: schedule_event(m, a); return SBI_OK;
    case CALL_OUTPUT: {
      const char *data = guest_bytes(m, a[1], a[2]);
      if (!data) return SBI_BAD_PARAMETER;
      if (a[0] == 3) text_append(&m->text[TEXT_FILE], data, a[2]);
      else keep_output(&m->text[TEXT_OUTPUT], data, a[2]);
      return SBI_OK;
    }
    case CALL_INPUT: {
      size_t left = m->input_len - m->input_at, part = a[1] < left ? a[1] : left;
      if (!guest_bytes(m, a[0], part)) return SBI_BAD_PARAMETER;
      cpu_ram_changed(&m->cpu, a[0], part);
      memcpy(m->cpu.ram + (a[0] - RAM_BASE), m->input + m->input_at, part);
      m->input_at += part;
      *value = part;
      return SBI_OK;
    }
    case CALL_START:
      schedule_start(&m->schedule);
      m->cpu.surprises = false;  // the agent has set up the network
      machine_stop(m, STOP_START);
      return SBI_OK;
    case CALL_EXIT:
      m->exit_code = (int64_t)a[0];
      machine_stop(m, STOP_EXIT);
      return SBI_OK;
    default: return SBI_NOT_SUPPORTED;
  }
}

void machine_sbi_call(machine_t *m) {
  cpu_t *c = &m->cpu;
  uint64_t *a = &c->x[10], extension = c->x[17], function = c->x[16], value = 0;
  int64_t error = SBI_NOT_SUPPORTED;
  switch (extension) {
    case SBI_BASE: error = sbi_base(function, a[0], &value); break;
    case SBI_TIME:
      m->timer = a[0];
      c->sip &= ~(1ull << IRQ_TIMER);
      error = SBI_OK;
      break;
    case SBI_RESET:
      machine_stop(m, a[0] == 0 ? STOP_POWEROFF : STOP_REBOOT);
      error = SBI_OK;
      break;
    case SBI_CONSOLE: error = sbi_console(m, function, a, &value); break;
    case SBI_HEISENBOX: error = sbi_heisenbox(m, function, a, &value); break;
  }
  a[0] = (uint64_t)error;
  a[1] = value;
}

// ---- running ----

void machine_stop(machine_t *m, enum stop_reason reason) {
  m->stop_now = true;
  m->reason = reason;
}

static void deliver_interrupts(machine_t *m) {
  cpu_t *c = &m->cpu;
  if (m->schedule.interrupted && c->prv == PRV_U) {
    // This happens before the running thread's next instruction, so nothing is lost.
    m->warp += m->schedule.delay;
    if (m->deadline != NEVER) m->deadline += m->schedule.delay;  // not the program's fault
    // Whoever slept until now has to be awake when the kernel looks for another thread.
    if (machine_time(m) >= m->timer) c->sip |= 1u << IRQ_TIMER;
    cpu_take_trap(c, INTERRUPT | IRQ_YIELD, 0);
    return;
  }
  uint64_t ready = c->sip & c->sie;
  if (!ready || (c->prv == PRV_S && !c->sie_bit)) return;
  cpu_take_trap(c, INTERRUPT | (ready & 2 ? 1 : IRQ_TIMER), 0);
}

// Every thread waits. Skips to the next alarm, if one will ever ring.
static void sleep_until_alarm(machine_t *m) {
  if (m->timer == NEVER || !(m->cpu.sie >> IRQ_TIMER & 1)) {
    machine_stop(m, STOP_IDLE);
  } else {
    m->warp += m->timer - machine_time(m);
    if (machine_time(m) > m->deadline) machine_stop(m, STOP_LATE);
  }
}

enum stop_reason machine_run(machine_t *m, uint64_t limit) {
  cpu_t *c = &m->cpu;
  m->stop_now = false;
  m->reason = STOP_LIMIT;
  while (!m->stop_now && c->icount < limit) {
    if (machine_time(m) >= m->timer) c->sip |= 1u << IRQ_TIMER;
    if (c->wfi) {
      if (!(c->sip & c->sie)) {
        sleep_until_alarm(m);
        continue;
      }
      c->wfi = false;
    }
    deliver_interrupts(m);
    uint64_t budget = limit - c->icount, now = machine_time(m);
    if (!(c->sip >> IRQ_TIMER & 1) && m->timer > now && m->timer - now < budget) budget = m->timer - now;
    if (m->observer) cpu_run_traced(c, budget);
    else cpu_run(c, budget);
    if (machine_time(m) > m->deadline && !m->stop_now) machine_stop(m, STOP_LATE);
  }
  return m->reason;
}

// ---- starting up ----

machine_t *machine_create(uint64_t ram_size) {
  machine_t *m = calloc(1, sizeof *m);
  if (!m) return NULL;
  uint8_t *ram = mmap(NULL, ram_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (ram == MAP_FAILED) {
    free(m);
    return NULL;
  }
  cpu_init(&m->cpu, m, ram, ram_size);
  schedule_init(&m->schedule);
  m->timer = m->deadline = NEVER;
  m->echo_fd = -1;
  return m;
}

bool machine_boot(machine_t *m, const machine_config_t *config) {
  cpu_t *c = &m->cpu;
  uint64_t kernel_at = 2 << 20, initrd_at = 64 << 20, tree_size = 1 << 16, tree_at = c->ram_size - tree_size;
  if (c->ram_size < initrd_at + tree_size) return false;
  if (kernel_at + config->kernel_size > initrd_at || initrd_at + config->initrd_size > tree_at) return false;
  memcpy(c->ram + kernel_at, config->kernel, config->kernel_size);
  if (config->initrd_size) memcpy(c->ram + initrd_at, config->initrd, config->initrd_size);
  uint64_t seed[4];
  for (uint64_t i = 0; i < 4; i++) seed[i] = mix(config->seed, i);
  fdt_build(c->ram + tree_at, tree_size,
            &(fdt_info_t){.ram_base = RAM_BASE, .ram_size = c->ram_size, .cmdline = config->cmdline,
                          .initrd_start = config->initrd_size ? RAM_BASE + initrd_at : 0,
                          .initrd_end = config->initrd_size ? RAM_BASE + initrd_at + config->initrd_size : 0,
                          .seed = (const uint8_t *)seed, .seed_len = sizeof seed});
  c->pc = RAM_BASE + kernel_at;
  c->x[10] = 0;
  c->x[11] = RAM_BASE + tree_at;
  return true;
}

// ---- snapshots ----

struct snapshot {
  cpu_t cpu;
  uint64_t warp, timer;
  size_t text_len[TEXTS];
  uint32_t mapping_count;
  schedule_saved_t schedule;
};

snapshot_t *machine_snapshot(machine_t *m) {
  snapshot_t *s = calloc(1, sizeof *s);
  if (!s) abort();
  cpu_save(&m->cpu, &s->cpu);
  s->warp = m->warp;
  s->timer = m->timer;
  for (int i = 0; i < TEXTS; i++) s->text_len[i] = m->text[i].len;
  s->mapping_count = m->mapping_count;
  schedule_save(&m->schedule, &s->schedule);
  return s;
}

void machine_restore(machine_t *m, const snapshot_t *s) {
  cpu_restore(&m->cpu, &s->cpu);
  m->warp = s->warp;
  m->timer = s->timer;
  for (int i = 0; i < TEXTS; i++) {
    m->text[i].len = s->text_len[i];
    if (m->text[i].data) m->text[i].data[m->text[i].len] = 0;
  }
  m->mapping_count = s->mapping_count;
  m->input_at = 0;
  schedule_restore(&m->schedule, &s->schedule);
}

// ---- called by the processor in traced mode ----

void machine_user_access(cpu_t *c, const access_t *a) {
  observer_t *o = c->m->observer;
  if (o->access) o->access(o, c->m, a);
}

void machine_user_fault(cpu_t *c) {
  observer_t *o = c->m->observer;
  if (o->fault) o->fault(o, c->m);
}

void machine_user_call(cpu_t *c, uint64_t target, uint64_t back) {
  observer_t *o = c->m->observer;
  if (o->call) o->call(o, c->m, target, back);
}

void machine_user_syscall(cpu_t *c, uint64_t pc) {
  observer_t *o = c->m->observer;
  if (o->syscall) o->syscall(o, c->m, pc);
}

void machine_user_resumed(cpu_t *c) {
  observer_t *o = c->m->observer;
  if (o->resumed) o->resumed(o, c->m);
}
