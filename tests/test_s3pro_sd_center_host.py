"""Host smoke tests for the S3 Pro SD helper functions (no firmware/hardware build)."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "main/usbhmsc/usbmode.c").read_text()
gui = (ROOT / "main/gui.c").read_text()
parser = (ROOT / "main/process/register_multisig.c").read_text()


def function(name):
    start = source.index("static bool " + name + "(")
    end = source.index("\n}", start) + 2
    return source[start:end]


def test_helpers():
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        # Run the actual production helper bodies against a temporary host directory.
        c = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <sys/stat.h>
#define MAX_FILENAME_SIZE 256
#define S3PRO_SD_NAME_MAX 48
#define S3PRO_SD_MOUNT_POINT "."
static const char PSBT_SUFFIX[] = ".psbt";
"""
        for name in ("s3pro_sd_safe_name", "s3pro_sd_output_name", "is_sd_psbt_file",
                     "is_sd_multisig_file", "s3pro_sd_normalize_multisig"):
            c += "\n" + function(name)
        c += r"""
int main(void) {
    char out[MAX_FILENAME_SIZE];
    assert(s3pro_sd_safe_name("transaction.psbt", 16));
    assert(!s3pro_sd_safe_name("../file", 7));
    assert(!s3pro_sd_safe_name("bad/name", 8));
    assert(!s3pro_sd_safe_name(".hidden", 7));
    assert(is_sd_psbt_file(".", "test.PSBT", 9));
    assert(!is_sd_psbt_file(".", "test.txt", 8));
    assert(is_sd_multisig_file(".", "setup.TXT", 9));
    assert(!is_sd_multisig_file(".", "setup.psbt", 10));
    assert(s3pro_sd_output_name(out, "jade-xpub", "", ".txt"));
    assert(!strcmp(out, "./jade-xpub.txt"));
    FILE *f = fopen(out, "wb");
    assert(f && fputs("do not overwrite", f) >= 0 && !fclose(f));
    assert(s3pro_sd_output_name(out, "jade-xpub", "", ".txt"));
    assert(!strcmp(out, "./jade-xpub-01.txt"));
    assert(s3pro_sd_output_name(out, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "_signed", ".psbt"));
    assert(strlen(out + 2) <= S3PRO_SD_NAME_MAX);
    assert(s3pro_sd_safe_name(out + 2, strlen(out + 2)));
    char data[] = "\xef\xbb\xbf# setup\r\nName: Wallet  \r\n\r\nPolicy: 2 of 3\n";
    size_t out_len;
    assert(s3pro_sd_normalize_multisig(data, sizeof(data)-1, &out_len));
    assert(!strcmp(data, "# setup\nName: Wallet\n\nPolicy: 2 of 3\n"));
    char invalid[] = "Name: A\0hidden";
    assert(!s3pro_sd_normalize_multisig(invalid, sizeof(invalid)-1, &out_len));
    char nonascii[] = "Name: \xff";
    assert(!s3pro_sd_normalize_multisig(nonascii, sizeof(nonascii)-1, &out_len));
    char blank[] = "   ";
    assert(!s3pro_sd_normalize_multisig(blank, sizeof(blank)-1, &out_len));
    return 0;
}
"""
        (tmp / "test.c").write_text(c)
        subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror", str(tmp / "test.c"), "-o", str(tmp / "test")], check=True)
        subprocess.run([str(tmp / "test")], cwd=tmp, check=True)


def test_raw_format_mock():
    # Exercise exact production control flow with simulated SD hardware.
    preamble = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char BYTE;
