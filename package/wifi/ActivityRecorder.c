// SPDX-License-Identifier: BSD-2-Clause-Patent
// asteroids: a 10 ms activity recorder for the WPSS crash hunt (wal_rx_fill_remote_pkt:593/602, a firmware DMA read of a host
// receive buffer that times out after 100 ms). The crashes come while the screen is busy (2026-12-09: 8 crashes in 32 active minutes,
// 1 in 96 idle ones; GPU pinned low still crashed), so this keeps what the host did in the last seconds before each fatal error.
// Every 10 ms a kernel thread records per CPU the idle share and the interrupts and IPIs taken, its own wake-up lateness, the display
// frames prepared, GPU busy time, the free page count and what the Wi-Fi dispatcher runs. AsteroidsWifi.cpp calls
// activity_recorder_freeze at a WPSS fatal error; the thread then writes the 3 s before it into the Wi-Fi log
// (`act<fatal>` lines, oldest first, then `act end`), 15 s after it at 10 lines a second (the 256-line ring overflowed at 40). The ring lives on the heap: the iOS 27 kernel's __DATA is full. wifi-act=0 turns it off.
#include <kern/thread.h>
#include <kern/clock.h>
#include <kern/processor.h>
#include <kern/recount.h>
#include <kern/kalloc.h>
#include <kern/sched_prim.h>
#include <machine/machine_routines.h>
#include <arm/cpu_data_internal.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern unsigned int vm_page_free_count;
extern volatile uint32_t native_legacy_prepare_calls __attribute__((weak_import));
extern volatile uint32_t native_gpu_time[16] __attribute__((weak_import));
extern volatile uint64_t nw_wifi_where[4];
void asteroids_wifi_log_line(const char *line);

#define ACT_CPUS 8
#define ACT_RING 512       // 5.12 s
#define ACT_KEEP 300       // 3 s before the fatal error
#define ACT_PERIOD_US 10000

struct act_sample {
  uint32_t ms;                 // since the recorder started
  uint16_t late_us;            // the thread's wake-up after its deadline
  uint16_t gpu_us;             // GPU busy time added in the period
  uint8_t idle[ACT_CPUS];      // idle share, percent
  uint8_t irq[ACT_CPUS];       // interrupts taken (capped at 255)
  uint8_t ipi;                 // IPIs, all CPUs
  uint8_t frames;              // display frames prepared
  uint8_t wkind, wdepth;       // Wi-Fi dispatcher: kind (1 irq, 2 timer, 3 work, 4 poll), nesting depth
  uint32_t free_pages;
};

static struct act_sample *act_ring, *act_frozen;
static volatile uint32_t act_n;          // samples written
static volatile uint32_t act_freeze;     // set by activity_recorder_freeze
static uint32_t act_frozen_n, act_emit;  // frozen samples, the next to write out
static uint32_t act_fatals, act_frozen_fatal, act_wait;   // fatal errors seen, the one frozen, periods before writing out

static uint8_t cap8(uint64_t v) {return v > 255 ? 255 : (uint8_t)v;}
static uint16_t cap16(uint64_t v) {return v > 65535 ? 65535 : (uint16_t)v;}

static void act_emit_some(unsigned lines) {
  char line[112];
  while (lines-- && act_emit < act_frozen_n) {
    const struct act_sample *s = &act_frozen[act_emit];
    const struct act_sample *last = &act_frozen[act_frozen_n - 1];
    int at = snprintf(line, sizeof line, "act%u %d l%u f%u g%u w%u/%u m%u i%u c", act_frozen_fatal, (int)s->ms - (int)last->ms, s->late_us, s->frames,
                      s->gpu_us, s->wkind, s->wdepth, s->free_pages, s->ipi);
    for (unsigned c = 0; c < ACT_CPUS && at > 0 && at < (int)sizeof line; ++c)
      at += snprintf(line + at, sizeof line - (unsigned)at, " %u:%x", s->idle[c] > 99 ? 99 : s->idle[c], s->irq[c]);
    asteroids_wifi_log_line(line);
    ++act_emit;
  }
  if (act_emit == act_frozen_n && act_frozen_n) {
    snprintf(line, sizeof line, "act end: fatal %u, %u samples (period %u us), newest at %u ms", act_frozen_fatal, act_frozen_n,
             ACT_PERIOD_US, act_frozen[act_frozen_n - 1].ms);
    asteroids_wifi_log_line(line);
    act_frozen_n = act_emit = 0;
  }
}

