// SPDX-License-Identifier: GPL-2.0
/*
 * CPUFreq governor based on scheduler-provided CPU utilization data.
 *
 * Copyright (C) 2016, Intel Corporation
 * Author: Rafael J. Wysocki <rafael.j.wysocki@intel.com>
 */

#include <trace/hooks/sched.h>

#include "haydn_adaptive.h"
#include "haydn_model.h"
#include <linux/input.h>
#ifdef CONFIG_HAYDN_CPUFREQ_TRACE
#include <linux/power_supply.h>
#include <linux/thermal.h>
#include "../../drivers/thermal/thermal_core.h"
#endif

#define IOWAIT_BOOST_MIN	(SCHED_CAPACITY_SCALE / 8)

struct sugov_tunables {
	struct gov_attr_set	attr_set;
	unsigned int		rate_limit_us;
	/* android/msm-5.4 schedutil: separate ramp-up and ramp-down limits */
	unsigned int		up_rate_limit_us;
	unsigned int		down_rate_limit_us;
	/* haydn adaptive frequency selection, see haydn_adaptive.h */
	unsigned int		haydn_mode;
	unsigned int		haydn_knee_freq;
	unsigned int		haydn_knee_hold_us;
	unsigned int		haydn_tload_min;
	unsigned int		haydn_tload_max;
};

struct sugov_policy {
	struct cpufreq_policy	*policy;

	struct sugov_tunables	*tunables;
	struct list_head	tunables_hook;

	raw_spinlock_t		update_lock;
	u64			last_freq_update_time;
	s64			freq_update_delay_ns;
	s64			up_rate_delay_ns;
	s64			down_rate_delay_ns;
	unsigned int		next_freq;
	unsigned int		cached_raw_freq;

	/* The next fields are only needed if fast switch cannot be used: */
	struct			irq_work irq_work;
	struct			kthread_work work;
	struct			mutex work_lock;
	struct			kthread_worker worker;
	struct task_struct	*thread;
	bool			work_in_progress;

	bool			limits_changed;
	bool			need_freq_update;

	struct haydn_ad		haydn;
	u64			haydn_now;
	bool			haydn_boosted;
	u8			haydn_cl;	/* enum haydn_cluster */
};

struct sugov_cpu {
	struct update_util_data	update_util;
	struct sugov_policy	*sg_policy;
	unsigned int		cpu;

	bool			iowait_boost_pending;
	unsigned int		iowait_boost;
	u64			last_update;

	unsigned long		util;
	unsigned long		util_raw;	/* CFS util before uclamp/RT/DL */
	unsigned long		bw_dl;
	unsigned long		max;

	/* The field below is for single-CPU policies only: */
#ifdef CONFIG_NO_HZ_COMMON
	unsigned long		saved_idle_calls;
#endif
};

static DEFINE_PER_CPU(struct sugov_cpu, sugov_cpu);

/************************ Governor internals ***********************/

static void sugov_update_rate_limit_us(struct sugov_policy *sg_policy)
{
	/*
	 * Cast rate_limit_us before multiplication to force 64-bit arithmetic.
	 * Otherwise, on 32-bit platforms, both operands are converted to
	 * 32-bit unsigned long and the multiplication may overflow.
	 */
	sg_policy->up_rate_delay_ns =
		(s64)sg_policy->tunables->up_rate_limit_us * NSEC_PER_USEC;
	sg_policy->down_rate_delay_ns =
		(s64)sg_policy->tunables->down_rate_limit_us * NSEC_PER_USEC;
	sg_policy->freq_update_delay_ns = min(sg_policy->up_rate_delay_ns,
					      sg_policy->down_rate_delay_ns);
}

static void sugov_update_rate_limit_us_sync(struct sugov_policy *sg_policy)
{
	/*
	 * Serialize with rate_limit_us_store() to prevent this path from using
	 * a stale rate limit tunable value to set the limit for the given
	 * policy.
	 */
	guard(mutex)(&sg_policy->tunables->attr_set.update_lock);

	sugov_update_rate_limit_us(sg_policy);
}

static bool sugov_should_update_freq(struct sugov_policy *sg_policy, u64 time)
{
	s64 delta_ns;

	/*
	 * Since cpufreq_update_util() is called with rq->lock held for
	 * the @target_cpu, our per-CPU data is fully serialized.
	 *
	 * However, drivers cannot in general deal with cross-CPU
	 * requests, so while get_next_freq() will work, our
	 * sugov_update_commit() call may not for the fast switching platforms.
	 *
	 * Hence stop here for remote requests if they aren't supported
	 * by the hardware, as calculating the frequency is pointless if
	 * we cannot in fact act on it.
	 *
	 * This is needed on the slow switching platforms too to prevent CPUs
	 * going offline from leaving stale IRQ work items behind.
	 */
	if (!cpufreq_this_cpu_can_update(sg_policy->policy))
		return false;

	sg_policy->haydn_now = time;

	if (unlikely(READ_ONCE(sg_policy->limits_changed))) {
		WRITE_ONCE(sg_policy->limits_changed, false);
		sg_policy->need_freq_update = true;

		/*
		 * The above limits_changed update must occur before the reads
		 * of policy limits in cpufreq_driver_resolve_freq() or a policy
		 * limits update might be missed, so use a memory barrier to
		 * ensure it.
		 *
		 * This pairs with the write memory barrier in sugov_limits().
		 */
		smp_mb();

		return true;
	}

	delta_ns = time - sg_policy->last_freq_update_time;

	return delta_ns >= sg_policy->freq_update_delay_ns;
}

/*
 * Last touch/key input, in sched_clock time. Never hold at the knee while
 * the user is interacting: the ROM's touch boost does not always reach the
 * process that draws (SystemUI's quick settings, for one).
 */
#define HAYDN_INPUT_NS	(500 * NSEC_PER_MSEC)	/* covers a fling */
static u64 haydn_last_input;

static void haydn_input_event(struct input_handle *handle, unsigned int type,
			      unsigned int code, int value)
{
	if (type == EV_ABS || type == EV_KEY)
		WRITE_ONCE(haydn_last_input, sched_clock());
}

static int haydn_input_connect(struct input_handler *handler,
			       struct input_dev *dev,
			       const struct input_device_id *id)
{
	struct input_handle *handle;
	int err;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;
	handle->dev = dev;
	handle->handler = handler;
	handle->name = "haydn_sugov";
	err = input_register_handle(handle);
	if (!err) {
		err = input_open_device(handle);
		if (!err)
			return 0;
		input_unregister_handle(handle);
	}
	kfree(handle);
	return err;
}