typedef uint32_t LBA_t;
typedef int sdspi_dev_handle_t;
typedef int sdspi_device_config_t;
typedef struct { int slot; } sdmmc_host_t;
typedef struct {
    bool is_mem, is_sdio, is_mmc;
    struct { uint32_t serial; } cid;
    struct { uint32_t capacity, sector_size; } csd;
} sdmmc_card_t;
typedef struct { int fmt, n_fat; } MKFS_PARM;
#define MALLOC_CAP_INTERNAL 1
#define MALLOC_CAP_8BIT 2
#define ESP_OK 0
#define FF_DRV_NOT_USED 255
#define FM_FAT32 2
#define CTRL_SYNC 0
#define RES_OK 0
#define FR_OK 0
static uint32_t s3pro_sd_serial = 123;
static uint64_t s3pro_sd_capacity_bytes = 1024ULL * 1024 * 1024;
static bool wrong_card, fail_init, fail_partition, fail_mkfs;
static int writes, registered, detached, synced, idle;
static void *heap_caps_malloc(size_t n, int flags) { (void)flags; return malloc(n); }
static int sdspi_host_init(void) { return 0; }
static sdspi_device_config_t s3pro_sd_slot(void) { return 0; }
static sdmmc_host_t s3pro_sd_host(void) { return (sdmmc_host_t){0}; }
static int sdspi_host_init_device(const sdspi_device_config_t *s, sdspi_dev_handle_t *h) {
    (void)s; *h = 1; return 0;
}
static int sdmmc_card_init(const sdmmc_host_t *h, sdmmc_card_t *c) {
    (void)h;
    if (fail_init) return 1;
    c->is_mem = true;
    c->cid.serial = wrong_card ? 124 : 123;
    c->csd.capacity = 2097152;
    c->csd.sector_size = 512;
    return 0;
}
static int ff_diskio_get_drive(BYTE *d) { *d = 0; return 0; }
static void ff_diskio_register_sdmmc(BYTE d, sdmmc_card_t *c) {
    assert(d == 0 && c->cid.serial == 123); ++registered;
}
static void ff_sdmmc_set_disk_status_check(BYTE d, bool b) { assert(d == 0 && b); }
static int f_fdisk(BYTE d, const LBA_t *p, void *w) {
    assert(d == 0 && p[0] == 100 && w && registered == 1); ++writes; return fail_partition;
}
static int f_mkfs(const char *p, const MKFS_PARM *o, void *w, unsigned n) {
    assert(!strcmp(p, "0:") && o->fmt == FM_FAT32 && o->n_fat == 2 && w && n == 4096);
    ++writes; return fail_mkfs;
}
static int disk_ioctl(BYTE d, int cmd, void *b) {
    assert(d == 0 && cmd == CTRL_SYNC && !b); ++synced; return 0;
}
static void ff_diskio_unregister(BYTE d) { assert(d == 0 && registered == 1); --registered; }
static int sdspi_host_remove_device(sdspi_dev_handle_t h) { assert(h == 1); ++detached; return 0; }
static void s3pro_sd_idle_cs(void) { ++idle; }
"""
    cases = r"""
int main(void) {
    wrong_card = true;
    assert(!s3pro_sd_format_raw() && !writes && !registered && detached == 1 && idle == 1);
    wrong_card = false; fail_init = true;
    assert(!s3pro_sd_format_raw() && !writes && !registered);
    fail_init = false; fail_partition = true;
    assert(!s3pro_sd_format_raw() && writes == 1 && !registered && !synced);
    fail_partition = false; fail_mkfs = true;
    assert(!s3pro_sd_format_raw() && writes == 3 && !registered && !synced);
    fail_mkfs = false;
    assert(s3pro_sd_format_raw() && writes == 5 && !registered && synced == 1 && detached == 5 && idle == 5);
    return 0;
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "format.c").write_text(preamble + function("s3pro_sd_format_raw") + cases)
        subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror", str(tmp / "format.c"), "-o", str(tmp / "format")], check=True)
        subprocess.run([str(tmp / "format")], cwd=tmp, check=True)


def test_source_invariants():
    # Static regression guards; these do not substitute for real I/O testing.
    raw = function("s3pro_sd_format_raw")
    assert raw.index("card->cid.serial != s3pro_sd_serial") < raw.index("f_fdisk(")
    assert raw.index("ff_diskio_register_sdmmc(") < raw.index("f_fdisk(")
    assert "FM_FAT32" in raw
    assert "ff_diskio_unregister(" in raw
    assert "sdspi_host_remove_device(" in raw
    assert "spi_flash" not in raw and "nvs_" not in raw
    assert ".format_if_mount_failed = false" in source
    assert "O_WRONLY | O_CREAT | O_EXCL" in source
    assert "gui_activity_wait_button(act, BTN_NO) != BTN_SETTINGS_SDCARD_FORMAT_CONFIRM" in source
    assert "BTN_SETTINGS_SDCARD_FORMAT_CONFIRM && (!touch_node || !held" in gui
    assert "#define S3PRO_APPROVAL_HOLD_MS 3000" in gui
    assert "data->click_event_id == BTN_OTA_ACCEPT" in gui
    assert "await_yesno_activity_critical(\"Save Multisig\"" in parser
    assert "memcmp(serialised, xpub_version" in parser


if __name__ == "__main__":
    test_helpers()
    test_raw_format_mock()
    test_source_invariants()
    print("SD Center host helper and static regression tests passed.")
