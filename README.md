<p align="center">
  <img src="docs/images/hero.jpg" width="760" alt="An iPod nano 7th generation showing the AirPods page, next to AirPods Pro 2 in their open case">
</p>

# n7airpods

**AirPods controls for the iPod nano 7th generation.** Battery for each bud and the case, listening modes,
Conversation Awareness and more, in an iOS-style page on a 2012 iPod nano.

![license MIT](https://img.shields.io/badge/license-MIT-blue)
![iPod nano 7G](https://img.shields.io/badge/iPod%20nano-7th%20gen%20%C2%B7%20fw%201.1.2-lightgrey)
![status experimental](https://img.shields.io/badge/status-experimental-orange)

It is an app for [NanoApps](https://github.com/nfzerox/NanoApps), plus a few resident modules that speak Apple's
AirPods control protocol (AAP) over the nano's own Bluetooth. Nothing runs on the AirPods and nothing is needed
from an iPhone.

> **Experimental.** The app adds support to NanoApps that patches the nano's Bluetooth handling at run time. Earlier versions
> were tested on one nano and one pair of AirPods, and during development the nano crashed more than once
> before the design settled. Read [Install](#install) before you start. This project is not affiliated with Apple.
>
> n7airpods 1.1.4 is built on NanoApps `31946cd`, which is newer than NanoApps 1.1.5; the two projects number their
> versions separately. It integrates stock-path AirPods swipe volume sync, enabled by default. It changes the nano's actual
> volume. The AirPods features were tested on one nano. The app's own setup, which keeps Themer, Layouts and other
> additions, has so far only been tested on a computer. Keep a copy of `Library/resident.hbapp`.

## What it does

<p align="center"><img src="docs/screenshots/page.png" width="420" alt="The AirPods page: batteries, noise control, settings, about"></p>

- **Battery** for the left bud, the right bud and the case, with charging bolts. The case level comes from the
  AirPods' Bluetooth advertisements; the last known level is dimmed when it is stale.
- **Noise control**: Off, Transparency, Adaptive and Noise Cancellation, for the models that have them. The page
  follows changes made on the buds too (a stem squeeze moves the highlight).
- **Settings**: Conversation Awareness and Noise Cancellation with One AirPod, for the models that have them.
- **Volume swipe**: a few seconds after the AirPods connect, swipe notifications update the nano's volume and
  slider. The app does not need to be open. Disable it by creating `/Apps/Data/airpods-stock-volume-sync.off` and rebooting.
- **Automatic Ear Detection**: taking an AirPod out pauses, putting it back resumes. Switch it off in the app.
- **Connect to This iPod**: pressing play reconnects your AirPods, always or only if this iPod used them last.
- **Volume limit**: Settings > Volume Limit also applies to the AirPods. Bringing them back after a stem swipe goes
  over the limit needs two-way volume sync.
- **Two-way volume sync** (experimental, off by default): create `/Apps/Data/airpods-volume-outbound.on` and reboot
  to send nano volume changes to the AirPods too. It needs a [build from source](#build-and-install-over-usb-optional-macos-or-linux);
  read the [risk and test notes](integration/README.md#volume-sync) first.
- **About**: model, serial number and firmware, read from the AirPods.
- **Only what your AirPods can do**: the page shows the rows the connected model supports, with the right
  pictures for each generation.
- **Feels native**: Inter typeface, iOS-dark colours, animated selection and switches, and scrolling at roughly
  50-60 fps (details in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#making-the-page-fast)).

<details>
<summary>More screenshots (other models, states)</summary>

<img src="docs/screenshots/models.png" alt="AirPods Pro, AirPods 4, AirPods 3 and AirPods Max pages">
<br><br>
<img src="docs/screenshots/states.png" width="520" alt="The empty and connecting states">

These are renders of the real page code with mock data (`tools/ui_preview`), not photos.
</details>

## Compatibility

| | |
|---|---|
| iPod | iPod nano 7th generation, firmware 1.1.2, running [NanoApps](https://github.com/nfzerox/NanoApps) |
| Computer for the install | Any computer that can copy files to the iPod disk |
| AirPods, **tested** | AirPods Pro 2 (USB-C), AirPods Pro 3 (A3064) |
| AirPods, supported on paper | AirPods 1, 2, 3, 4 (and 4 with ANC), Pro, Pro 2, Max, Max (USB-C) |

"On paper" means the page knows what each model can do (from published protocol documentation) but I have only
been able to try one. The page is built to fall back to the basics (batteries) for anything it does not
recognise, rather than offer controls that might not exist. If you try another model, please open an issue and
say how it went.

## Install

You need an iPod nano 7G that already runs NanoApps (follow
[its README](https://github.com/nfzerox/NanoApps#download-and-install-nanoapps) first), and AirPods paired with the
nano in its Bluetooth settings.

### Prebuilt package

The [1.1.4 release](https://github.com/danfragoso/n7airpods/releases/tag/v1.1.4) includes the Apple product
images and icon described in [NOTICE.md](NOTICE.md). The package holds just the app. The installer checks the
prebuilt ZIP against a pinned SHA-256 digest.

1. Download [n7airpods-1.1.4-prebuilt.zip](https://github.com/danfragoso/n7airpods/releases/download/v1.1.4/n7airpods-1.1.4-prebuilt.zip)
   and unzip it. No compiler, Python or `ipodhax` is needed. On macOS or Linux, running `./install.sh` from this
   checkout downloads, verifies and extracts the same package locally.
2. Back up `Library/resident.hbapp` to your computer.
3. Copy `AirPods.nanoapp` into the iPod's **Apps** folder, without replacing the whole folder. Eject.
4. Open **AirPods** on the iPod and tap **Set Up**.
5. Restart: hold Sleep/Wake and Home until the Apple logo appears.

Setup adds AirPods support to the NanoApps resident you have. What Themer, Layouts and other apps added stays, in either
order of installation; it also upgrades the residents of releases 0.1.2 and 1.1.3. The previous file is kept as
`Library/resident.hbapp.airpods.bak`. Do not turn the iPod off during those few seconds: a half-written resident means
reinstalling NanoApps from a computer. After NanoApps is reinstalled or updated, tap **Set Up** again.
See [how it works](integration/README.md#the-add-on). See
[SHA256SUMS](https://github.com/danfragoso/n7airpods/releases/download/v1.1.4/SHA256SUMS)
for the archive checksums.

#### Previous version

The [1.1.3 release](https://github.com/danfragoso/n7airpods/releases/tag/v1.1.3) includes the Apple product
images and icon described in [NOTICE.md](NOTICE.md). The installer checks the prebuilt ZIP against a pinned SHA-256 digest.

1. Download [n7airpods-1.1.3-prebuilt.zip](https://github.com/danfragoso/n7airpods/releases/download/v1.1.3/n7airpods-1.1.3-prebuilt.zip)
   and unzip it. No compiler, Python or `ipodhax` is needed.
2. Back up `Library/resident.hbapp` and any existing `Apps/AirPods.nanoapp` to your computer.
3. If the resident already provides the AirPods query service, copy only `AirPods.nanoapp` into **Apps**.
   This preserves the installed resident. The stock NanoApps and 0.1.2 residents lack this service.
4. For a first installation or a deliberate upgrade to the new volume feature, the matching resident is in
   `Optional-Resident/resident.hbapp`. Copy it to `Library/resident.hbapp` along with the app update only if
   you can replace the resident. Stop if you need an existing custom or newer resident preserved.
5. Eject safely, disconnect and restart after a resident change. Connect your AirPods and open AirPods.

The 1.1.3 package builds from NanoApps `31946cd` plus the AirPods, Layouts, and compatibility changes.
The matching app and resident booted and connected to AirPods on one nano after an upgrade from 0.1.2.
Layouts/AirPods injection fixtures passed in both orders; the original closed-source Themer was not tested.
See [SHA256SUMS](https://github.com/danfragoso/n7airpods/releases/download/v1.1.3/SHA256SUMS)
for the archive checksums.

### Build and install over USB (optional, macOS or Linux)

```sh
git clone https://github.com/danfragoso/n7airpods.git
cd n7airpods
./install.sh --build-only     # optional, writes nothing to the iPod
./install.sh --from-source    # the app over USB; then tap Set Up on the iPod
# To explicitly replace the resident too, provide an exact backup stored off the iPod
./install.sh --replace-resident /path/to/saved/resident.hbapp
```

The USB installer requires a running NanoApps disk runtime. Even with `--yes`, the app update preserves
the resident. Explicit replacement checks the backup against the installed bytes, validates both slots and
refuses to downgrade a newer resident. An installed Themer V10 extension is moved onto the new resident; copying
`resident.hbapp` by hand does not do that, so open Themer once afterwards and restart. It publishes the app and resident together with one backup receipt.

NanoApps downloads build dependencies on the first run. Keep the nano connected until installation finishes.
USB install backups are in `.nanoapps-compatible/build/install-backups`. Use `--nanoapps DIR` for a fresh checkout if
an older checkout is pinned to another version or has conflicting source edits; the installer refuses to overwrite
modified overlay files. See `./install.sh --help` for options.

To build the matching prebuilt and source ZIPs locally without writing to the iPod, run
`python3 tools/package_release.py`. It creates `build/n7airpods-1.1.4-prebuilt.zip` and
`build/packages/n7airpods-1.1.4-source.zip`, and refuses to replace existing release ZIPs. Set `NANOAPPS` to use
another checkout. Both release scripts require and verify the Apple product images and icon. The source ZIP
includes their sources and only files named in `tools/release-files.txt`. Add new release sources to this
manifest and to Git. For a local build with generic artwork, use `./install.sh --build-only --no-apple-art`.

### Experimental extension (offline only)

`./install-extension.sh --build-only` builds the separately maintained query-based app and relocatable bridge
against NanoApps `31946cd`; it does not write to the iPod. `--compose-resident BASE --composition-output OUT`
creates an offline candidate at a new path. This bridge only exposes a compatible existing AirPods service; it
does not install the volume fix or start a transport. Device publication, Themer, and both Layouts installation
orders have not been validated. See [integration/README.md](integration/README.md).

`python3 tools/package_airpods_release.py` builds an app-only ZIP and a source ZIP for this extension workflow,
without the 1.1.4 add-on. That app-only ZIP cannot add AirPods support to a resident.

### Updating and removing

- To update, copy the new app over the old one and open it. It offers to update its add-on if that changed.
- To remove it, delete `Apps/AirPods.nanoapp` and reinstall NanoApps, or restore your backup of the resident.
- To rebuild and restore the stock resident, run `./install.sh --restore-stock`.

## Using it

1. Pair your AirPods with the nano (Settings, Bluetooth) and connect them as you would for music.
2. Open **AirPods** on the Home screen.
3. After a moment the page appears. Tap a noise-control mode; flip a switch; scroll down for About.

If the AirPods are not connected the page says **Connect Your AirPods**. If the link is up but the control channel
is not, it says **Connecting...** and offers **Try Again**.

Plugging the nano into a computer switches its Bluetooth off (it enters disk mode), so the AirPods disconnect.
Unplug, and they reconnect.

## Troubleshooting

| What you see | What to do |
|---|---|
| "Connect Your AirPods" although they are connected | The page needs the normal audio link first. Check Bluetooth settings, put the AirPods in and reconnect, then tap **Try Again**. |
| "Connecting..." does not go away | Tap **Try Again**. After three failed attempts the resident waits until the link changes or you retry. Taking the AirPods out and in again, or reconnecting, restarts it. |
| Placeholder images and missing controls just after connecting | Give the AirPods a moment to report the model. The page updates automatically. |
| "Set Up AirPods" | Tap **Set Up**, then restart. It appears again after NanoApps is reinstalled or updated. |
| "Restart Your iPod" after you did restart | This NanoApps version is not supported yet. AirPods support stays inactive and everything else keeps working. |
| "Reinstall NanoApps" | The app does not recognise the resident, or it contains an AirPods version it cannot replace. Nothing was changed. |
| A switch snaps back with "Could not reach the AirPods" | The change could not be sent. Wait for the connection and try again. |
| The switches do not reflect a change you made on your iPhone | The AirPods only announce their settings when they connect; nothing tells the nano about later changes. Reconnect to refresh. |
| Case battery is dimmed or shows "-" | The case only advertises while its lid is open or it is charging; the page keeps the last level it saw. |
| Missing `ipodhax` during source install | Use the [prebuilt package](#install) to skip Python packaging. |
| `install.sh --from-source` reports "no iPod found" | Connect the iPod, wake it, and use a direct USB port. For "Input/output error" see NanoApps' README (`./start fsck`). |
| Something else | Read the device's log: in `.nanoapps`, run `./start trace 200`. The Bluetooth flight recorder is read with `python3 tools/btlog.py` (see [tools/README.md](tools/README.md)). Open an issue with what you see. |

For debugging, the resident looks for optional marker files at the path `/Apps/Data/` on the iPod:
`btlog.off` turns the Bluetooth flight recorder off, and `did.on` turns on a Device-ID experiment that is off by
default. `airpods-handoff.on` turns on [handoff between devices](integration/README.md#handoff-between-devices).
`airpods-stock-volume-sync.off` disables all volume sync, even with other volume markers present.
The stock bridge also stays inactive if the logger or EarPods volume hook is unavailable, the expected firmware bytes
differ, or the legacy `avrcp-volume-sync.on` marker is present. `avrcp-probe.on` enables diagnostics but also prevents
the stock bridge from initializing; remove it and reboot to restore swipe volume sync. Trace tags are `AVSTKINI`,
`AVSTKVOL`, and `AVSTKERR`.

## Build, test, hack

```sh
./install.sh --build-only          # matching app + resident, checkout in .nanoapps-compatible
./install-extension.sh --build-only # experimental query-based app + bridge, checkout in .nanoapps
tools/run_host_tests.sh            # AES and BLE parser unit tests, no iPod needed
# For Unicorn 2.1.4, build a separate extension that retains the functions the tests call
make -C .nanoapps/apps/aap_extension BUILD=build/emulator EXTRA_CFLAGS=-fno-inline
NANOAPPS=.nanoapps-compatible AAP_EXTENSION_BUILD=.nanoapps/apps/aap_extension/build/emulator \
  python3 -m unittest discover -s tools
python3 tools/package_release.py  # app and source ZIPs
tools/ui_preview/                  # render the page on the desktop (see tools/README.md)
```

| Folder | |
|---|---|
| `app/aap_ctl/` | the app: the page (`aap_ui.c`), the model table, generated icons, fonts and pictures |
| `integration/` | the resident modules and the NanoApps patch ([README](integration/README.md)) |
| `docs/` | [how it works](docs/ARCHITECTURE.md), [the AAP protocol notes](docs/PROTOCOL.md), [artwork](docs/ASSETS.md), and the [research log](docs/research/README.md) |
| `tools/` | tests, the desktop preview, asset generators, the flight-recorder reader |
| `research/` | the reverse-engineering phase: firmware scripts and early probes. Historical, and some of it crashed the iPod |

## Ideas

Not promises, in the order I would do them: an Adaptive noise level slider; live in-ear status for each bud;
more settings (Personalized Volume, volume swipe, tone volume, press speed and hold duration, sleep detection);
pausing music when a bud comes out. Not planned: renaming the AirPods and the hearing-aid features, which need
an enrollment from an iPhone.

## Credits

- [NanoApps](https://github.com/nfzerox/NanoApps) by nfzerox and contributors: the platform that makes this
  possible. Its own thanks go to nano7-untethered, andrew867's NanoApps, NanoBtFix (Merquice), nano7-a1717-dock,
  nano7kit (Shimku) and ipod_sun (ninjaprawn); NanoBtFix's work on this device's Bluetooth was the foundation.
- [LibrePods](https://github.com/kavishdevar/librepods) by kavishdevar: its documentation of the AirPods protocol
  made this possible. No code was copied.
- [blueth4w](https://github.com/kilo2071/blueth4w) (kilo2071) showed the nano's Bluetooth stack could be understood;
  [wInd3x](https://github.com/freemyipod/wInd3x) (freemyipod) made the firmware readable.
- [Inter](https://github.com/rsms/inter) typeface, [LVGL](https://github.com/lvgl/lvgl).

## License

MIT, see [LICENSE](LICENSE). Apple's artwork and third-party components have their own terms, see
[NOTICE.md](NOTICE.md). Apple, AirPods and iPod are trademarks of Apple Inc.
