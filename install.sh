#!/usr/bin/env bash
# ./install.sh                 download, verify and unpack the prebuilt files for manual copying
# ./install.sh --from-source   install just the app over USB; it adds its own AirPods support to the resident
# --replace-resident BACKUP    replace the resident with one that has AirPods built in, given an exact local backup
# ./install.sh --build-only    build locally without writing to the iPod
# ./install.sh --restore-stock reinstall the unpatched NanoApps resident
# --nanoapps DIR               choose a source checkout (implies --from-source)
# --no-apple-art               omit Apple artwork (implies --from-source)
# --yes                        skip USB install confirmation
# -h, --help                   show this help
set -euo pipefail

VERSION=1.1.4
PREBUILT_SHA256=b3b20feef957780d0ccfa3e85e3b0e770b4634d3fbb6eaf49e58596683248195
SOURCE=0
NANOAPPS_REPO="https://github.com/nfzerox/NanoApps.git"
NANOAPPS_COMMIT="31946cd88c9f54d0fd9f0f5517c1e78a2f99138e"

HERE="$(cd "$(dirname "$0")" && pwd)"
WORK="$HERE/.nanoapps-compatible"
BUILD_ONLY=0
ASSUME_YES=0
RESTORE=0
BACKUP=""

say()  { printf '\033[1m==> %s\033[0m\n' "$*"; }
note() { printf '    %s\n' "$*"; }
die()  { printf '\033[31merror:\033[0m %s\n' "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || die "'$1' is required but not installed"; }

usage() { sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'; }

while [ $# -gt 0 ]; do
    case "$1" in
        --replace-resident)
            [ $# -ge 2 ] && [ -f "$2" ] || die "--replace-resident needs a local backup of Library/resident.hbapp"
            BACKUP="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
            SOURCE=1; shift 2 ;;
        --from-source)   SOURCE=1; shift ;;
        --nanoapps)      SOURCE=1; [ $# -ge 2 ] || die "--nanoapps needs a directory"; WORK="$2"; shift 2 ;;
        --build-only)    BUILD_ONLY=1; shift ;;
        --restore-stock) RESTORE=1; shift ;;
        --no-apple-art)  SOURCE=1; export APPLE_ART=0; shift ;;
        --yes|-y)        ASSUME_YES=1; shift ;;
        -h|--help)       usage; exit 0 ;;
        *)               die "unknown option: $1 (try --help)" ;;
    esac
done

if [ "$BUILD_ONLY" = 1 ] && { [ "$RESTORE" = 1 ] || [ -n "$BACKUP" ]; }; then
    die "--build-only cannot be combined with a resident install"
fi
if [ "$RESTORE" = 1 ] && [ -n "$BACKUP" ]; then
    die "choose either --restore-stock or --replace-resident"
fi

if [ ! -f "$HERE/app/aap_ctl/aap_art.c" ]; then
    export APPLE_ART=0
    note "Apple artwork is absent; using generic artwork."
fi

if [ "$SOURCE$BUILD_ONLY$RESTORE" = 000 ]; then
    [ -n "$PREBUILT_SHA256" ] || die "No verified $VERSION release ZIP is published; use --build-only."
    need curl
    need unzip
    name="n7airpods-$VERSION-prebuilt.zip"
    mkdir -p "$HERE/build"
    dest="$(mktemp -d "$HERE/build/n7airpods-$VERSION.XXXXXX")"
    say "Downloading $name"
    curl -fsSL --proto '=https' --proto-redir '=https' --retry 2 \
        "https://github.com/danfragoso/n7airpods/releases/download/v$VERSION/$name" -o "$dest/$name"
    if command -v shasum >/dev/null; then
        digest="$(shasum -a 256 < "$dest/$name")"
    else
        need sha256sum
        digest="$(sha256sum < "$dest/$name")"
    fi
    [ "${digest%% *}" = "$PREBUILT_SHA256" ] || die "Prebuilt checksum mismatch. Do not install."
    unzip -q "$dest/$name" -d "$dest"
    say "Verified and unpacked in $dest. Nothing written to the iPod."
    cat "$dest/READ-ME-FIRST.txt"
    exit 0
fi

need git
need python3
need make
need cmp
need find
need tar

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

compatible_sources="$HERE/integration/compatible"
patch_file="$compatible_sources/nanoapps.patch"

patched() { git -C "$1" apply --reverse --check "$patch_file" >/dev/null 2>&1; }

check_overlay() {
    local source="$1" target="$2" file relative
    while IFS= read -r file; do
        relative="${file#"$source"/}"
        if [ -L "$target/$relative" ] ||
           { [ -e "$target/$relative" ] && ! cmp -s "$file" "$target/$relative"; }; then
            die "refusing to overwrite modified source: $target/$relative
       Use a clean checkout: --nanoapps <new directory>"
        fi
    done < <(find "$source" -type f ! -path "$source/build/*" -print)
}

