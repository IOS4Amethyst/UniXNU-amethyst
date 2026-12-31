/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stands in for AmethystVideo.cpp in builds without AMETHYST_VIDEO=1: the kernel's linker needs every weak symbol defined. BootLog.c prints
 * nothing while amethyst_video_stats[3] is 0. */
#include <stdint.h>
volatile int32_t amethyst_video_stats[24];
volatile uint32_t amethyst_video_survey[16];
char amethyst_video_text[128];
volatile uint32_t amethyst_video_trace[25];
/* the VideoToolbox service's counters (drivers/QcomIris/kernel): stage 0 prints nothing */
volatile uint32_t vt_paravirt_stage, vt_paravirt_opens, vt_paravirt_messages, vt_paravirt_refused, vt_paravirt_dropped, vt_paravirt_buffer_fail,
    vt_paravirt_closes, vt_host_sessions, vt_host_frames_in, vt_host_frames_out, vt_host_frames_dropped, vt_host_errors, vt_host_error_stage,
    vt_host_unknown, vt_host_last_unknown, vt_host_trace_count;
volatile int32_t vt_host_error_value;
char vt_host_trace[8][112];
int amethyst_video_wanted(void);
int amethyst_video_wanted(void) {return 0;}
void amethyst_video_start(void);
void amethyst_video_start(void) {}
void amethyst_camera_start(void);
void amethyst_camera_start(void) {}
