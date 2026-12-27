# Integration

This directory is the source for the AirPods relocatable resident extension. `install-extension.sh` copies it into a pinned
NanoApps checkout for compilation; it no longer adds AirPods code to `system/silver_resident.c` or builds a
replacement resident. The 1.1.3 installer instead uses `compatible/` to build the working resident's AirPods and
snapshot services against NanoApps `31946cd`. The archived `upstream/` sources are from 0.1.2 and are not used by
the 1.1.3 installer. The stock-path volume bridge is enabled by default and can be disabled with
`/Apps/Data/airpods-stock-volume-sync.off`.

The bridge consumes verified stock Bluetooth logger notifications, requires a unique AVRCP/A2DP peer with a
matching resident-owned AAP channel, and queues volume changes to the existing EarPods task. The task checks
ownership again before applying the volume. Disconnects and local volume changes invalidate queued events. It does not install an AVRCP receiver hook or send registration
commands. The opt-in version worked on one device; this combined build and default-on mode need hardware tests.

| File | Build location | Purpose |
|---|---|---|
| `aap_extension.c`, `aap_extension.h`, `aap_extension.mk` | `apps/aap_extension/` | Extension entry, original-entry chaining, and legacy AAP service bridge |
| `aap_transport.c`, `aap_le.c` | `apps/aap_extension/` | Transport and LE implementation retained for future integration; not started by this bridge |
| `aes128.c`, `aes128.h` | `apps/aap_extension/` | LE advertisement decryption |
| `btlog.c`, `did_spoof.c` | `apps/aap_extension/` | Guarded Bluetooth recorder and opt-in Device-ID experiment |
| `aap_extension.h` | `apps/aap_extension/` | Private module interfaces |
| `hb_aap_shared.h` | `sdk/` | Versioned AirPods state read/written by the app and extension |
| `hb_extension.h` | `sdk/` | Trace-chained extension query protocol |
| `nanoapps-aap.patch` | applied with `git apply` | LVGL back-buffer optimization only; no resident source edits |

## Extension chain and services

The extension's relocatable entry first calls the entry already in the resident image. It then searches the bounded
resident image span for exactly one `HB_SHARED_MAGIC`/version match with a valid trace callback. If it cannot find
that unique shared block, it does not publish the AAP service.

If an AAP query service already exists, the bridge leaves it unchanged. Otherwise it checks the two known legacy
AirPods field offsets, requiring an in-image state with matching magic, ABI, size, and an in-image Thumb poll
function. It refuses incompatible or conflicting matches. For a valid legacy state, it wraps `hb_shared.trace`
using compare-and-swap, answers AAP queries with the existing state, and forwards other queries and trace events.
The existing resident remains responsible for the transport and background polling. The AirPods app validates
the query response and returned state ABI.

If no known compatible state is found, the bridge does nothing: it does not start a transport, patch Bluetooth
instructions, or hook Home dispatch. Unknown legacy layouts cannot safely be distinguished from a resident with
no transport, so first-install support needs a reliable resident capability/identity check. The dormant hook
implementation has not been proven safe for concurrent instruction execution. These checks do not prove that
arbitrary residents are compatible.

## Build and verification

```sh
./install-extension.sh --build-only
```

The build produces `apps/aap_ctl/build/aap_ctl.hbapp` and
`apps/aap_extension/build/aap_extension.hbapp`. The extension is not a full resident image and must not be copied
to `/Library/resident.hbapp` by itself. `install-extension.sh --compose-resident BASE --composition-output OUT` can make an
offline candidate from a checksummed resident file; its Python composer mirrors the Layouts in-memory composer.
The output must be a new path on a filesystem that supports hard links; an existing file is never replaced.
The extension installer intentionally performs no device writes. The composed image and recovery/publication path still need
hardware tests, including Themer and Layouts install orders.

For bridge and shared-prefix boundary tests, keep the emulator binary separate from release builds.
After the normal build, run `make -C .nanoapps/apps/aap_extension BUILD=build/emulator EXTRA_CFLAGS=-fno-inline`
and `AAP_EXTENSION_BUILD=.nanoapps/apps/aap_extension/build/emulator python3 -m unittest tools.test_aap_extension_emulator`
from this project's root. These tests require Unicorn 2.1.4 and `arm-none-eabi-nm`.

## Compatibility boundaries

- Structural validity alone does not establish runtime compatibility; the actual mounted resident has not been
  identified or tested with this bridge. Published shared layouts cannot be identified safely by version alone.
- This bridge does not install Home or Bluetooth hooks. It preserves the previous trace callback and the existing
  resident entry, but has not been tested with the original Themer on hardware.
- No claim is made that every Themer build, arbitrary resident, or arbitrary mixture of patches works. The current
  evidence is an offline build and source-level guards; hardware tests are still required.
