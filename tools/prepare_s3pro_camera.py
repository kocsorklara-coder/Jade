"""Prepare the pinned esp32-camera 2.1.7 driver for Jade S3 Pro autofocus.

Run from the Jade project directory (ESP-IDF v5.5.5, esp32-camera 2.1.7).
Only changes the camera component's SCCB-ng AF path, not sdkconfig, wallet
code, bootloader, camera entropy path, GPIO, clocks, or power management.
"""
from pathlib import Path
import re
import shutil
import sys

ROOT = Path.cwd()
COMPONENT = ROOT / "managed_components" / "espressif__esp32-camera"
FILES = (
    "driver/private_include/sccb.h",
    "driver/sccb-ng.c",
    "sensors/ov5640_af.c",
    "driver/esp_camera_af.c",
)
MARKER = "JADE_OV5640_FAST_AF_V1"
BACKUP = ROOT / "jade-af-driver-backup"

def replace_once(text, pattern, replacement, name):
    text, n = re.subn(pattern, lambda m: replacement(m), text, flags=re.MULTILINE)
    if n != 1:
        raise ValueError(f"{name}: expected exactly one matching source block, found {n}")
    return text

def updated_sources(original):
    header, sccb, af, api = original
    header = replace_once(header, r"^#include\s+<stdint\.h>\s*$",
                          lambda m: m[0].rstrip() + "\n#include <stddef.h>\n", "sccb header include")
    header = replace_once(header, r"^int SCCB_Write16\([^;]+;\s*$",
                          lambda m: m[0].rstrip() + """
/* JADE_OV5640_FAST_AF_V1: write and verify a bounded firmware block. */
int SCCB_Write16_BurstVerified(uint8_t slv_addr, uint16_t reg, const uint8_t *data, size_t len);
""", "SCCB_Write16 declaration")
    fn = """
/* JADE_OV5640_FAST_AF_V1: only OV5640 AF RAM; no clock/routing changes. */
int SCCB_Write16_BurstVerified(uint8_t slv_addr, uint16_t reg, const uint8_t *data, size_t len)
{
    if (!data || len == 0 || len > 64 || reg < 0x8000 || reg > 0x8fff
        || len > 0x9000u - reg) {
        return -1;
    }
    i2c_master_dev_handle_t *handle = get_handle_from_address(slv_addr);
    if (!handle || !*handle) {
        return -1;
    }
    uint8_t tx[66] = { reg >> 8, reg & 0xff };
    uint8_t verify[64];
    memcpy(tx + 2, data, len);
    // Compare every byte, not merely the I2C ACK. If a module does not support
    // sequential read/write, the caller falls back to the original uploader.
    if (i2c_master_transmit(*handle, tx, len + 2, 100) != ESP_OK
        || i2c_master_transmit_receive(*handle, tx, 2, verify, len, 100) != ESP_OK
        || memcmp(verify, data, len) != 0) {
        return -1;
    }
    return 0;
}

"""
    sccb = replace_once(sccb, r"^int SCCB_Write16\(", lambda m: fn + m[0], "SCCB_Write16 definition")

    af = replace_once(af, r'^#include\s+"sensor\.h"\s*$',
                      lambda m: m[0].rstrip() + '\n#include "sccb.h"\n', "AF include")
    af = replace_once(af,
        r"^static esp_err_t ov5640_af_firmware_load\(sensor_t\s*\*\s*sensor,\s*uint32_t timeout_ms\)",
        lambda _: "static esp_err_t ov5640_af_firmware_load_impl(sensor_t *sensor, uint32_t timeout_ms, bool burst)",
        "AF loader signature")
    # Keep the native single-register loop intact as a fallback.
    loop = r"    uint16_t addr = 0x8000;\s*\n    for \(size_t i = 0; i < sizeof\(ov5640_af_firmware\); i\+\+\) \{\s*\n        ret = ov5640_reg_write\(sensor, addr, ov5640_af_firmware\[i\]\);\s*\n        if \(ret != ESP_OK\) \{\s*\n            return ret;\s*\n        \}\s*\n        addr\+\+;\s*\n    \}"
    def new_loop(m):
        slow = "\n".join("    " + line for line in m[0].splitlines())
        return """    /* JADE_OV5640_FAST_AF_V1: verified 64-byte chunks, then native fallback. */
#if defined(CONFIG_SCCB_HARDWARE_I2C_DRIVER_NEW) && CONFIG_SCCB_HARDWARE_I2C_DRIVER_NEW
    if (burst) {
        _Static_assert(sizeof(ov5640_af_firmware) <= 4096, "OV5640 AF RAM overflow");
        for (size_t offset = 0; offset < sizeof(ov5640_af_firmware);) {
            const size_t remaining = sizeof(ov5640_af_firmware) - offset;
            const size_t count = remaining > 64 ? 64 : remaining;
            if (SCCB_Write16_BurstVerified(sensor->slv_addr, 0x8000 + offset,
                    ov5640_af_firmware + offset, count) != 0) {
                return ESP_FAIL;
            }
            offset += count;
        }
    } else
#else
    (void)burst;
#endif
    {
""" + slow + "\n    }"
    af = replace_once(af, loop, new_loop, "native AF firmware loop")
    wrapper = """
/* JADE_OV5640_FAST_AF_V1: fallback also covers firmware-start timeouts.
 * The native loader resets the sensor MCU before rewriting the full blob.
 */
static esp_err_t ov5640_af_firmware_load(sensor_t *sensor, uint32_t timeout_ms)
{
#if defined(CONFIG_SCCB_HARDWARE_I2C_DRIVER_NEW) && CONFIG_SCCB_HARDWARE_I2C_DRIVER_NEW
    if (ov5640_af_firmware_load_impl(sensor, timeout_ms, true) == ESP_OK) {
        return ESP_OK;
    }
#endif
    return ov5640_af_firmware_load_impl(sensor, timeout_ms, false);
}

"""
    af = replace_once(af, r"^static esp_err_t ov5640_af_start\(",
                      lambda m: wrapper + m[0], "AF start signature")
    # ESP-IDF 5.5.5 still references TAG in ESP_LOGE when the configured
    # default log level is NONE. Avoid changing the project's log level.
    api = replace_once(api,
        r'^#if CONFIG_LOG_DEFAULT_LEVEL > 0\s*\nstatic const char \*TAG = "camera_af";\s*\n#endif\s*$',
        lambda _: '#define TAG "camera_af" /* JADE_OV5640_FAST_AF_V1 */\n',
        "AF logging tag")
    return header, sccb, af, api

