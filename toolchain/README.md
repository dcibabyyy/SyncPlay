# QNX development toolchain

The [2016 G-Series build profile](targets/edge-2016-g-series.sh) records assembly `GB5T-14G371-CFC`, hardware `GB5T-14G380-BC` and SYNC `3.4.23188`. Its provisional compiler tuple is `arm-fmods-nto-qnx6.5.0eabi`, with ARMv7-A, VFPv3-D16 and the softfp calling convention for the hello probe. The verification and ELF scripts report the intended APIM beside the tool or binary metadata. The installed runtime ABI and library set require separate validation. [QNX evidence and limits](../docs/QNX_TOOLCHAIN.md)

## Build inputs

Use an existing Linux development environment such as WSL2 Ubuntu. Provide GCC/G++, GNU Make, Git, GNU Patch, tar, xz, coreutils, Flex, Bison, Awk, and host development headers and libraries for GMP, MPFR, MPC and zlib. The Binutils recipe links host tools statically, so the host must also have corresponding static runtime libraries. [GCC host prerequisites](https://gcc.gnu.org/install/prerequisites.html)

1. Provide the official GNU `binutils-2.42.tar.xz`. `build-toolchain.sh` checks the SHA-256 against the [GNU release announcement](https://sourceware.org/pipermail/binutils/2024-January/132213.html) before extraction.
2. Provide the `bigunclemax/gcc` shallow clone at `a07570b654eb6e70adaf5af813b73799d94c9df8`. The script makes a build copy of the pinned source, preserving the upstream checkout. [Compiler source](https://github.com/bigunclemax/gcc/tree/a07570b654eb6e70adaf5af813b73799d94c9df8)
3. Provide an authorized compatible QNX SDP/sysroot with target headers, CRT objects, libraries and loader. Use a location outside the SyncPlay git tree. Some distributions put `usr/include` and the target library directories under `target/qnx6`. The correct directory and any target-library layout adjustments depend on the authorized SDK. The third-party sysroot link in the original recipe has unverified provenance. [QNX SDP 6.5.0 distribution information](https://community.qnx.com/sf/wiki/do/viewPage/projects.community/wiki/SDP_6.5.0)

From the SyncPlay project root, use an existing user-writable build parent directory. WSL's native filesystem is suitable for the out-of-tree build and preserves Linux executable modes.

```bash
bash toolchain/build-toolchain.sh \
    /path/to/binutils-2.42.tar.xz /path/to/gcc \
    /path/to/authorized/qnx6 /path/to/new-syncplay-toolchain-build

export PATH="/path/to/new-syncplay-toolchain-build/install/bin:$PATH"
bash toolchain/verify-qnx.sh
bash toolchain/build-hello.sh /path/to/local-artifacts
bash toolchain/build-network-probes.sh /path/to/local-artifacts
```

`SYNCPLAY_BUILD_JOBS` defaults to 2. The build saves `binutils.log` and `gcc.log` in the build directory. With the authorized QNX SDP 6.5 environment active, the scripts also support the official `qcc -Vgcc_ntoarmv7le` driver and its `QNX_TARGET` sysroot. The custom cross-compiler takes precedence when present or explicitly selected. `verify-qnx.sh` checks ARM/QNX macros and compiles the portable authentication boundary, iAP2 link framing and network probes against the target headers. [QNX ARMv7 compiler configuration](https://www.qnx.com/developers/docs/6.5.0SP1/neutrino/technotes/QNX_for_ARMv7_Cortex_Processors.html)

`build-hello.sh` publishes the inspected hello probe and its ELF report. `build-network-probes.sh` links `syncplay-qnx-socket-probe` and `syncplay-qnx-http-link` against `libsocket` and publishes both with their ELF reports after validation. These probes contain no accessory identity. The three probes built successfully with the Docker toolchain below. Execution on the APIM remains pending. [QNX socket reference](https://www.qnx.com/developers/docs/6.5.0SP1.update/com.qnx.doc.neutrino_lib_ref/s/socket.html)

## Docker toolchain candidate

The Luka-dev source release builds GCC 4.9.4 or 8.5.0 with the driver name `arm-unknown-nto-qnx6.5.0eabi-gcc`. It documents ARMv7-A, EABI5 softfp, VFPv3-D16 and `/usr/lib/ldqnx.so.2`. The owner approved local use of the repository's QNX SDP files for the GCC 8.5 C/C++ build. The verified local image is `syncplay-qnx65-gcc85:9591788`. [Source release](https://github.com/luka-dev/qnx65-armv7-toolchain/releases) · [Build record](../docs/QNX_TOOLCHAIN.md#local-qnx-cross-build)

For an authorized installation of this driver, run `SYNCPLAY_QNX_CC=arm-unknown-nto-qnx6.5.0eabi-gcc bash toolchain/build-network-probes.sh /path/to/local-artifacts` inside the build environment. For a container build, mount an extracted development archive, which excludes the private identity. The compiler preflight and ELF validation apply to both GCC driver spellings.

For a compiler installed outside `PATH`, set `SYNCPLAY_QNX_CC` to the absolute path of the verified compiler. To inspect a known ARM QNX binary offline, optionally set `SYNCPLAY_QNX_READELF` to an absolute GNU `readelf` path and call `bash toolchain/inspect-elf.sh /path/to/binary`. Inspect the ELF report for architecture attributes, loader, dependencies, size and SHA-256. Compare against an APIM inventory before any execution. Once the authorized foreground application launch path and target are confirmed, this executable's expected stdout is `SyncPlay QNX hello` and its successful exit status is zero.
