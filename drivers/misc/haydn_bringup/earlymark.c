// SPDX-License-Identifier: GPL-2.0-only
/*
 * haydn 6.1 bring-up: early boot stage bars on the splash framebuffer.
 *
 * The first 6.1 boots reset ~2 s after the Mi logo with nothing on screen
 * and nothing in pstore, so they die before any console. Stage 0 is
 * painted from head.S with the MMU off; the rest from C: through
 * early_ioremap() until the slab allocator is up, then ioremap_wc().
 * The display keeps scanning out the splash buffer, so the bars show
 * how far the boot got.
 */
#include <linux/haydn_mark.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <asm/early_ioremap.h>

static const u32 haydn_mark_colours[] = {
	0xffff0000,	/* 0 red: kernel entry (head.S) */
	0xff00ff00,	/* 1 green: first C code in setup_arch */
	0xff0000ff,	/* 2 blue: DT parsed */
	0xffffff00,	/* 3 yellow: paging_init done */
	0xffff00ff,	/* 4 magenta: setup_arch done */
	0xff00ffff,	/* 5 cyan: mm_init done */
	0xffffffff,	/* 6 white: console_init done */
	0xffff8000,	/* 7 orange: rest_init */
	0xff8000ff,	/* 8 purple: about to run /init */
};

/*
 * __ref: the early_ioremap() path is only taken before the slab allocator
 * is up, long before the init sections are freed
 */
void __ref haydn_early_mark(unsigned int stage)
{
	phys_addr_t pa = HAYDN_MARK_FB_BASE +
		(phys_addr_t)(HAYDN_MARK_Y0 + stage * HAYDN_MARK_STEP) *
		HAYDN_MARK_STRIDE;
	size_t len = HAYDN_MARK_H * HAYDN_MARK_STRIDE;
	u32 c = haydn_mark_colours[stage % ARRAY_SIZE(haydn_mark_colours)];
	bool late = slab_is_available();
	void __iomem *va;
	size_t i;

	va = late ? ioremap_wc(pa, len) : early_ioremap(pa, len);
	if (!va)
		return;
	for (i = 0; i < len; i += 4)
		writel_relaxed(c, va + i);
	wmb();
	if (late)
		iounmap(va);
	else
		early_iounmap(va, len);
}
