#!/bin/sh
set -eu

KERNEL_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)
CONFIG_FILE="$KERNEL_DIR/config/ac8227l_h71010.config"
SOURCE_HASHES="$KERNEL_DIR/provenance/H7.10.10_SOURCE_SHA256SUMS"

if [ ! -f "$KERNEL_DIR/Makefile" ] || [ ! -f "$KERNEL_DIR/COPYING" ]; then
	printf '%s\n' 'error: kernel source tree or COPYING license is missing' >&2
	exit 2
fi
if [ ! -f "$CONFIG_FILE" ] || [ ! -f "$SOURCE_HASHES" ]; then
	printf '%s\n' 'error: exported config or source hash list is missing' >&2
	exit 2
fi
(
	cd "$KERNEL_DIR"
	sha256sum -c "$SOURCE_HASHES"
)

: "${CROSS_COMPILE:?Set CROSS_COMPILE to the ARM cross-compiler prefix (ending in -)}"
if ! command -v "${CROSS_COMPILE}gcc" >/dev/null 2>&1; then
	printf 'error: compiler not found: %sgcc\n' "$CROSS_COMPILE" >&2
	exit 2
fi

OUTPUT_DIR=${O:-"${TMPDIR:-/tmp}/ac8227l-h71010-out"}
BUILD_JOBS=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}
mkdir -p "$OUTPUT_DIR"
cp "$CONFIG_FILE" "$OUTPUT_DIR/.config"
make -C "$KERNEL_DIR" O="$OUTPUT_DIR" ARCH=arm \
	CROSS_COMPILE="$CROSS_COMPILE" olddefconfig
make -C "$KERNEL_DIR" O="$OUTPUT_DIR" ARCH=arm \
	CROSS_COMPILE="$CROSS_COMPILE" -j"$BUILD_JOBS" zImage
printf 'zImage: %s/arch/arm/boot/zImage\n' "$OUTPUT_DIR"
