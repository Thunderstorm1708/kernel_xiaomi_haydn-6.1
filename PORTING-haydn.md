# haydn (Mi 11X Pro / Redmi K40 Pro+, SM8350 "lahaina") on Linux 6.1

Porting log for the haydn 6.1 kernel. It records what was taken from where,
every change made to get lahaina running on 6.1 and why, how to build, and what
is still open, so that a person or an AI can follow the same path later.

The 5.10 port (`Thunderstorm1708/kernel_xiaomi_haydn-5.10`, branch `haydn-5.10`)
is the working reference: it boots and everything on haydn works there. Its own
`PORTING-haydn.md` (on `haydn-5.10-diag`) has the full 5.10 history.

## Base

| Part | Source |
| --- | --- |
| Kernel (Google `android14-6.1` + Qualcomm 6.1 platform drivers) | LineageOS `android_kernel_qcom_sm8650`, `lineage-22.2`, `1fdf3c8d14cf17b8e54c51b636e473270442210c` (6.1.182). This repo is a GitHub fork of it, with its full history. |
| `modules/` (Qualcomm 6.1 display, camera, graphics, audio, video, EVA, data, WLAN, BT, ...) | LineageOS `android_kernel_qcom_sm8650-modules`, `lineage-22.2`, `d42952388ea4d22227016ba29cda4b624e4cd2fa`, imported with `git subtree --squash` |
| `devicetrees/` (Qualcomm 6.1 device trees, reference) | LineageOS `android_kernel_qcom_sm8650-devicetrees`, `lineage-22.2`, `f9d5f3d0e7aeb0a498d7b150d4e03de290ab8ef5`, imported with `git subtree --squash` |
| `devicetrees/haydn/` (lahaina + haydn) | haydn 5.10 tree, `arch/arm64/boot/dts/vendor/qcom`: `lahaina{,-v2,-v2.1}.dts`, `haydn-sm8350-overlay.dts` and every file they include |
| Lahaina dt-bindings headers | haydn 5.10 tree `include/dt-bindings` (clocks, interconnect, ADC, ION, camera, audio) |

## Layout

One repo, laid out like Qualcomm's three 6.1 repos (it can be split into
three with `git subtree split` once 6.1 is stable):

```
(top level)          kernel: LineageOS sm8650 6.1 + the lahaina core
modules/             qcom/opensource/... (Qualcomm 6.1 drivers) + haydn techpacks and Xiaomi drivers
devicetrees/qcom/    Qualcomm 6.1 trees (reference, untouched)
devicetrees/haydn/   lahaina + haydn trees (built when ARCH_LAHAINA=y)
arch/arm64/configs/vendor/lahaina_GKI.config   lahaina vendor config
.github/workflows/build.yml                    CI
```

`arch/arm64/boot/dts/vendor` points at `devicetrees/` (upstream it points at
a separate `sm8650-devicetrees` checkout).

Updates: kernel `git merge` from LineageOS `lineage-22.2` (shared history);
`modules/` and `devicetrees/` with `git subtree pull --squash` from their repos.
The `lineage-22.2` branch of this repo is left untouched as the upstream copy.

## Branches and rules

* `haydn-6.1`: main. Code only goes here after it is confirmed on the phone.
  No notes-only commits: a notes change goes into the same commit as the fix.
* `haydn-6.1-diag`: test builds, debug options, and the running notes.
* Commits are authored and committed as `Thunderstorm1708
  <Thunderstorm1708@users.noreply.github.com>`, without co-author lines.

## Build

```
export ARCH=arm64 LLVM=1 LLVM_IAS=1
make O=out gki_defconfig vendor/lahaina_GKI.config
make O=out -j$(nproc) Image modules dtbs
```

CI (GitHub Actions, clang 18 + ccache) builds the same on every push to
`haydn-6.1` and `haydn-6.1-diag` and uploads Image, the lahaina dtb, the
haydn overlay and the config. The AnyKernel3 zip is added once something can
boot.