static void haydn_input_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id haydn_input_ids[] = {
	{	/* touchscreens */
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT | INPUT_DEVICE_ID_MATCH_ABSBIT,
		.evbit = { BIT_MASK(EV_ABS) },
		.absbit = { [BIT_WORD(ABS_MT_POSITION_X)] =
			    BIT_MASK(ABS_MT_POSITION_X) },
	},
	{	/* keys (power, volume) */
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT,
		.evbit = { BIT_MASK(EV_KEY) },
	},
	{ }
};

static struct input_handler haydn_input_handler = {
	.event		= haydn_input_event,
	.connect	= haydn_input_connect,
	.disconnect	= haydn_input_disconnect,
	.name		= "haydn_sugov",
	.id_table	= haydn_input_ids,
};

static int __init haydn_input_init(void)
{
	if (!IS_ENABLED(CONFIG_CPU_FREQ_GOV_SCHEDUTIL_HAYDN))
		return 0;
	return input_register_handler(&haydn_input_handler);
}
late_initcall(haydn_input_init);

/* ~8.4 ms windows for the haydn target load controller */
#define HAYDN_SUGOV_WIN_SHIFT	23

/*
 * Note one CPU's utilization for the haydn controller: the CFS util before
 * uclamp/RT/DL, and whether something boosted it (uclamp_min, RT or DL
 * running, iowait boost), which must never be held at the knee.
 */
static void haydn_sugov_note(struct sugov_policy *sg_policy,
			     struct sugov_cpu *sg_cpu, bool first)
{
	struct haydn_ad *ad = &sg_policy->haydn;
	unsigned long raw = sg_cpu->util_raw;
	bool boosted = sg_cpu->iowait_boost ||
		       sg_cpu->util > raw + (raw >> 3) + 16;

	if (first) {
		ad->raw_util = 0;
		ad->raw_max = 1;
		sg_policy->haydn_boosted = false;
	}
	if (raw * ad->raw_max >= sg_cpu->max * ad->raw_util) {
		ad->raw_util = raw;
		ad->raw_max = sg_cpu->max;
	}
	sg_policy->haydn_boosted |= boosted;
}

static struct haydn_view haydn_view;

static unsigned long haydn_sugov_freq(struct sugov_policy *sg_policy,
				      unsigned long util, unsigned long max)
{
	struct cpufreq_policy *policy = sg_policy->policy;
	struct sugov_tunables *t = sg_policy->tunables;
	struct haydn_ad *ad = &sg_policy->haydn;
	unsigned int fmax = policy->cpuinfo.max_freq;
	unsigned long cap_cur = mult_frac(max, policy->cur, fmax);
	u64 ws = sg_policy->haydn_now >> HAYDN_SUGOV_WIN_SHIFT;
	u64 since_input = sched_clock() - READ_ONCE(haydn_last_input);
	unsigned int tl_min = t->haydn_tload_min, tl_max = t->haydn_tload_max;
	unsigned int tl_def = 80, hold_us = t->haydn_knee_hold_us;
	unsigned long freq;
	bool urgent;

	if (t->haydn_mode == 2) {
		/* v1 model: context from all clusters, per-context targets */
		const struct haydn_ctx_param *p;

		if (ws != ad->last_ws && ad->raw_max)
			haydn_view_update(&haydn_view, sg_policy->haydn_cl,
				min(ad->raw_util * 1024 / ad->raw_max, 1024UL),
				sg_policy->haydn_boosted);
		ad->ctx = haydn_classify(&haydn_view,
					 since_input < HAYDN_TOUCH_NS);
		p = &haydn_model[ad->ctx][sg_policy->haydn_cl];
		tl_min = p->tl_min;
		tl_max = p->tl_max;
		tl_def = p->tl_def;
		hold_us = p->hold_ms * USEC_PER_MSEC;
	}

	haydn_ad_window(ad, ws, cap_cur,
			mult_frac(max, policy->cpuinfo.min_freq, fmax), max,
			haydn_pct_to_tl(tl_min), haydn_pct_to_tl(tl_max),
			haydn_pct_to_tl(tl_def));

	urgent = sg_policy->haydn_boosted || since_input < HAYDN_INPUT_NS ||
		 (policy->cur >= t->haydn_knee_freq &&
		  util * 100 >= cap_cur * 95);

	freq = haydn_ad_map(ad, util, max, fmax, t->haydn_knee_freq,
			    (u64)hold_us * NSEC_PER_USEC,
			    urgent, sg_policy->haydn_now);

#ifdef CONFIG_HAYDN_CPUFREQ_TRACE
	{
		struct haydn_ad *ad = &sg_policy->haydn;
		unsigned int u = max ? min(util * 1024 / max, 1024UL) : 0;

		ad->n_dec++;
		ad->n_boost += sg_policy->haydn_boosted;
		ad->util_sum += u;
		ad->freq_sum += min_t(unsigned long, freq, fmax) / 1000;
		/* time-weighted running frequency between decisions */
		if (ad->cur_last) {
			u64 dt = div_u64(min_t(u64, sg_policy->haydn_now -
					       ad->cur_last, NSEC_PER_SEC),
					 NSEC_PER_USEC);

			ad->cur_wsum += (u64)ad->cur_last_mhz * dt;
			ad->cur_wtime += dt;
		}
		ad->cur_last = sg_policy->haydn_now;
		ad->cur_last_mhz = policy->cur / 1000;
		if (u > ad->util_max)
			ad->util_max = u;
	}
#endif
	return freq;
}

static bool sugov_update_next_freq(struct sugov_policy *sg_policy, u64 time,
				   unsigned int next_freq)
{
	if (sg_policy->need_freq_update) {
		sg_policy->need_freq_update = false;
		/*
		 * The policy limits have changed, but if the return value of
		 * cpufreq_driver_resolve_freq() after applying the new limits
		 * is still equal to the previously selected frequency, the
		 * driver callback need not be invoked unless the driver
		 * specifically wants that to happen on every update of the
		 * policy limits.
		 */
		if (sg_policy->next_freq == next_freq &&
		    !cpufreq_driver_test_flags(CPUFREQ_NEED_UPDATE_LIMITS))
			return false;
	} else if (sg_policy->next_freq == next_freq) {
		return false;
	} else {
		s64 delta_ns = time - sg_policy->last_freq_update_time;

		if (next_freq > sg_policy->next_freq &&
		    delta_ns < sg_policy->up_rate_delay_ns)
			return false;
		if (next_freq < sg_policy->next_freq &&
		    delta_ns < sg_policy->down_rate_delay_ns)
			return false;
	}

	sg_policy->next_freq = next_freq;
	sg_policy->last_freq_update_time = time;

	return true;
}

static void sugov_deferred_update(struct sugov_policy *sg_policy)
{
	if (!sg_policy->work_in_progress) {
		sg_policy->work_in_progress = true;
		irq_work_queue(&sg_policy->irq_work);
	}
}

