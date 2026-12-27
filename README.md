<p align="center">
  <img src="docs/images/hero.jpg" width="760" alt="An iPod nano 7th generation showing the AirPods page, next to AirPods Pro 2 in their open case">
</p>

# n7airpods

**AirPods controls for the iPod nano 7th generation.** Battery for each bud and the case, listening modes,
Conversation Awareness and more, in an iOS-style page on a 2012 iPod nano.

![license MIT](https://img.shields.io/badge/license-MIT-blue)
![iPod nano 7G](https://img.shields.io/badge/iPod%20nano-7th%20gen%20%C2%B7%20fw%201.1.2-lightgrey)
![status experimental](https://img.shields.io/badge/status-experimental-orange)

It is an app for [NanoApps](https://github.com/nfzerox/NanoApps), with an experimental relocatable resident bridge
for an existing AirPods control protocol (AAP) service. Nothing runs on the AirPods and nothing is needed from an
iPhone.

> **Experimental.** The bridge chains the existing resident entry and can expose a compatible legacy AirPods
> service without starting a second transport. It cannot currently add AirPods support to a resident without that
> service. Bridge publication and both installation orders have not been validated on hardware. The installer
> therefore builds only and makes no device changes. Read
> [Install](#install) before using it. This project is not affiliated with Apple.
>
> A Layouts hardware test booted with Themer, but the previously installed
> AirPods app used an incompatible shared-memory layout and did not show its
> connection. On a subsequent test, the current query-based app and matching
> resident displayed the connection and played audio. This covers one device
> and install order; updating the app alone is not sufficient.

## What it does

<p align="center"><img src="docs/screenshots/page.png" width="420" alt="The AirPods page: batteries, noise control, settings, about"></p>

- **Battery** for the left bud, the right bud and the case, with charging bolts. The case level comes from the
  AirPods' Bluetooth advertisements; the last known level is dimmed when it is stale.
- **Noise control**: Off, Transparency, Adaptive and Noise Cancellation, for the models that have them. The page
  follows changes made on the buds too (a stem squeeze moves the highlight).
- **Settings**: Conversation Awareness and Noise Cancellation with One AirPod, for the models that have them.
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
| Computer for the install | macOS (tested) or Linux (whatever NanoApps' own installer supports) |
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

```sh
git clone https://github.com/danfragoso/n7airpods.git
cd n7airpods
./install.sh --build-only     # builds app + extension; writes nothing to the iPod
```

`install.sh` uses NanoApps commit `da072f0`, applies the app's optional LVGL performance patch, and builds both
`aap_ctl.hbapp` and `aap_extension.hbapp`. The first run may install build dependencies and compile LVGL.
**It does not install, reboot, or otherwise write to a connected device.** For offline inspection only, provide a
resident slot copied from the device and a new output path:

```sh
./install.sh --compose-resident /path/to/resident.hbapp \
  --composition-output /path/to/aap-resident-candidate.hbapp
```

The composition preserves the resident's image and version and adds the extension with an entry-chain relocation.
The output must be a new path on a filesystem that supports hard links. It is not hardware-validated and must not
be published to the device yet: recovery, reliable resident identification, and compatibility remain unresolved.

Options: `--nanoapps DIR` (use another NanoApps checkout), `--no-apple-art` (leave out Apple's pictures, see
[docs/ASSETS.md](docs/ASSETS.md)). `--compose-resident FILE` requires `--composition-output FILE` and performs no
device I/O. The old `--restore-stock` and `--yes` options are intentionally removed: neither should replace or
overwrite an unknown resident.

### Prebuilt files

Run `python3 tools/package_airpods_release.py` to create:

- `build/packages/AirPods-G7.zip`: user ZIP containing `AirPods-G7/Apps/` and
  `AirPods-G7/Data/`, with `AirPods.nanoapp` but no resident or existing user data.
- `build/packages/AirPods-G7-source.zip`: cleaned developer and AI source package,
  including [AGENTS.md](AGENTS.md).

The ZIPs do not install a resident or replace `Library/resident.hbapp`. Do not install an older ZIP that
contains a full resident over a Themer- or Layouts-modified resident.

### Updating and removing

- **Update**: `git pull`, then `./install.sh --build-only` again.
- **Remove the app**: delete `Apps/AirPods.nanoapp` from the iPod's disk.
- **Resident recovery**: do not use an older `--restore-stock` installer. Preserve the existing resident and its
  backup; a recovery workflow must identify and restore the exact prior image.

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
| "Resident update needed" | The AirPods service is not available in the active resident chain. The current installer builds only; do not install an older full-resident ZIP over a modified resident. |
| A switch snaps back with "Could not reach the AirPods" | The change could not be sent. Wait for the connection and try again. |
| The switches do not reflect a change you made on your iPhone | The AirPods only announce their settings when they connect; nothing tells the nano about later changes. Reconnect to refresh. |
| Case battery is dimmed or shows "-" | The case only advertises while its lid is open or it is charging; the page keeps the last level it saw. |
| Something else | Read the device's log: in `.nanoapps`, run `./start trace 200`. The Bluetooth flight recorder is read with `python3 tools/btlog.py` (see [tools/README.md](tools/README.md)). Open an issue with what you see. |

For debugging, the resident looks for two optional marker files at the path `/Apps/Data/` on the iPod:
`btlog.off` turns the Bluetooth flight recorder off, and `did.on` turns on a Device-ID experiment that is off by
default ([docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#safety-rules-the-code-follows)). I have not exercised either
switch on a device.

## Build, test, hack

```sh
./install.sh --build-only          # app + relocatable extension built; no device writes
tools/run_host_tests.sh            # AES and BLE parser unit tests, no iPod needed
tools/ui_preview/                  # render the page on the desktop (see tools/README.md)
```

| Folder | |
|---|---|
| `app/aap_ctl/` | the app: the page (`aap_ui.c`), the model table, generated icons, fonts and pictures |
| `integration/` | the relocatable resident extension and the LVGL patch ([README](integration/README.md)) |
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
