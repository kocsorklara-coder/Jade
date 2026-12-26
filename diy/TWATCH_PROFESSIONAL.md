# LilyGO T-Watch S3 — DIY Professional V10 (integrated source)

Experimental community firmware based on the T-Watch S3 battery/touch/haptics branch
(`9c31b5467414083e284c7b222f2f4dd1adaf6263`) and Advanced Power v1.
Not official Blockstream firmware; not an independent security audit.

**V10 is the integrated source release (V5 Eco baseline plus V6–V10).** It contains the cumulative
Advanced Power, Professional v1, HOME, v2, v3 Stealth, v4 Classic and v5 Eco
changes. The latest design is the original Jade carousel with direct touch
swipes, a physical crown for HOME/watch mode, and an orange clock face with
selectable backlight-saving modes. The older patch instructions in the
version history are retained for existing patch-based installations only;
do not reapply them to this branch.

The project owner reported successful ESP-IDF 5.5.5 compilation, signed OTA
installation and physical operation of V5 Eco on a T-Watch S3. Extracted
host tests passed; this is not comprehensive device or security validation.
Battery runtime is not measured. The published source also includes the
T-Watch-only esp_psram component requirement for the reported build fix.

## V10 consolidated changes (26 December 2026)

- V6: [Fluid carousel and Smart Time](TWATCH_V6_FLUID_SMART_TIME.md).
- V7: [Secure PIN, trusted pairing, Jade Green theme](TWATCH_V7_PIN_BLE_THEME.md).
- V8/V9: BLE stable identity and authenticated transport, indication acknowledgement,
  RPC buffer accounting, and optional auth time compatibility. Time hints that
  require local review cannot silently change the clock.
- V9G: exact GDK RPC login allowlist, without extending it to file signing.
- V10: PMU temperature and system voltage mix-ins to the existing RNG; these
  are supplemental observable inputs, not credited as independent entropy.

The consolidated source is reconstructed from the project owner's local patch
and additional files against the verified V5 branch commit
`dd6a0df14fe799eb2367bed1b9a373f00b49d551`. Existing clock font contents are
preserved. The local signing-key path change is deliberately excluded.
No device-specific configuration, signing key, binary or fuse change is included.

Host checks: V6 graphics/time, V7 PIN/touch/legacy approvals/BLE policy, and
V10 GDK allowlist/transport buffer logic passed. The V6 harness was updated to
exercise the revised optional-auth time function; the V10 tests use a mock
parser for the buffer loop, not an actual CBOR or BLE integration test.
This consolidation has not been fully compiled under ESP-IDF or validated on
physical hardware; it is not an independent security audit. Use a disposable
wallet for full signed build and target testing before real funds.

## Features
- Direct-touch brightness page: five PWM levels or battery/USB-aware Auto, live
  preview, explicit Save and Back cancellation. Auto is not ambient-light sensing.
- AXP2101 battery %, battery/VBUS/system voltage, charge status, idle dimming and
  wallet-clearing reboot behavior from Advanced Power v1.
- Security Center available from Boot Menu, Options > Device > Settings, and
  Options > Device > Info, including before a seed is loaded. Reads actual
  Secure Boot v2, flash encryption mode, JTAG and ROM download eFuses. Also
  displays app/fuse security versions, the anti-rollback **build** flag,
  approval policy, Bluetooth/USB CDC/debug/NVS encryption build flags, running
  app version and full app ELF SHA-256 (not the signed OTA binary SHA-256).
  Virtual fuses are explicitly identified; a clear per-interface fuse is not
  proof of an accessible interface. No fuse is written by the Security Center.
- Numeric diagnostics: chip revision, CPU cores, reset reason, PSRAM, internal
  free RAM, largest DMA block. Power Info remains in Device Info.
- Marked critical buttons require a continuous direct 3-second hold with visible
  numeric countdown. Virtual navigation taps cannot authorize these buttons;
  moving, releasing early, a read error, excessive sampling gap, activity
  switch or failed event dispatch cancels the authorization. OTA and other
  marked critical actions use the same direct hold because the power crown
  is not a trusted GUI confirmation button. This is not a claim about all
  unmarked actions. Only the exact RPC GDK login challenge (32 bytes, specified prefix and derivation path m/1195487518) may bypass message confirmation; file signing and all other messages retain confirmation.
