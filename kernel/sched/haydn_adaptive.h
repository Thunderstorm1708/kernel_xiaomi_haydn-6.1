/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * haydn adaptive frequency selection for the schedutil and walt cpufreq
 * governors.
 *
 * Replaces only the "util -> frequency" step of the governor, per policy,
 * when haydn_mode is set. Everything else stays as it is: load tracking
 * (PELT for schedutil, WALT for walt), uclamp and iowait boosts, the walt
 * boosts, policy min/max (ROM boosts and thermal), the up/down rate limits.
 *
 * Two parts:
 *
 * 1. Adaptive target load. Stock schedutil and walt run every cluster at a
 *    fixed 80 % target load (freq = 1.25 * fmax * util / cap). Here each
 *    policy has its own target load that starts at 80 % and is adjusted
 *    once per window (~8 ms for schedutil, the WALT window for walt):
 *      - saturated (busy >= 95 % of the capacity it actually ran at, and
 *        not already at fmax): more headroom, quickly (-4 %);
 *      - over-provisioned (busy < 50 % of the capacity it ran at, and
 *        above fmin): less headroom, slowly (+0.8 %);
 *      - otherwise drift back towards 80 %.
 *    It stays within [haydn_tload_min, haydn_tload_max]. Fast to give
 *    headroom, slow to take it away: responsiveness first.
 *
 * 2. Knee hold (big and prime clusters). Above the "knee" frequency the
 *    voltage, and with it the energy per instruction, rises steeply on
 *    SM8350. A short burst asking for more than the knee is held at the
 *    knee for haydn_knee_hold_us; only demand that lasts longer goes
 *    above. A policy saturated below the knee goes to the knee first
 *    (already a big step); saturated at or above the knee it goes on up.
 *    Never held when anything latency critical drives the policy:
 *    uclamp, RT/DL or iowait boost (schedutil), any walt boost reason
 *    (rtg/hispeed/nwd/pl/early detection, ...).
 *
 * All integer maths, a handful of operations per decision, under the
 * policy's update_lock like the rest of the governor.
 */

#ifndef _HAYDN_ADAPTIVE_H
#define _HAYDN_ADAPTIVE_H

#define HAYDN_TL_SCALE		1024
#define HAYDN_TL_DEFAULT	819	/* 80 %, same as stock walt */
#define HAYDN_TL_SAT_STEP	41	/* -4 % on a saturated window */
#define HAYDN_TL_OVER_STEP	8	/* +0.8 % on an over-provisioned one */
#define HAYDN_TL_DRIFT_STEP	2

struct haydn_ad {
	u64		last_ws;	/* last WALT window seen */
	u64		knee_since;	/* demand above the knee since, 0 = not */
	bool		knee_released;	/* went above the knee for this demand */
	unsigned long	raw_util;	/* policy util of the last decision, */
	unsigned long	raw_max;	/* before walt boosts, and its cap */
	unsigned int	tload;		/* current target load, /1024 */
	bool		sat;		/* last window was saturated */
	u8		ctx;		/* haydn_mode=2: context of the last window */
	/* statistics (haydn_stats), cumulative */
	u64		n_windows;
	u64		n_sat;
	u64		n_over;
	u64		n_knee_hold;
	/* per-decision accumulators for the diag trace, cumulative */
	u64		n_dec;
	u64		n_boost;
	u64		util_sum;	/* util in 1/1024 of the policy cap */
	u64		freq_sum;	/* chosen frequency, MHz */
	u64		cur_wsum;	/* running frequency x time, MHz.us */
	u64		cur_wtime;	/* time covered, us */
	u64		cur_last;	/* last decision, ns */
	unsigned int	cur_last_mhz;	/* frequency since then */
	unsigned int	util_max;	/* reset by the trace reader */
};

static inline unsigned int haydn_pct_to_tl(unsigned int pct)
{
	return DIV_ROUND_CLOSEST(pct * HAYDN_TL_SCALE, 100);
}

static inline void haydn_ad_reset(struct haydn_ad *ad)
{
	memset(ad, 0, sizeof(*ad));
	ad->tload = HAYDN_TL_DEFAULT;
}

/*
 * Once per WALT window: adapt the target load from the last window.
 * @avg_cap: capacity at the average frequency the policy ran at
 * @cap_max: capacity at fmax, @cap_min: capacity at fmin
 */
static inline void haydn_ad_window(struct haydn_ad *ad, u64 ws,
				   unsigned long avg_cap,
				   unsigned long cap_min, unsigned long cap_max,
				   unsigned int tl_min, unsigned int tl_max,
				   unsigned int tl_def)
{
	unsigned long util;

	if (ws == ad->last_ws)
		return;
	ad->last_ws = ws;
	ad->n_windows++;
	ad->sat = false;

	if (!avg_cap || !ad->raw_max)
		return;

	/* the last decision's util, in the policy's capacity units */
	util = ad->raw_util;
	if (ad->raw_max != cap_max)
		util = mult_frac(util, cap_max, ad->raw_max);

	if (util * 100 >= avg_cap * 95 && avg_cap * 100 < cap_max * 98) {
		ad->sat = true;
		ad->n_sat++;
		ad->tload = ad->tload > tl_min + HAYDN_TL_SAT_STEP ?
			    ad->tload - HAYDN_TL_SAT_STEP : tl_min;
	} else if (util * 2 < avg_cap && avg_cap > cap_min + (cap_min >> 3)) {
		ad->n_over++;
		ad->tload = min(ad->tload + HAYDN_TL_OVER_STEP, tl_max);
	} else if (ad->tload < tl_def) {
		ad->tload = min(ad->tload + HAYDN_TL_DRIFT_STEP, tl_def);
	} else if (ad->tload > tl_def) {
		ad->tload = max(ad->tload - HAYDN_TL_DRIFT_STEP, tl_def);
	}
	ad->tload = clamp(ad->tload, tl_min, tl_max);
}

/*
 * util -> frequency for one decision.
 * @urgent: a latency critical reason drives the policy, or it is
 *          saturated at or above the knee
 */
static inline unsigned long haydn_ad_map(struct haydn_ad *ad,
					 unsigned long util, unsigned long cap,
					 unsigned int fmax, unsigned int knee,
					 u64 hold_ns, bool urgent, u64 now)
{
	unsigned long freq;

	if (!cap)
		return fmax;

	freq = div64_u64((u64)fmax * util * HAYDN_TL_SCALE,
			 (u64)cap * max(ad->tload, 1U));

	if (!knee || freq <= knee) {
		ad->knee_since = 0;
		ad->knee_released = false;
		return freq;
	}

	if (ad->knee_released)
		return freq;

	if (!ad->knee_since)
		ad->knee_since = now;

	if (!urgent && now - ad->knee_since < hold_ns) {
		ad->n_knee_hold++;
		return knee;
	}

	/* stays released until the demand drops back to the knee */
	ad->knee_released = true;
	return freq;
}

#endif /* _HAYDN_ADAPTIVE_H */
