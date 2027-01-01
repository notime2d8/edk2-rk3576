#!/usr/bin/env bash
#
# Build the U-Boot SPL and DDR init blob into out/<PLATFORM>/idbloader.img.
# Boards that require the RK3576 SD boost get idbloader-sd-boost.img.
# scripts/package.sh uses the board's loader when assembling the image.
#
# Usage:  scripts/build-spl.sh <board>
#
# The board config says what to build (SPL_* in boards/<board>.conf).  A
# board without SPL_DEFCONFIG has no SPL build here and the script exits 0.
#
# Inputs, all pinned:
#   U-Boot      SPL_UBOOT_TAG at SPL_UBOOT_COMMIT, cloned once into
#               third_party/u-boot (or UBOOT_DIR), exported clean per build
#   board files SPL_BOARD_DIR: spl.config and optional defconfig and DTS
#               overrides
#   patches     SPL_PATCH_DIR/*.patch, applied in order
#   DDR blob    SPL_DDR_BLOB from armbian/rkbin at RKBIN_COMMIT, SHA-256
#               checked (or RKBIN_DIR with the file in it)
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/scripts/lib/common.sh"

BOARD="${1:-}"
[ -n "$BOARD" ] || die "usage: $0 <board>"
CONF="$ROOT/boards/$BOARD.conf"
[ -f "$CONF" ] || die "no such board config: $CONF"
# shellcheck disable=SC1090
. "$CONF"

if [ -z "${SPL_DEFCONFIG:-}" ]; then
    info "$BOARD has no SPL build (no SPL_DEFCONFIG in $CONF); nothing to do"
    exit 0
fi
: "${PLATFORM_NAME:?}" "${SPL_UBOOT_TAG:?}" "${SPL_UBOOT_COMMIT:?}" "${SPL_PATCH_DIR:?}"
: "${SPL_BOARD_DIR:?}" "${SPL_DDR_BLOB:?}" "${SPL_DDR_SHA256:?}"

RKBIN_COMMIT=98f106532c684c1741c10d027566bfd3662a4698   # armbian/rkbin
UBOOT_URL="${UBOOT_URL:-https://github.com/u-boot/u-boot.git}"
UBOOT_DIR="${UBOOT_DIR:-$ROOT/third_party/u-boot}"
OUTDIR="$ROOT/out/$PLATFORM_NAME"
mkdir -p "$OUTDIR"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

step "U-Boot $SPL_UBOOT_TAG"

if ! git -C "$UBOOT_DIR" cat-file -e "$SPL_UBOOT_COMMIT^{commit}" 2>/dev/null; then
    # .git is a file in a worktree or a submodule.
    if [ -e "$UBOOT_DIR/.git" ]; then
        # --depth would make a full clone shallow.
        DEPTH=()
        if [ "$(git -C "$UBOOT_DIR" rev-parse --is-shallow-repository)" = true ]; then DEPTH=(--depth 1); fi
        git -C "$UBOOT_DIR" fetch "${DEPTH[@]}" origin "refs/tags/$SPL_UBOOT_TAG:refs/tags/$SPL_UBOOT_TAG"
    else
        # Only an empty folder is replaced.
        [ ! -e "$UBOOT_DIR" ] || rmdir "$UBOOT_DIR" 2>/dev/null \
            || die "$UBOOT_DIR is not a git checkout and not empty; move it away or set UBOOT_DIR"
        git clone --depth 1 --branch "$SPL_UBOOT_TAG" "$UBOOT_URL" "$UBOOT_DIR"
    fi
fi
git -C "$UBOOT_DIR" cat-file -e "$SPL_UBOOT_COMMIT^{commit}" \
    || die "$UBOOT_DIR has no commit $SPL_UBOOT_COMMIT ($SPL_UBOOT_TAG moved?)"

SRC="$WORK/src"
mkdir -p "$SRC"
git -C "$UBOOT_DIR" archive "$SPL_UBOOT_COMMIT" | tar -x -C "$SRC"
ok "exported $SPL_UBOOT_COMMIT"

BD="$ROOT/$SPL_BOARD_DIR"
if [ -f "$BD/$SPL_DEFCONFIG" ]; then
    cp "$BD/$SPL_DEFCONFIG" "$SRC/configs/"
