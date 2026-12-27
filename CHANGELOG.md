# Changelog

## 1.1.3 - NanoApps 31946cd with compatibility changes (#7)

- Add stock-path AirPods volume-swipe synchronization to the working resident, enabled by default with an opt-out.
  It does not intercept AVRCP commands or alter play/pause and skip handling.
- Keep the NanoApps base at 31946cd. USB app updates leave the resident in place. A combined USB update
  requires an exact external backup and refuses to downgrade the installed resident.
- Require a resident-owned AirPods channel for volume updates. Drop queued changes on disconnect and
  let the off marker override legacy sync.
- Retry Home view refreshes at most 20 times after loading a layout. Resume saves after failed recovery
  or a missing timer. Replacing an unknown resident can still remove its modifications.
- Add a matching app/resident prebuilt ZIP and a developer source ZIP. Both include verified Apple artwork.
  Limit developer ZIPs to the tracked files in the release manifest.
- Verified an upgrade from 0.1.2 and AirPods connection on one nano. On first connection the page can briefly
  show placeholder images until the model is identified.

## Unreleased extension work

- Build an experimental relocatable bridge that preserves the existing resident entry and trace callback.
  It exposes either of two compatible legacy AirPods state layouts through a versioned query and does not
  initialize a transport or install hooks when no compatible state is found.
- Add offline resident composition, duplicate-marker rejection, bounded shared-state checks, and synthetic
  emulator tests. These do not establish device compatibility.
- Preserve the build-only extension workflow as `install-extension.sh`; it does not publish to a device.
- Keep upstream 0.1.2 installer sources separately from the experimental extension sources.

## 0.1.2 - NanoApps 31946cd

- Default to the prebuilt app and resident. Running `./install.sh` verifies and extracts the ZIP for manual copying.
  Use `--from-source` for USB installation. Check packaging imports before changing the resident (#2).
- Wrap the resident with NanoApps version metadata and checksum for disk installation.
- Integrate #6 by @devaudrey and update to NanoApps `31946cd`. Preserve Bluetooth serial polling and the
  Bluetooth and network shared slots. Use a portable memory barrier for host tests.

## 0.1.1 - NanoApps 1.1.4

- Moved to NanoApps 1.1.4 (`40e92c8`). The 0.1.0 installer pinned NanoApps 1.0.1, so on an iPod already running
  a newer NanoApps it replaced the resident with an older one and lost what 1.1.x added (iOS app support,
  Lightning EarPods, the H2 AirPods Bluetooth fix, status-bar icons). `--restore-stock` now restores the 1.1.4
  resident as well. The patch makes the same five changes; only its context moved.

## 0.1.0 - first public release

- AirPods page for the iPod nano 7G (NanoApps app `aap_ctl`): battery for left bud, right bud and case with
  charging state; name, model, serial and firmware; listening mode (Off, Transparency, Adaptive, Noise
  Cancellation, per model); Conversation Awareness and Noise Cancellation with One AirPod.
- Case battery and lid state from BLE advertisements, exact levels with the AirPods' proximity key.
- Resident modules for NanoApps: the AAP L2CAP channel, the LE listener, a Bluetooth flight recorder.
- iOS-style UI with the Inter typeface, 60-fps-class scrolling (cached page, direct RGB565 present), animated
  selection and switches, press feedback.
- `install.sh` builds everything from source against a pinned NanoApps commit and installs it;
  `--build-only`, `--no-apple-art` and `--restore-stock` options.
- Tested on an iPod nano 7G (A1446), firmware 1.1.2, with AirPods Pro 2 (USB-C). Other models are in the capability
  table but unverified.
