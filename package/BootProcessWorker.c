// SPDX-License-Identifier: BSD-2-Clause-Patent
// A fault while reading a user stack must not block the persistent log writer.
#include <kern/thread.h>
#include <kern/clock.h>
#include <kern/misc_protos.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern int nprocs;
extern void boot_process_capture(void);
static unsigned started;

static void capture_worker(void *argument, wait_result_t result) {
  (void)argument;
  (void)result;
  thread_set_thread_name(current_thread(), "boot_process_probe");
  for (;;) {
    if (nprocs > 0) boot_process_capture();
    assert_wait_timeout((event_t)&started, THREAD_UNINT, 2000, NSEC_PER_MSEC);
    thread_block(THREAD_CONTINUE_NULL);
  }
}

void boot_process_start(void) {
  unsigned enabled = 0;
  if (!PE_parse_boot_argn("boot-ui-trace", &enabled, sizeof enabled) || (enabled != 1 && enabled != 2)) return;
  if (__atomic_exchange_n(&started, 1, __ATOMIC_ACQ_REL)) return;
  thread_t thread;
  if (kernel_thread_start_priority(capture_worker, NULL, MINPRI_KERNEL, &thread) == KERN_SUCCESS) {
    thread_deallocate(thread);
    printf("sheng-log: process stack capture enabled\n");
  } else {
    __atomic_store_n(&started, 0, __ATOMIC_RELEASE);
    printf("sheng-log: process stack worker could not start\n");
  }
}

// cpu-top=1: every 2 s, the CPU time (xnu's recount, user + system) each thread used since the last pass, summed per process, so the
// log names what keeps the CPUs busy. gpu42 (2026-12-21): the keyboard froze for 2-4 s while the busiest A520 core sat at 94-99 % and,
// during the freezes, every cluster was near full; the swap/GPU counters showed nothing submitted, so a CPU hog starves the UI.
// Rows (log-power group): "[cpu top] <window ms> all=<% of one CPU> thr=<threads>", then "P" rows (processes) and "T" rows (threads).
#include <kern/processor.h>
#include <kern/task.h>
extern queue_head_t threads;
extern uint64_t recount_thread_time_mach(struct thread *thread);
extern void proc_name(int pid, char *buf, int size);
extern int task_pid(task_t task);
#include <arm/thread.h>
#include <vm/vm_map_xnu.h>
enum {CpuTopSlots = 4096, CpuTopPids = 1024, CpuTopProcs = 8, CpuTopThreads = 9, CpuTopRows = 20, CpuTopWakers = 8};
struct cpu_top_prev {uint64_t tid, cpu; uint32_t runs;};
// The threads that were put on a core most often: with the screen off these are what keeps the cores from sleeping. "W" rows, runs a
// second; a kernel thread without a name has its continuation's address without the slide (0: none).
static struct cpu_top_waker {uint32_t runs; int pid; uint64_t tid, at; char name[24];} cpu_top_wakers[CpuTopWakers];
struct cpu_top_thread {uint64_t delta, tid; int pid; char name[28]; thread_t thread;};
static struct cpu_top_prev cpu_top_table[2][CpuTopSlots];
static unsigned cpu_top_side, cpu_top_started;
static struct {int pid; uint64_t delta, faults;} cpu_top_pid[CpuTopPids];   // faults: page faults of the process since it started
static char cpu_top_text[2][CpuTopRows][120];
static unsigned cpu_top_count[2];
static volatile unsigned cpu_top_published;   // passes published; copy (n - 1) % 2 is the newest complete one, 0 = none yet

