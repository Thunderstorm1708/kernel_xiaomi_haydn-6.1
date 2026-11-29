// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2016, 2020 The Linux Foundation. All rights reserved.
 *
 * haydn 6.1: the msm-5.4 subsystem notifier is gone; use the remoteproc
 * qcom SSR notifier (qcom_common) with the lahaina SSR names.
 */

#include <linux/module.h>
#include <linux/remoteproc.h>
#include <linux/remoteproc/qcom_rproc.h>
#include "audio_ssr.h"

static const char * const audio_ssr_domains[AUDIO_SSR_DOMAIN_MAX] = {
	[AUDIO_SSR_DOMAIN_ADSP] = "lpass",
	[AUDIO_SSR_DOMAIN_MODEM] = "mpss",
};

/**
 * audio_ssr_register -
 *        register to SSR framework
 *
 * @domain_id: Domain ID to register with
 * @nb: notifier block
 *
 * Returns handle pointer on success or error PTR on failure
 */
void *audio_ssr_register(int domain_id, struct notifier_block *nb)
{
	if ((domain_id < 0) ||
	    (domain_id >= AUDIO_SSR_DOMAIN_MAX)) {
		pr_err("%s: Invalid service ID %d\n", __func__, domain_id);
		return ERR_PTR(-EINVAL);
	}

	return qcom_register_ssr_notifier(audio_ssr_domains[domain_id], nb);
}
EXPORT_SYMBOL(audio_ssr_register);

/**
 * audio_ssr_deregister -
 *        Deregister handle from SSR framework
 *
 * @handle: SSR handle
 * @nb: notifier block
 *
 * Returns 0 on success or error on failure
 */
int audio_ssr_deregister(void *handle, struct notifier_block *nb)
{
	return qcom_unregister_ssr_notifier(handle, nb);
}
EXPORT_SYMBOL(audio_ssr_deregister);

/**
 * audio_ssr_is_up -
 *        whether the domain's remoteproc is already running
 *
 * @domain_id: Domain ID
 *
 * The lahaina remoteprocs auto boot, possibly before the audio modules
 * load, so the AFTER_POWERUP notification may already have been sent.
 */
bool audio_ssr_is_up(int domain_id)
{
	if ((domain_id < 0) ||
	    (domain_id >= AUDIO_SSR_DOMAIN_MAX))
		return false;

	return qcom_ssr_last_event(audio_ssr_domains[domain_id]) ==
		QCOM_SSR_AFTER_POWERUP;
}
EXPORT_SYMBOL(audio_ssr_is_up);

/**
 * audio_ssr_send_nmi -
 *        msm-5.4 SSR NMI hook; nothing to do with remoteproc
 *
 * @ssr_cb_data: SSR callback data
 */
void audio_ssr_send_nmi(void *ssr_cb_data)
{
}
EXPORT_SYMBOL(audio_ssr_send_nmi);