static void act_thread(void *arg __unused, wait_result_t wr __unused) {
  uint64_t period, start = mach_absolute_time(), deadline;
  nanoseconds_to_absolutetime(ACT_PERIOD_US * 1000ull, &period);
  deadline = start + period;
  uint64_t lastIdle[ACT_CPUS] = {0}, lastIrq[ACT_CPUS] = {0}, lastIpi = 0, lastAt = start;
  uint32_t lastFrames = &native_legacy_prepare_calls ? native_legacy_prepare_calls : 0;
  uint32_t lastGpu = &native_gpu_time ? native_gpu_time[10] : 0;
  unsigned emitTick = 0;
  for (;;) {
    assert_wait_deadline((event_t)&act_ring, THREAD_UNINT, deadline);
    thread_block(THREAD_CONTINUE_NULL);
    const uint64_t now = mach_absolute_time();
    uint64_t late = 0, span = 0;
    absolutetime_to_nanoseconds(now > deadline ? now - deadline : 0, &late);
    absolutetime_to_nanoseconds(now - lastAt, &span);
    struct act_sample *s = &act_ring[act_n % ACT_RING];
    uint64_t ms = 0;
    absolutetime_to_nanoseconds(now - start, &ms);
    s->ms = (uint32_t)(ms / 1000000);
    s->late_us = cap16(late / 1000);
    uint64_t ipi = 0;
    const int maxCpu = ml_get_max_cpu_number();
    for (int i = 0; i < ACT_CPUS; ++i) {
      s->idle[i] = 0; s->irq[i] = 0;
      if (i > maxCpu) continue;
      processor_t p = processor_array[i];
      if (!p) continue;
      cpu_data_t *cd = processor_to_cpu_datap(p);
      if (!cd) continue;
      struct recount_usage usage;
      uint64_t idle = 0, idleNs = 0;
      recount_processor_usage(&p->pr_recount, &usage, &idle);
      absolutetime_to_nanoseconds(idle - lastIdle[i], &idleNs);
      if (lastIdle[i] && span) s->idle[i] = cap8(idleNs * 100 / span);
      lastIdle[i] = idle;
      const uint64_t irq = cd->cpu_stat.irq_ex_cnt;
      s->irq[i] = cap8(irq - lastIrq[i]);
      lastIrq[i] = irq;
      ipi += cd->cpu_stat.ipi_cnt;
    }
    s->ipi = cap8(ipi - lastIpi); lastIpi = ipi;
    const uint32_t frames = &native_legacy_prepare_calls ? native_legacy_prepare_calls : 0;
    s->frames = cap8(frames - lastFrames); lastFrames = frames;
    const uint32_t gpu = &native_gpu_time ? native_gpu_time[10] : 0;
    s->gpu_us = cap16(gpu - lastGpu); lastGpu = gpu;
    const uint64_t where = nw_wifi_where[0];
    s->wkind = (uint8_t)where; s->wdepth = (uint8_t)nw_wifi_where[2];
    s->free_pages = vm_page_free_count;
    ++act_n;
    lastAt = now;
    // the first readings have no previous value to subtract
    if (act_n < 3) memset(s->irq, 0, sizeof s->irq);
    if (act_freeze) {
      ++act_fatals;
      if (!act_frozen_n) {   // a fatal error while the last one is still being written out is counted, not kept
        const uint32_t n = act_n < ACT_KEEP ? act_n : ACT_KEEP;
        for (uint32_t k = 0; k < n; ++k) act_frozen[k] = act_ring[(act_n - n + k) % ACT_RING];
        act_frozen_n = n; act_emit = 0; act_frozen_fatal = act_fatals; act_wait = 1500;   // 15 s: past the log burst of the fatal error
      }
      act_freeze = 0;
    }
    if (act_wait) --act_wait;
    else if (act_frozen_n && ++emitTick % 10 == 0) act_emit_some(1);   // 10 lines a second
    deadline += period;
    if (deadline < now) deadline = now + period;   // fell behind: skip, the lateness shows it
  }
}