## Bring-up plan

1. Base, layout, configs, CI (done: this commit set).
2. Lahaina core from msm-5.10: GCC, CAMCC, DISPCC, GPUCC, VIDEOCC clocks,
   pinctrl-lahaina, interconnect (lahaina, epss-l3), RPMh/AOP bits, GDSC,
   SMMU, the UFS PHY (`phy-qcom-ufs-qmp-v4-lahaina.c` is already in 6.1).
   Goal: boots to an on-screen kernel log (diag).
3. Display (SDE/DSI panel) and touch, UFS. Goal: lock screen.
4. Radios: remoteprocs, IPA, modem, WLAN (cnss), Bluetooth.
5. Media: GPU (kgsl), audio, camera, video, CVP.
6. Power: suspend, idle, battery.

## Lessons from 5.10 to carry over

Each of these was a real bug on 5.10; check the 6.1 code for the same thing.

| 5.10 fix (commit on `haydn-5.10`) | What to check on 6.1 |
| --- | --- |
| `irqchip/gic-v3, genirq: resend IRQs in software as in msm-5.4` (`98a62ff7f`) | `gic_retrigger()` sets `GICD_ISPENDR`; on haydn that hangs the SoC after resume (screen-off restarts). Same code in 6.1. |
| `pinctrl-msm, qcom-pdc: do not enable disabled wake IRQs on suspend` (`580ab3361`), `pinctrl-msm: clear latched GPIO IRQ state before enabling` (`a335e9e9c`) | 5.4 behaviour for TLMM/PDC wake IRQs. |
| `haydn: drop the GENI serial console and early console` | `SERIAL_MSM_GENI_CONSOLE` selects the early console; the DT `earlycon` then stays registered and every KERN_ERR line is polled out at 115200 baud (lag, slow wake, slow boot). |
| `msm_geni_serial: accept the msm-5.4 TIOCPMGET/PUT/ACT ioctl numbers` | The 5.4-era vendor BT HAL uses 0x544D-0x544F; without them BT init stalls at the baud switch. |
| `msm: camera: icp: reject negative AXI path index` | CamX sends `path_data_type` 0 for IPE; `- IPE_START_OFFSET` is negative. UBSAN bounds trap on GKI. |
| `haydn_GKI: build the CVP driver`, `msm_cvp: build on 5.10` | CamX face detection opens a CVP session on every camera start. |
| `devfreq: enable the msm-5.4 CPU-L3/LLCC/DDR scaling governors` | mem_latency, compute and bw_hwmon for the lahaina devfreq nodes. |

## Status

| Build | Result | Notes |
| --- | --- | --- |
| #4-#8 (diag) | build OK | base, layout, lahaina DT; stage-2 core pieces below |
| #34 (diag, 9b7ef2e54) | build + zip OK | first full build with haydn_GKI: 390 modules (62M) in vendor_boot, every recovery first-stage module present |

### Stage 3: device drivers and techpacks (diag, built, not booted yet)

All from haydn 5.10, each as an unchanged import commit plus a 6.1 port
commit. Vendor UAPI kept at the 5.4/5.10 layout everywhere (the haydn
vendor HALs are built against it).

