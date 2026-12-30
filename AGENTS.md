# AirPods engineering context

Read this file and [integration/README.md](integration/README.md) before changing
the app, resident bridge, composer, or installer.

## Boundaries

- The app is `app/aap_ctl/`; its source folder identity is `aap_ctl`, display
  name `AirPods`, bundle ID `org.nanoapps.aap_ctl`, and package folder
  `AirPods.nanoapp`.
- The app reads a versioned resident service through `aap_resident_transport`.
  It must not assume that an absent service means a transport will start.
- A hardware test used an older AirPods app compiled against a snapshot-first
  shared layout with a newer AirPods-first resident; its transport lookup
  returned null in ARM emulation and the device app did not show its
  connection. The current query-based app and a resident that answers its
  service query passed ARM emulation and one hardware test: the user confirmed
  app connection, audio, Layouts ordering and the existing theme. This does not
  verify other install orders, all AirPods controls, or automatic injection.
- `integration/aap_extension.c` is an experimental relocatable bridge for an
  existing legacy AAP transport. It chains the original resident entry, finds
  exactly one compatible shared block, refuses unknown layouts and existing
  services, wraps `hb_shared.trace` with compare-and-swap, and forwards
  ordinary trace events.
- The app installs its own resident support: `app/aap_ctl/aap_install.c` appends the add-on in
  `integration/compatible/system/airpods_extension/` to the installed resident. Keep the record in
  `airpods_extension.h` stable and raise `AIRPODS_EXT_VERSION` with every change to the add-on or the modules it shares
  with the integrated resident. It must contain no code that matches Themer's registration-call pattern.
- The bridge does not start a second transport or patch Bluetooth instructions.
- Themer's source is at github.com/ZanuZoss/Themer; its V10 patcher appends to the
  resident and redirects the unique app-registration call, so keep that call
  sequence unique and the resident span under 256 KiB. `themer_carry.py` mirrors
  it for resident replacement. Layouts and AirPods must preserve existing Home, shared-state, service, and resident entry behavior.
  Independent injection chains must share resident identity and hook checks,
  never replace the resident wholesale.
- The extension's hardware publication path is disabled. The separate release
  installer can replace the resident and includes the stock-path volume fix,
  enabled by default. The matching 1.1.3 app and resident booted and connected
  to AirPods on one nano after an upgrade from 0.1.2. Offline
  composition does not prove resident identity, Themer compatibility, Layouts
  coexistence, reboot safety, or recovery.

## Persistent data and markers

- The app's primary state is resident-owned AAP transport state, not a private
  app directory.
- Optional resident markers are `/Apps/Data/btlog.off` and
  `/Apps/Data/did.on`; `/Apps/Data/airpods-stock-volume-sync.off` disables
  volume sync. `/Apps/Data/airpods-volume-outbound.on` opts in to nano-to-AirPods
  sync and `/Apps/Data/airpods-volume-half-on-connect.on` to the unfinished
  halfway option. No marker belongs in a release ZIP by default.
- Preserve existing app folders and `/Data`; the user package contains only app
  files and an empty Data directory.

## Build and tests

- `./install-extension.sh --build-only` overlays and builds app plus resident extension
  in `.nanoapps`; it makes no iPod writes.
- `./install.sh --build-only` builds the matching app and replacement
  resident in `.nanoapps-compatible`; other installer modes can write to a device.
- `NANOAPPS=.nanoapps-compatible python3 -m unittest tools.test_stock_volume_emulator`
  tests the integrated stock-path bridge with Unicorn.
- `NANOAPPS=.nanoapps-compatible python3 -m unittest tools.test_handoff_emulator` tests device handoff.
- `NANOAPPS=.nanoapps-compatible python3 -m unittest tools.test_auto_emulator` tests ear detection, reconnecting and
  the volume limit.
- `NANOAPPS=.nanoapps-compatible python3 -m unittest tools.test_app_loading_emulator` tests making room for big apps.
- `NANOAPPS=.nanoapps-compatible python3 tools/test_aap_install.py` tests the app's resident installer, and
  `tools/test_addon_emulator.py` boots its result in Unicorn. `RESIDENT_SAMPLES` and `THEMER_PATCHER` add real files.
- `python3 tools/test_compose_resident_extension.py` tests offline composition
  without Unicorn.
- `tools/run_host_tests.sh` runs host protocol and parser tests.
- For Unicorn, build a separate extension with
  `make -C .nanoapps/apps/aap_extension BUILD=build/emulator EXTRA_CFLAGS=-fno-inline`.
  Run `NANOAPPS=.nanoapps-compatible AAP_EXTENSION_BUILD=.nanoapps/apps/aap_extension/build/emulator python3 -m unittest discover -s tools`.
- Cross-project Layouts/Themer emulation is run from the NanoApps checkout:
  `AAP_EXTENSION_BUILD=/path/to/aap_extension/build python3 -m unittest
  test_layouts_airpods_integration`. It verifies distinct app identities,
  resident hook ownership, and Layouts/AirPods composition in both orders.
  It does not verify the original closed-source Themer on hardware.
- Offline composition tests: build with `./install-extension.sh --build-only`, compose
  only to a new local path, and retain the exact base resident and output.
- Do not present build-only or emulator success as device-install readiness.

## Release and compatibility rules

- `python3 tools/package_airpods_release.py` builds `build/packages/AirPods-G7.zip`
  and `build/packages/AirPods-G7-source.zip`.
- `python3 tools/package_release.py` builds and verifies the 1.1.4 app ZIP
  and developer source ZIP. Both release scripts require Apple
  product images and icon art. Keep the generic mode available for local builds.
- The 1.1.4 ZIP has only `Apps/AirPods.nanoapp` and the read-me; the app adds its resident support itself. Use `--replace-resident BACKUP` only for deliberate
  combined installs with a matching backup off the device.
- The user ZIP contains `AirPods-G7/Apps/` and `AirPods-G7/Data/`, no resident,
  and no existing user data.
- Keep `tools/release-files.txt` in sync with tracked source files and required art.
  Exclude local checkouts, backups, build outputs, caches and firmware.
- Keep resident recovery explicit and checked. Do not run any replacement or
  `--restore-stock` workflow without an identified, recoverable resident and
  hardware validation.