/**
 * get_next_freq - Compute a new frequency for a given cpufreq policy.
 * @sg_policy: schedutil policy object to compute the new frequency for.
 * @util: Current CPU utilization.
 * @max: CPU capacity.
 *
 * If the utilization is frequency-invariant, choose the new frequency to be
 * proportional to it, that is
 *
 * next_freq = C * max_freq * util / max
 *
 * Otherwise, approximate the would-be frequency-invariant utilization by
 * util_raw * (curr_freq / max_freq) which leads to
 *
 * next_freq = C * curr_freq * util_raw / max
 *
 * Take C = 1.25 for the frequency tipping point at (util / max) = 0.8.
 *
 * The lowest driver-supported frequency which is equal or greater than the raw
 * next_freq (as calculated above) is returned, subject to policy min/max and
 * cpufreq driver limitations.
 */
static unsigned int get_next_freq(struct sugov_policy *sg_policy,
				  unsigned long util, unsigned long max)
{
	struct cpufreq_policy *policy = sg_policy->policy;
	unsigned int freq = arch_scale_freq_invariant() ?
				policy->cpuinfo.max_freq : policy->cur;
	unsigned long next_freq = 0;
	unsigned long raw_util = util;

	util = map_util_perf(util);
	trace_android_vh_map_util_freq(util, freq, max, &next_freq, policy,
			&sg_policy->need_freq_update);
	if (next_freq)
		freq = next_freq;
	else if (sg_policy->tunables->haydn_mode && arch_scale_freq_invariant())
		freq = haydn_sugov_freq(sg_policy, raw_util, max);
	else
		freq = map_util_freq(util, freq, max);

	if (freq == sg_policy->cached_raw_freq && !sg_policy->need_freq_update)
		return sg_policy->next_freq;

	sg_policy->cached_raw_freq = freq;
	return cpufreq_driver_resolve_freq(policy, freq);
}

static void sugov_get_util(struct sugov_cpu *sg_cpu)
{
	struct rq *rq = cpu_rq(sg_cpu->cpu);

	sg_cpu->max = arch_scale_cpu_capacity(sg_cpu->cpu);
	sg_cpu->bw_dl = cpu_bw_dl(rq);
	sg_cpu->util_raw = cpu_util_cfs(sg_cpu->cpu);
	sg_cpu->util = effective_cpu_util(sg_cpu->cpu, sg_cpu->util_raw,
					  FREQUENCY_UTIL, NULL);
}

/**
 * sugov_iowait_reset() - Reset the IO boost status of a CPU.
 * @sg_cpu: the sugov data for the CPU to boost
 * @time: the update time from the caller
 * @set_iowait_boost: true if an IO boost has been requested
 *
 * The IO wait boost of a task is disabled after a tick since the last update
 * of a CPU. If a new IO wait boost is requested after more then a tick, then
 * we enable the boost starting from IOWAIT_BOOST_MIN, which improves energy
 * efficiency by ignoring sporadic wakeups from IO.
 */
static bool sugov_iowait_reset(struct sugov_cpu *sg_cpu, u64 time,
			       bool set_iowait_boost)
{
	s64 delta_ns = time - sg_cpu->last_update;

	/* Reset boost only if a tick has elapsed since last request */
	if (delta_ns <= TICK_NSEC)
		return false;

	sg_cpu->iowait_boost = set_iowait_boost ? IOWAIT_BOOST_MIN : 0;
	sg_cpu->iowait_boost_pending = set_iowait_boost;

	return true;
}

/**
 * sugov_iowait_boost() - Updates the IO boost status of a CPU.
 * @sg_cpu: the sugov data for the CPU to boost
 * @time: the update time from the caller
 * @flags: SCHED_CPUFREQ_IOWAIT if the task is waking up after an IO wait
 *
 * Each time a task wakes up after an IO operation, the CPU utilization can be
 * boosted to a certain utilization which doubles at each "frequent and
 * successive" wakeup from IO, ranging from IOWAIT_BOOST_MIN to the utilization
 * of the maximum OPP.
 *
 * To keep doubling, an IO boost has to be requested at least once per tick,
 * otherwise we restart from the utilization of the minimum OPP.
 */
static void sugov_iowait_boost(struct sugov_cpu *sg_cpu, u64 time,
			       unsigned int flags)
{
	bool set_iowait_boost = flags & SCHED_CPUFREQ_IOWAIT;

	/* Reset boost if the CPU appears to have been idle enough */
	if (sg_cpu->iowait_boost &&
	    sugov_iowait_reset(sg_cpu, time, set_iowait_boost))
		return;

	/* Boost only tasks waking up after IO */
	if (!set_iowait_boost)
		return;

	/* Ensure boost doubles only one time at each request */
	if (sg_cpu->iowait_boost_pending)
		return;
	sg_cpu->iowait_boost_pending = true;

	/* Double the boost at each request */
	if (sg_cpu->iowait_boost) {
		sg_cpu->iowait_boost =
			min_t(unsigned int, sg_cpu->iowait_boost << 1, SCHED_CAPACITY_SCALE);
		return;
	}

	/* First wakeup after IO: start with minimum boost */
	sg_cpu->iowait_boost = IOWAIT_BOOST_MIN;
}

/**
 * sugov_iowait_apply() - Apply the IO boost to a CPU.
 * @sg_cpu: the sugov data for the cpu to boost
 * @time: the update time from the caller
 *
 * A CPU running a task which woken up after an IO operation can have its
 * utilization boosted to speed up the completion of those IO operations.
 * The IO boost value is increased each time a task wakes up from IO, in
 * sugov_iowait_boost(), and it's instead decreased by this function,
 * each time an increase has not been requested (!iowait_boost_pending).
 *
 * A CPU which also appears to have been idle for at least one tick has also
 * its IO boost utilization reset.
 *
 * This mechanism is designed to boost high frequently IO waiting tasks, while
 * being more conservative on tasks which does sporadic IO operations.
 */
static void sugov_iowait_apply(struct sugov_cpu *sg_cpu, u64 time)
{
	unsigned long boost;

	/* No boost currently required */
	if (!sg_cpu->iowait_boost)
		return;

	/* Reset boost if the CPU appears to have been idle enough */
	if (sugov_iowait_reset(sg_cpu, time, false))
		return;

	if (!sg_cpu->iowait_boost_pending) {
		/*
		 * No boost pending; reduce the boost value.
		 */
		sg_cpu->iowait_boost >>= 1;
		if (sg_cpu->iowait_boost < IOWAIT_BOOST_MIN) {
			sg_cpu->iowait_boost = 0;
			return;
		}
	}

	sg_cpu->iowait_boost_pending = false;

	/*
	 * sg_cpu->util is already in capacity scale; convert iowait_boost
	 * into the same scale so we can compare.
	 */
	boost = (sg_cpu->iowait_boost * sg_cpu->max) >> SCHED_CAPACITY_SHIFT;
	boost = uclamp_rq_util_with(cpu_rq(sg_cpu->cpu), boost, NULL);
	if (sg_cpu->util < boost)
		sg_cpu->util = boost;
}

