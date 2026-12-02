#!/bin/bash
set -e

# ===== Colors =====

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[0;33m'
BLUE='\033[0;34m'
BOLD='\033[1m'
NC='\033[0m'

# ===== Args =====

TARGET="${1:-qemu-virt-arm64}"   # LK project target
BUILD_TYPE="${2:-release}"       # debug / release
JOBS="${3:-$(nproc)}"

# ===== Toolchain =====

TOOLCHAIN_URL="https://developer.arm.com/-/media/Files/downloads/gnu/14.2.rel1/binrel/arm-gnu-toolchain-14.2.rel1-x86_64-aarch64-none-elf.tar.xz"
TOOLCHAIN_ARCHIVE="arm-gnu-toolchain-14.2.rel1-x86_64-aarch64-none-elf.tar.xz"
TOOLCHAIN_DIR="arm-gnu-toolchain-14.2.rel1-x86_64-aarch64-none-elf"
TOOLCHAIN_PATH="$(pwd)/$TOOLCHAIN_DIR/bin"


if [ ! -d "$TOOLCHAIN_PATH" ]; then
echo -e "${YELLOW}Downloading toolchain...${NC}"

if command -v wget &> /dev/null; then
    wget -O "$TOOLCHAIN_ARCHIVE" "$TOOLCHAIN_URL"
elif command -v curl &> /dev/null; then
    curl -L -o "$TOOLCHAIN_ARCHIVE" "$TOOLCHAIN_URL"
else
    echo -e "${RED}Error: Need wget or curl${NC}"
    exit 1
fi

echo -e "${YELLOW}Extracting toolchain...${NC}"
tar -xf "$TOOLCHAIN_ARCHIVE"
rm -f "$TOOLCHAIN_ARCHIVE"

fi

export PATH="$TOOLCHAIN_PATH:$PATH"
export ARCH=arm64
export CROSS_COMPILE=aarch64-none-elf-
export TOOLCHAIN_PREFIX=aarch64-none-elf-

# ===== Build Flags =====

EXTRA_FLAGS=""

if [ "$BUILD_TYPE" = "debug" ]; then
EXTRA_FLAGS="DEBUG=1"
fi

# ===== Info =====

echo
echo -e "${BOLD}LK Target: ${BLUE}$TARGET${NC}"
echo -e "${BOLD}Build Type: ${BLUE}$BUILD_TYPE${NC}"
echo -e "${BOLD}Jobs: ${BLUE}$JOBS${NC}"
echo

# ===== Clean =====

echo -e "${YELLOW}Cleaning...${NC}"
make $TARGET clean || true

# ===== Build =====

echo -e "${YELLOW}Building LK...${NC}"
make $TARGET $EXTRA_FLAGS -j$JOBS

# ===== Check output =====

OUT_DIR="build-$TARGET"

if [ -d "$OUT_DIR" ]; then
echo
echo -e "${GREEN}Build completed!${NC}"
echo -e "${BOLD}Output directory:${NC} $OUT_DIR"
echo

echo -e "${BOLD}Generated files:${NC}"
ls -lh "$OUT_DIR"

else
echo -e "${RED}Build failed: output directory not found${NC}"
exit 1
fi