static uint64_t cpu_top_lookup(const struct cpu_top_prev *table, uint64_t tid, int *found, uint32_t *runs) {
  for (unsigned i = (unsigned)(tid * 0x9e3779b97f4a7c15ull >> 52) % CpuTopSlots, n = 0; n < CpuTopSlots; ++n, i = (i + 1) % CpuTopSlots) {
    if (!table[i].tid) break;
    if (table[i].tid == tid) {*found = 1; *runs = table[i].runs; return table[i].cpu;}
  }
  *found = 0; return 0;
}
static void cpu_top_store(struct cpu_top_prev *table, uint64_t tid, uint64_t cpu, uint32_t runs) {
  for (unsigned i = (unsigned)(tid * 0x9e3779b97f4a7c15ull >> 52) % CpuTopSlots, n = 0; n < CpuTopSlots; ++n, i = (i + 1) % CpuTopSlots)
    if (!table[i].tid || table[i].tid == tid) {table[i].tid = tid; table[i].cpu = cpu; table[i].runs = runs; return;}
}
// "S" rows: pid, thread, then pc, lr and the callers' return addresses. Shared cache addresses are without the slide, as `ipsw dyld a2s`
// takes them. Only reads: the registers saved at the thread's last entry into the kernel (it may run on meanwhile, then the stack is only
// roughly right) and its frame chain through its own map. This worker may wait for a page; the log writer never does.
static unsigned cpu_top_stack(thread_t thread, int pid, char (*rows)[120], unsigned n, char tag) {
  const uint64_t mask = (1ull << 39) - 1;
  uint64_t frames[20]; unsigned count = 0;
  task_t task = get_threadtask(thread);
  if (!task || !thread->machine.upcb) return n;
  vm_map_t map = get_task_map_reference(task);
  if (!map) return n;
  const uint32_t raw = task->task_shared_region_slide, slide = raw == UINT32_MAX ? 0 : raw;
  frames[count++] = get_saved_state_pc(thread->machine.upcb) & mask;
  frames[count++] = get_saved_state_lr(thread->machine.upcb) & mask;
  uint64_t fp = get_saved_state_fp(thread->machine.upcb) & mask;
  while (count < 20 && fp && !(fp & 15)) {
    uint64_t frame[2];
    if (vm_map_read_user(map, fp, frame, sizeof frame) != KERN_SUCCESS) break;
    frames[count++] = frame[1] & mask;
    if ((frame[0] & mask) <= fp) break;
    fp = frame[0] & mask;
  }
  vm_map_deallocate(map);
  for (unsigned i = 0; i < count && n < CpuTopRows; ) {
    unsigned at = (unsigned)snprintf(rows[n], 120, "%c %d t%llu", tag, pid, (unsigned long long)thread->thread_id);
    for (unsigned k = 0; k < 10 && i < count; ++k, ++i)
      if (at < 109) at += (unsigned)snprintf(rows[n] + at, 120 - at, " %llx",
          (unsigned long long)(frames[i] >= 0x180000000ull && frames[i] - slide >= 0x180000000ull ? frames[i] - slide : frames[i]));
    ++n;
  }
  return n;
}
// "R" rows, only with the screen off: the user thread that is put on a core most often, caught while it runs. An "S" row of such a
// thread shows only where it waits (its run loop); what it does between two waits is in the registers of its other kernel entries. For
// 150 ms this worker looks every 50 us and keeps up to three stacks it has not reported before. At most ten times a boot, 20 s apart.
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
static unsigned cpu_top_burst(thread_t thread, int pid, char (*rows)[120], unsigned n) {
  static uint64_t seen[32]; static unsigned known;
  unsigned kept = 0;
  for (unsigned look = 0; look < 3000 && kept < 3 && known < 32; ++look, delay(50)) {
    if (!thread->active || !thread->machine.upcb) break;
    const uint64_t pc = get_saved_state_pc(thread->machine.upcb), lr = get_saved_state_lr(thread->machine.upcb),
                   key = (pc * 31 + lr) * 31 + get_saved_state_fp(thread->machine.upcb);
    unsigned i = 0;
    while (i < known && seen[i] != key) ++i;
    if (i < known) continue;
    seen[known++] = key;
    if (thread->state & TH_WAIT) continue;           // where it waits: known from now on, not reported
    n = cpu_top_stack(thread, pid, rows, n, 'R');
    ++kept;
  }
  return n;
}
static void cpu_top_pass(uint64_t window) {
  const struct cpu_top_prev *old = cpu_top_table[cpu_top_side];
  struct cpu_top_prev *next = cpu_top_table[cpu_top_side ^ 1];
  memset(next, 0, sizeof cpu_top_table[0]);
  memset(cpu_top_pid, 0, sizeof cpu_top_pid);
  struct cpu_top_thread top[CpuTopThreads];
  memset(top, 0, sizeof top);
  uint64_t all = 0; unsigned count = 0;
  memset(cpu_top_wakers, 0, sizeof cpu_top_wakers);
  thread_t thread;
  lck_mtx_lock(&tasks_threads_lock);
  queue_iterate(&threads, thread, thread_t, threads) {
    ++count;
    if (thread->state & TH_IDLE) continue;
    const uint64_t tid = thread->thread_id, cpu = recount_thread_time_mach(thread);
    if (!tid) continue;
    const uint32_t runs = thread->c_switch;
    cpu_top_store(next, tid, cpu, runs);
    int found = 0; uint32_t ran = 0; const uint64_t before = cpu_top_lookup(old, tid, &found, &ran);
    if (!found || cpu < before) continue;            // new since the last pass: no window to measure
    if (runs - ran > cpu_top_wakers[CpuTopWakers - 1].runs) {
      unsigned k = CpuTopWakers - 1;
      while (k && cpu_top_wakers[k - 1].runs < runs - ran) {cpu_top_wakers[k] = cpu_top_wakers[k - 1]; --k;}
      struct cpu_top_waker *w = &cpu_top_wakers[k];
      w->runs = runs - ran; w->pid = task_pid(get_threadtask(thread)); w->tid = tid;
      const uint64_t at = (uint64_t)ptrauth_strip((void *)thread->continuation, ptrauth_key_function_pointer);
      w->at = at ? VM_KERNEL_UNSLIDE(at) : 0;
      char name[64] = {}; thread_get_thread_name(thread, name);
      strlcpy(w->name, name, sizeof w->name);
    }
    const uint64_t delta = cpu - before;
    if (!delta) continue;
    all += delta;
    const int pid = task_pid(get_threadtask(thread));
    for (unsigned i = (unsigned)pid % CpuTopPids, n = 0; n < CpuTopPids; ++n, i = (i + 1) % CpuTopPids)
      if (!cpu_top_pid[i].delta || cpu_top_pid[i].pid == pid) {cpu_top_pid[i].pid = pid; cpu_top_pid[i].delta += delta; cpu_top_pid[i].faults = counter_load(&get_threadtask(thread)->faults); break;}
    if (delta > top[CpuTopThreads - 1].delta) {
      unsigned k = CpuTopThreads - 1;
      while (k && top[k - 1].delta < delta) {top[k] = top[k - 1]; --k;}
      top[k].delta = delta; top[k].tid = tid; top[k].pid = pid; top[k].thread = thread;
      char name[64] = {}; thread_get_thread_name(thread, name);
      strlcpy(top[k].name, name, sizeof top[k].name);
    }
  }
  // One of the four hottest user threads per pass, in turn: its user stack says what it is busy with.
  thread_t sampled = THREAD_NULL; int sampled_pid = 0;
  for (unsigned i = 0, user = 0, want = cpu_top_published % 4; window && i < CpuTopThreads && top[i].delta; ++i) {
    if (top[i].pid <= 0 || top[i].delta * 10 < window) continue;    // the kernel, or under 10 %
    sampled = top[i].thread; sampled_pid = top[i].pid;
    if (user++ == want) break;
  }
  if (sampled) thread_reference(sampled);
  static unsigned bursts, burst_wait;
  thread_t busy = THREAD_NULL; int busy_pid = 0;
  if (burst_wait) --burst_wait;
  else if (window && bursts < 10 && &native_legacy_panel_off && native_legacy_panel_off) {
    uint64_t span = 0; absolutetime_to_nanoseconds(window, &span); span /= NSEC_PER_MSEC;
    const struct cpu_top_waker *w = cpu_top_wakers;
    while (w < cpu_top_wakers + CpuTopWakers && w->pid <= 0) ++w;
    if (w < cpu_top_wakers + CpuTopWakers && w->runs * 1000ull >= 100 * (span ? span : 1))
      queue_iterate(&threads, thread, thread_t, threads) if (thread->thread_id == w->tid) {
        busy = thread; busy_pid = w->pid; thread_reference(busy); ++bursts; burst_wait = 10;
        break;
      }
  }
  lck_mtx_unlock(&tasks_threads_lock);
  cpu_top_side ^= 1;
  if (!window) return;   // nothing was sampled either
  // The processes with the most time, then their names (proc_name takes the proc list lock: outside tasks_threads_lock).
  struct {int pid; uint64_t delta, faults;} procs[CpuTopProcs];
  memset(procs, 0, sizeof procs);
  for (unsigned i = 0; i < CpuTopPids; ++i) {
    const uint64_t delta = cpu_top_pid[i].delta;
    if (delta <= procs[CpuTopProcs - 1].delta) continue;
    unsigned k = CpuTopProcs - 1;
    while (k && procs[k - 1].delta < delta) {procs[k] = procs[k - 1]; --k;}
    procs[k].pid = cpu_top_pid[i].pid; procs[k].delta = delta; procs[k].faults = cpu_top_pid[i].faults;
  }
  const unsigned side = cpu_top_published % 2;   // the copy the reader is not on
  char (*rows)[120] = cpu_top_text[side];
  unsigned n = 0;
  uint64_t ms = 0; absolutetime_to_nanoseconds(window, &ms); ms /= NSEC_PER_MSEC;
  snprintf(rows[n++], 120, "[cpu top] %llums all=%llu%% thr=%u", (unsigned long long)ms, (unsigned long long)(all * 100 / window), count);
  for (unsigned i = 0; i < CpuTopProcs && procs[i].delta; i += 2) {
    char a[20] = {}, b[20] = {};
    proc_name(procs[i].pid, a, sizeof a);
    if (i + 1 < CpuTopProcs && procs[i + 1].delta) proc_name(procs[i + 1].pid, b, sizeof b);
    if (i + 1 < CpuTopProcs && procs[i + 1].delta)
      snprintf(rows[n++], 120, "P %3llu.%llu%% %d %.19s | %3llu.%llu%% %d %.19s",
               (unsigned long long)(procs[i].delta * 100 / window), (unsigned long long)(procs[i].delta * 1000 / window % 10), procs[i].pid, a,
               (unsigned long long)(procs[i + 1].delta * 100 / window), (unsigned long long)(procs[i + 1].delta * 1000 / window % 10),
               procs[i + 1].pid, b);
    else
      snprintf(rows[n++], 120, "P %3llu.%llu%% %d %.19s", (unsigned long long)(procs[i].delta * 100 / window),
               (unsigned long long)(procs[i].delta * 1000 / window % 10), procs[i].pid, a);
  }
  if (busy) {            // first, so the stacks are not cut off at the end of the table
    n = cpu_top_burst(busy, busy_pid, rows, n);
    thread_deallocate(busy);
  }
  // "F" row: page faults since the start of each of these processes; two passes give the rate.
  if (n < CpuTopRows) {
    unsigned at = (unsigned)snprintf(rows[n], 120, "F");
    for (unsigned i = 0; i < CpuTopProcs && procs[i].delta && at < 96; ++i)
      at += (unsigned)snprintf(rows[n] + at, 120 - at, " %d:%llu", procs[i].pid, (unsigned long long)procs[i].faults);
    ++n;
  }
  for (unsigned i = 0; i < CpuTopThreads && top[i].delta && n < CpuTopRows; ++i) {
    char process[20] = {}; proc_name(top[i].pid, process, sizeof process);
    snprintf(rows[n++], 120, "T %3llu.%llu%% %d %.19s/%.27s t%llu", (unsigned long long)(top[i].delta * 100 / window),
             (unsigned long long)(top[i].delta * 1000 / window % 10), top[i].pid, process, top[i].name[0] ? top[i].name : "-",
             (unsigned long long)top[i].tid);
  }
  for (unsigned i = 0; i + 1 < CpuTopWakers && n < CpuTopRows && cpu_top_wakers[i].runs; i += 2) {
    const struct cpu_top_waker *a = &cpu_top_wakers[i], *b = a + 1;
    const unsigned per = ms ? (unsigned)ms : 1;
    snprintf(rows[n++], 120, "W %u %d %.23s t%llu %llx | %u %d %.23s t%llu %llx", a->runs * 1000 / per, a->pid, a->name[0] ? a->name : "-",
             (unsigned long long)a->tid, (unsigned long long)a->at, b->runs * 1000 / per, b->pid, b->name[0] ? b->name : "-",
             (unsigned long long)b->tid, (unsigned long long)b->at);
  }
  if (sampled) {
    n = cpu_top_stack(sampled, sampled_pid, rows, n, 'S');
    thread_deallocate(sampled);
  }
  cpu_top_count[side] = n;
  __atomic_store_n(&cpu_top_published, cpu_top_published + 1, __ATOMIC_RELEASE);
}
// BootLog's copy of the newest complete pass.
unsigned boot_cpu_top_rows(char out[][120], unsigned max) {
  const unsigned published = __atomic_load_n(&cpu_top_published, __ATOMIC_ACQUIRE);
  if (!published) return 0;
  const unsigned side = (published - 1) % 2, n = cpu_top_count[side] < max ? cpu_top_count[side] : max;
  for (unsigned i = 0; i < n; ++i) memcpy(out[i], cpu_top_text[side][i], 120);
  return n;
}
static void cpu_top_worker(void *argument, wait_result_t result) {
  (void)argument; (void)result;
  thread_set_thread_name(current_thread(), "boot_cpu_top");
  uint64_t last = 0;
  for (;;) {
    const uint64_t now = mach_absolute_time();
    cpu_top_pass(last ? now - last : 0);
    last = now;
    assert_wait_timeout((event_t)&cpu_top_started, THREAD_UNINT, 2000, NSEC_PER_MSEC);
    thread_block(THREAD_CONTINUE_NULL);
  }
}
void boot_cpu_top_start(void) {
  unsigned enabled = 0;
  if (!PE_parse_boot_argn("cpu-top", &enabled, sizeof enabled) || enabled != 1) return;
  if (__atomic_exchange_n(&cpu_top_started, 1, __ATOMIC_ACQ_REL)) return;
  thread_t thread;
  if (kernel_thread_start_priority(cpu_top_worker, NULL, MINPRI_KERNEL, &thread) == KERN_SUCCESS) {
    thread_deallocate(thread);
    printf("sheng-log: cpu-top enabled\n");
  } else {
    __atomic_store_n(&cpu_top_started, 0, __ATOMIC_RELEASE);
  }
}