#ifdef CONFIG_NO_HZ_COMMON
static bool sugov_cpu_is_busy(struct sugov_cpu *sg_cpu)
{
	unsigned long idle_calls = tick_nohz_get_idle_calls_cpu(sg_cpu->cpu);
	bool ret = idle_calls == sg_cpu->saved_idle_calls;

	sg_cpu->saved_idle_calls = idle_calls;
	return ret;
}
#else
static inline bool sugov_cpu_is_busy(struct sugov_cpu *sg_cpu) { return false; }
#endif /* CONFIG_NO_HZ_COMMON */

/*
 * Make sugov_should_update_freq() ignore the rate limit when DL
 * has increased the utilization.
 */
static inline void ignore_dl_rate_limit(struct sugov_cpu *sg_cpu)
{
	if (cpu_bw_dl(cpu_rq(sg_cpu->cpu)) > sg_cpu->bw_dl)
		WRITE_ONCE(sg_cpu->sg_policy->limits_changed, true);
}

static inline bool sugov_update_single_common(struct sugov_cpu *sg_cpu,
					      u64 time, unsigned int flags)
{
	sugov_iowait_boost(sg_cpu, time, flags);
	sg_cpu->last_update = time;

	ignore_dl_rate_limit(sg_cpu);

	if (!sugov_should_update_freq(sg_cpu->sg_policy, time))
		return false;

	sugov_get_util(sg_cpu);
	sugov_iowait_apply(sg_cpu, time);
	if (sg_cpu->sg_policy->tunables->haydn_mode)
		haydn_sugov_note(sg_cpu->sg_policy, sg_cpu, true);

	return true;
}

static void sugov_update_single_freq(struct update_util_data *hook, u64 time,
				     unsigned int flags)
{
	struct sugov_cpu *sg_cpu = container_of(hook, struct sugov_cpu, update_util);
	struct sugov_policy *sg_policy = sg_cpu->sg_policy;
	unsigned int cached_freq = sg_policy->cached_raw_freq;
	unsigned int next_f;

	if (!sugov_update_single_common(sg_cpu, time, flags))
		return;

	next_f = get_next_freq(sg_policy, sg_cpu->util, sg_cpu->max);
	/*
	 * Do not reduce the frequency if the CPU has not been idle
	 * recently, as the reduction is likely to be premature then.
	 *
	 * Except when the rq is capped by uclamp_max.
	 */
	if (!uclamp_rq_is_capped(cpu_rq(sg_cpu->cpu)) &&
	    sugov_cpu_is_busy(sg_cpu) && next_f < sg_policy->next_freq &&
	    !sg_policy->need_freq_update) {
		next_f = sg_policy->next_freq;

		/* Restore cached freq as next_freq has changed */
		sg_policy->cached_raw_freq = cached_freq;
	}

	if (!sugov_update_next_freq(sg_policy, time, next_f))
		return;

	/*
	 * This code runs under rq->lock for the target CPU, so it won't run
	 * concurrently on two different CPUs for the same target and it is not
	 * necessary to acquire the lock in the fast switch case.
	 */
	if (sg_policy->policy->fast_switch_enabled) {
		cpufreq_driver_fast_switch(sg_policy->policy, next_f);
	} else {
		raw_spin_lock(&sg_policy->update_lock);
		sugov_deferred_update(sg_policy);
		raw_spin_unlock(&sg_policy->update_lock);
	}
}

static void sugov_update_single_perf(struct update_util_data *hook, u64 time,
				     unsigned int flags)
{
	struct sugov_cpu *sg_cpu = container_of(hook, struct sugov_cpu, update_util);
	unsigned long prev_util = sg_cpu->util;

	/*
	 * Fall back to the "frequency" path if frequency invariance is not
	 * supported, because the direct mapping between the utilization and
	 * the performance levels depends on the frequency invariance.
	 */
	if (!arch_scale_freq_invariant()) {
		sugov_update_single_freq(hook, time, flags);
		return;
	}

	if (!sugov_update_single_common(sg_cpu, time, flags))
		return;

	/*
	 * Do not reduce the target performance level if the CPU has not been
	 * idle recently, as the reduction is likely to be premature then.
	 *
	 * Except when the rq is capped by uclamp_max.
	 */
	if (!uclamp_rq_is_capped(cpu_rq(sg_cpu->cpu)) &&
	    sugov_cpu_is_busy(sg_cpu) && sg_cpu->util < prev_util)
		sg_cpu->util = prev_util;

	cpufreq_driver_adjust_perf(sg_cpu->cpu, map_util_perf(sg_cpu->bw_dl),
				   map_util_perf(sg_cpu->util), sg_cpu->max);

	sg_cpu->sg_policy->last_freq_update_time = time;
}

static unsigned int sugov_next_freq_shared(struct sugov_cpu *sg_cpu, u64 time)
{
	struct sugov_policy *sg_policy = sg_cpu->sg_policy;
	struct cpufreq_policy *policy = sg_policy->policy;
	unsigned long util = 0, max = 1;
	unsigned int j;

	for_each_cpu(j, policy->cpus) {
		struct sugov_cpu *j_sg_cpu = &per_cpu(sugov_cpu, j);
		unsigned long j_util, j_max;

		sugov_get_util(j_sg_cpu);
		sugov_iowait_apply(j_sg_cpu, time);
		if (sg_policy->tunables->haydn_mode)
			haydn_sugov_note(sg_policy, j_sg_cpu,
					 j == cpumask_first(policy->cpus));
		j_util = j_sg_cpu->util;
		j_max = j_sg_cpu->max;

		if (j_util * max > j_max * util) {
			util = j_util;
			max = j_max;
		}
	}

	return get_next_freq(sg_policy, util, max);
}

static void
sugov_update_shared(struct update_util_data *hook, u64 time, unsigned int flags)
{
	struct sugov_cpu *sg_cpu = container_of(hook, struct sugov_cpu, update_util);
	struct sugov_policy *sg_policy = sg_cpu->sg_policy;
	unsigned int next_f;

	raw_spin_lock(&sg_policy->update_lock);

	sugov_iowait_boost(sg_cpu, time, flags);
	sg_cpu->last_update = time;

	ignore_dl_rate_limit(sg_cpu);

	if (sugov_should_update_freq(sg_policy, time)) {
		next_f = sugov_next_freq_shared(sg_cpu, time);

		if (!sugov_update_next_freq(sg_policy, time, next_f))
			goto unlock;

		if (sg_policy->policy->fast_switch_enabled)
			cpufreq_driver_fast_switch(sg_policy->policy, next_f);
		else
			sugov_deferred_update(sg_policy);
	}
unlock:
	raw_spin_unlock(&sg_policy->update_lock);
}

