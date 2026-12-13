/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * haydn frequency model, v1 (haydn_mode=2 in schedutil).
 *
 * Trained offline on haydn hzt traces (#126/#128: 2 h 10 min of screen-on
 * use: calls, video, scrolling, app launches, a game, idle with the
 * screen on), against the SM8350 energy model (dynamic-power-coefficient
 * 100/515/845, voltage interpolated over each cluster's OPP range) with a
 * saturation (stutter) budget: per context and cluster, the highest target
 * load whose saturation rate stays within 1 point of stock 80 %; for the
 * heavy context the target that lowers saturation for a small energy cost.
 *
 * Context, from what every policy can see each ~8 ms window:
 *   heavy        big or prime util >= 450/1024 (smoothed over ~256 ms)
 *   interactive  touch/key within 1 s, or > 50 % of big-cluster decisions
 *                boosted (top-app uclamp, RT, iowait)
 *   light        little + big + prime util < 200
 *   steady       everything else (video, calls, music, background)
 *
 * Per context and cluster: the target load the adaptive controller drifts
 * to, its bounds, and the knee hold. The controller keeps adapting inside
 * those bounds on the phone.
 *
 * Simulated on the training traces (relative to stock 80 %): big cluster
 * about 3-5 % less energy in steady and interactive use at the same
 * saturation; heavy use 7 points fewer saturated intervals on the big
 * cluster (57 -> 50 %) for about 3 % more energy; light use unchanged
 * (the clusters already sit at their lowest OPP).
 */

#ifndef _HAYDN_MODEL_H
#define _HAYDN_MODEL_H

enum haydn_ctx {
	HAYDN_CTX_LIGHT,
	HAYDN_CTX_STEADY,
	HAYDN_CTX_INTERACTIVE,
	HAYDN_CTX_HEAVY,
	HAYDN_NR_CTX,
};

enum haydn_cluster { HAYDN_LITTLE, HAYDN_BIG, HAYDN_PRIME, HAYDN_NR_CLUSTER };

struct haydn_ctx_param {
	u8	tl_def;		/* % */
	u8	tl_min;		/* % */
	u8	tl_max;		/* % */
	u8	hold_ms;	/* knee hold, 0 = none */
};

/* [context][cluster] */
static const struct haydn_ctx_param haydn_model[HAYDN_NR_CTX][HAYDN_NR_CLUSTER] = {
	[HAYDN_CTX_LIGHT] = {
		{ 90, 80, 95,  0 }, { 90, 80, 95, 40 }, { 90, 80, 95, 40 },
	},
	[HAYDN_CTX_STEADY] = {
		{ 90, 75, 95,  0 }, { 90, 75, 95, 20 }, { 90, 75, 95, 40 },
	},
	/*
	 * v1.1 (#129 trace): never less headroom than stock while the user
	 * interacts, and no knee hold (Flipkart scrolling stuttered with the
	 * big cluster at 90 %); heavy back to stock 80 %: the lower target
	 * only made the phone hotter and reach the thermal caps sooner
	 * (big/prime capped to 1.67-1.9 GHz at 43-44 C skin).
	 */
	[HAYDN_CTX_INTERACTIVE] = {
		{ 80, 65, 90,  0 }, { 80, 65, 90,  0 }, { 80, 65, 90,  0 },
	},
	[HAYDN_CTX_HEAVY] = {
		{ 80, 70, 90,  0 }, { 80, 70, 90,  0 }, { 80, 70, 90,  0 },
	},
};

#define HAYDN_HEAVY_UTIL	450
#define HAYDN_LIGHT_UTIL	200
#define HAYDN_TOUCH_NS		(2000 * NSEC_PER_MSEC)	/* incl. fling momentum */

/* shared view of all clusters, smoothed util (1/1024) and boost share */
struct haydn_view {
	unsigned int	util[HAYDN_NR_CLUSTER];	/* x32 fixed point */
	unsigned int	boost;			/* big cluster, x32 */
};

static inline void haydn_view_update(struct haydn_view *v, int cl,
				     unsigned int util, bool boosted)
{
	/* EWMA, 1/32 per ~8 ms window: about 256 ms */
	v->util[cl] = v->util[cl] - (v->util[cl] >> 5) + util;
	if (cl == HAYDN_BIG)
		v->boost = v->boost - (v->boost >> 5) + (boosted ? 1024 : 0);
}

static inline enum haydn_ctx haydn_classify(const struct haydn_view *v,
					    bool touched)
{
	unsigned int l = READ_ONCE(v->util[HAYDN_LITTLE]) >> 5;
	unsigned int b = READ_ONCE(v->util[HAYDN_BIG]) >> 5;
	unsigned int p = READ_ONCE(v->util[HAYDN_PRIME]) >> 5;

	if (b >= HAYDN_HEAVY_UTIL || p >= HAYDN_HEAVY_UTIL)
		return HAYDN_CTX_HEAVY;
	/*
	 * v1.2 (#130 trace): only touch makes a context interactive. Top-app
	 * boost alone is video/music playback (YouTube 1440p60 ran big/prime
	 * at ~1 GHz for ~170 util as "interactive"); boosted frames still
	 * bypass the knee hold through the urgent path in schedutil.
	 */
	if (touched)
		return HAYDN_CTX_INTERACTIVE;
	if (l + b + p < HAYDN_LIGHT_UTIL)
		return HAYDN_CTX_LIGHT;
	return HAYDN_CTX_STEADY;
}

#endif /* _HAYDN_MODEL_H */
