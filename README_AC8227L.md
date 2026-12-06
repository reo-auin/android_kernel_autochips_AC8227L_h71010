# AC8227L kernel source export

This directory is a source-only export of the latest actual container worktree at `/tmp/h71010-b53/src`, intended as the H7.10.10 source snapshot. The Git base is commit `3b0022b6254ea49b381c1066c5ab18e22b6204fb` (`Snapshot v2.3 source baseline for isolated v2.4`). The exported content is **not byte-for-byte identical to that commit**: it preserves the 44 modified tracked files and four untracked source files present in the container worktree, plus the documented one-line compile include fix below. Git/worktree metadata was intentionally omitted. `provenance/H7.10.10_TRACKED_FROM_HEAD.patch` captures the full tracked diff from HEAD; `provenance/H7.10.10_UNTRACKED_FILES.txt` and `H7.10.10_UNTRACKED_SOURCE_SHA256SUMS` inventory and pin the four untracked files. `provenance/H7.10.10_FROM_H7.10.9.patch` is the exact three-file clock-diagnostic candidate delta; `provenance/H7.10.10_EXPORT_COMPILE_FIX.patch` records the export-only header fix. The preceding candidate delta/report are retained under `provenance/H7.10.9_*`.

H7.10.10 adds probe-time copies of CCF handle names, parent names, and matching DT provider compatible/node for DSI0, UFOE, and the active MIPI clock handle. Those value copies are reported at the existing selector with lookup result, age and stage. MIPI `/2` and `/4` entries are identified as not requested by the active source mapping. Names establish identity only: enable state and PHY readiness remain unknown. The changes add no clock enable, rate change, MMIO, PHY promotion, or DSI gate opening.

## Source status and build limitation

The interrupted H7.10.10 image build did not produce a zImage. It exposed an implicit declaration of `__clk_get_name` in `drivers/misc/mediatek/video/mt8127/dispsys/ddp_drv.c`. The declaration is in this kernel's `include/linux/clk-provider.h`; the export adds that include, recorded in `H7.10.10_EXPORT_COMPILE_FIX.patch`. A temporary copy of the exported source then compiled the affected `ddp_drv.o` translation unit successfully. No full kernel image build was run after this fix, so H7.10.10 is not represented as image-verified. This is distinct from the earlier verified H7.10.9 image/source.

The exported config is `config/ac8227l_h71010.config`, copied from the isolated H7.10.10 output config and matching the H7.10.9 parent config SHA-256 `510694f465c94d40100a21b296f4a17244641084451472887f05bb041e8cc107`.

## Build

`build-ac8227l.sh` is portable across hosts with a POSIX shell, `make`, `sha256sum`, `getconf`, and a compatible ARM cross-toolchain. Set `CROSS_COMPILE` to the compiler prefix ending in `-`; optionally set `O` to an external output directory and `JOBS` to a parallelism count. The script verifies the recorded source/config hashes, copies the config to the output directory, runs `olddefconfig`, then builds `zImage`. For example:

```sh
CROSS_COMPILE=/opt/arm-gcc/bin/arm-linux-androideabi- \
O=/tmp/ac8227l-out JOBS=8 ./build-ac8227l.sh
```

The cross-toolchain and host build dependencies are not included. A compatible toolchain is required; the earlier isolated build used ARM GCC 4.9. The `__clk_get_name` declaration issue is fixed in this export by including `linux/clk-provider.h`, and the affected `ddp_drv.o` compiled successfully. The full image build was not rerun, so full-image build status remains unverified.

## License and export contents

The kernel `COPYING` license file is retained, along with source-tree license notices. This export does not include `.git`/worktree metadata, kernel objects or modules, generated image/DTB outputs, firmware `.img` files, toolchains/prebuilts, or private-key file types (`.pem`, `.key`, `.p12`, `.pfx`). Other source-tree files and the full H7.10.9 working changes are preserved. Third-party subtrees can carry additional license terms; review their notices before redistribution. No new license grant is made by this export.

`provenance/H7.10.10_SOURCE_SHA256SUMS` pins the changed source files, exported config, license, and provenance patches. `SOURCE_TREE_SHA256SUMS` records hashes for every exported regular file except that checksum list itself. Symlinks resolve within this tree; the build script contains no references to the original container/worktree paths.

## Prebuilt host executable audit

These four host binaries were present in the captured worktree and remain in this snapshot so that the exported files match that source state. They are not kernel objects and are not needed by `build-ac8227l.sh`, which builds only `zImage`:

| File | Observed type | Source-tree use | Source-only disposition |
|---|---|---|---|
| `scripts/dtc/dtc_overlay` | Static x86-64 ELF | Invoked directly by the DTB rule in `scripts/Makefile.lib`; the retained `scripts/dtc/Makefile` builds `dtc`, not this helper | Exclude in a source-only follow-up; document/provide a reproducible replacement if DTB builds are required |
| `scripts/dtc/ufdt_apply_overlay` | Static x86-64 ELF | Invoked only by the `dtbo_check` rule in `scripts/drvgen/drvgen.mk` | Exclude in a source-only follow-up; optional DTBO checking will need an external or source-built helper |
| `tools/dct/old_dct/DrvGen` | Static i386 ELF | Legacy-format fallback called by `tools/dct/DrvGen.py` when its DWS XML parse fails | Exclude in a source-only follow-up; keep the Python generator and identify the legacy fallback dependency |
| `tools/dct/old_dct/DrvGen.exe` | PE32 | Windows counterpart of the legacy DrvGen fallback | Exclude in a source-only follow-up |

They were retained for snapshot fidelity, not because they are prerequisites for the portable zImage build. They are prebuilt host tools, so the canonical source-only export should remove them in a separately reviewed cleanup and update the tree checksum manifest at that time. Their hashes remain covered by the current `SOURCE_TREE_SHA256SUMS`.