static void sugov_work(struct kthread_work *work)
{
	struct sugov_policy *sg_policy = container_of(work, struct sugov_policy, work);
	unsigned int freq;
	unsigned long flags;

	/*
	 * Hold sg_policy->update_lock shortly to handle the case where:
	 * in case sg_policy->next_freq is read here, and then updated by
	 * sugov_deferred_update() just before work_in_progress is set to false
	 * here, we may miss queueing the new update.
	 *
	 * Note: If a work was queued after the update_lock is released,
	 * sugov_work() will just be called again by kthread_work code; and the
	 * request will be proceed before the sugov thread sleeps.
	 */
	raw_spin_lock_irqsave(&sg_policy->update_lock, flags);
	freq = sg_policy->next_freq;
	sg_policy->work_in_progress = false;
	raw_spin_unlock_irqrestore(&sg_policy->update_lock, flags);

	mutex_lock(&sg_policy->work_lock);
	__cpufreq_driver_target(sg_policy->policy, freq, CPUFREQ_RELATION_L);
	mutex_unlock(&sg_policy->work_lock);
}

static void sugov_irq_work(struct irq_work *irq_work)
{
	struct sugov_policy *sg_policy;

	sg_policy = container_of(irq_work, struct sugov_policy, irq_work);

	kthread_queue_work(&sg_policy->worker, &sg_policy->work);
}

/************************** sysfs interface ************************/

static struct sugov_tunables *global_tunables;
static DEFINE_MUTEX(global_tunables_lock);

static inline struct sugov_tunables *to_sugov_tunables(struct gov_attr_set *attr_set)
{
	return container_of(attr_set, struct sugov_tunables, attr_set);
}

static ssize_t rate_limit_us_show(struct gov_attr_set *attr_set, char *buf)
{
	struct sugov_tunables *tunables = to_sugov_tunables(attr_set);

	return sprintf(buf, "%u\n", tunables->rate_limit_us);
}

static ssize_t
rate_limit_us_store(struct gov_attr_set *attr_set, const char *buf, size_t count)
{
	struct sugov_tunables *tunables = to_sugov_tunables(attr_set);
	struct sugov_policy *sg_policy;
	unsigned int rate_limit_us;

	if (kstrtouint(buf, 10, &rate_limit_us))
		return -EINVAL;

	tunables->rate_limit_us = rate_limit_us;
	tunables->up_rate_limit_us = rate_limit_us;
	tunables->down_rate_limit_us = rate_limit_us;

	list_for_each_entry(sg_policy, &attr_set->policy_list, tunables_hook)
		sugov_update_rate_limit_us(sg_policy);

	return count;
}

static struct governor_attr rate_limit_us = __ATTR_RW(rate_limit_us);

static void sugov_update_delays(struct sugov_tunables *tunables)
{
	struct sugov_policy *sg_policy;

	list_for_each_entry(sg_policy, &tunables->attr_set.policy_list, tunables_hook) {
		sg_policy->up_rate_delay_ns =
			(s64)tunables->up_rate_limit_us * NSEC_PER_USEC;
		sg_policy->down_rate_delay_ns =
			(s64)tunables->down_rate_limit_us * NSEC_PER_USEC;
		sg_policy->freq_update_delay_ns =
			min(sg_policy->up_rate_delay_ns,
			    sg_policy->down_rate_delay_ns);
	}
}

static ssize_t up_rate_limit_us_show(struct gov_attr_set *attr_set, char *buf)
{
	return sprintf(buf, "%u\n", to_sugov_tunables(attr_set)->up_rate_limit_us);
}

static ssize_t up_rate_limit_us_store(struct gov_attr_set *attr_set,
				      const char *buf, size_t count)
{
	struct sugov_tunables *tunables = to_sugov_tunables(attr_set);
	unsigned int v;

	if (kstrtouint(buf, 10, &v))
		return -EINVAL;
	tunables->up_rate_limit_us = v;
	sugov_update_delays(tunables);
	return count;
}

static ssize_t down_rate_limit_us_show(struct gov_attr_set *attr_set, char *buf)
{
	return sprintf(buf, "%u\n", to_sugov_tunables(attr_set)->down_rate_limit_us);
}

static ssize_t down_rate_limit_us_store(struct gov_attr_set *attr_set,
					const char *buf, size_t count)
{
	struct sugov_tunables *tunables = to_sugov_tunables(attr_set);
	unsigned int v;

	if (kstrtouint(buf, 10, &v))
		return -EINVAL;
	tunables->down_rate_limit_us = v;
	sugov_update_delays(tunables);
	return count;
}

static struct governor_attr up_rate_limit_us = __ATTR_RW(up_rate_limit_us);
static struct governor_attr down_rate_limit_us = __ATTR_RW(down_rate_limit_us);

/* haydn adaptive frequency selection */
static void haydn_sugov_reset(struct gov_attr_set *attr_set)
{
	struct sugov_policy *sg_policy;

	list_for_each_entry(sg_policy, &attr_set->policy_list, tunables_hook) {
		unsigned long flags;

		raw_spin_lock_irqsave(&sg_policy->update_lock, flags);
		haydn_ad_reset(&sg_policy->haydn);
		sg_policy->limits_changed = true;
		raw_spin_unlock_irqrestore(&sg_policy->update_lock, flags);
	}
}

#define haydn_sugov_attr(name, lo, hi, reset)				\
static ssize_t name##_show(struct gov_attr_set *attr_set, char *buf)	\
{									\
	return sprintf(buf, "%u\n", to_sugov_tunables(attr_set)->name);	\
}									\
static ssize_t name##_store(struct gov_attr_set *attr_set,		\
			    const char *buf, size_t count)		\
{									\
	unsigned int v;							\
									\
	if (kstrtouint(buf, 10, &v) || v < (lo) || v > (hi))		\
		return -EINVAL;						\
	to_sugov_tunables(attr_set)->name = v;				\
	if (reset)							\
		haydn_sugov_reset(attr_set);				\
	return count;							\
}									\
static struct governor_attr name = __ATTR_RW(name)

haydn_sugov_attr(haydn_mode, 0, 2, true);
haydn_sugov_attr(haydn_knee_freq, 0, 10000000, false);
haydn_sugov_attr(haydn_knee_hold_us, 0, 1000000, false);
haydn_sugov_attr(haydn_tload_min, 50, 95, true);
haydn_sugov_attr(haydn_tload_max, 50, 95, true);