| Part | Where | 6.1 notes |
| --- | --- | --- |
| Display | modules/.../display-drivers (6.1, lahaina SDE) | Xiaomi mi_disp, doze/FOD, DSI drive strength, 5.4 SDE UAPI layout, QoS LUT DT |
| Audio | techpack/audio (APR) + AUDIO_QGKI ASoC | SSR via remoteproc notifier + qcom_ssr_last_event() |
| Video | techpack/video (msm_vidc, iris2) | vpu20_4v loaded by mdt + PAS 9 (no PIL) |
| Camera | techpack/camera (Spectra) | ICP IOVA discard hole cut out of qcom,iommu-dma-addr-pool; binds to synx |
| IPA/rmnet | techpack/dataipa (+ ipa_fmwk), datarmnet, datarmnet-ext | modules; ipa_fws by mdt + PAS 0xf; mpss SSR notifier; ipa_usb as the 6.1 f_gsi ipa_usb_ops; 5.10 msm_ipa.h (6.1 dataipa ioctl numbers differ) |
| CVP, synx | drivers/media/platform/msm/{cvp,synx} | evass by the driver's own mdt + PAS 26 path |
| WLAN | drivers/staging/qcacld-3.0 (+ host-cmn, fw-api) | cfg80211 link_id wrappers, per-link roam/connect/chandef, link_sta_params |
| NFC | drivers/nfc/qti (SN1xx, /dev/nq-nci) | module |

Config: USB_BAM, MSM_HSUSB_PHY, POWER_RESET_MSM, CNSS_UTILS, CNSS_QMI_SVC
are modules (their providers are modules on 6.1; built in they broke the
vmlinux link or were never linked). The PIL nodes qcom,venus, qcom,evass,
qcom,ipa_fws are disabled; their drivers load the images themselves.

### Stage 2 done (diag, compile + DT checked, not booted yet)

- Clocks GCC/CAMCC/DISPCC/GPUCC/VIDEOCC/DEBUGCC, clk-rpmh lahaina, pinctrl-lahaina.
- Interconnect lahaina + epss-l3 on the 6.1 helpers; LLCC lahaina slices.
- PDC (`qcom,pdc`), AOP QMP (`qcom,aoss-qmp`, `qmp_aop` kept as a mbox shim
  for GPU, qoslat devfreq and IPA).
- QUPv3: engines moved under their `qcom,geni-se-qup` wrappers.
- Remoteprocs ADSP/CDSP/SLPI/MPSS (`qcom,lahaina-*-pas`, boot on probe) and
  SPSS (`qcom,lahaina-spss-pas`, booted by spcom); GLINK edges inside them.
- ION from haydn 5.10 (the DMA-BUF heaps conversion was reverted: the vendor uses libion).
- Sleep stats -> one `qcom,rpmh-stats-v3` node; sys-pm-vx lahaina table.
- cpufreq `qcom,cpufreq-epss`, `qcom,skip-enable-check` honoured.
- PMIC/regulator/GDSC compatibles checked; enabled qpnp-power-on, PBS,
  ADC5, ADC TM5, REFGEN.

### Full 5.10 bring-up file cross-check

Every section of the 5.10 `PORTING-haydn.md` (diag) checked against 6.1.
"DT" = the fix is in the haydn DT that 6.1 inherited from 5.10.

