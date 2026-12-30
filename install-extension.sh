#!/usr/bin/env bash
# install-extension.sh - build the experimental AirPods extension.
#
#   ./install-extension.sh                 build the app and extension; never writes to a device
#   ./install-extension.sh --build-only    same as above (explicitly build only)
#   ./install-extension.sh --compose-resident BASE --composition-output OUT
#                                also compose a local resident image for offline inspection
#
# What it does, in order:
#   1. gets NanoApps (github.com/nfzerox/NanoApps) at the exact commit this project was made against
#   2. applies integration/nanoapps-aap.patch and adds the relocatable extension and app sources
#   3. builds the app and a separate relocatable extension with NanoApps' own ./start
#   4. does not publish to a device: a device-specific resident composition and recovery test are required
#
# Options:
#   --nanoapps DIR   use DIR for the NanoApps checkout (default: ./.nanoapps, created if missing)
#   --compose-resident FILE   exact checksummed resident slot to extend (offline only)
#   --composition-output FILE   new path for the composed image; must not already exist
#   --no-apple-art   build without Apple's AirPods pictures and icon art (the page draws generic stand-ins)
#   -h, --help       this text
set -euo pipefail

NANOAPPS_REPO="https://github.com/nfzerox/NanoApps.git"
NANOAPPS_COMMIT="31946cd88c9f54d0fd9f0f5517c1e78a2f99138e"    # NanoApps release build

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="$HERE/.nanoapps"
COMPOSE_BASE=""
COMPOSE_OUTPUT=""

say()  { printf '\033[1m==> %s\033[0m\n' "$*"; }
note() { printf '    %s\n' "$*"; }
die()  { printf '\033[31merror:\033[0m %s\n' "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || die "'$1' is required but not installed"; }

usage() { sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; }

while [ $# -gt 0 ]; do
    case "$1" in
        --nanoapps)      [ $# -ge 2 ] || die "--nanoapps needs a directory"; WORK="$2"; shift 2 ;;
        --compose-resident) [ $# -ge 2 ] || die "--compose-resident needs a base resident file"; COMPOSE_BASE="$2"; shift 2 ;;
        --composition-output) [ $# -ge 2 ] || die "--composition-output needs a destination"; COMPOSE_OUTPUT="$2"; shift 2 ;;
        --build-only)    shift ;;
        --no-apple-art)  export APPLE_ART=0; shift ;;
        -h|--help)       usage; exit 0 ;;
        *)               die "unknown option: $1 (try --help)" ;;
    esac
done

if [ ! -f "$HERE/app/aap_ctl/aap_art.c" ]; then
    export APPLE_ART=0
    note "Apple artwork is absent; using generic artwork."
fi

if [ -n "$COMPOSE_BASE" ] && [ -z "$COMPOSE_OUTPUT" ]; then
    die "--compose-resident requires --composition-output"
fi
if [ -z "$COMPOSE_BASE" ] && [ -n "$COMPOSE_OUTPUT" ]; then
    die "--composition-output requires --compose-resident"
fi

need git
need python3
need make

case "$(uname -s)" in
    Darwin|Linux) ;;
    *) die "NanoApps' installer runs on macOS and Linux only" ;;
esac

# --- a NanoApps checkout at the pinned commit -----------------------------------------------------------
checkout() {   # checkout DIR
    local dir="$1"
    if [ ! -e "$dir" ]; then
        say "Cloning NanoApps into $dir"
        git clone --quiet "$NANOAPPS_REPO" "$dir"
        git -C "$dir" checkout --quiet "$NANOAPPS_COMMIT"
    fi
    [ -d "$dir/.git" ] || die "$dir exists but is not a git checkout of NanoApps"
    local head; head="$(git -C "$dir" rev-parse HEAD)"
    if [ "$head" != "$NANOAPPS_COMMIT" ]; then
        die "$dir is at ${head:0:12}, but this release is made for NanoApps ${NANOAPPS_COMMIT:0:12}.
       Check it out (git -C $dir checkout $NANOAPPS_COMMIT) or point --nanoapps at a fresh directory."
    fi
}