static ssize_t haydn_stats_show(struct gov_attr_set *attr_set, char *buf)
{
	struct sugov_policy *sg_policy;
	ssize_t len = 0;

	list_for_each_entry(sg_policy, &attr_set->policy_list, tunables_hook) {
		struct haydn_ad *ad = &sg_policy->haydn;

		len += scnprintf(buf + len, PAGE_SIZE - len,
			"policy%u tload=%u%% windows=%llu sat=%llu over=%llu knee_hold=%llu\n",
			sg_policy->policy->cpu,
			DIV_ROUND_CLOSEST(ad->tload * 100, HAYDN_TL_SCALE),
			ad->n_windows, ad->n_sat, ad->n_over, ad->n_knee_hold);
	}
	return len;
}
static struct governor_attr haydn_stats = __ATTR_RO(haydn_stats);

/*
 * haydn defaults: knee at the highest OPP at or below 80 % of fmax on the
 * big and prime clusters (none on the little one), held for 20 ms on big
 * and 40 ms on prime; target load between 65 % and 90 %.
 */
static void haydn_sugov_tunables_init(struct cpufreq_policy *policy,
				      struct sugov_tunables *tunables)
{
	unsigned long cap = arch_scale_cpu_capacity(policy->cpu);
	struct cpufreq_frequency_table *pos;
	unsigned int fmax = policy->cpuinfo.max_freq;
	unsigned int knee = 0;

	/* 2 = v1 model (haydn_model.h), 1 = adaptive only, 0 = stock */
	tunables->haydn_mode = IS_ENABLED(CONFIG_CPU_FREQ_GOV_SCHEDUTIL_HAYDN) ?
			       2 : 0;
	tunables->haydn_tload_min = 65;
	tunables->haydn_tload_max = 90;

	/* no knee on the little cluster (the one with cpu0) */
	if (cpumask_test_cpu(0, policy->related_cpus) || !policy->freq_table)
		return;

	cpufreq_for_each_valid_entry(pos, policy->freq_table)
		if (pos->frequency <= fmax / 5 * 4 && pos->frequency > knee)
			knee = pos->frequency;

	tunables->haydn_knee_freq = knee;
	tunables->haydn_knee_hold_us = cap >= SCHED_CAPACITY_SCALE ? 40000 : 20000;
}

static struct attribute *sugov_attrs[] = {
	&rate_limit_us.attr,
	&up_rate_limit_us.attr,
	&down_rate_limit_us.attr,
	&haydn_mode.attr,
	&haydn_knee_freq.attr,
	&haydn_knee_hold_us.attr,
	&haydn_tload_min.attr,
	&haydn_tload_max.attr,
	&haydn_stats.attr,
	NULL
};
ATTRIBUTE_GROUPS(sugov);

static void sugov_tunables_free(struct kobject *kobj)
{
	struct gov_attr_set *attr_set = to_gov_attr_set(kobj);

	kfree(to_sugov_tunables(attr_set));
}

static struct kobj_type sugov_tunables_ktype = {
	.default_groups = sugov_groups,
	.sysfs_ops = &governor_sysfs_ops,
	.release = &sugov_tunables_free,
};

/********************** cpufreq governor interface *********************/

struct cpufreq_governor schedutil_gov;

static struct sugov_policy *sugov_policy_alloc(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy;

	sg_policy = kzalloc(sizeof(*sg_policy), GFP_KERNEL);
	if (!sg_policy)
		return NULL;

	sg_policy->policy = policy;
	raw_spin_lock_init(&sg_policy->update_lock);
	return sg_policy;
}

static void sugov_policy_free(struct sugov_policy *sg_policy)
{
	kfree(sg_policy);
}

static int sugov_kthread_create(struct sugov_policy *sg_policy)
{
	struct task_struct *thread;
	struct sched_attr attr = {
		.size		= sizeof(struct sched_attr),
		.sched_policy	= SCHED_DEADLINE,
		.sched_flags	= SCHED_FLAG_SUGOV,
		.sched_nice	= 0,
		.sched_priority	= 0,
		/*
		 * Fake (unused) bandwidth; workaround to "fix"
		 * priority inheritance.
		 */
		.sched_runtime	=  1000000,
		.sched_deadline = 10000000,
		.sched_period	= 10000000,
	};
	struct cpufreq_policy *policy = sg_policy->policy;
	int ret;

	/* kthread only required for slow path */
	if (policy->fast_switch_enabled)
		return 0;

	trace_android_vh_set_sugov_sched_attr(&attr);
	kthread_init_work(&sg_policy->work, sugov_work);
	kthread_init_worker(&sg_policy->worker);
	thread = kthread_create(kthread_worker_fn, &sg_policy->worker,
				"sugov:%d",
				cpumask_first(policy->related_cpus));
	if (IS_ERR(thread)) {
		pr_err("failed to create sugov thread: %ld\n", PTR_ERR(thread));
		return PTR_ERR(thread);
	}

	ret = sched_setattr_nocheck(thread, &attr);
	if (ret) {
		kthread_stop(thread);
		pr_warn("%s: failed to set SCHED_DEADLINE\n", __func__);
		return ret;
	}

	sg_policy->thread = thread;
	kthread_bind_mask(thread, policy->related_cpus);
	init_irq_work(&sg_policy->irq_work, sugov_irq_work);
	mutex_init(&sg_policy->work_lock);

	wake_up_process(thread);

	return 0;
}

static void sugov_kthread_stop(struct sugov_policy *sg_policy)
{
	/* kthread only required for slow path */
	if (sg_policy->policy->fast_switch_enabled)
		return;

	kthread_flush_worker(&sg_policy->worker);
	kthread_stop(sg_policy->thread);
	mutex_destroy(&sg_policy->work_lock);
}

static struct sugov_tunables *sugov_tunables_alloc(struct sugov_policy *sg_policy)
{
	struct sugov_tunables *tunables;

	tunables = kzalloc(sizeof(*tunables), GFP_KERNEL);
	if (tunables) {
		gov_attr_set_init(&tunables->attr_set, &sg_policy->tunables_hook);
		if (!have_governor_per_policy())
			global_tunables = tunables;
	}
	return tunables;
}

static void sugov_clear_global_tunables(void)
{
	if (!have_governor_per_policy())
		global_tunables = NULL;
}

