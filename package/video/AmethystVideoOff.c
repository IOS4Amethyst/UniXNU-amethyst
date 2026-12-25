/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stands in for AmethystVideo.cpp in builds without AMETHYST_VIDEO=1: the kernel's linker needs every weak symbol defined. BootLog.c prints
 * nothing while amethyst_video_stats[3] is 0. */
#include <stdint.h>
volatile int32_t amethyst_video_stats[24];
volatile uint32_t amethyst_video_survey[16];
char amethyst_video_text[128];
volatile uint32_t amethyst_video_trace[25];
int amethyst_video_wanted(void);
int amethyst_video_wanted(void) {return 0;}
void amethyst_video_start(void);
void amethyst_video_start(void) {}
