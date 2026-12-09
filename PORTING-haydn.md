# haydn (Mi 11X Pro / Redmi K40 Pro+, SM8350 "lahaina") on Linux 6.1

Branch `haydn-6.1` (main) and `haydn-6.1-diag` (main + on-screen boot log,
logdump boot log and debug options, see [Debugging](#debugging)).

This file is the porting log for this tree. It records what was taken from
where, every change made to get lahaina running on 6.1 and why, how to build,
flash and debug, and what is still open, so that a person or an AI picking
this up later (or porting haydn/lahaina to another kernel version) can follow
the same path without rediscovering it. Update it together with each change.

The 5.10 port (`Thunderstorm1708/kernel_xiaomi_haydn-5.10`) was the working
reference for every haydn driver; its `PORTING-haydn.md` (on
`haydn-5.10-diag`) has the 5.10 history. Most haydn fixes below are carried
over from there; the 6.1-only problems are marked **6.1**.

## Contents

1. [Base](#base)
2. [Layout](#layout)
3. [Approach](#approach)
4. [Build](#build)
5. [Install: AnyKernel3 zip](#install-anykernel3-zip)
6. [Status](#status)
7. [Changes against 6.1](#changes-against-61)
8. [Debugging](#debugging)
9. [Boot test history](#boot-test-history)
10. [Known issues and TODO](#known-issues-and-todo)
11. [Porting to another kernel: checklist](#porting-to-another-kernel-checklist)
12. [Branches and rules](#branches-and-rules)

## Base

| Part | Source |
| --- | --- |
| Kernel (Google `android14-6.1` + Qualcomm 6.1 platform drivers) | LineageOS `android_kernel_qcom_sm8650`, `lineage-22.2`, `1fdf3c8d14cf17b8e54c51b636e473270442210c` (6.1.182). This repo is a GitHub fork of it, with its full history; branch `lineage-22.2` is the untouched upstream copy. |
| `modules/` (Qualcomm 6.1 display, graphics, DSP, securemsm, ...) | LineageOS `android_kernel_qcom_sm8650-modules`, `lineage-22.2`, `d42952388ea4d22227016ba29cda4b624e4cd2fa`, `git subtree --squash` |
| `devicetrees/` (Qualcomm 6.1 device trees, reference) | LineageOS `android_kernel_qcom_sm8650-devicetrees`, `lineage-22.2`, `f9d5f3d0e7aeb0a498d7b150d4e03de290ab8ef5`, `git subtree --squash` |
| `devicetrees/haydn/` (lahaina + haydn) | haydn 5.10 tree, `arch/arm64/boot/dts/vendor/qcom`: `lahaina{,-v2,-v2.1}.dts`, `haydn-sm8350-overlay.dts` and every file they include |
| Lahaina SoC drivers (clocks, TLMM, interconnect, LLCC, RPMh clocks) | msm-5.10 (haydn 5.10 tree), ported to the 6.1 helpers |
| `techpack/` audio, video, camera, dataipa, datarmnet, datarmnet-ext | haydn 5.10 tree (the msm-5.4-era techpacks the vendor HALs are built against), ported to 6.1 |
| WLAN (`drivers/staging/qcacld-3.0`, `qca-wifi-host-cmn`, `fw-api`), cnss2, NFC, CVP, synx, ION | haydn 5.10 tree, ported to 6.1 |
| Xiaomi drivers (touch, fingerprint, hwid, IR, battery charger, thermal, mi_disp) | haydn 5.10 tree |

The vendor userspace is the haydn msm-5.4 one (5.4 HALs, 5.4 sepolicy).
Every UAPI the HALs use is kept at the 5.4/5.10 layout.

## Layout

```
(top level)          kernel: LineageOS sm8650 6.1 + the lahaina core
modules/             qcom/opensource/... (Qualcomm 6.1 display, graphics, DSP, securemsm)
techpack/            haydn 5.10 techpacks: audio, video, camera, dataipa, datarmnet(-ext)
devicetrees/qcom/    Qualcomm 6.1 trees (reference, untouched, not built)
devicetrees/haydn/   lahaina + haydn trees (built when ARCH_LAHAINA=y)
arch/arm64/configs/vendor/lahaina_GKI.config   lahaina platform config
arch/arm64/configs/vendor/haydn_GKI.config     haydn device config + kernel command line
scripts/haydn/ext_modules.sh                   builds/installs the modules/ and techpack/ modules
.github/workflows/build.yml                    CI: Image, dtb, dtbo, modules, AnyKernel3 zip
```

`arch/arm64/boot/dts/vendor` points at `devicetrees/`. Updates: kernel
`git merge` from LineageOS `lineage-22.2` (shared history); `modules/` and
`devicetrees/` with `git subtree pull --squash`.

## Approach

* Start from a current Qualcomm 6.1 tree (sm8650) instead of forward-porting
  msm-5.10: the core, GKI and most Qualcomm drivers are already 6.1.
* Add the lahaina SoC pieces 6.1 does not have from msm-5.10, ported to the
  6.1 frameworks (clk-rcg/alpha-pll helpers, icc-rpmh, 6.1 remoteproc PAS
  instead of PIL/subsystem_restart).
* Convert the lahaina DT to the 6.1 bindings where a 6.1 driver replaced the
  5.x one (PDC, AOP QMP, QUPv3, remoteprocs, RSC, PCIe, SDE/DSI, ADC_TM,
  cpufreq-epss); keep the rest as on 5.10.
* Bring every haydn driver and techpack over from the working 5.10 tree as an
  unchanged import plus a 6.1 port, so the 5.4 vendor HALs keep working.
* Everything is built as modules loaded from the vendor_boot ramdisk in first
  stage (the haydn ROMs ship a monolithic 5.4 kernel without modules).
* Debug on the diag branch (on-screen kernel log + logdump), fix on main.

## Build

```
export ARCH=arm64 LLVM=1 LLVM_IAS=1
make O=out gki_defconfig vendor/lahaina_GKI.config vendor/haydn_GKI.config
make O=out -j$(nproc) Image modules dtbs
O=out scripts/haydn/ext_modules.sh build
```

clang 18. CI (`.github/workflows/build.yml`, GitHub Actions + ccache) runs on
every push to `haydn-6.1` and `haydn-6.1-diag` and on manual dispatch. It
uploads the AnyKernel3 zip and a `dist/` artifact (Image, dtb, dtbo.img,
config, vendor modules, error summary). The diag branch adds
`vendor/haydn_diag.config`.

Kernel command line (`CONFIG_CMDLINE` in `haydn_GKI.config`, appended to the
bootloader's):

```
stack_depot_disable=on kasan.stacktrace=off kvm-arm.mode=protected
cgroup_disable=pressure cgroup.memory=nokmem loglevel=4 clk_ignore_unused
pd_ignore_unused arm-smmu.disable_bypass=0 bootconfig deferred_probe_timeout=30
```

* `clk_ignore_unused pd_ignore_unused`: every 6.1 test build ran with them;
  some 5.4-era vendor modules do not vote all the clocks/GDSCs they use.
* `deferred_probe_timeout=30`: 6.1 drops fw_devlink waits 10 s after
  late_initcall (5.10 never did). When first stage loading ran past that,
  sync_state turned clocks and interconnects off before their consumers
  loaded.

## Install: AnyKernel3 zip

AnyKernel3 is cloned at build time (osm0sis/AnyKernel3, pinned to `41f04bd`).

| Content | Goes to |
| --- | --- |
| `Image` | `boot` (kernel replaced, ramdisk kept) |
| `dtbo.img` | `dtbo` |
| `dtb` (lahaina, v2, v2.1) | `vendor_boot` dtb |
| `vendor_modules/` (all `.ko`, `modules.load`, `modules.load.recovery`, `modules.dep`, `modules.alias`, `modules.softdep`) | `vendor_boot` ramdisk `lib/modules` (replaced) |

* Device check: `haydn`, `haydnin`, `haydnpro`.
* `modules.load` is the kernel build order with `qrtr.ko` first and
  `wlan.ko` last (see [First stage modules](#first-stage-modules)).
* haydn has **no recovery partition**: recovery boots with the kernel in
  `boot`, so a kernel that does not boot also breaks recovery. Keep the stock
  `boot`, `vendor_boot` and `dtbo` images of the installed ROM for fastboot.

## Status

Confirmed on the phone with the 6.1 test builds #100-#117:

| Area | State |
| --- | --- |
| Boot, display (120 Hz, doze/FOD), touch, fingerprint | works |
| GPU (KGSL A660) | works |
| Wi-Fi (QCA6490 over PCIe), hotspot | works (hotspot since #103) |
| Mobile data, calls (audio both ways, proximity), ringtone | works |
| Audio, Dolby, cs35l41 amps, ultrasound proximity | works |
| Sensors (SLPI) | works |
| Camera, video recording | works (CDSP up since #111) |
| Video playback (YouTube, hardware decoder) | works |
| CPU idle (LPM) | works (#98: 27 min without stalls) |
| CDSP, CVP | works (#111) |
| Deep sleep / idle drain, Wi-Fi on | works (#117: ~0.5 %/h overnight, system sleep in 93 % of suspended time over two days) |

## Changes against 6.1

### Lahaina SoC core

* Clocks GCC/CAMCC/DISPCC/GPUCC/VIDEOCC/DEBUGCC, RPMh clocks, TLMM,
  interconnect (lahaina NoCs + EPSS L3), LLCC slice table, sys_pm_vx: from
  msm-5.10 on the 6.1 helpers.
* **6.1** `clk: qcom: alpha-pll`: the `*_pll_configure()` helpers run before
  the clock is registered; with the display PLL left on by the bootloader the
  "already enabled" message called `clk_hw_get_name()` on a NULL core (oops
  in dispcc probe, #44). Use the init name until registration.
* **6.1** camcc `sleep_clk_src`: mux 0 is the 32 kHz sleep clock, so no safe
  config (the 19.2 MHz recalc failed the vdd vote).
* **6.1** debugcc: muxes registered with `devm_clk_register_debug_mux()`.
* **6.1** `gcc-lahaina`: the QUP wrapper core/core_2x clocks have no DT
  consumer, so 6.1 turned them off at gcc sync_state (~23 s); the next SE
  register access (touch SPI) hung the bus and froze the phone (#66-#69).
  Marked critical. `interconnect: lahaina`: the QUP BCMs are keepalive for
  the same reason (QUP1 BCM fell to 0 after sync_state).
* `cpufreq: qcom-hw`: honour `qcom,skip-enable-check`; DT as
  `qcom,cpufreq-epss`.
* `devfreq`: the msm-5.4 CPU-L3/LLCC/DDR memlat, compute and bw_hwmon
  governors and qoslat (from 5.10). **6.1** `devfreq_icc`: set the DDR-type
  OPP mask with `dev_pm_opp_set_supported_hw()` again (every DDR device
  failed -19).
* `cpuidle: qcom-lpm`: load cleanly when cpuidle is disabled (first stage
  insmod failure rebooted the phone with `cpuidle.off=1`).
* **6.1** `soc: qcom: crypto-qti-hwkm`: HWKM v1 is initialised with its clock
  on, from both the program_key and derive_raw_secret paths, as msm-5.10 did.
  Without it UFS reported "OCS error 9" (invalid crypto config), F2FS could
  not read the superblock and vold could not mount /data (#63).
* `secure_buffer`: `hyp_assign_phys()` back for the 5.4 users.

### Remoteprocs and the msm-5.4 subsystem interface

* ADSP/CDSP/SLPI/MPSS as 6.1 `qcom_q6v5_pas` remoteprocs
  (`qcom,lahaina-*-pas`, values from the msm-5.10 pil-tz nodes, boot on
  probe, except the CDSP: the 5.4 vendor init starts it through
  `/sys/kernel/boot_cdsp/boot` (cdsp-loader) once its firmware partition is
  up, as on 5.4); SPSS as `qcom,lahaina-spss-pas`. `qcom_ssr_last_event()` added for
  the audio notifier. Recovery is on by default (the 5.4 userspace sets
  it through the msm-5.4 `restart_level` node, not remoteproc).
* `drivers/misc/haydn_bringup/subsys_compat.c` (`CONFIG_HAYDN_SUBSYS_COMPAT`),
  for the 5.4 vendor userspace:
  - `/sys/bus/msm_subsys/devices/subsysN/{name,state,...}`: libmdmdetect
    (RIL, netmgrd, data daemons) finds the modem there. The devices sit under
    the msm-5.4 platform paths (`soc/4080000.qcom,mss` subsys3,
    `17300000.qcom,lpass` subsys0, `5c00000.qcom,ssc` subsys4,
    `98900000.qcom,turing` subsys1), because the vendor sepolicy genfs labels
    only those paths (`vendor_sysfs_ssr`).
  - `/dev/subsys_<name>`: pm-service lists a peripheral only if it can open
    it ("PerMgrSrv: No such peripheral modem", QCRIL not registering, data
    calls failing with `OEM_DCFAILCAUSE_4`). The 5.4 open/release were power
    votes; remoteproc keeps the DSPs up, so they are no-ops.
  - `/sys/kernel/boot_slpi/boot` for the 5.4 sensors_ssc (SLPI boots on
    probe).
  - `restart_level` is writable: vendor init writes `related` to every
    subsystem and failed each write on a read-only attribute.
* `qcom_q6v5`: once a DSP is offline its watchdog IRQ is masked until the
  next start. A crashed DSP kept its watchdog line asserted and the IRQ
  storm froze the phone (#110).
* **6.1** `msm_cvp`: the 6.1 CDSP glink edge node is named `glink-edge`;
  accept it by its `qcom,glink-label`/`label` "cdsp" (CVP never probed, the
  camera HAL's CVP session timed out).

### IOMMU

* **6.1** `arm-smmu`: `iommu_device_register()` probes masters already on
  the bus before the SMMU is bound to its driver, so
  `arm_smmu_get_by_fwnode()` missed it and those masters silently got no
  group/domain (msm_vidc "no iommu domain", then an oops, #49/#50). Keep a
  table of registered SMMUs and look there first.
* `arm-smmu` handoff SMRs: also accept the msm-5.10 rule (the bootloader SMR
  covers the listed id); haydn lists exact ids while the bootloader programs
  masked SMRs, so the splash stream was never handed off.
* **6.1** `qcom-io-pgtable-arm`: ignore the LLC/outer-WBWA quirks on a
  coherent table walk (6.1 WARNed and failed the domain for every
  `qcom,iommu-pagetable = "LLC"` master, #54). The vidc context banks also
  lost their LLC page-table property in the DT.
* GPU SMMU: `dma-coherent` removed from `kgsl_smmu` in the base dtb (the 5.10
  `/delete-property/` lived in the overlay, which cannot delete base
  properties). Non-coherent GPU table walks are part of the 5.10 rendering
  fix.

### QUPv3, PCIe, USB, input

* DT: QUPv3 engines under their `qcom,geni-se-qup` wrappers, 6.1
  interconnect paths.
* **6.1** `spi-msm-geni`: `pm_runtime_get_sync()` could return 1 (already
  active) without `spi_geni_runtime_resume()` ever having run, so the SE
  clock/votes were off and the first register read hung the bus (#68).
  Track it and run the resume when needed.
* `msm_geni_serial`: accept the msm-5.4 TIOCPMGET/PUT/ACT numbers
  (0x544D-0x544F) used by the 5.4 Bluetooth HAL (from 5.10).
* **6.1** PCIe: `device_type = "pci"` (the 6.1 OF parser otherwise reads both
  RC ranges as invalid), 6.1 clock/reset/supply names (`gdsc-core-vdd`,
  `vreg-1p2`, per-clock frequencies). `pci-msm`: clear the RC pointer when
  probe fails (cnss2 used freed memory, oops #57).
* **6.1** PCIe0/WLAN use PCIe DRV in system suspend, as on 5.4: the ADSP
  keeps the link in L1ss while the SoC sleeps. The 6.1 `pci-msm` only sets
  up DRV from `qcom,drv-name = "lpass"`; the 5.4 `qcom,drv-supported` is
  only read by cnss2, so with just that one cnss2 waited for a DRV connect
  that never came and PCIe0 held XO in every suspend (no system sleep,
  ~2 %/h). Both properties are set now (log: "msm_pcie: RC0: DRV connected").
  The WLAN firmware does not support non-DRV (link down) suspend: it wakes
  the host with a page fault right after PERST (#116).
* USB from 5.10: dwc3-msm/xhci-plat host-mode fixes, UCSI skips GET_PDOS
  (the 5.4 ADSP charger firmware never answers it). `f_fs`: keep
  `functionfs_bind`/`ffs_closed` out of line (kretprobed by f_fs_ipc_log).
  snps-hs PHY: refgen warning only with a refgen supply.
* `qpnp-power-on`: 15.6 ms software debounce for the power key (it bounced
  into double/long presses), `pmic-wd-bark` IRQ optional.

### IRQ, power management, thermal

* From 5.10 (resume hangs): GIC/genirq resend edge IRQs in software as in
  msm-5.4 (setting `GICD_ISPENDR` hung the SoC after resume);
  qcom-pdc/pinctrl-msm do not enable wake IRQs the 5.4-era drivers disabled
  for suspend; clear a latched GPIO IRQ before enabling the line.
* PM: no VT switch around suspend (it cost 1-6 s per resume; 6.1 has no
  `CONFIG_ANDROID`).
* `thermal core`: re-evaluate zones asynchronously after suspend (from 5.10,
  4-7 s per resume); **6.1** treat `THERMAL_MAX_LIMIT` as the cooling
  device's max state (the lahaina maps failed to bind, -22); policy_engine
  on the 6.1 thermal OF API.
* **6.1** `mi_thermal_interface`: the power_supply notifier chain is atomic
  (RCU); reading the USB online state goes to the ADSP over glink and
  sleeps, stalling RCU grace periods. Read it from a work item.
* **6.1** schedutil `up_rate_limit_us`/`down_rate_limit_us` back (the
  Android tunables; 6.1 has only `rate_limit_us`). The msm-5.4 libperfmgr
  sets ramp-up and ramp-down separately on touch/scroll hints every 0.5 s
  and every write failed.
* **6.1** WALT: the power HAL tunables (`sched_busy_hyst_ns`,
  `sched_busy_hysteresis_enable_cpus`, `sched_min_task_util_for_boost`,
  `sched_min_task_util_for_colocation`) also under `/proc/sys/kernel`, the
  msm-5.4 paths libperfmgr writes (6.1 has them under `/proc/sys/walt`).
* **6.1** driver core: backport of the 6.4 fw_devlink sync_state timeout.
  A provider whose DT consumers never all bind (unused nodes) kept its
  boot-on clocks and votes forever; 30 s after the deferred probe timeout
  pending `sync_state()` calls are forced ("Timed out. Forcing
  sync_state()").
* **6.1** `epss-l3`: no `get_bw`, so the interconnect core started every
  CPU L3 node at INT_MAX until `icc_sync_state()` had run for all
  providers, which never happens on lahaina (the RPMh NoCs use their own
  sync_state): L3 stayed at its top frequency. Report 0 at boot.
* **6.1** perf: `find_get_context()` runs the LSM perf_event{cpu} check for
  kernel counters too (5.5+); the 5.4 sepolicy has no rule for it and the
  memlat governors failed to create their counters. Skip it for kernel
  owned events.
* Config: power-efficient workqueues by default, `NR_CPUS=8`, no
  `clk_ignore_unused`/`pd_ignore_unused` (never used on 5.4).
* Touch: the focaltech driver holds a 100 us CPU latency QoS request from
  the touch IRQ until 200 ms after the last report, so cores in deep idle
  do not add up to ~1 ms per touch event (no frequency boost).
* **6.1** `lib/sbitmap`: the swap_lock backport found its locks with
  `sb->map_nr`, which `sbitmap_resize()` lowers (kyber), so lookups landed
  inside the word array: a corrupt spinlock and a panic in kyber_timer_fn
  after unlock (#91). Use the allocated word count (`map_nr_alloc`).

### ION, qseecom, mem-buf

* ION (msm-5.4 core and heaps) from haydn 5.10: the vendor gralloc, qseecom
  and keymaster use libion. Lazy mapping for ION buffers. DT back on
  `qcom,msm-ion`.
* qseecom: native lahaina qseecom in securemsm-kernel, ION SHM bridge.
* **6.1** mem-buf: `qcom,vmid` (HLOS = 3) in the DT; built without the Gunyah
  core.
* **6.1** ION buffers have no mem_buf VM permissions: display and fastrpc
  import them as plain HLOS buffers instead of failing (every SurfaceFlinger
  import failed with "get vmid list failure -22", #75).

### Display (`modules/.../display-drivers`)

* msm_drm built for lahaina with the LineageOS lahaina fixes, haydn DSI PHY
  drive strength/LP11/RSC timing, Xiaomi mi_disp events and class, doze, FOD
  HBM, brightness mapping, the 5.4 SDE UAPI layout, and the 5.10 display
  fixes. DT converted to the 6.1 SDE/DSI bindings and QoS LUT layout.
* **6.1** UBWC: 6.1 compares `qcom,sde-ubwc-version` with
  `SDE_HW_UBWC_VER()` (major in bits 31:28); the 5.x value 0x400 matched
  nothing and every frame was garbled in tiles (#77).
* **6.1** splash: never return the no-map splash carve-out to the buddy
  allocator (pages without a linear mapping were handed out: paging-request
  oops after unlock, #80).

### GPU (`modules/.../graphics-kernel`)

* Lahaina A660 config with the haydn 5.10 KGSL fixes: a660v2 BCL as on 5.4,
  cache range ops cover every page of an unaligned range, command lists
  copied like msm-5.4 (the 5.4 Adreno driver passes larger elements), the
  noisy access-check message at debug level.
* I/O coherency off by default (`msm_kgsl.gpu_iocoherent=0`, from 5.10): the
  GPU read stale data (garbled boot animation, #76).
* `gpu_ifpc` / `gpu_preempt` switches (on by default as on 5.4/5.10; the
  diag builds turn them off).

### Audio (`techpack/audio`, ALSA/ASoC core)

* The lahaina APR audio techpack from haydn 5.10, with the msm-5.4
  (AUDIO_QGKI) ASoC extensions it needs; SSR through the remoteproc notifier.
  Xiaomi MIUS ultrasound proximity.
* **6.1** ASoC inverted the DAI naming default: `legacy_dai_naming` on every
  component driver (every msm-dai-q6 port failed to register).
* **6.1** cs35l41 amps: `i2c0 = &qupv3_se8_i2c` alias so they register as
  `cs35l41.0-0040/41`, the names the dailinks expect (the sound card stayed
  deferred).
* **6.1** soc-pcm: do not force a BE nonatomic when a nonatomic FE uses it.
  After that, atomic FEs (VoiceMMode1) were refused and voice calls had no
  audio; making all links nonatomic instead froze the phone as soon as media
  played (q6asm_callback calls `snd_pcm_period_elapsed()` with IRQs off, which
  then takes the stream mutex, #87/#88). msm-5.10 never forced it.
* **6.1** do not call the msm `delay_blk` hook from `.pointer`: it sends an
  APR command and sleeps under the PCM stream spinlock ("scheduling while
  atomic" on every sync_ptr, then glink timeouts and a frozen system, #90).

### Video (`techpack/video`, msm_vidc)

* The haydn 5.10 msm_vidc (iris2) on 6.1; firmware loaded by mdt + PAS 9;
  DT IRQs with `platform_get_irq()` (6.1 no longer copies them into the
  resources; same for CVP, camera, IPA). Context bank probe fails cleanly
  without an IOMMU domain.
* **6.1** v4l2 compat: copy `v4l2_plane.reserved[]` for 32-bit callers.
  msm_vidc takes the dma-buf fd from `reserved[]`, so the 32-bit codec2 HAL
  queued fd 0 and the decoder hit SYS ERROR (YouTube black screen).
* **6.1** release buffer references (RBR): a decoder output buffer requeued
  while still read-only is mapped again. msm-5.4 `DMA_ATTR_DELAYED_UNMAP`
  returned the same IOVA, so the RBR handler found it by device address; on
  6.1 the new mapping has a new IOVA, the lookup missed and the buffer leaked
  until the decoder starved (YouTube freezes, #98/#99). When the address
  lookup misses, find the held buffer by its dma_buf.
* Decode batching off (it held client output buffers back on top of the RBR
  holds; kept off as on the tested build).

### Camera, CVP, synx

* Spectra techpack from haydn 5.10 (ICP IOVA discard hole cut out of
  `qcom,iommu-dma-addr-pool`, binds to synx), msm_cvp and global synx
  (CamX opens a CVP session on every camera start).

### Data (IPA, rmnet) and WLAN

* dataipa (+ ipa_fmwk), datarmnet, datarmnet-ext from haydn 5.10; ipa_fws by
  mdt + PAS 0xf; 5.10 `msm_ipa.h` (the 6.1 dataipa ioctl numbers differ).
* cnss2 (QCA6490 over PCIe), qcacld-3.0 with cfg80211 per-link wrappers for
  6.1.
* WLAN suspend: link PM in system suspend through DRV (see PCIe). If DRV is
  not connected at suspend the link stays up for that suspend instead of
  aborting it. Runtime link suspend stays off
  (`cnss2.wlan_pcie_runtime_pm=0`): it cycled on every packet and crashed
  the firmware (MHI state 0x45 assert, scheduler watchdog bite, #112).
  **6.1** MHI: `mhi_pm_resume_force()` continues on a non-M3 state as
  upstream does, and cnss2 restarts WLAN if the MHI resume still fails
  (otherwise cnss stays in SUSPEND and every later system suspend aborts).
* qca-wifi-host-cmn: `unsafe_memcpy()` for the netlink log/PTT messages
  (6.1 FORTIFY field-spanning WARN at boot).
* **6.1** hotspot: since 5.12 cfg80211 calls `add/del_virtual_intf` with
  the wiphy mutex held, and its NETDEV_REGISTER/UNREGISTER notifier takes
  that mutex again for a wdev it did not register. qcacld registered the
  softAP netdev with plain `register_netdevice()`, deadlocking with the
  RTNL held: the hotspot never came up and every Wi-Fi/network call hung
  behind it. Register through `cfg80211_register_netdevice()` /
  `cfg80211_unregister_netdevice()` when called with the wiphy mutex held,
  as the 6.1 qcacld does.
* **6.1** since 5.15 the private netdev ioctls (`SIOCDEVPRIVATE`..+15) reach
  only `.ndo_siocdevprivate`. netmgrd configures rmnet_ipa0 with
  `RMNET_IOCTL_EXTENDED` (data formats, QMAP mux channels) and the Wi-Fi HAL
  sends driver commands to wlan0 the same way; both failed with
  -EOPNOTSUPP (every data call `OEM_DCFAILCAUSE_4`). Route them through
  `.ndo_siocdevprivate`.

### Xiaomi drivers

* Focaltech FT3658 touch (SPI, built-in firmware images), xiaomi_touch,
  fingerprint (Goodix, FPC), hwid, IR (ir-spi), the Xiaomi battery charger
  (`qti_battery_charger` + xiaomi extensions), `thermal_message` +
  `mi_thermal_interface`, the mi_disp notifier, NFC (QTI SNxxx), ultrasound
  proximity: from haydn 5.10.

### First stage modules

* `qrtr.ko` first in `modules.load`: 5.10 had QRTR built in; on 6.1 it is a
  module sorted after drivers/, and every QMI client (remoteproc sysmon,
  memshare, cooling devices) failed to create its socket.
* `wlan.ko` last (as on 5.10, loaded in first stage after cnss2).
* No GKI module protection (`MODULE_SIG_PROTECT` off): every module here is
  built and unsigned, so the GKI-owned exports (libarc4 first) were refused
  and first stage init rebooted (#43).
* CoreSight off: the phone reset while loading coresight-tmc (#45); it is
  debug-only.
* cliffs/volcano SoC drivers dropped from the config (modules only).

### Device tree side

`devicetrees/haydn/` is the 5.10 lahaina + haydn tree with: PDC, AOP QMP,
QUPv3, RSC (DRV/channel layout), remoteprocs, sleep stats + sys-pm-vx,
cpufreq-epss, ADC_TM, CPU pause/hotplug cooling, core hang detect +
`qcom,pmu`, PCIe, SDE/DSI, UBWC version and TBU IOVA widths in the 6.1
bindings; PMR735B disabled (haydn has none); `ddr_cdev` with the 6.1
property names; mem-buf VM id; splash carve-out `no-map`; CDSP disabled.

## Debugging

The `haydn-6.1-diag` branch is main plus:

* `vendor/haydn_diag.config`: kernel log on the bootloader splash buffer from
  `setup_arch` on (`earlycon=haydnfb keep_bootcon`, dropped after 40 s so the
  console does not draw with IRQs off for long), `loglevel=7`, panic stays on
  screen, DPM watchdog.
* bootlog: every boot's kernel log on the logdump partitions (two most recent
  boots alternate), with the deferred-probe dump before /init and a probe
  trace. Read it from recovery:
  ```
  dd if=/dev/block/sda24 bs=1M count=16 | tr -d '\0' > /sdcard/logA.txt
  dd if=/dev/block/sde59 bs=1M count=16 | tr -d '\0' > /sdcard/logB.txt
  ```
* logcap: logcat crash/error lines and selected tags mirrored into the
  kernel log, so they land in logdump.
* Per-driver traces where a boot died silently (SMMU, SPI, KGSL probe steps,
  module init names) and once-a-second msm_vidc buffer counters.

Fixes are found on diag, then committed to main without the diag code.

## Boot test history

| Build | Result | Cause / fix |
| --- | --- | --- |
| #43 | first stage init reboots | GKI module protection refused libarc4 → off |
| #44 | oops in dispcc probe | alpha-pll name before registration |
| #45 | reset loading coresight-tmc | CoreSight off |
| #49, #50 | panic in msm_vidc probe, no IOMMU domain | registered-SMMU lookup, vidc probe check |
| #51 | IPI stall at 13.5 s | on-screen console drawing with IRQs off (fb console dropped after 40 s later) |
| #53, #54 | qcom_lpm load failure; WARN loop on LLC page tables | cpuidle fix; LLC quirks ignored on coherent walks |
| #57, #61 | cnss2 oops; PCIe RCs never probe | pci-msm RC pointer; 6.1 PCIe supply names, `device_type` |
| #63 | /data not mounted (UFS OCS error 9) | HWKM v1 init with its clock on |
| #66-#69 | touch SPI freezes the phone | QUP wrapper clocks critical, QUP BCMs keepalive, SPI forced resume |
| #73 | reaches Android, no SurfaceFlinger | msm_drm back in first stage |
| #75 | nothing on the panel | ION buffers without mem_buf vmperm |
| #76, #77 | garbled boot animation / lock screen | GPU non-coherent, UBWC version encoding |
| #79 | boot animation freezes | CDSP firmware assert; CDSP disabled |
| #80 | home screen, oops after unlock | splash carve-out never freed |
| #81-#86 | no mobile data, no audio | msm_subsys compat, cs35l41 alias, SIOCDEVPRIVATE, v4l2 compat |
| #87-#91 | freezes at YouTube/ringtone/unlock | soc-pcm BE forcing, delay_blk, mi_thermal RCU, sbitmap locks |
| #98 | CPU idle on, stable 27 min; YouTube freezes | decode batching off |
| #99, #100 | YouTube plays | RBR lookup by dma_buf; everything above confirmed on #100 |
| #101 | smoother scrolling; hotspot hangs Wi-Fi | schedutil up/down rate limits, WALT kernel/ tunables, touch latency QoS |
| #103 | hotspot works | qcacld virtual interfaces registered through cfg80211 |
| #105, #106 | speakerphone cut-outs fixed | cs35l41 receiver amp names without the component prefix |
| #108-#111 | camera "can't connect"; freeze after boot | CDSP via cdsp-loader, CVP glink edge, q6v5 watchdog IRQ mask; perf LSM, sync_state backport |
| #112, #113 | Wi-Fi runtime suspend crash while streaming | runtime link suspend off |
| #114-#116 | still ~3 %/h idle | MHI forced resume; firmware page fault on link down |
| #117 | ~0.5 %/h idle with Wi-Fi on | PCIe DRV (`qcom,drv-name`), epss-l3 boot bandwidth |

## Known issues and TODO

* `wifi_therm` reads ~63 °C even with Wi-Fi off (bogus ADC channel/scaling).
* Flashlight QS tile turns grey once the torch is on (SystemUI:
  "FlashlightMapper: invalid Level data. level:0, max:500"; the HAL
  advertises torch strength up to the 500 mA torch current but reports
  level 0). Also on 5.10, not on 5.4; to compare with the 5.4 log.
* libperfmgr `cpu.uclamp` writes fail (percent vs raw values); not a kernel
  regression.
* KGSL warns once at boot in `kgsl_memdesc_init` (I/O coherency off on
  haydn); harmless.

## Porting to another kernel: checklist

Problems that came up on 6.1 and will come up again on a newer kernel:

1. Module protection/signing: unsigned vendor_boot modules and GKI exports.
2. fw_devlink + sync_state: boot-on clocks/BCMs without a DT consumer get
   turned off (QUP); `deferred_probe_timeout`.
3. Modules that used to be built in (qrtr): load order in `modules.load`.
4. Changed defaults (ASoC DAI naming, nonatomic BE forcing, platform IRQ
   resources, `ndo_siocdevprivate`, v4l2 compat fields).
5. DMA mapping attributes the 5.4 drivers relied on
   (`DMA_ATTR_DELAYED_UNMAP` same-IOVA behaviour).
6. Atomic notifier chains and spinlock contexts that 5.4 drivers sleep in
   (power_supply notifier, PCM `.pointer`).
7. 5.4 sysfs/dev nodes the vendor userspace and its sepolicy expect
   (msm_subsys, `/dev/subsys_*`).
8. DT bindings that changed under the same compatible (UBWC version, PCIe,
   SDE/DSI, RSC, PDC, QMP).

## Branches and rules

* `haydn-6.1`: main. Code only goes here after it is confirmed on the phone;
  no debug code.
* `haydn-6.1-diag`: test builds, debug options and diag traces.
* Commits are authored and committed as `Thunderstorm1708
  <Thunderstorm1708@users.noreply.github.com>`, without co-author lines.