static int sugov_init(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy;
	struct sugov_tunables *tunables;
	int ret = 0;

	/* State should be equivalent to EXIT */
	if (policy->governor_data)
		return -EBUSY;

	cpufreq_enable_fast_switch(policy);

	sg_policy = sugov_policy_alloc(policy);
	if (!sg_policy) {
		ret = -ENOMEM;
		goto disable_fast_switch;
	}

	ret = sugov_kthread_create(sg_policy);
	if (ret)
		goto free_sg_policy;

	mutex_lock(&global_tunables_lock);

	if (global_tunables) {
		if (WARN_ON(have_governor_per_policy())) {
			ret = -EINVAL;
			goto stop_kthread;
		}
		policy->governor_data = sg_policy;
		sg_policy->tunables = global_tunables;

		gov_attr_set_get(&global_tunables->attr_set, &sg_policy->tunables_hook);
		goto out;
	}

	tunables = sugov_tunables_alloc(sg_policy);
	if (!tunables) {
		ret = -ENOMEM;
		goto stop_kthread;
	}

	tunables->rate_limit_us = cpufreq_policy_transition_delay_us(policy);
	tunables->up_rate_limit_us = tunables->rate_limit_us;
	haydn_sugov_tunables_init(policy, tunables);
	tunables->down_rate_limit_us = tunables->rate_limit_us;

	policy->governor_data = sg_policy;
	sg_policy->tunables = tunables;

	ret = kobject_init_and_add(&tunables->attr_set.kobj, &sugov_tunables_ktype,
				   get_governor_parent_kobj(policy), "%s",
				   schedutil_gov.name);
	if (ret)
		goto fail;

out:
	mutex_unlock(&global_tunables_lock);
	return 0;

fail:
	kobject_put(&tunables->attr_set.kobj);
	policy->governor_data = NULL;
	sugov_clear_global_tunables();

stop_kthread:
	sugov_kthread_stop(sg_policy);
	mutex_unlock(&global_tunables_lock);

free_sg_policy:
	sugov_policy_free(sg_policy);

disable_fast_switch:
	cpufreq_disable_fast_switch(policy);

	pr_err("initialization failed (error %d)\n", ret);
	return ret;
}

static void sugov_exit(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy = policy->governor_data;
	struct sugov_tunables *tunables = sg_policy->tunables;
	unsigned int count;

	mutex_lock(&global_tunables_lock);

	count = gov_attr_set_put(&tunables->attr_set, &sg_policy->tunables_hook);
	policy->governor_data = NULL;
	if (!count)
		sugov_clear_global_tunables();

	mutex_unlock(&global_tunables_lock);

	sugov_kthread_stop(sg_policy);
	sugov_policy_free(sg_policy);
	cpufreq_disable_fast_switch(policy);
}

#ifdef CONFIG_HAYDN_CPUFREQ_TRACE
/*
 * haydn diag: one compact line per 250 ms into the kernel log (and so into
 * logdump) for training the haydn frequency model, plus the battery
 * current and a few temperatures once a second. Deferrable: never wakes
 * an idle CPU, nothing is written while the system is suspended.
 *
 * hzt <ms> [i=<uA> t=<little>,<big>,<prime>,<gpu>,<skin> (deg C)]
 * then per policy:
 *   <cpu>:<dec>,<avg util>,<max util>,<boosted>,<sat>,<over>,<hold>,
 *         <avg requested MHz>,<tload %>,<time-weighted running MHz>,
 *         <context: 0 light, 1 steady, 2 interactive, 3 heavy>
 * util in 1/1024 of the cluster capacity; dec/boosted are decisions,
 * sat/over are ~8 ms windows, hold are knee holds, all in the interval.
 */
#define HAYDN_TRACE_MS	250

struct haydn_trace_prev {
	u64 n_dec, n_boost, util_sum, freq_sum, cur_wsum, cur_wtime;
	u64 n_sat, n_over, n_hold;
};

static struct sugov_policy *haydn_trace_pol[NR_CPUS];
static struct haydn_trace_prev haydn_trace_prev[NR_CPUS];
static struct power_supply *haydn_trace_batt;
static unsigned int haydn_trace_ticks;
static DEFINE_MUTEX(haydn_trace_lock);	/* policies come and go */

/* little, big, prime, GPU, skin (quiet_therm) */
static const char * const haydn_trace_tz_names[] = {
	/* haydn names its tsens zones *-step (lahaina-thermal-overlay) */
	"cpu-0-0-step", "cpu-1-0-step", "cpu-1-6-step", "gpuss-0-step", "quiet_therm",
};
static struct thermal_zone_device *haydn_trace_tz[ARRAY_SIZE(haydn_trace_tz_names)];

static void haydn_trace_fn(struct work_struct *work);
static DECLARE_DEFERRABLE_WORK(haydn_trace_work, haydn_trace_fn);

/* once: list every thermal zone (id, type, temp) to find the sensor names */
static int haydn_trace_tz_list(struct thermal_zone_device *tz, void *data)
{
	int temp = 0;

	thermal_zone_get_temp(tz, &temp);
	pr_info("hzt-tz %d %s %d\n", tz->id, tz->type, temp / 1000);
	return 0;
}

