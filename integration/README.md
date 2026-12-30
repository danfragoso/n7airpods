# Integration

This directory is the source for the AirPods relocatable resident extension. `install-extension.sh` copies it into a pinned
NanoApps checkout for compilation; it no longer adds AirPods code to `system/silver_resident.c` or builds a
replacement resident. The 1.1.4 installer instead uses `compatible/` to build the working resident's AirPods and
snapshot services against NanoApps `31946cd`. The archived `upstream/` sources are from 0.1.2 and are not used by
the 1.1.4 installer. The stock-path volume bridge is enabled by default and can be disabled with
`/Apps/Data/airpods-stock-volume-sync.off`.

## The add-on

The app carries its resident code as an add-on and installs it itself, so users copy one folder. The add-on
(`compatible/system/airpods_extension/`) is built from the same sources as the integrated resident.

**Installing** (`app/aap_ctl/aap_install.c`). The app checks the installed `/Library/resident.hbapp` as the boot loader does
and appends the add-on behind it, as Themer and Layouts do. The add-on becomes the file's entry and calls the
entry it took over. Every existing byte stays, except in three cases:

- An older AirPods add-on at the end of the file is replaced.
- An older one that others were added behind is switched off with a flag, and the new one goes to the end.
- The AirPods code built into releases 0.1.2 and 1.1.3 is switched off. It is recognised by the exact code at 4 or 6 places.

Any other resident with AirPods code is refused. The old file is first saved to `/Library/resident.hbapp.airpods.bak`. Both
files are read back and compared; if the new one is wrong, the old one is put back. Losing power during the write leaves
no usable resident until NanoApps is reinstalled.

**Running.** After the resident has set itself up, the add-on wraps the Home controller's dispatch and message
slots, the volume setter (on top of the EarPods hook, if present) and the trace function that answers service queries.
It has its own task and timer. If the Home slot does not point into this resident, the shared block is not the known
version, or AirPods support already runs, it does nothing. Trace tags: `APXARMED`, `APXBT`, `APXVOL`, `APXREADY`; the
app logs `AAPSETUP` with the `aap_install_t` status.

**Limits.** Themer accepts residents up to 256 KiB of memory; NanoApps 31946cd with the add-on needs 223 KiB. The app
is close to the 1 MB loader limit (`tools/test_app_memory.py`). Raise `AIRPODS_EXT_VERSION` with every change to the
add-on, or installed copies are not updated.

Tested on a computer only: 82 saved residents (33 taken, 49 with other AirPods versions refused), Themer's own
patcher before and after, and ARM emulation.

## Volume sync

Both directions require a unique AVRCP/A2DP peer with a matching resident-owned AAP channel.
`/Apps/Data/airpods-stock-volume-sync.off` disables both.

**When it starts.** Volume sync needs the AAP channel, which the resident opens about two seconds after the
AirPods' audio link comes up. A one-second timer on the Home controller drives this on every screen
(`hb_aap_background_poll`), faster while the channel is opening. The app and Home dispatch still poll too; a guard
drops overlapping polls. Trace tags: `AAPTIMER` when the timer is bound, then `AAPOPEN`, `AAPDONE` and `AVRCPPE`.
`AVSYNCER 1` means a volume change was dropped because no AAP peer was open. Confirmed on one nano,
alongside Themer and Layouts.

**Handshake.** The firmware accepts a write a few milliseconds before the channel is really open. In recordings, two of
three such early first frames were never answered, leaving the whole connection without settings, handoff or stem
volume. The resident now waits for the firmware's open event (`AAPEV`), and repeats the handshake (`AAPAGAIN`) up to
five times if nothing arrives within 1.5 seconds.

**After connecting.** The AirPods report their volume as they connect. Once the nano plays through them, its own volume
is set to that (`AVFIRST`), unless it was changed on the nano in the meantime.

**Themer.** Themer appends its extension to `/Library/resident.hbapp` and redirects one registration call; it keeps
the AirPods code. `--replace-resident` moves an installed Themer V10 extension onto the new resident
(`compatible/tools/themer_carry.py`). The output matched Themer's own patcher byte for byte, compiled on a desktop.

**Stems to nano (on by default).** The bridge consumes verified stock Bluetooth logger notifications and queues
volume changes to the existing EarPods task, which checks ownership again before applying them. Disconnects and
local volume changes invalidate queued events. It does not intercept AVRCP commands. The diagnostic marker
`/Apps/Data/avrcp-probe.on` also keeps it from starting.

**Nano to AirPods (opt-in, experimental).** Create `/Apps/Data/airpods-volume-outbound.on` and reboot. The sender
chains to the stock AVRCP receiver to match responses, sends one Set Absolute Volume command at a time, gives up
on an unanswered command after two seconds, and does not echo stem changes back. Remove the marker and reboot to
turn it off.

Known risk: the sender runs on whichever task noticed the volume change (or received the previous reply), which
is not always the AVRCP receive task. The native routine picks a transaction label before marking it busy, and
interleaved calls returned the same label in ARM emulation. A collision has not been observed on a device.
The firmware dispatch queue is not used here because it could hold a volume change for up to 2 seconds.

In one short hardware test on 2026-12-29 (firmware 1.1.2, before the merge with the 1.1.3 ownership checks), both
directions worked: the AirPods accepted all 23 nano volume commands and 12 stem steps moved the slider, with no
errors. After the merge and the switch to sending without the queue, a brief test on the same nano showed no
noticeable delay from nano to AirPods. Longer use has not been tested.

