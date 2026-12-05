#!/bin/bash
# Build (and optionally install) the out-of-tree vendor modules haydn uses
# from modules/qcom/opensource, in dependency order, against the kernel
# built in $O (default: out).
#   scripts/haydn/ext_modules.sh build            # make modules
#   scripts/haydn/ext_modules.sh install <path>   # modules_install to <path>
# Make flags come from the environment (ARCH, LLVM, CC, ...).
set -e
K=$(cd "$(dirname "$0")/../.." && pwd)
O=${O:-out}
M=$K/modules/qcom/opensource
action=${1:-build}
inst=$2

# name | dir | extra make arguments | KCFLAGS
# (trace headers default to the Qualcomm kernel_platform/sm8650-modules
# layout; point them at this tree)
LIST=(
  "kgsl|$M/graphics-kernel|KGSL_PATH=$M/graphics-kernel KERNEL_SRC=$K CONFIG_QCOM_KGSL=m|"
  "securemsm|$M/securemsm-kernel|SSG_MODULE_ROOT=$M/securemsm-kernel|-DSMCINVOKE_TRACE_INCLUDE_PATH=$M/securemsm-kernel/smcinvoke/compat"
  "dsp|$M/dsp-kernel|DSP_ROOT=$M/dsp-kernel|-DDSP_TRACE_INCLUDE_PATH=$M/dsp-kernel/dsp"
  "spu|$M/spu-kernel|SPU_ROOT=$M/spu-kernel CONFIG_MSM_SPCOM=m CONFIG_MSM_SPSS_UTILS=m|"
  "ext_display|$M/mm-drivers/msm_ext_display|MSM_EXT_DISPLAY_ROOT=$M/mm-drivers/|"
  "display|$M/display-drivers|DISPLAY_ROOT=$M/display-drivers CONFIG_DRM_MSM=y|"
  "fm_rtc6226|$M/bt-kernel/rtc6226|BT_ROOT=$M/bt-kernel CONFIG_I2C_RTC6226_QCA=m|"
)

# USE_CCACHE=1: build with ccache clang like the kernel build in CI
cc=()
[ -n "$USE_CCACHE" ] && cc=(CC="ccache clang" HOSTCC="ccache clang")

extra=""
for e in "${LIST[@]}"; do
  IFS='|' read -r name dir args kcflags <<< "$e"
  echo "=== $name ($dir)"
  if [ "$action" = install ]; then
    make -C "$K" O="$O" "${cc[@]}" M="$dir" $args KBUILD_EXTRA_SYMBOLS="$extra" \
      INSTALL_MOD_PATH="$inst" INSTALL_MOD_STRIP=1 INSTALL_MOD_DIR=extra/$name \
      DEPMOD=true modules_install
  else
    make -C "$K" O="$O" "${cc[@]}" M="$dir" $args KBUILD_EXTRA_SYMBOLS="$extra" \
      KCFLAGS="$KCFLAGS $kcflags" -j"$(nproc --all)" modules
  fi
  extra="$extra $dir/Module.symvers"
done