void activity_recorder_freeze(void) {act_freeze = 1;}

// The NoC QoS that Linux's interconnect driver programs at probe (Nothing's msm-6.1 drivers/interconnect/qcom/volcano.c qosbox
// entries, qnoc-qos.c qcom_icc_set_qos): per master port, MAINCTL_LO (port + 8) default priority bits 6:4, urgent message forwarding
// bit 3, priority forwarding disable bit 24. The WPSS (qxm_wlan_q6) is a gem_noc master next to the GPU (qnm_gpu); GPU memory traffic
// alone sets off the WPSS DMA timeout (2026-12-09, GpuLoad.m); with Linux's values (the bootloader leaves urgent forwarding on for
// the GPU ports) 3 runs of 15 min under that load had no WPSS fatal, against a fatal ~70 s into each run before. Only gem_noc and
// system_noc (no clocks needed; mmss_noc left out: its registers may be unreachable while the multimedia domain is off). Applied and
// logged at Wi-Fi start; noc-qos=0 only logs the bootloader's values.
struct act_qos {uint32_t noc, offset; uint8_t prio, urg, fwd_off; char name[13];};
static const uint32_t act_noc_base[3] = {0x24100000, 0, 0x1680000};   // gem_noc, (mmss_noc), system_noc
static const struct act_qos act_qos_ports[] = {
  {0, 0xf1000, 1, 0, 1, "gpu_tcu"}, {0, 0xf3000, 6, 0, 1, "sys_tcu"}, {0, 0x31000, 0, 0, 1, "gpu0"}, {0, 0x71000, 0, 0, 1, "gpu1"},
  {0, 0xf5000, 0, 1, 0, "lpass"}, {0, 0x33000, 0, 1, 0, "mnoc_hf0"}, {0, 0x73000, 0, 1, 0, "mnoc_hf1"}, {0, 0x35000, 0, 1, 0, "mnoc_sf0"},
  {0, 0x75000, 0, 1, 0, "mnoc_sf1"}, {0, 0x37000, 0, 0, 1, "nsp0"}, {0, 0x77000, 0, 0, 1, "nsp1"}, {0, 0xf7000, 2, 1, 0, "pcie"},
  {0, 0xf9000, 0, 1, 0, "snoc_gc"}, {0, 0xfb000, 0, 1, 0, "snoc_sf"},
  {2, 0x1c000, 2, 0, 1, "apss"}, {2, 0x1d000, 2, 0, 1, "cnoc_data"}, {2, 0x1e000, 2, 0, 1, "pimem"}, {2, 0x1f000, 2, 0, 1, "gic"},
};

