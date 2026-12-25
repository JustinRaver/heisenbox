// The processor: one RV64GC hart with supervisor and user mode and Sv39 paging.
//
// Everything the guest can observe is a function of the machine state and the number of
// instructions executed so far. Nothing in here may read a host clock, host randomness or
// an address of the host.
#ifndef HEISENBOX_CPU_H
#define HEISENBOX_CPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define NOINLINE __attribute__((noinline))

// The interpreter is a chain of tail calls. preserve_none lets the compiler keep the few
// values every handler needs in registers across the whole chain.
#define MUSTTAIL __attribute__((musttail))
#if defined(__x86_64__) && defined(__has_feature)
#if __has_feature(address_sanitizer)  // clang 19 stops with an internal error if it gets both
#define PRESERVE_NONE
#endif
#endif
#ifndef PRESERVE_NONE
#if defined(__has_attribute) && __has_attribute(preserve_none)
#define PRESERVE_NONE __attribute__((preserve_none))
#else
#define PRESERVE_NONE
#endif
#endif

// WebAssembly cannot tell the flags of a floating-point operation, nor round in another way.
#ifdef __wasm__
enum { HOST_HAS_FLAGS = 0 };
#else
enum { HOST_HAS_FLAGS = 1 };
#endif

#define RAM_BASE 0x80000000ull
#define PAGE_SIZE 4096ull
#define PAGE_MASK (~(PAGE_SIZE - 1))

enum { PRV_U = 0, PRV_S = 1 };
enum access { ACC_READ, ACC_WRITE, ACC_EXEC };

enum cause {
  CAUSE_FETCH_ACCESS = 1,
  CAUSE_ILLEGAL = 2,
  CAUSE_BREAKPOINT = 3,
  CAUSE_LOAD_MISALIGNED = 4,
  CAUSE_LOAD_ACCESS = 5,
  CAUSE_STORE_MISALIGNED = 6,
  CAUSE_STORE_ACCESS = 7,
  CAUSE_ECALL_U = 8,
  CAUSE_FETCH_PAGE = 12,
  CAUSE_LOAD_PAGE = 13,
  CAUSE_STORE_PAGE = 15,
};

#define IRQ_TIMER 5
#define IRQ_YIELD 24       // ours: takes the processor from the running thread
#define INTERRUPT (1ull << 63)

#define SSTATUS_SIE (1ull << 1)
#define SSTATUS_SPIE (1ull << 5)
#define SSTATUS_SPP (1ull << 8)
#define SSTATUS_FS (3ull << 13)
#define SSTATUS_SUM (1ull << 18)
#define SSTATUS_MXR (1ull << 19)
#define SSTATUS_UXL (2ull << 32)
#define SSTATUS_SD (1ull << 63)

typedef struct cpu cpu_t;
typedef struct op op_t;
typedef struct code_page code_page_t;
typedef PRESERVE_NONE void handler_t(const op_t *op, cpu_t *c, int64_t n);

// One decoded instruction. A code page holds one for each possible instruction start.
struct op {
  handler_t *fn;
  int32_t imm;
  uint8_t rd, rs1, rs2, aux;
};

// What stands behind a scheduling point: its number, the real handler, and what it touches.
typedef struct {
  handler_t *fn;
  uint32_t point;
  uint8_t touch;
} behind_t;
enum { TOUCH_NOTHING, TOUCH_READ, TOUCH_WRITE, TOUCH_ATOMIC, TOUCH_KERNEL };

#define SLOTS 2048

// The decoded form of one physical page. The two extra slots lead on to the next page.
struct code_page {
  op_t ops[SLOTS + 2];
  const uint8_t *data;
  uint32_t pfn;
  uint32_t cross_insn;     // the instruction that spans the end of this page, when last seen
  handler_t *cross_fn;
  uint32_t cross_point;    // the scheduling point before it
  uint64_t identity;       // hash of the contents, names the page independent of its address
  behind_t *behind;        // by slot, null if the page has no scheduling point
  handler_t *decode;       // what a slot holds before it is decoded
  code_page_t *next_free;
};

#define TLB_SIZE 256
#define TLB_INDEX(va) (((va) >> 12) & (TLB_SIZE - 1))
#define NO_POINT UINT32_MAX

#define TLB_EMPTY 0x800ull // never equal to a masked address: no mask keeps this bit

typedef struct {
  uint64_t tag;
  uint64_t add;            // host address minus guest virtual address
} tlb_entry_t;