fi
if [ -n "${SPL_DTS:-}" ]; then
    cp "$BD/$SPL_DTS" "$SRC/dts/upstream/src/arm64/rockchip/"
    cp "$BD/${SPL_DTS%.dts}-u-boot.dtsi" "$SRC/arch/arm/dts/"
fi
# Any other .dtsi in the board directory is one the board DTS includes and
# U-Boot's dts/upstream lacks (the CM5-IO's rk3576-armsom-cm5.dtsi).
for f in "$BD"/*.dtsi; do
    [ -e "$f" ] || continue
    case "$f" in *-u-boot.dtsi) continue ;; esac
    cp "$f" "$SRC/dts/upstream/src/arm64/rockchip/"
done

shopt -s nullglob
PATCHES=("$ROOT/$SPL_PATCH_DIR"/*.patch)
shopt -u nullglob
for p in "${PATCHES[@]}"; do
    patch -p1 -d "$SRC" --forward --batch -s < "$p" || die "patch does not apply: ${p#"$ROOT"/}"
    info "applied ${p#"$ROOT"/}"
done

step "DDR init blob"

DDR="$WORK/$SPL_DDR_BLOB"
if [ -n "${RKBIN_DIR:-}" ] && [ -f "$RKBIN_DIR/$SPL_DDR_BLOB" ]; then
    cp "$RKBIN_DIR/$SPL_DDR_BLOB" "$DDR"
else
    # A board may take its blob from another rkbin (SPL_RKBIN_URL, a raw
    # base URL pinned to a commit); the default is armbian/rkbin.
    curl -sSfL -o "$DDR" \
        "${SPL_RKBIN_URL:-https://raw.githubusercontent.com/armbian/rkbin/$RKBIN_COMMIT/rk35}/$SPL_DDR_BLOB" \
        || die "could not fetch $SPL_DDR_BLOB (set RKBIN_DIR to a directory that has it)"
fi
echo "$SPL_DDR_SHA256  $DDR" | sha256sum -c --quiet - || die "$SPL_DDR_BLOB: SHA-256 mismatch"
ok "$SPL_DDR_BLOB"

step "Building the SPL ($SPL_DEFCONFIG)"

MAKE_ARGS=(-C "$SRC" O="$WORK/build")
[ "$(uname -m)" = aarch64 ] || MAKE_ARGS+=(CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-gnu-}")

LOG="$OUTDIR/build-spl.log"
{
    make "${MAKE_ARGS[@]}" "$SPL_DEFCONFIG"
    "$SRC/scripts/kconfig/merge_config.sh" -m -O "$WORK/build" "$WORK/build/.config" "$BD/spl.config"
    make "${MAKE_ARGS[@]}" olddefconfig
} > "$LOG" 2>&1 || die "configuring failed, see $LOG"

# merge_config.sh only warns when a value does not survive olddefconfig
# (an unmet dependency).  Every line of the fragment has to be in .config.
while IFS= read -r line; do
    case "$line" in ""|"# CONFIG_"*" is not set") ;; "#"*) continue ;; esac
    [ -n "$line" ] || continue
    grep -qxF -- "$line" "$WORK/build/.config" || die "spl.config: '$line' did not take (dependency?)"
done < "$BD/spl.config"

# BL31 is only there to keep binman quiet about u-boot.itb, which is not used:
# the FIT this SPL loads is built by package.sh.  idbloader.img has no BL31.
make "${MAKE_ARGS[@]}" -j"$(nproc)" \
    BL31="$ROOT/binaries/bl31.elf" ROCKCHIP_TPL="$DDR" >> "$LOG" 2>&1 \
    || die "build failed, see $LOG"

IDB="$WORK/build/idbloader.img"
if [ "${SPL_RK3576_SD_BOOST:-0}" = 1 ]; then
    step "Adding RK3576 BootROM SD boost"
    # Same Rockchip inputs and IDB format as Armbian's RK3576 spl-blobs path.
    # U-Boot's normal idbloader image omits FlashBoost.
    while read -r digest path; do
        mkdir -p "$WORK/rkbin/$(dirname "$path")"
        if [ -n "${RKBIN_TOOLS_DIR:-}" ]; then
            cp "$RKBIN_TOOLS_DIR/$path" "$WORK/rkbin/$path"
        else
            curl -fsSL "https://raw.githubusercontent.com/armbian/rkbin/$RKBIN_COMMIT/$path" \
                -o "$WORK/rkbin/$path" || die "could not fetch $path (set RKBIN_TOOLS_DIR for offline builds)"
        fi
        echo "$digest  $WORK/rkbin/$path" | sha256sum -c --quiet - || die "$path: SHA-256 mismatch"
    done <<'EOF'
5f33eb26bfcb098096d0fea5261b56fe523f3666354b4f4c8c29134f9caf89d0 rk35/RK3576MINIALL.ini
c07aa38c1b816d53e1c2635577356a75627f29667dd9e1133d44dd4b00fd17f6 rk35/rk3576_boost_v1.02.bin
1ccac7349056bd68f72d93b2ad717e82ce1ec67b3f8c69fd3f10e60be58c7be2 rk35/rk3576_usbplug_v1.03.bin
30c5ae87038b77117fa27fb4c39d697e835492386f96f9553f57f343cee9f4dc tools/boot_merger
EOF
    chmod +x "$WORK/rkbin/tools/boot_merger"
    sed -e 's|=bin/rk35/|=rkbin/rk35/|' \
        -e "s|rkbin/rk35/rk3576_ddr_.*\.bin|${DDR##*/}|" \
        -e 's|^FlashBoot=.*|FlashBoot=build/spl/u-boot-spl.bin|' \
        -e 's|^IDB_PATH=.*|IDB_PATH=idbloader-sd-boost.img|' \
        "$WORK/rkbin/rk35/RK3576MINIALL.ini" > "$WORK/rk3576.ini"
    (cd "$WORK" && rkbin/tools/boot_merger rk3576.ini) >> "$LOG" 2>&1 \
        || die "boot_merger failed (requires x86-64), see $LOG"
    IDB="$WORK/idbloader-sd-boost.img"
