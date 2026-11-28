vendor := $(srctree)/$(src)

# haydn: the Qualcomm 6.1 trees in qcom/ are kept as a reference only; their
# module overlays need headers from the module repos, so skip them for lahaina
ifneq ($(CONFIG_ARCH_LAHAINA),y)
ifneq "$(wildcard $(vendor)/qcom)" ""
	subdir-y += qcom
endif
endif

# haydn: lahaina (SM8350) and the haydn board, see haydn/Makefile
ifneq "$(wildcard $(vendor)/haydn)" ""
	subdir-y += haydn
endif