void activity_recorder_noc_qos(void) {
  unsigned apply = 1;
  PE_parse_boot_argn("noc-qos", &apply, sizeof apply);
  vm_offset_t va[3] = {0};
  for (unsigned n = 0; n < 3; ++n) if (act_noc_base[n]) va[n] = ml_io_map(act_noc_base[n], 0x100000);
  char line[112];
  unsigned changed = 0;
  for (unsigned i = 0; i < sizeof act_qos_ports / sizeof act_qos_ports[0]; ++i) {
    const struct act_qos *p = &act_qos_ports[i];
    if (!va[p->noc]) continue;
    volatile uint32_t *reg = (volatile uint32_t *)(va[p->noc] + p->offset + 8);
    const uint32_t before = *reg;
    uint32_t after = before;
    if (apply) {
      after = (before & ~((1u << 24) | (7u << 4) | (1u << 3))) | ((uint32_t)p->fwd_off << 24) | ((uint32_t)p->prio << 4) | ((uint32_t)p->urg << 3);
      if (after != before) {*reg = after; __asm__ volatile ("dsb sy" ::: "memory"); after = *reg; ++changed;}
    }
    snprintf(line, sizeof line, "noc qos %s %u+%x: %08x -> %08x (linux prio %u urg %u fwd_off %u)", p->name, p->noc, p->offset, before,
             after, p->prio, p->urg, p->fwd_off);
    asteroids_wifi_log_line(line);
  }
  snprintf(line, sizeof line, "noc qos: %s, %u ports changed", apply ? "applied" : "read only", changed);
  asteroids_wifi_log_line(line);
}

// wifi-memload=<threads>: memory traffic with the screen idle (does DDR load alone set off the crash?). Each thread copies 8 MiB
// back and forth for 300 ms, then sleeps 700 ms, as the UI's bursts do.
#define ACT_LOAD_BYTES (8u << 20)
static void act_load_thread(void *arg __unused, wait_result_t wr __unused) {
  uint8_t *a = kalloc_data(ACT_LOAD_BYTES, Z_WAITOK | Z_ZERO), *b = kalloc_data(ACT_LOAD_BYTES, Z_WAITOK | Z_ZERO);
  if (!a || !b) return;
  uint64_t burst, rest;
  nanoseconds_to_absolutetime(300ull * 1000000ull, &burst);
  nanoseconds_to_absolutetime(700ull * 1000000ull, &rest);
  // wifi-memload-mode=1: instead of copying, what the UI's buffer traffic also brings: cache maintenance to the point of coherency
  // (dc civac, as the GPU driver's per-submission cleans) and a broadcast TLB invalidation per 4 KiB page (as unmapping does).
  unsigned mode = 0;
  PE_parse_boot_argn("wifi-memload-mode", &mode, sizeof mode);
  for (;;) {
    const uint64_t end = mach_absolute_time() + burst;
    while (mach_absolute_time() < end) {
      if (!mode) {memcpy(b, a, ACT_LOAD_BYTES); memcpy(a, b, ACT_LOAD_BYTES); continue;}
      for (uint32_t off = 0; off < ACT_LOAD_BYTES; off += 64) {
        a[off] = (uint8_t)off;
        __asm__ volatile ("dc civac, %0" :: "r" (a + off) : "memory");
        if (!(off & 4095)) {
          const uint64_t page = ((uint64_t)(uintptr_t)(a + off) >> 12) & 0xfffffffffffull;
          __asm__ volatile ("dsb ishst; tlbi vaae1is, %0; dsb ish" :: "r" (page) : "memory");
        }
      }
      __asm__ volatile ("dsb sy; isb" ::: "memory");
    }
    assert_wait_deadline((event_t)&act_load_thread, THREAD_UNINT, mach_absolute_time() + rest);
    thread_block(THREAD_CONTINUE_NULL);
  }
}

void activity_recorder_start(void) {
  unsigned on = 1;
  PE_parse_boot_argn("wifi-act", &on, sizeof on);
  if (!on || act_ring) return;
  act_ring = kalloc_data(ACT_RING * sizeof *act_ring, Z_WAITOK | Z_ZERO);
  act_frozen = kalloc_data(ACT_KEEP * sizeof *act_frozen, Z_WAITOK | Z_ZERO);
  if (!act_ring || !act_frozen) return;
  thread_t thread;
  if (kernel_thread_start_priority(act_thread, NULL, 90, &thread) == KERN_SUCCESS) thread_deallocate(thread);
  unsigned load = 0;
  PE_parse_boot_argn("wifi-memload", &load, sizeof load);
  for (unsigned i = 0; i < load && i < 8; ++i)
    if (kernel_thread_start_priority(act_load_thread, NULL, 31, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