fi
[ -f "$IDB" ] || die "no ${IDB##*/}, see $LOG"
[ "$(head -c 4 "$IDB")" = "RKNS" ] || die "${IDB##*/} does not start with RKNS"
SPL_VER="$(strings -n 20 "$IDB" | grep -o 'U-Boot SPL [0-9][^ ]*' | head -1 || true)"
if grep -qx 'CONFIG_SPL_ROCKCHIP_ARMBIAN_ONCE=y' "$WORK/build/.config"; then
    grep -qa 'ArmbianOnce/1' "$IDB" || die "SPL_ROCKCHIP_ARMBIAN_ONCE is on but its tag is not in the SPL"
fi

# What the option promises: the way back to the boot ROM is in the SPL, and
# what calls it.  Without ROCKCHIP_BROM_HELPER it would build and do nothing.
SPL_BIN="$WORK/build/spl/u-boot-spl.bin"
info "u-boot-spl.bin: $(stat -c%s "$SPL_BIN") bytes, $(grep '^CONFIG_SPL_MAX_SIZE' "$WORK/build/.config")"
if grep -qx 'CONFIG_SPL_ROCKCHIP_DNL_KEY=y' "$WORK/build/.config"; then
    grep -qa 'RecoveryKey/1' "$IDB" || die "SPL_ROCKCHIP_DNL_KEY is on but its text is not in the SPL"
    for sym in rockchip_spl_dnl_key longjmp; do
        grep -qw "$sym" "$WORK/build/spl/u-boot-spl.sym" || die "$sym is not in the SPL"
    done
    grep -w 'save_boot_params\|rockchip_spl_dnl_key' "$WORK/build/spl/u-boot-spl.sym"
fi

cp "$IDB" "$OUTDIR/${IDB##*/}"
cp "$WORK/build/.config" "$OUTDIR/spl.config"
ok "$OUTDIR/${IDB##*/}  ($(stat -c%s "$IDB") bytes, ${SPL_VER:-no version string})"
echo "  next: scripts/package.sh $BOARD"
