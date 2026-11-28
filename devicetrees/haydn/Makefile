# SPDX-License-Identifier: GPL-2.0
#
# haydn (Mi 11X Pro / Redmi K40 Pro+, SM8350 lahaina) device trees, carried
# over from the haydn 5.10 tree (arch/arm64/boot/dts/vendor/qcom there).
# Base SoC dtbs go into vendor_boot, the haydn overlay into dtbo.img.

dtb-$(CONFIG_ARCH_LAHAINA) += lahaina.dtb lahaina-v2.dtb lahaina-v2.1.dtb
dtb-$(CONFIG_ARCH_LAHAINA) += haydn-sm8350-overlay.dtbo

always-y	+= $(dtb-y)
clean-files	:= *.dtb *.dtbo