static void haydn_trace_fn(struct work_struct *work)
{
	char line[320];
	int len, cpu;

	if (haydn_trace_ticks == 240)		/* ~60 s after start */
		for_each_thermal_zone(haydn_trace_tz_list, NULL);

	mutex_lock(&haydn_trace_lock);
	len = scnprintf(line, sizeof(line), "hzt %u",
			jiffies_to_msecs(jiffies - INITIAL_JIFFIES));

	if (!(haydn_trace_ticks++ % (1000 / HAYDN_TRACE_MS))) {
		union power_supply_propval val;

		if (!haydn_trace_batt)
			haydn_trace_batt = power_supply_get_by_name("battery");
		if (haydn_trace_batt &&
		    !power_supply_get_property(haydn_trace_batt,
				POWER_SUPPLY_PROP_CURRENT_NOW, &val))
			len += scnprintf(line + len, sizeof(line) - len,
					 " i=%d", val.intval);

		len += scnprintf(line + len, sizeof(line) - len, " t=");
		for (cpu = 0; cpu < ARRAY_SIZE(haydn_trace_tz); cpu++) {
			int temp = 0, err;

			if (IS_ERR_OR_NULL(haydn_trace_tz[cpu]))
				haydn_trace_tz[cpu] = thermal_zone_get_zone_by_name(
						haydn_trace_tz_names[cpu]);
			err = IS_ERR(haydn_trace_tz[cpu]) ?
			      PTR_ERR(haydn_trace_tz[cpu]) :
			      thermal_zone_get_temp(haydn_trace_tz[cpu], &temp);
			/* a failed read shows as e<errno> */
			len += scnprintf(line + len, sizeof(line) - len,
					 err ? "%se%d" : "%s%d", cpu ? "," : "",
					 err ? -err : temp / 1000);
		}
	}

	for_each_possible_cpu(cpu) {
		struct sugov_policy *sg = READ_ONCE(haydn_trace_pol[cpu]);
		struct haydn_trace_prev *p = &haydn_trace_prev[cpu];
		struct haydn_ad *ad;
		u64 dec, n;

		if (!sg)
			continue;
		ad = &sg->haydn;
		dec = READ_ONCE(ad->n_dec) - p->n_dec;
		n = dec ? dec : 1;
		len += scnprintf(line + len, sizeof(line) - len,
			" %d:%llu,%llu,%u,%llu,%llu,%llu,%llu,%llu,%u,%llu,%u,%u", cpu, dec,
			div64_u64(READ_ONCE(ad->util_sum) - p->util_sum, n),
			READ_ONCE(ad->util_max),
			READ_ONCE(ad->n_boost) - p->n_boost,
			READ_ONCE(ad->n_sat) - p->n_sat,
			READ_ONCE(ad->n_over) - p->n_over,
			READ_ONCE(ad->n_knee_hold) - p->n_hold,
			div64_u64(READ_ONCE(ad->freq_sum) - p->freq_sum, n),
			DIV_ROUND_CLOSEST(READ_ONCE(ad->tload) * 100,
					  HAYDN_TL_SCALE),
			div64_u64(READ_ONCE(ad->cur_wsum) - p->cur_wsum,
				  max_t(u64, READ_ONCE(ad->cur_wtime) - p->cur_wtime, 1)),
			READ_ONCE(ad->ctx),
			/* max allowed (mi_thermald / ROM caps), MHz */
			READ_ONCE(sg->policy->max) / 1000);
		WRITE_ONCE(ad->util_max, 0);
		p->n_dec = ad->n_dec;
		p->n_boost = ad->n_boost;
		p->util_sum = ad->util_sum;
		p->freq_sum = ad->freq_sum;
		p->cur_wsum = ad->cur_wsum;
		p->cur_wtime = ad->cur_wtime;
		p->n_sat = ad->n_sat;
		p->n_over = ad->n_over;
		p->n_hold = ad->n_knee_hold;
	}
	mutex_unlock(&haydn_trace_lock);
	pr_info("%s\n", line);
	queue_delayed_work(system_power_efficient_wq, &haydn_trace_work,
			   msecs_to_jiffies(HAYDN_TRACE_MS));
}

static void haydn_trace_attach(struct sugov_policy *sg_policy, bool on)
{
	static bool started;
	unsigned int cpu = sg_policy->policy->cpu;

	mutex_lock(&haydn_trace_lock);
	memset(&haydn_trace_prev[cpu], 0, sizeof(haydn_trace_prev[cpu]));
	WRITE_ONCE(haydn_trace_pol[cpu], on ? sg_policy : NULL);
	mutex_unlock(&haydn_trace_lock);
	if (on && !started) {
		started = true;
		queue_delayed_work(system_power_efficient_wq, &haydn_trace_work,
				   msecs_to_jiffies(HAYDN_TRACE_MS));
	}
}
#else
static inline void haydn_trace_attach(struct sugov_policy *sg_policy, bool on) {}
#endif

static int sugov_start(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy = policy->governor_data;
	void (*uu)(struct update_util_data *data, u64 time, unsigned int flags);
	unsigned int cpu;

	sugov_update_rate_limit_us_sync(sg_policy);
	sg_policy->last_freq_update_time	= 0;
	sg_policy->next_freq			= 0;
	sg_policy->work_in_progress		= false;
	sg_policy->limits_changed		= false;
	sg_policy->cached_raw_freq		= 0;
	haydn_ad_reset(&sg_policy->haydn);
	sg_policy->haydn_cl =
		cpumask_test_cpu(0, policy->related_cpus) ? HAYDN_LITTLE :
		arch_scale_cpu_capacity(policy->cpu) >= SCHED_CAPACITY_SCALE ?
		HAYDN_PRIME : HAYDN_BIG;
	haydn_trace_attach(sg_policy, true);

	sg_policy->need_freq_update = cpufreq_driver_test_flags(CPUFREQ_NEED_UPDATE_LIMITS);

	for_each_cpu(cpu, policy->cpus) {
		struct sugov_cpu *sg_cpu = &per_cpu(sugov_cpu, cpu);

		memset(sg_cpu, 0, sizeof(*sg_cpu));
		sg_cpu->cpu			= cpu;
		sg_cpu->sg_policy		= sg_policy;
	}

	if (policy_is_shared(policy))
		uu = sugov_update_shared;
	else if (policy->fast_switch_enabled && cpufreq_driver_has_adjust_perf())
		uu = sugov_update_single_perf;
	else
		uu = sugov_update_single_freq;

	for_each_cpu(cpu, policy->cpus) {
		struct sugov_cpu *sg_cpu = &per_cpu(sugov_cpu, cpu);

		cpufreq_add_update_util_hook(cpu, &sg_cpu->update_util, uu);
	}
	return 0;
}

static void sugov_stop(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy = policy->governor_data;
	unsigned int cpu;

	for_each_cpu(cpu, policy->cpus)
		cpufreq_remove_update_util_hook(cpu);

	synchronize_rcu();
	haydn_trace_attach(sg_policy, false);

	if (!policy->fast_switch_enabled) {
		irq_work_sync(&sg_policy->irq_work);
		kthread_cancel_work_sync(&sg_policy->work);
	}
}

static void sugov_limits(struct cpufreq_policy *policy)
{
	struct sugov_policy *sg_policy = policy->governor_data;

	if (!policy->fast_switch_enabled) {
		mutex_lock(&sg_policy->work_lock);
		cpufreq_policy_apply_limits(policy);
		mutex_unlock(&sg_policy->work_lock);
	}

	/*
	 * The limits_changed update below must take place before the updates
	 * of policy limits in cpufreq_set_policy() or a policy limits update
	 * might be missed, so use a memory barrier to ensure it.
	 *
	 * This pairs with the memory barrier in sugov_should_update_freq().
	 */
	smp_wmb();

	WRITE_ONCE(sg_policy->limits_changed, true);
}

struct cpufreq_governor schedutil_gov = {
	.name			= "schedutil",
	.owner			= THIS_MODULE,
	.flags			= CPUFREQ_GOV_DYNAMIC_SWITCHING,
	.init			= sugov_init,
	.exit			= sugov_exit,
	.start			= sugov_start,
	.stop			= sugov_stop,
	.limits			= sugov_limits,
};

#ifdef CONFIG_CPU_FREQ_DEFAULT_GOV_SCHEDUTIL
struct cpufreq_governor *cpufreq_default_governor(void)
{
	return &schedutil_gov;
}
#endif

cpufreq_governor_init(schedutil_gov);
