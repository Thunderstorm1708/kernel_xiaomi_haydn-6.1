/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * haydn 6.1 bring-up: paint a coloured bar per early boot stage into the
 * XBL splash framebuffer, to see how far a boot gets before any console.
 */
#ifndef _LINUX_HAYDN_MARK_H
#define _LINUX_HAYDN_MARK_H

/* splash buffer of the haydn DT (simple-framebuffer, 1080x2400 a8r8g8b8) */
#define HAYDN_MARK_FB_BASE	0xdfc00000
#define HAYDN_MARK_STRIDE	(1080 * 4)
#define HAYDN_MARK_Y0		200	/* first bar (stage 0, head.S) */
#define HAYDN_MARK_STEP		110	/* rows between bars */
#define HAYDN_MARK_H		40	/* bar height in rows */

#ifndef __ASSEMBLY__
#ifdef CONFIG_HAYDN_EARLY_MARK
void haydn_early_mark(unsigned int stage);
#else
static inline void haydn_early_mark(unsigned int stage) { }
#endif
#endif
#endif
