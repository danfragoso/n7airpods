# Changelog

## Unreleased

- Build an experimental relocatable bridge that preserves the existing resident entry and trace callback.
  It exposes either of two compatible legacy AirPods state layouts through a versioned query and does not
  initialize a transport or install hooks when no compatible state is found.
- Add offline resident composition, duplicate-marker rejection, bounded shared-state checks, and synthetic
  emulator tests. These do not establish device compatibility.
- Disable device publication until Themer/Layouts coexistence and recovery are hardware-validated.

## 0.1.2 - NanoApps da072f0

- Migrated the resident integration to the latest NanoApps release build (`da072f0`,
  `da072f0159c5c1af324c8a679cc618624fa9007a`). The patch preserves NanoApps' current Bluetooth
  serial/RFCOMM modules and appends the AAP shared-state extension after the existing shared slots.
  AAP polling is integrated alongside the existing Bluetooth serial poll.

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