def main():
    metadata = (COMPONENT / "idf_component.yml").read_text(encoding="utf-8")
    if not re.search(r"^version:\s*[\x22\x27]?2\.1\.7[\x22\x27]?\s*$", metadata, re.MULTILINE):
        raise ValueError("Expected managed esp32-camera version 2.1.7; do not patch another version.")
    paths = [COMPONENT / name for name in FILES]
    original = [p.read_text(encoding="utf-8") for p in paths]
    applied = [MARKER in s for s in original]
    if all(applied):
        print("OV5640 AF already prepared. No files changed.")
        return
    if any(applied):
        raise ValueError("Partial prior patch detected. Restore original files before continuing.")
    updated = updated_sources(original)  # validate all anchors before doing any writes
    if BACKUP.exists():
        raise ValueError("Backup directory already exists. Keep it intact; inspect it first.")
    for p, rel in zip(paths, FILES):
        dest = BACKUP / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(p, dest)
    try:
        for path, content in zip(paths, updated):
            path.write_text(content, encoding="utf-8", newline="\n")
    except Exception:
        for path, rel in zip(paths, FILES):
            shutil.copyfile(BACKUP / rel, path)
        raise
    print("OV5640 AF prepared (verified burst + native fallback, release-build TAG fix).")
    print("Source backup:", BACKUP)

if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print("STOP:", exc, file=sys.stderr)
        sys.exit(1)