- Multisig Center: actual stored script variant, threshold, sorted/ordered
  policy, existing signer order, and fingerprint-match indicator. A fingerprint
  match is a review aid, **not** proof of key identity.
- Dedicated bottom-center HOME key (direct-touch mode). Supported dashboard,
  settings, preferences, session, Security Center and diagnostic screens unwind
  to the main dashboard; an uncommitted brightness/theme/preferences preview
  is discarded. HOME does not select, sign, delete or cancel a protected workflow.
  Tap on-screen controls to select; for digit/PIN entry tap the digit row and use
  the left/right strip buttons to change the value. Tap the splash to open Boot Menu.
  Active transaction, PIN, setup, multisig confirmation, and OTA workflows
  keep their own explicit navigation; some nested workflow/detail screens
  intentionally do not respond to HOME. A wake-only tap does not navigate.
- Gold professional startup wordmark and locked Watch Mode: original large
  digital clock glyphs, date, CET/CEST or UTC, explicit wallet lock state,
  charge information and HOME. Available only without decrypted wallet keys.
  Optional boot directly into the clock; default boot remains the wallet menu.
- Watch Settings in Display: three persistent DRV2605 haptic levels (Off, Soft,
  Normal), time zone, boot view, explicit Save and Back. A distinct finite
  vibration marks acceptance of the held input, not a successful signature.
  Low-battery haptic warning in Watch Mode.
- PCF8563 RTC: UTC synchronization through the existing set_epoch/auth time
  request, validated calendar, battery-low and oscillator-stop detection.
  Restore only a previously synchronized valid time; show SYNC TIME otherwise.
  Existing TOTP can use the restored system time. This does not add a separate
  OTP database or credential export. RTC time is not cryptographically attested.
- AXP2101: actual VBUS-good status, PMU die temperature diagnostics, disable
  unused LoRa ALDO4 rail, explicitly confirmed battery-only Power Off; clear
  decrypted keys first and reboot safely if shutdown fails. USB power keeps
  Lock / Restart available. Idle policy remains secure reboot or dim.
- Read-only BMA423 presence diagnostic; no motion wake, raise-to-wake, or
  automatic orientation until the vendor feature configuration and wake path
  can be validated on the physical target.
- No camera, QR scanning, lamp, autofocus, microSD or USB-host features were
  introduced. The unsupported USB Storage option is hidden; normal USB serial
  and BLE functionality remain. No LoRa, microphone or Wi-Fi feature added.
  No audio driver or motion sensor feature configuration is introduced.

## Build and update (integrated V10)

Use ESP-IDF 5.5.5. For a fresh source checkout:

```cmd
git clone --recurse-submodules -b diy/twatchs3-professional https://github.com/kocsorklara-coder/Jade.git Jade-TWatch
cd Jade-TWatch
python tools\mkdefaults.py configs\sdkconfig_display_ttgo_twatchs3.defaults NDEBUG SECURE
idf.py -D SDKCONFIG_DEFAULTS=sdkconfig.defaults reconfigure
idf.py menuconfig
```

The board defaults by themselves are not a production security configuration.
Check the generated configuration before building: ESP32-S3/T-Watch S3,
direct touch, Secure Boot v2, flash encryption release mode, NVS encryption,
ROM download restriction and debug disabled. Under Secure Boot, configure the
private signing key matching the existing device, stored outside Git. For an
existing provisioned device, preserve the original secure sdkconfig, signing
key and partition layout; do not regenerate or reprovision them. The repository
does not contain a device-specific signing key or a pre-signed firmware image.

```cmd
findstr /I "CONFIG_BOARD_TYPE_TTGO_TWATCHS3 CONFIG_DISPLAY_TOUCH_DIRECT CONFIG_DEBUG_MODE CONFIG_SECURE_BOOT CONFIG_SECURE_FLASH_ENCRYPTION_MODE_RELEASE CONFIG_SECURE_DISABLE_ROM_DL_MODE CONFIG_NVS_ENCRYPTION" sdkconfig
idf.py build
espsecure.py verify_signature --version 2 --keyfile C:/path/to/original-key.pem build/jade.bin
```

On Windows, if Ninja reports a command line that is too long, use the
existing CONFIG_AMALGAMATED_BUILD=y build option and reconfigure. The
T-Watch diagnostics' esp_psram dependency is included in main/CMakeLists.txt.

Only after a successful build and signature verification, update an already
provisioned test device through its trusted signed OTA path. Exit watch mode
and replace COMx with the device's actual serial port:

