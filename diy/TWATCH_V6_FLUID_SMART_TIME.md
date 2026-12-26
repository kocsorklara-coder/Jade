# T-Watch S3 Professional V6 — Fluid Graphics & Smart Time

Incremental update for V5 Eco (published base dd6a0df14fe799eb2367bed1b9a373f00b49d551).
No signing key, bootloader, secure boot, flash encryption, ROM download, JTAG,
NVS configuration, partitions, transport configuration or wallet signing logic
is changed. No new RPC, network client, automatic Bluetooth activation, or
background network scanning is added.

## Fluid Graphics

The 240x240 touchscreen home uses four cyclic, theme-colored rounded cards:
Setup/Ready/Session, Options, Security, Watch Mode/Lock & Watch. Antialiased
original line-art masks and text use 24,496 bytes of packed flash coverage data;
their generator requires Pillow only when regenerating. Rendering borrows the
existing RGB565 framebuffer (no new full-screen buffer). A swipe follows the
finger and settles on a card; a side tap moves one card, a stationary center
tap opens the selected menu. Swipe the card area, not the status bar or footer.
Neighbor cards are deliberately cropped; all labels fit when centered.
The original watch face, status bar, long-label marquee, native menus and all
critical confirmation screens remain native. No camera-specific features.
A non-framebuffer configuration keeps the V5 home instead.

The main dashboard consumes a dedicated index, never a generic select,
transaction approval, signing or OTA event. A waking tap, vertical gesture,
interruption, stale sample, release after a screen change or moving card cannot
open a card. Root crown behavior and the V5 3-second approval paths are unchanged.

## Smart Time

Watch Settings → Time & RTC shows the current UTC snapshot, RTC calendar
integrity, last RTC-set marker, and a manual UTC editor. Edit one field at a time
by tapping the field row and +/-; review the exact UTC date/time with the
existing critical 3-second hold. Wallet must be locked to make a local change.
Existing Brussels daylight-saving display behavior is unchanged.

Existing set_epoch and optional auth_user epoch inputs use the same policy:
- Full unsigned epoch validated before casting, RTC I/O or setting system time.
  Supported UTC range 2020-01-01 through 2099-12-31.
- If the system clock and validated RTC are both invalid, an existing host
  time request can bootstrap the RTC, provided it is not below the last
  verified RTC-set marker.
- Normal remote synchronization is constrained to 120 seconds of the running
  RTC and at most 2 seconds backward relative to system time. A remote fine sync
  never rewrites the RTC or NVS; repeated remote requests cannot shift the RTC
  anchor. It can still shift displayed system time inside that bounded window.
- A larger adjustment, clock rollback, or failed RTC while running returns a
  clear RPC error; lock the wallet, set UTC locally, then retry the wallet app.
  This also affects auth_user requests carrying an out-of-policy epoch.
- On bootstrap/local set, stop the PCF8563, write the calendar, restart, and
  verify the RTC readback and NVS marker before changing system time. A failed
  write retains the old marker and attempts to stop the RTC; if a bus fault also
  prevents invalidation the RTC state is uncertain and must be checked.
- The RTC can maintain the time only while its hardware supply remains alive.
  A completely discharged battery cannot provide a reliable UTC reference.
  Host epoch is not authenticated as real time, especially on first recovery;
  use a trusted phone/computer, or set and check UTC locally. The marker is
  only a lower bound from the last RTC set, not a current time oracle.
- Watch Mode still stops BLE and permits only the pre-existing USB methods
  allowed in V5, including set_epoch. A compatible client must actually send
  the epoch. There is no new background phone pairing or time server.
  No unsolicited host confirmation is displayed or accepted in stealth mode.
  No new system-time setter is invoked during the serialized signing process.
- RTC is a drift anchor, not a cryptographically authenticated source; any
  time-dependent use, including TOTP, requires independently correct time.
  No RTC power-rail changes or forced low-battery shutdown: available board
  documentation does not establish RTC retention through complete depletion.

## Validation

Run `python tests/test_twatch_v6_host.py` with GCC/Clang-compatible cc on
a host. The test compiles the actual renderer/gestures and RTC/RPC policy with
hardware stubs and UBSan, tests the 240x240 framebuffer bounds, palette,
navigation, stale/wake/vertical gestures, activity generation, epoch limits,
calendar leap day, no remote RTC ratchet, readback and failure handling.
It is not a full ESP-IDF build or hardware security audit.

Before using real funds, build and verify both signed binaries using the
existing key, update with the established signed OTA path, and test with a
disposable wallet: every main card and crown navigation, lock/watch wake,
large/small/rejected date changes, cold boot with a valid RTC, reboot with
invalid RTC, BLE/USB unlock with a real client, signing/rejection/critical
hold, TOTP if used, and OTA. Do not erase flash or modify eFuses.
