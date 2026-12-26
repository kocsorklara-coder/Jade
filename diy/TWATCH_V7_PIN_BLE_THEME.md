# T-Watch S3 Professional V7 — Secure PIN & Trusted Pairing

Incremental patch for the V6 Fluid Graphics & Smart Time tree. All changes
are board-scoped. The original signed OTA procedure, wallet PIN server,
attempt limits, PIN length, PIN verification/confirmation, seed handling,
Secure Boot, Flash Encryption, NVS encryption, debug configuration, watch
mode, critical transaction/OTA touches and existing theme IDs are preserved.

## PIN input

Secret six-digit PIN entry (unlock, create/confirm and wallet-erase PIN)
uses a 240x240 layout with masked progress, a 56px center digit, large
minus/plus controls, a separate Back/Cancel and Next/Done button. The
center number itself is not a hidden Enter button. Random initialization
at each position, six-digit completion, back/cancel semantics and PIN
attempt warnings retain the existing Jade model. Accepted digits are
not printed in the progress label; going back clears the uncommitted
slot. The nonsecret reset challenge, numeric indices and word-number
entry retain the legacy layout.

Four board-specific button events replace generic SELECT for this screen.
While the main task handles a touch, input is disarmed. The GUI re-arms
it only after processing the next display update. A waking tap,
touch which began disarmed, stale sample, screen change, drag, failed
event post or other event ID cannot advance the PIN. A failed event post
can retry with a fresh press. Crown HOME is not enabled on PIN entry.
No PIN values are persisted by this UI.

## Bluetooth

Secure Connections, MITM, encrypted/authenticated GATT and bonding
configuration are not relaxed. For a **new** bond, match the six-digit
numeric-comparison values displayed on both devices, confirm on the
phone and hold Pair on the watch for three seconds. Do not manually
type the comparison value anywhere. Deny defaults to selected.
The watch's separate confirmation on a first bond is necessary; a phone
confirmation alone cannot authenticate the connection. The watch rejects
the request if the confirmation screen is superseded, stealth is active,
BLE stops, or the 25-second window expires. Each challenge has its own
two event IDs so stale approval events from a different challenge cannot
authorize it. No numeric comparison value is written to the T-Watch log.

A normal reconnect uses the existing stored cryptographic bond. The
previous repeat-pairing handler silently deleted the old bond; T-Watch
now returns BLE_GAP_REPEAT_PAIRING_IGNORE, leaving it intact. Explicit
Reset Pairings requires local three-second confirmation. A genuinely
lost/mismatched bond may require the user to forget the watch on the
phone and reset pairings on the watch, then complete fresh numeric
comparison. There is no auto-acceptance based on an address/name, no
Just Works fallback introduced, and no new radio or network interface.
If the phone/app repeatedly requests a genuinely different bond, the
firmware cannot safely treat it as an authenticated reconnect. Real
Blockstream Wallet testing is still needed to establish the reported
duplicate prompt's cause.

## Jade Green

The original Jade Green RGB565 theme is available as theme 5 (sixth
option). Professional Gold (0), Bitcoin Orange (1), Liquid Blue (2),
Cypherpunk Black (3) and Open-Source Opal (4) retain existing stored IDs.
No storage migration is needed. The V6 fluid carousel inherits the
restored Jade Green palette, as do the regular Jade menus.

## Verification

Run the host tests with cc and Python:
- python tests/test_twatch_v6_host.py
- python tests/test_twatch_v7_host.py

The V7 suite compiles extracted real PIN model, touch handler and BLE
callback with mocked hardware/GUI. It covers random selection, masking,
Back/Cancel, six digits and reset; one event per rendered selection,
wake, stale samples, activity changes, legacy three-second approvals,
repeat bond refusal, first confirmation, previous challenge event
rejection, denial, timeout, invalid code and stealth rejection.
These are not a full ESP-IDF build or hardware security audit.

After the signed OTA, test with a disposable wallet before real funds:
enter/set/confirm PIN, verify back/cancel and last-attempt warning,
try rapid taps, test first/reconnect BLE and reject a mismatched code,
then lock, reboot, reconnect, exercise the existing critical hold and
verify the six themes. If valid reconnect fails, forget the phone bond
and reset pairings deliberately (do not reset the wallet/erase flash).