```cmd
python jade_ota.py --serialport COMx --skipble --noagent --fwfile-uncompressed build\jade.bin
```

Do not use raw writes, erase NVS, generate a different signing key or change
eFuses merely to update existing firmware.

## Validation status
The two variants were checked against verified GitHub source snapshots using
`git apply --check`. The extracted touch logic passed 14 mocked host cases
and the extracted brightness handler passed 8 mocked host cases. Previous
Advanced Power policy tests also passed. These tests are not a full ESP-IDF
compilation, target concurrency test, physical test or security audit.

Before using real funds:
- Build and verify signatures. Test on a disposable wallet first.
- Check every brightness value, cancel, save, reboot and idle wake, and Auto
  behavior with battery and USB. Check display readability and touch orientation.
- Compare all Security Center values with the device's actual provisioning state.
  Confirm the displayed SHA-256 is the app ELF digest.
- Check each menu in uninitialized, locked and unlocked states; Back must return
  to the originating menu. Check all label wrapping on the 240px display.
- Confirm tap, short hold, moving hold, read interruption, wake tap, activity
  switch and virtual navigation select cannot approve a marked critical action.
  Check a full uninterrupted 3s press, release and repeat behavior. Verify
  transactions, messages, OTA and fee warnings on disposable data.
- Verify independently the complete multisig descriptor, keys, derivations,
  script type, receive/change addresses and signer order against the coordinator.


## V2 incremental update (after Professional v1 and HOME fix)

Do not reapply v1. Keep the existing sdkconfig and signing key. From the existing
existing patch-based source tree:

```cmd
git apply --check Jade_TWatchS3_Professional_V2.patch
git apply Jade_TWatchS3_Professional_V2.patch
idf.py build
espsecure.py verify_signature --version 2 --keyfile C:/path/to/original-key.pem build/jade.bin
```

Only after a successful build/signature check, use the same signed OTA procedure
as before. Verify that the clock displays the correct date/time after a host
time sync and after a reboot, including TOTP with a disposable test credential.
Test charge detection, battery-only power-off and crown restart, dimming,
all haptic levels, boot preference, HOME and critical approvals. The RTC and
VBUS/PMU checks passed mocked register tests, including malformed calendar,
battery-low/STOP, DST transitions, failed writes and USB presence. These are
host tests; a full target build, power measurement and hardware validation
have not been performed.

## V3 Stealth — incremental update after V2

V3 supersedes the older bottom navigation strip and V2 watch-face design
described above. The whole 240 x 240 panel is now the application surface.
The clock shows only centered 24-hour time, date below, and battery percentage
and icon at the upper right. Unsynchronized time is shown as dashes.
The Brussels/UTC choice is retained, without a zone label. The dashboard
has directly tappable rows; menus have gold titles and dark cards. Back is
at the upper left wherever a cancellable menu provides it. Selectors use
local arrows or their explicit value area, not global navigation buttons.
Protected flows keep their own controls; a swipe or crown cannot authorize
a protected operation.

A short physical crown press returns from supported menus to the dashboard,
or toggles the clock when on the locked dashboard. A dimmed device may consume
the first press only to wake. Watch entry requires a successful crown press
on the root dashboard at least once. From an unlocked dashboard, Lock & Watch
requires a direct hold and clears the keychain first. Bluetooth is stopped
in the clock view; USB requests are limited to get_version_info and set_epoch.
Touch only wakes the display in this view. This is visual discretion, not
undetectability over USB. Clock mode uses the existing idle/backlight policy.
If necessary, tap the startup splash and use Boot Menu > Watch Settings to
restore On boot: Menu. Leave auto-watch off until physical crown operation
has been verified.

Apply only to the tree with Professional V2 installed. Do not change the
existing signing key, security configuration, eFuses or partitions. Set
CONFIG_DISPLAY_HEIGHT=240 in both the current sdkconfig and sdkconfig.defaults
(if present), replacing the old value of 200. The watch board defaults are
updated by this patch. Keep CONFIG_DISPLAY_WIDTH=240 and
CONFIG_DISPLAY_TOUCH_DIRECT=y. Run idf.py reconfigure and idf.py build,
then verify the app signature before using the existing signed OTA procedure.