patch_file="$HERE/integration/nanoapps-aap.patch"

patched() { git -C "$1" apply --reverse --check "$patch_file" >/dev/null 2>&1; }

overlay() {    # overlay DIR: patch + new files + the app
    local dir="$1"
    if patched "$dir"; then
        note "NanoApps patch already applied"
    elif git -C "$dir" apply --check "$patch_file" 2>/dev/null; then
        git -C "$dir" apply "$patch_file"
        note "applied integration/nanoapps-aap.patch"
    else
        die "integration/nanoapps-aap.patch does not apply to $dir (files already edited by hand?).
       No files were reset. Use a clean checkout: --nanoapps <new directory>"
    fi
    mkdir -p "$dir/apps/aap_extension"
    for f in aap_extension.c aap_extension.h aap_transport.c aap_le.c aes128.c aes128.h btlog.c did_spoof.c; do
        cp "$HERE/integration/$f" "$dir/apps/aap_extension/$f"
    done
    cp "$HERE/integration/hb_aap_shared.h" "$dir/sdk/hb_aap_shared.h"
    cp "$HERE/integration/hb_extension.h" "$dir/sdk/hb_extension.h"
    cp "$HERE/integration/aap_extension.mk" "$dir/apps/aap_extension/Makefile"
    mkdir -p "$dir/system/airpods_extension"        # only the header: this app does not carry the add-on
    cp "$HERE/integration/compatible/system/airpods_extension/airpods_extension.h" "$dir/system/airpods_extension/"
    note "copied the relocatable resident extension"
    mkdir -p "$dir/apps/aap_ctl"
    if command -v rsync >/dev/null 2>&1; then
        rsync -a --exclude build "$HERE/app/aap_ctl/" "$dir/apps/aap_ctl/"
    else
        (cd "$HERE/app/aap_ctl" && tar cf - .) | (cd "$dir/apps/aap_ctl" && tar xf -)
    fi
    if [ "${APPLE_ART:-1}" = 0 ]; then rm -f "$dir/apps/aap_ctl/icon_art.png"; note "left out Apple's artwork (--no-apple-art)"; fi
    note "copied the app (apps/aap_ctl)"
}

# --- build ------------------------------------------------------------------------------------------------
checkout "$WORK"
say "Adding the AirPods changes to $WORK"
overlay "$WORK"

say "Building the app"
(cd "$WORK" && ./start build aap_ctl)
say "Building the AirPods resident extension"
make -s -C "$WORK/apps/aap_extension"

app_bin="$WORK/apps/aap_ctl/build/aap_ctl.hbapp"
ext_bin="$WORK/apps/aap_extension/build/aap_extension.hbapp"
[ -f "$app_bin" ] || die "the app did not build ($app_bin missing)"
[ -f "$ext_bin" ] || die "the extension did not build ($ext_bin missing)"
sum() { if command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | cut -c1-16; else sha256sum "$1" | cut -c1-16; fi; }
note "app      $(wc -c < "$app_bin" | tr -d ' ') bytes  sha256 $(sum "$app_bin")...  $app_bin"
note "extension $(wc -c < "$ext_bin" | tr -d ' ') bytes  sha256 $(sum "$ext_bin")...  $ext_bin"

if [ -n "$COMPOSE_BASE" ]; then
    [ ! -e "$COMPOSE_OUTPUT" ] || die "composition output already exists: $COMPOSE_OUTPUT"
    python3 "$HERE/tools/compose_resident_extension.py" \
        --nanoapps "$WORK" \
        --base-resident "$COMPOSE_BASE" \
        --extension "$ext_bin" \
        --extension-elf "$WORK/apps/aap_extension/build/aap_extension.reloc.elf" \
        --output "$COMPOSE_OUTPUT"
    note "composed resident is an offline candidate only; it has not been installed"
fi

say "Build finished. Nothing was written to the iPod."
note "The experimental bridge chains the existing resident entry and reuses a compatible legacy AirPods service."
note "Device composition/publication remains disabled until compatibility and recovery are validated on-device."