**Volume limit.** The AirPods' 0..127 always maps to the nano's whole 0..256 scale, and both directions stop at
Settings > Volume Limit or the lower maximum of some regions. The firmware ignores the setting for Bluetooth, so the
volume hook enforces it while the AirPods are connected. If the AirPods report more (a stem swipe, another device, or
as they connect), the nano sends them back to the limit, but only while it is the one playing. That correction needs
the outbound marker. The firmware also refuses to
set the limit during Bluetooth audio (its slider jumps to the maximum and nothing is saved), so the volume manager's
set-limit method is replaced while the AirPods are the output. Recorder marks: `AVLIMIT`, `AVLIMSET`. Tested on the desktop and in ARM emulation only.

**Halfway on connect (unfinished, leave off).** `/Apps/Data/airpods-volume-half-on-connect.on`, together with the
outbound marker, is meant to set both volumes to about 50% on connection. Connection detection only runs from the
UI dispatch hook, so it may never start, and it has not worked in a hardware test.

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

## Handoff between devices

Opt-in and experimental: create `/Apps/Data/airpods-handoff.on` and `/Apps/Data/did.on`, then reboot.

**The last device where play was pressed gets the AirPods.** Pressing play on the nano claims them once and asks
the other connected devices to let go. When another device takes them, the AirPods pause the nano; it accepts that
and claims nothing until play is pressed again. It also does not claim during a call on another device.

The nano must never answer a takeover with a new claim. The first version did, and a recorded session with an iPhone
shows the two trading the AirPods until both fell silent. It also ran from the UI poll, which sleeps with the screen,
so frames went out late and a press of play could be missed. Now the EarPods task notices playback changes and the
work runs on the Bluetooth task.

Confirmed on one nano with an iPhone: with `did.on`, both stay connected to the AirPods, each sees the other's
messages, and the AirPods honour the nano's claim. A session with an iPhone also confirmed
the current policy: claim, concede, and claim again on the next press of play. The claim needs the AAP channel, which is still opened from the UI poll: if the AirPods connect while the
screen is off, handoff starts when the screen next wakes.

The AirPods send their device list once, usually before the handshake is finished. It is noted then and acted on
afterwards. An earlier version ignored it, so after a reconnect the nano played without ever claiming the AirPods
(recorded). The list also names devices that are not connected. In the recordings, the byte after each address is 0
for those, 1 while connecting and 2 when connected. A device that connects while the nano holds the AirPods is told
that the nano is playing.

The policy and packets are in `aap_handoff.h`. Recorder marks: `HOLIST` (devices in the list), `HOSRC` (audio source
type, list position), `HOREL`/`HORELD` (message from another device), `HOACT` (`hoff_action_t`), `HOTX` (kind and
target, result) and `HOLAG` (ms the Bluetooth task took to run a request, when over 200).

## Ear detection and reconnecting

Both are settings of the nano, kept by the resident in `/Apps/Data/airpods-settings.bin` with the address of the last
AirPods, and shown in the app through ABI 12. The decisions are in `aap_auto.h`; the EarPods task runs them, so they
work with the screen off. A recording on one nano confirms both ear detection and reconnecting.

**Automatic Ear Detection.** Fewer AirPods in the ears than before pauses, if the nano is playing through them. It
resumes when as many are back, unless the user or another device intervened or five minutes passed.

**Connect to This iPod.** The AirPods hold two devices. In a recorded session a Mac joined as the third and the AirPods
dropped the nano, which stayed disconnected. Pressing play now does what tapping the AirPods in Settings > Bluetooth
does (`connectServices`), with one retry after 12 seconds. Nothing happens without a press, because reconnecting would
push out a device in use; nor with something plugged in or other Bluetooth audio connected. "When Last Connected"
also skips it if another device was playing or connecting when the link ended. After reconnecting, the handoff claim is
allowed even if that device is playing, as it is for any press of play in the 30 seconds before the control channel
is ready. Music that was already playing by then claims nothing.

Recorder marks: `AUTOCON` (1 play, 2 Connect button; result, -1 = no longer paired), `AUTOEND` (this iPod was last,
device count), `AUTOEAR` (1 pause, 2 resume; left and right).

## Memory for big apps

At boot the firmware sets aside 18 buffers of 1.36 MB for reading music and video ahead: 24 MB of its 42 MB heap. With
the resident and its icons loaded, about 2.3 MB is free, and Themer needs 3.9 MB in one piece.

When an app does not fit, the resident returns the fewest unused buffers that lie side by side and make room for it
(three for Themer) and loads the app again. `system/silver_resident/media_memory.h` removes them the way the firmware's
own trim does, under its lock. It never takes a buffer that holds audio, and keeps at least 13 in total and 4 unused.
The buffers go back to the firmware at the next restart; until then the freed memory is reused for the next big app.
If too few buffers are unused, the app does not open, as before. The trace ring records each attempt as `MEDIAMEM`:
unused, wanted and returned buffers, then the bytes needed.

The loader also used to refuse apps that would have fit, because the firmware reports its largest free block rounded
down to a power of two. If at least 1 MB would remain in total, the allocator now decides, and it fails cleanly.

Confirmed on one nano with Themer.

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