overlay() {    # overlay DIR: patch + new files + the app
    local dir="$1"
    check_overlay "$compatible_sources/sdk" "$dir/sdk"
    check_overlay "$compatible_sources/system" "$dir/system"
    check_overlay "$compatible_sources/tools" "$dir/tools"
    check_overlay "$HERE/app/aap_ctl" "$dir/apps/aap_ctl"
    if patched "$dir"; then
        note "NanoApps patch already applied"
    elif git -C "$dir" apply --check "$patch_file" 2>/dev/null; then
        git -C "$dir" apply "$patch_file"
        note "applied integration/compatible/nanoapps.patch"
    else
        die "integration/compatible/nanoapps.patch does not apply to $dir.
       No files were reset. Use a clean checkout: --nanoapps <new directory>"
    fi
    (cd "$compatible_sources" && tar cf - sdk system tools) | (cd "$dir" && tar xf -)
    note "copied the resident modules"
    mkdir -p "$dir/apps/aap_ctl"
    if command -v rsync >/dev/null 2>&1; then
        rsync -a --exclude build "$HERE/app/aap_ctl/" "$dir/apps/aap_ctl/"
    else
        (cd "$HERE/app/aap_ctl" && tar cf - .) | (cd "$dir/apps/aap_ctl" && tar xf -)
    fi
    if [ "${APPLE_ART:-1}" = 0 ]; then rm -f "$dir/apps/aap_ctl/icon_art.png"; note "left out Apple's artwork (--no-apple-art)"; fi
    note "copied the app (apps/aap_ctl)"
}

confirm() {    # confirm "what is about to happen"
    [ "$ASSUME_YES" = 1 ] && return 0
    printf '\n%s\nContinue? [y/N] ' "$1"
    read -r ans
    case "$ans" in y|Y|yes|YES) return 0 ;; *) echo "Cancelled. Nothing was written to the iPod."; exit 1 ;; esac
}

# --- restore the stock resident -------------------------------------------------------------------------
if [ "$RESTORE" = 1 ]; then
    STOCK="${WORK}-stock"
    say "Preparing an unpatched NanoApps checkout in $STOCK"
    checkout "$STOCK"
    patched "$STOCK" && die "$STOCK has the AirPods patch applied; use a clean directory"
    confirm "This replaces the resident on the connected iPod nano with NanoApps' own, and restarts the iPod.
The AirPods app will then offer to set itself up again; delete
Apps/AirPods.nanoapp from the iPod's disk to remove it."
    say "Installing the stock resident"
    (cd "$STOCK" && ./start install --resident-only)
    say "Done. The iPod runs NanoApps' own resident again."
    exit 0
fi

# --- build ------------------------------------------------------------------------------------------------
checkout "$WORK"
say "Adding the AirPods changes to $WORK"
overlay "$WORK"

say "Building the app"
(cd "$WORK" && ./start build aap_ctl)
say "Building the resident"
make -s -C "$WORK/system/silver_resident"

app_bin="$WORK/apps/aap_ctl/build/aap_ctl.hbapp"
res_bin="$WORK/system/silver_resident/build/silver_resident.hbapp"
[ -f "$app_bin" ] || die "the app did not build ($app_bin missing)"
[ -f "$res_bin" ] || die "the resident did not build ($res_bin missing)"
sum() { if command -v shasum >/dev/null 2>&1; then shasum -a 256 "$1" | cut -c1-16; else sha256sum "$1" | cut -c1-16; fi; }
note "app      $(wc -c < "$app_bin" | tr -d ' ') bytes  sha256 $(sum "$app_bin")...  $app_bin"
note "resident $(wc -c < "$res_bin" | tr -d ' ') bytes  sha256 $(sum "$res_bin")...  $res_bin"

if [ "$BUILD_ONLY" = 1 ]; then
    say "Build finished. Nothing was written to the iPod."
    exit 0
fi

# The patched NanoApps installer validates the running runtime and optional
# backup on the mounted volume, then publishes app and resident in one transaction.
if [ -n "$BACKUP" ]; then
    confirm "This installs AirPods and replaces the resident. An installed Themer V10 extension is kept;
any other resident modifications are removed.
This experimental build was tested on one nano. Keep your exact backup for rollback."
else
    confirm "This installs only the AirPods app. Open it on the iPod and tap Set Up; it adds AirPods support to the
resident you have and keeps Themer, Layouts and other additions."
fi

(cd "$WORK" && N7AIRPODS_BACKUP="$BACKUP" ./start install aap_ctl)
say "Done."
note "On the iPod: pair your AirPods in Settings if you have not, connect them, then open the AirPods app. If it asks, tap Set Up and restart."
