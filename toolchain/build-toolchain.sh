#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 4 ]]; then
    printf 'Usage: bash toolchain/build-toolchain.sh binutils-2.42.tar.xz gcc-source authorized-sysroot new-build-directory\n' >&2
    exit 2
fi

if [[ $(uname -s) != Linux ]]; then
    printf 'Run the build in a Linux development environment such as WSL2 Ubuntu.\n' >&2
    exit 1
fi

for dependency in gcc g++ make git patch tar xz sha256sum flex bison awk; do
    if ! command -v "$dependency" >/dev/null; then
        printf 'Missing host build prerequisite: %s\n' "$dependency" >&2
        exit 1
    fi
done

binutils_archive=$(realpath -- "$1")
gcc_source=$(cd -- "$2" && pwd -P)
sysroot=$(cd -- "$3" && pwd -P)
build_dir=$(realpath -- "$4")
toolchain_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$toolchain_dir/targets/edge-2016-g-series.sh"
gcc_commit=a07570b654eb6e70adaf5af813b73799d94c9df8
binutils_digest=f6e4d41fd5fc778b06b7891457b3620da5ecea1006c6a4a41ae998109f85a800
jobs=${SYNCPLAY_BUILD_JOBS:-2}

if [[ ! $jobs =~ ^[1-9][0-9]*$ ]]; then
    printf 'SYNCPLAY_BUILD_JOBS must be a positive integer.\n' >&2
    exit 2
fi
if [[ $(git -C "$gcc_source" rev-parse HEAD) != "$gcc_commit" ||
      -n $(git -C "$gcc_source" status --porcelain --untracked-files=normal) ]]; then
    printf 'Use a clean checkout of GCC commit %s.\n' "$gcc_commit" >&2
    exit 1
fi
if [[ $sysroot == / || ! -f $sysroot/usr/include/sys/neutrino.h ]]; then
    printf 'Pass the authorized QNX target sysroot directory with usr/include/sys/neutrino.h.\n' >&2
    exit 1
fi
if [[ $(sha256sum < "$binutils_archive") != "$binutils_digest  -" ]]; then
    printf 'The archive digest differs from the published GNU Binutils 2.42 tar.xz digest.\n' >&2
    exit 1
fi
if [[ -e $build_dir ]]; then
    printf 'Use a new build directory to keep the toolchain inputs reproducible.\n' >&2
    exit 1
fi

mkdir -- "$build_dir"
prefix="$build_dir/install"
patched_source="$build_dir/gcc-source"
mkdir -- "$build_dir/binutils-build" "$build_dir/gcc-build" "$patched_source"
tar -xJf "$binutils_archive" -C "$build_dir"
git -C "$gcc_source" archive "$gcc_commit" | tar -xf - -C "$patched_source"
patch -d "$patched_source" -p1 --batch < "$toolchain_dir/patches/gcc-preserve-qnx-arm-eabi.patch"
if [[ $(sh "$patched_source/config.sub" "$target") != "$target" ]]; then
    printf 'Patched GCC config.sub did not preserve the full ARM QNX target.\n' >&2
    exit 1
fi
export LC_ALL=C

(
    cd -- "$build_dir/binutils-build"
    LDFLAGS=--static "$build_dir/binutils-2.42/configure" \
        --target="$target" --prefix="$prefix" --disable-nls --enable-lto
    make -j "$jobs"
    make install
) 2>&1 | tee "$build_dir/binutils.log"

(
    cd -- "$build_dir/gcc-build"
    "$patched_source/configure" \
        --target="$target" --prefix="$prefix" --with-sysroot="$sysroot" \
        --with-as="$prefix/bin/$target-as" --with-ld="$prefix/bin/$target-ld" \
        --with-default-libstdcxx-abi=gcc4-compatible \
        --enable-gnu-indirect-function=no --with-system-zlib \
        --with-float="$arm_float_abi" --with-arch="$arm_arch" --with-fpu=vfpv3 \
        --enable-threads=posix --enable-__cxa_atexit --enable-languages=c,c++ \
        --disable-werror --disable-nls --disable-tls --disable-libssp \
        --disable-libstdcxx-pch --enable-libgomp --enable-shared \
        --enable-static --enable-multilib --disable-libsanitizer
    make -j "$jobs"
    make install
) 2>&1 | tee "$build_dir/gcc.log"

export PATH="$prefix/bin:$PATH"
SYNCPLAY_QNX_CC="$prefix/bin/$target-gcc" bash "$toolchain_dir/verify-qnx.sh"
printf 'Toolchain installed in %s\n' "$prefix"
