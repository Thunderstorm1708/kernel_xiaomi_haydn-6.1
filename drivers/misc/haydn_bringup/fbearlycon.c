// SPDX-License-Identifier: GPL-2.0-only
/*
 * haydn 6.1 bring-up: kernel log as text on the XBL splash framebuffer,
 * from setup_arch on ("earlycon=haydnfb keep_bootcon").
 *
 * The first 6.1 boots reach /init (stage bars) but showed no fbcon text
 * and left nothing in logdump. This draws every printk line straight into
 * the splash buffer the display keeps scanning out: through
 * early_ioremap() one text line at a time until an early initcall maps
 * the whole buffer. Ring mode: at the bottom it wraps to the top and
 * keeps a blank line under the newest text.
 */
#include <linux/console.h>
#include <linux/font.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/moduleparam.h>
#include <linux/workqueue.h>
#include <linux/serial_core.h>
#include <linux/string.h>
#include <asm/early_ioremap.h>

#define FB_BASE		0xdfc00000
#define FB_W		1080
#define FB_H		2400
#define FB_STRIDE	(FB_W * 4)
#define FG		0xffffffff
#define BG		0xff000000

static const struct font_desc *font;
static unsigned int cols, rows, cx, cy;
static void __iomem *fb_all;	/* whole buffer, once mapped late */

static void line_clear(void __iomem *line)
{
	size_t i, len = (size_t)font->height * FB_STRIDE;

	for (i = 0; i < len; i += 4)
		writel_relaxed(BG, line + i);
}

static void glyph(void __iomem *line, unsigned int col, unsigned char c)
{
	unsigned int pitch = DIV_ROUND_UP(font->width, 8);
	const u8 *g = (const u8 *)font->data + c * pitch * font->height;
	unsigned int x, y;

	for (y = 0; y < font->height; y++) {
		void __iomem *p = line + y * FB_STRIDE + col * font->width * 4;

		for (x = 0; x < font->width; x++)
			writel_relaxed((g[y * pitch + x / 8] & (0x80 >> (x % 8))) ?
				       FG : BG, p + x * 4);
	}
}

/* __ref: early_ioremap() only until haydnfb_late_map() (early initcall) */
static void __iomem *__ref line_map(unsigned int row)
{
	phys_addr_t pa = FB_BASE + (phys_addr_t)row * font->height * FB_STRIDE;

	if (fb_all)
		return fb_all + (pa - FB_BASE);
	return early_ioremap(pa, (size_t)font->height * FB_STRIDE);
}

static void __ref line_unmap(void __iomem *line)
{
	if (!fb_all)
		early_iounmap(line, (size_t)font->height * FB_STRIDE);
}

static void newline(void __iomem **line)
{
	void __iomem *next;

	cx = 0;
	cy = (cy + 1) % rows;
	line_unmap(*line);
	/* keep a blank line under the newest text */
	next = line_map((cy + 1) % rows);
	if (next) {
		line_clear(next);
		line_unmap(next);
	}
	*line = line_map(cy);
}

static struct console *haydnfb_con;

/*
 * Drop the console once msm_drm owns the panel: the text is no longer
 * visible, and 6.1 calls con->write with IRQs off, so a log flood
 * (codec errors, logcat via logcap) kept a CPU drawing glyphs with
 * interrupts disabled for seconds: touch SPI and glink timeouts, RCU
 * expedited stalls, whole-UI freezes and heat.
 */
static unsigned int haydnfb_secs = 40;
core_param(haydnfb_secs, haydnfb_secs, uint, 0444);

static void haydnfb_off_fn(struct work_struct *w)
{
	if (haydnfb_con && (haydnfb_con->flags & CON_ENABLED)) {
		pr_info("haydnfb: console off after %us\n", haydnfb_secs);
		unregister_console(haydnfb_con);
	}
}
static DECLARE_DELAYED_WORK(haydnfb_off_work, haydnfb_off_fn);

static void haydnfb_write(struct console *con, const char *s, unsigned int n)
{
	void __iomem *line = line_map(cy);

	if (!line)
		return;
	while (n--) {
		unsigned char c = *s++;

		if (c == '\n') {
			newline(&line);
			if (!line)
				return;
			continue;
		}
		if (c == '\r')
			continue;
		if (cx >= cols) {
			newline(&line);
			if (!line)
				return;
		}
		glyph(line, cx++, c);
	}
	line_unmap(line);
}

static int __init haydnfb_setup(struct earlycon_device *dev, const char *opt)
{
	void __iomem *line;
	unsigned int r;

	font = find_font("TER16x32");
	if (!font)
		font = find_font("VGA8x16");
	if (!font)
		return -ENODEV;
	cols = FB_W / font->width;
	rows = FB_H / font->height;
	cx = cy = 0;
	for (r = 0; r < rows; r++) {
		line = line_map(r);
		if (!line)
			return -ENOMEM;
		line_clear(line);
		line_unmap(line);
	}
	dev->con->write = haydnfb_write;
	haydnfb_con = dev->con;
	return 0;
}
EARLYCON_DECLARE(haydnfb, haydnfb_setup);

static int __init haydnfb_late_map(void)
{
	void __iomem *all;

	if (!font)
		return 0;
	all = ioremap_wc(FB_BASE, (size_t)FB_H * FB_STRIDE);
	if (!all)
		return -ENOMEM;
	/* console writes run under the console lock: switch under it too */
	console_lock();
	fb_all = all;
	console_unlock();
	if (haydnfb_secs)
		schedule_delayed_work(&haydnfb_off_work, haydnfb_secs * HZ);
	return 0;
}
early_initcall(haydnfb_late_map);