| 5.10 item | 6.1 state |
| --- | --- |
| RPMh `FAST_PATH_TCS` in tcs-config | DT has it; 6.1 also needs the drv@N/channel@0 layout: converted |
| IOMMU `qcom,iommu-dma` node, `qcom,handoff-smrs` for splash | DT. SMMU reviewed against 6.1 arm-smmu: TBUs needed `qcom,iova-width` (added); old-style TBUs, actlr, handoff, power votes and client props parse as on 5.10. kgsl_smmu stays without `qcom,adreno-smmu` as on 5.10 (revisit if the 6.1 KGSL is used) |
| QUPv3 interconnect paths | converted to the 6.1 child layout |
| cnss `qcom,wlan`; first-stage modules.load failures are fatal | DT; check every first-stage module probes |
| GLINK smem start | 6.1 remoteproc subdevs start the edges |
| PIL/SSR, cdsp-loader/sensors_ssc 5.4 versions | 6.1 remoteprocs; cdsp/adsp loaders get `qcom,rproc-handle`; no 6.1 `boot_slpi` (SLPI boots on probe) |
| SPSS generic IRQ during resume | `qcom_spss.c` IRQ handling to check before power stage |
| ION: lahaina gralloc/qseecom/keymaster use libion | ported from haydn 5.10 (core built in, heaps as modules; iosys_map vmap, named shrinker, ghd_rm_get_vmid, hyp_assign_phys back); DT back on `qcom,msm-ion` |
| qseecom ION SHM bridge, mem-buf exclusive owner | ported; securemsm-kernel builds native qseecom for lahaina (not the smcinvoke compat stub). qseecom.c compiles; the modules/ tree is not in CI yet |
| DMA_ATTR bit 15 clash | fix carried in msm_ion_dma_buf.c (6.1 defines LLC_NWA as 0, kept for the 5.10 techpacks) |
| qseecom regions | DT |
| dwc3-msm-ops kretprobe, xhci-plat sysdev, ucsi GET_PDOS, connector node, role switch | USB stage (connector/role DT present) |
| Focaltech DRM notifier | touch stage |
| Display: vblank hooks, splash no-map, fill_modes, one-to-one map, TE IRQ, GEM free | display stage |
| GPU: zap-shader region, kgsl list copy, cache range op, kgsl_smmu non-coherent | DT (zap, delete dma-coherent); code at GPU stage |
| Diag fbcon resume cost, `pm_vt_switch` with CONFIG_ANDROID | diag config / power stage |
| Bluetooth: wrap2 s4 clock table + VDD, TIOCPM numbers, console off | clocks copied from 5.10 (table fix in); serial ioctls at radio stage |
| Audio QGKI soc-pcm/hostless/routing stubs, us_prox, pcm_native | audio stage (5.10 techpack) |
| fastrpc slpi sensors PDR | DT |
| Camera regulator voltage votes, ICP path index, CVP | camera stage |
| devfreq memlat/compute/bw_hwmon, memlat hotplug returns 0 | power stage |
| Power key debounce | DT |
| thermal_pm_notify synchronous reads | power stage |
| walt_suspend ktime | power stage |
| libperfmgr/schedutil nodes | power stage |
| GIC resend, PDC wake, TLMM latched IRQ | power stage (see table above) |
| PDC, TSENS, HWKM v1 for FBE | done: PDC; THERMAL_TSENS_LEGACY and QTI_HW_KEY_MANAGER_V1 on (both drivers already in this tree); 5.10 invalidate-key-before-init fix to check |
| ramoops, warm reset, logdump x2, bootlog | DT ramoops; bootlog with the diag config |

### First boot test (diag)

- `vendor/haydn_diag.config`: simplefb on the XBL splash buffer + fbcon
  (TER16x32), `panic_timeout=0`, bootlog to logdump, DPM watchdog,
  `loglevel=7 printk.devkmsg=on clk_ignore_unused pd_ignore_unused`.
- bootlog ported from 5.10 diag (with the deferred-probe dump before /init
  and the probe trace after it). Read: `dd if=/dev/block/by-name/logdump
  bs=1M count=16 | tr -d '\0'` (check both logdump partitions).
- CI builds the AnyKernel3 zip as on 5.10: Image, dtb, dtbo.img, every module
  in vendor_boot with modules.load in build order.
- logcap (logcat crash/error lines and init/zygote/SurfaceFlinger/... tags
  mirrored into dmesg, so on screen and in logdump) as on 5.10 diag.
- DRM fbdev emulation off (as on 5.10): the console stays on simplefb; the
  log is on screen until msm_drm takes over scanout.
- All haydn device drivers and techpacks are in (table above).
- First stage init stops on the first module that fails to load; the
  on-screen log and logdump show which one.

### Still open for stage 2-3

- `qcom,adc-tm7` nodes -> 6.1 `qcom-spmi-adc-tm5` binding; `qcom,qpnp-revid`.
- `qcom,cpu-isolate` under cpufreq_hw (thermal).
- trustedvm PIL node (no lahaina use expected).
- First boot: check every first-stage module probes (on-screen log /
  logdump), then remoteproc + firmware loads (venus, evass, ipa_fws).