typedef struct {
  uint64_t tag;
  code_page_t *page;
} exec_entry_t;

typedef struct {
  tlb_entry_t read[TLB_SIZE], write[TLB_SIZE];
} data_tlb_t;

struct machine;

struct cpu {
  // The state of the guest's processor. A snapshot copies this part.
  uint64_t x[33];          // x[32] swallows writes to x0
  uint64_t f[32];
  uint32_t fs;             // floating point unit: 0 off, 1 initial, 2 clean, 3 dirty
  uint32_t frm, fflags;
  bool fp_ready;           // on, dirty, and in a rounding mode that the host has too
  bool wfi;
  bool lr_valid;
  uint32_t prv;
  uint64_t pc;             // valid whenever the interpreter is not running
  uint64_t icount;
  uint64_t sie_bit, spie, spp, sum, mxr;
  uint64_t sie, sip;
  uint64_t stvec, sscratch, sepc, scause, stval, satp, scounteren, senvcfg;
  uint64_t lr_addr, lr_value, lr_pc;
  bool surprises;          // see syscall_brings_surprises()

  // What the interpreter keeps for itself.
  data_tlb_t *data;        // translation tables of the current privilege
  exec_entry_t *exec;
  code_page_t *page;       // the page being executed, and its virtual address
  uint64_t page_va;
  uint64_t end;            // the instruction count at which the current budget runs out
  bool reenter;            // the page being executed was changed: look it up again
  uint64_t trap_cause, trap_value;
  uint64_t clock_reads;    // how often programs have read the clock without the kernel's help
  uint64_t resumed_at;     // the instruction count when user code was entered last
  uint64_t stretches;      // how often it was left after at least one instruction

  uint8_t *ram;
  uint64_t ram_size;
  bool *dirty;             // by physical page number: written since the last snapshot
  uint32_t *dirty_list, dirty_count;
  uint8_t *undo;           // what those pages held before, in the order of the list
  code_page_t **code;      // by physical page number, null where nothing was executed
  code_page_t *free_pages;
  uint32_t code_pages;
  struct machine *m;

  data_tlb_t data_tlbs[3]; // user, supervisor, supervisor allowed to touch user pages
  exec_entry_t exec_tlbs[2][TLB_SIZE];
};

void cpu_init(cpu_t *c, struct machine *m, uint8_t *ram, uint64_t ram_size);
void cpu_run(cpu_t *c, uint64_t budget);
void cpu_run_traced(cpu_t *c, uint64_t budget);
void cpu_take_trap(cpu_t *c, uint64_t cause, uint64_t value);
void cpu_flush_tlb(cpu_t *c);
void cpu_flush_code(cpu_t *c);
void cpu_update_context(cpu_t *c);
uint64_t cpu_sstatus(const cpu_t *c);

// Reads guest memory without any side effect on the machine. Returns false if unmapped.
bool cpu_peek(cpu_t *c, uint64_t satp, uint64_t va, void *out, size_t len);
bool cpu_translate_quiet(cpu_t *c, uint64_t satp, uint64_t va, uint64_t *pa);

// The first mapped page from `va` on, which is the start of one, or `end` if there is none before that.
uint64_t cpu_find_mapped(cpu_t *c, uint64_t satp, uint64_t va, uint64_t end, uint64_t *pa);
bool cpu_read_physical(const cpu_t *c, uint64_t pa, void *out, size_t len);

static inline bool pa_in_ram(const cpu_t *c, uint64_t pa, uint64_t len) {
  return pa >= RAM_BASE && pa - RAM_BASE < c->ram_size && len <= c->ram_size - (pa - RAM_BASE);
}

// Call before the host changes guest memory, so that decoded instructions stay true.
void cpu_ram_changed(cpu_t *c, uint64_t pa, uint64_t len);

// Every change of guest memory is preceded by this call.
static inline void cpu_mark_dirty(cpu_t *c, uint64_t pfn) {
  if (likely(!c->undo || c->dirty[pfn])) return;
  memcpy(c->undo + ((uint64_t)c->dirty_count << 12), c->ram + (pfn << 12), PAGE_SIZE);
  c->dirty[pfn] = true;
  c->dirty_list[c->dirty_count++] = (uint32_t)pfn;
}

// Remembers this moment in `saved`, and later returns to it.
void cpu_save(cpu_t *c, cpu_t *saved);
void cpu_restore(cpu_t *c, const cpu_t *saved);

#endif