Host tests exercised the actual extracted V3 crown, touch, raw navigation,
brightness and V2 RTC/PMU logic with mocks. They do not establish device
compatibility or a full firmware build. Before using a real wallet, test
the crown and edge cases (short/long, dimmed, wake, simultaneous touch,
activity switch), full-panel orientation, PIN entry, all protected holds,
all menus including Back, Bluetooth/USB transitions, OTA and boot recovery
on a disposable wallet. Exit the clock using the crown before OTA.

## V4 Classic — incremental update after V3 Stealth

V4 restores the Jade two-panel home carousel, system status bar, original
theme color, black backgrounds and white text instead of the V3 custom
cards/gold branding. The 240 x 240 panel remains fully usable. Tap the
highlighted (left) panel to open it, tap the preview (right) panel to advance,
or swipe horizontally to cycle in either direction. No bottom navigation
strip is restored. The minimalist white watch face keeps time, date and
battery percentage/icon, with crown-only exit.

Menu rows have full-width touch targets and original thin separators.
Back remains at upper left where appropriate. Word-labelled header actions
have wider targets. The native marquee pauses at both ends and moves only
when a single-line navigation label exceeds its available width. It is
enabled for the home labels, menu labels, settings values and read-only
diagnostic pages. Existing explicit scroll/wrap policies for custom
transaction, signing, recovery and OTA details stay in effect. Critical
button countdowns never receive a new marquee. The Boot Menu now supports
its five entries on the 240px panel (including Watch Settings for recovery).

Any genuine, accepted physical crown press in an opt-in menu verifies
the crown in this boot; the dashboard records that verification. From a
submenu a short press returns home. On the actual root, a short press
toggles to Watch Mode when locked; a persisted unlocked wallet is locked
first. A temporary signer still requires its original explicit hold
confirmation before clearing temporary keys. In Watch Mode a short
press exits; if dimmed, the first press may only wake the screen. If the
root press does not switch, open Options, use the physical crown to
return, then select Watch Mode from the home carousel. Peripherals
diagnostics reports a detected press. Do not enable auto-watch until
successful exit has been physically tested.

Apply this patch only to the V3 tree. No signing key, security/partition
configuration or 240x240 display config changes are required.
Host tests exercise the extracted crown and root logic, native marquee
(including explicit-handler precedence), touch/PIN/carousel/back,
brightness and RTC/PMU logic. Full ESP-IDF build and physical interaction
must still be verified, including signing/OTA and boot recovery on a
disposable wallet.

## V5 Eco — incremental update after V4 Classic

The clock digits are orange; the date, battery percentage and battery
glyph stay white against black. The original Jade status bar uses the
native crossed Bluetooth glyph in red when disabled, the normal
Bluetooth glyph in white when enabled, and the connected glyph in green
when connected. The root carousel accepts a left/right swipe over its
content area (30 px, predominantly horizontal); taps on the two panels,
PIN navigation, critical approval holds and crown-only clock exit retain
their existing behavior.

Watch Settings now provides a persistent Screen preference:
- Eco dim (default for existing preferences): minimum backlight PWM
  after 10 seconds of inactivity. The clock stays visible.
- Tap to wake: backlight fully off after 15 seconds of inactivity.
  Touch wakes the display without changing mode or approving any action.
- Normal: the usual 90-second idle dim.

A touch wakes a dimmed/off clock. As in V4, the first crown press while
dimmed/off may be consumed by wake; the next crown press exits the clock.
Normal brightness returns on wake or exit. The saved global brightness,
real wallet idle lock, existing NVS fields and crown behavior are
preserved. Existing radio-off/stealth restrictions remain in force.
While dark the clock skips battery telemetry; an awake Eco clock samples
battery about every 30 seconds. The LCD backlight minimum duty is 32/255
when PWM is available; this is not a measurement of total device power.
The GPIO fallback remains available if PWM fails. No deep sleep, light
sleep or additional hardware power-domain changes are made.

For historical patch-based installations only, apply V5 on top of V4 Classic.
The integrated branch needs no patches. No security, signing or sdkconfig
changes were introduced by V5. Host tests exercise the extracted timer/wake policy, BLE icon
states, touch/root gestures, crown, critical approvals, marquee,
brightness and RTC/PMU logic. Full ESP-IDF build, OTA and device tests
are still required. Test all three Screen preferences using a disposable
wallet, including repeated touch/crown wake, exiting the clock, return
to normal brightness, and actual BLE connect/disconnect. Battery savings
depend on the panel, software activity and actual backlight current;
runtime has not been measured.
