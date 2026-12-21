# LilyGO T-Display S3 Pro Camera — DIY Professional

This experimental community fork targets the LilyGO T-Display S3 Pro Camera with the GC0308 or OV5640 module. It is not official Blockstream firmware and has not undergone an independent security audit. Do not install on official Jade hardware.

## Features

- Direct touchscreen navigation, including camera controls and HOME navigation. HOME cancels unconfirmed settings changes in the supported menus without bypassing sensitive-operation confirmations.
- Centered **PROFESSIONAL / DIY Edition** branding beside the Jade logo and gold startup branding; warm gold (#E7BD73) independent of the selected UI theme.
- Camera and Bluetooth coexistence fixes, fast preview, bounded frame recovery and numeric diagnostics.
- OV5640 autofocus with verified burst upload and native fallback; GC0308 remains fixed-focus.
- Adjustable display brightness, battery/charging readout, power management and external-power-aware camera lamp.
- Security Center (actual secure boot, flash-encryption mode and eFuse readout); Hardware Diagnostics. Both are accessible before loading a seed via Options → Device → Info. Security Center is also accessible via Options → Device → Settings. The Security Center also displays the approval policy, compile-time interface/debug flags, running firmware version and app ELF SHA-256 (not the signed OTA file hash).
- S3 Pro final transaction and message confirmation: physical button or an uninterrupted three-second touch hold with visible countdown. Other marked critical controls, including OTA approval, require the physical button on S3 Pro. A cancelled, interrupted or moved hold must not authorize. Explicit message-signing confirmation is required even for GDK login challenges on S3 Pro, which may change the companion-app flow.
- Multisig Center: display the registered script variant, threshold, signer order and whether the reviewed signer is identified as this wallet. These are review aids, not a substitute for checking every cosigner key and derivation against an independently trusted wallet policy.
- Storage PSBT handling: reject malformed binary SD PSBTs instead of falling back to base64, and clear the allocated file buffers and serialized output after use.
- QR illumination/contrast hints, without modifying QR payloads or the entropy collection path.
- Experimental microSD support: card information, PSBT signing/export, single-signer xpub export and standard sorted BIP48 Bitcoin multisig descriptor export. Existing signing confirmations remain required. No USB-host/OTG activation is introduced by these SD actions.

Touch, camera, Bluetooth, AF, lamp, Security Center and diagnostic screens have been exercised by the contributor on hardware across the preceding development builds. A microSD card was not available for end-to-end testing: **PSBT signing and Sparrow import remain experimental**. Test with disposable wallets and test transactions; independently verify receive/change addresses and transaction outputs. The published branch reproduces the source patches and build fix, not a byte-for-byte verified binary. The final combined approval, multisig and Security Center changes were reported working by the contributor; no independent audit or fresh full ESP-IDF build has been performed for this publication. MicroSD compatibility remains subject to end-to-end testing.

## Build (Windows ESP-IDF command prompt)

This branch is based on the Jade source used with ESP-IDF **v5.5.5** and the managed esp32-camera **2.1.7** component. Check `main/idf_component.yml` before building. Use a fresh clone to avoid stale board configurations and previously modified managed components.

```cmd
git clone --recursive -b diy/s3pro-professional https://github.com/kocsorklara-coder/Jade.git
cd Jade
git rev-parse HEAD
idf.py --version
```

For an already provisioned DIY Secure Boot V2 device, use the **same private signing key** that originally provisioned the device. Never generate a replacement key for an OTA update. Keep keys offline and outside the repository. For a new blank device only, generate a unique RSA-3072 signing key (see [DIY security instructions](README.md#enabling-secure-boot)); never overwrite an existing key. Set the local `CONFIG_SECURE_BOOT_SIGNING_KEY` entry in `tools/mkdefaults.dat.json` to the absolute path of your own key, using forward slashes on Windows. Do not commit that local change.

```cmd
python tools\mkdefaults.py configs\sdkconfig_display_ttgo_tdisplays3procamera.defaults NDEBUG SECURE
findstr /I "CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA CONFIG_CAMERA_AF_SUPPORT CONFIG_GC0308_SUPPORT CONFIG_OV5640_SUPPORT CONFIG_BT_ENABLED CONFIG_DISPLAY_TOUCH_DIRECT CONFIG_DEBUG_MODE CONFIG_SECURE_BOOT CONFIG_SECURE_FLASH_ENC_ENABLED CONFIG_SECURE_FLASH_ENCRYPTION_MODE_RELEASE CONFIG_SECURE_DISABLE_ROM_DL_MODE CONFIG_NVS_ENCRYPTION" sdkconfig
```

Verify the board, camera and touch options and that Secure Boot V2, signing, Release-mode flash encryption and ROM Download disable are configured. `CONFIG_DEBUG_MODE` must not be set. A build configuration alone does not prove that the real eFuses have been provisioned.

The dependencies are downloaded by configuration. The fork may not have release tags, so fetch the official upstream tags first (this does not merge or modify the checked-out source). Reset the defaults path left by `mkdefaults.py` and give the build an explicit version ending in DIY, based on the nearest upstream version tag and checked-out Git revision. Stop if the tag lookup fails:

```cmd
git fetch --tags https://github.com/Blockstream/Jade.git
git describe --tags --match "1.*"
for /f "delims=" %V in ('git describe --tags --match "1.*"') do set "JADE_DIY_VERSION=%V-DIY"
idf.py -D SDKCONFIG_DEFAULTS=sdkconfig.defaults -D PROJECT_VER=%JADE_DIY_VERSION% reconfigure
python tools\prepare_s3pro_camera.py
idf.py build
```

The driver preparation step applies the release-build logging TAG fix and the verified AF burst uploader to the pinned managed component. It validates source anchors, saves originals and is idempotent on a fully prepared checkout. Do not run it against a different camera release. If dependency regeneration restores those sources, start with a clean checkout and reapply the preparation step. It does not change logging configuration, cryptography, signing or entropy collection.

Verify the signatures against your own signing key before installation (use absolute paths):

```cmd
espsecure.py verify_signature --version 2 --keyfile C:/path/to/your-key.pem build/bootloader/bootloader.bin
espsecure.py verify_signature --version 2 --keyfile C:/path/to/your-key.pem build/jade.bin
```

## Upgrade an already provisioned device

Use the signed OTA app image only, never raw flash writes to a release-encrypted, ROM-download-disabled device. Disconnect other serial hardware if necessary and find the device's actual COM port:

```cmd
python -m serial.tools.list_ports -v
python jade_ota.py --serialport COM9 --skipble --noagent --fwfile-uncompressed build\jade.bin
```

COM9 is only an example. The serial OTA preflight waits for the connection to settle and tolerates up to three narrowly matched stale invalid-request framing errors while waiting for the matching version response. It fails on unexpected responses and does not retry firmware writes or bypass signature validation. Check the target device before accepting the update. Keep a safe backup of your existing signed firmware and key. For brand-new, unprovisioned hardware only, follow the repository's [DIY Guide](README.md) and Espressif secure boot / flash encryption provisioning guidance. First secure boot can permanently burn eFuses. Do not flash bootloader or app separately with hard-coded offsets copied from another build; use the actual build's partition layout and verify all images before the first normal boot.

## Test checklist

- Security Center: Secure Boot V2 enabled, Flash Encryption Release, Pad JTAG hard disabled, USB JTAG disabled, ROM Download disabled. Per-interface ROM download fuses can be clear when the global disable fuse is set.
- Before importing a seed, check Options → Device → Info (Firmware Version, Device Info, Security Center and Hardware Diagnostics), and Options → Device → Settings → Security Center. The uninitialized Device menu has only Settings and Info; no additional Factory Reset route is introduced.
- Test touch in menus and while scanning QR, HOME cancellation of unconfirmed settings, camera rotation, Bluetooth on/off and repeated camera open/close.
- On a disposable wallet, verify final transaction/message approval accepts a deliberate uninterrupted 3-second hold or physical button, and rejects taps, cancelled/moved holds and presses across activity switches. Verify OTA and other physical-only approvals cannot be triggered by touch. Test explicit GDK login confirmation, as well as PSBT fee warnings.
- Verify multisig threshold, script variant, key order and signer fingerprints against the independently exported coordinator policy. Verify that app ELF SHA-256 is labeled separately from OTA binary SHA-256.
- Verify that the startup and home-screen wordmarks remain warm gold after selecting a different menu theme.
- Confirm GC0308 vs OV5640 in Hardware Diagnostics after opening an interactive scan. Test OV5640 autofocus and external-power-dependent lamp.
- For microSD, use a FAT32 card inserted before power-on. Do not insert sensitive seed files. Use disposable wallet data and small test transactions. Verify Sparrow addresses, receive/change branches, policies and signed PSBT outputs independently before using funds. Descriptor export is watch-only but reveals wallet history/address information; keep the card private.
- Hardware Diagnostics reports numeric status only. It does not measure RNG entropy quality or certify the security of the device.

No proximity-triggered privacy mode is implemented. No IMU-based face-down detection has been verified on this board.

