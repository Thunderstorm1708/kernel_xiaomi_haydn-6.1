vendor := $(srctree)/$(src)

ifneq "$(wildcard $(vendor)/qcom)" ""
	subdir-y += qcom
endif

# haydn: lahaina (SM8350) and the haydn board, see haydn/Makefile
ifneq "$(wildcard $(vendor)/haydn)" ""
	subdir-y += haydn
endif
