"""Host smoke tests for S3 Pro 3-state menus; does not compile ESP-IDF firmware."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ui = (ROOT / "main/ui/dashboard.c").read_text()
dispatch = (ROOT / "main/process/dashboard.c").read_text()
storage = (ROOT / "main/usbhmsc/usbmode.c").read_text()
gui = (ROOT / "main/gui.c").read_text()


def grab(source, declaration):
    start = source.index(declaration)
    return source[start:source.index("\n}", start) + 2]


def test_menu_factories():
    factories = [
        "make_s3pro_options_activity", "make_wallet_settings_activity",
        "make_usbstorage_settings_activity", "make_s3pro_sd_tools_activity",
        "make_s3pro_device_settings_activity", "make_s3pro_preferences_activity",
        "make_s3pro_wallet_setup_activity", "make_s3pro_authentication_activity",
    ]
    functions = "\n".join(grab(ui, "gui_activity_t* " + f + "(") for f in factories)
    guard_functions = "\n".join(grab(dispatch, f"static bool {f}(") for f in
                                ("s3pro_require_wallet", "s3pro_pin_wallet_unlocked", "s3pro_require_pin_wallet"))
    ids = sorted(set(re.findall(r"\bBTN_[A-Z0-9_]+\b", functions)))
    c = r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#define CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA
#define JADE_SYMBOLS_16x16_FONT 0
#define GUI_DEFAULT_FONT 0
#define TFT_WHITE 0
#define GUI_ALIGN_CENTER 0
#define GUI_ALIGN_MIDDLE 0
#define GUI_BUTTON_EVENT_NONE 0
typedef struct { int placeholder; } gui_view_node_t;
typedef struct { const char *txt; int font, ev_id; gui_view_node_t *content; } btn_data_t;
typedef struct { const char *title; size_t count; int back; int events[4]; } gui_activity_t;
static gui_activity_t model;
static gui_view_node_t node;
static gui_activity_t* make_menu_activity(const char* title, btn_data_t* header, size_t nh,
                                         btn_data_t* menu, size_t count) {
    assert(nh == 2 && count >= 1 && count <= 4);
    model.title = title; model.count = count; model.back = header[0].ev_id;
    for (size_t i = 0; i < count; ++i) {
        assert(menu[i].txt || menu[i].content);
        model.events[i] = menu[i].ev_id;
    }
    return &model;
}
static void gui_make_text(gui_view_node_t** p, const char* text, int color) {
    (void)text; (void)color; *p = &node;
}
static void gui_set_align(gui_view_node_t* p, int x, int y) { (void)p; (void)x; (void)y; }
static bool loaded, pin, temporary;
static int messages;
static bool keychain_get(void) { return loaded; }
static bool keychain_has_pin(void) { return pin; }
static bool keychain_has_temporary(void) { return temporary; }
static void await_message_2(const char* a, const char* b) { assert(a && b); ++messages; }
"""
    c += "\nenum {" + ",".join(ids) + "};\n" + functions + "\n" + guard_functions
    c += r"""
static void expect(int back, size_t count, int a, int b, int c, int d) {
    int ids[] = {a,b,c,d};
    assert(model.count == count && model.back == back);
    for (size_t i = 0; i < count; ++i) assert(ids[i] == model.events[i]);
}
int main(void) {
    for (int state = 0; state < 5; ++state) {
        loaded = state >= 2;
        pin = state == 1 || state == 2 || state == 4;
        temporary = state >= 3;
        assert(s3pro_require_wallet() == loaded);
        assert(s3pro_pin_wallet_unlocked() == (state == 2));
        assert(s3pro_require_pin_wallet() == (state == 2));
        make_s3pro_options_activity();
        expect(BTN_SETTINGS_EXIT, 4, BTN_SETTINGS_DEVICE, BTN_SETTINGS_USBSTORAGE,
               BTN_SETTINGS_WALLET, BTN_SETTINGS_AUTHENTICATION);
        make_usbstorage_settings_activity(loaded);
        expect(BTN_SETTINGS_USBSTORAGE_EXIT, 4, BTN_SETTINGS_SDCARD_TOOLS,
               BTN_SETTINGS_SDCARD_SIGN, BTN_SETTINGS_SDCARD_EXPORT_XPUB, BTN_SETTINGS_SDCARD_IMPORT_MULTISIG);
        make_s3pro_sd_tools_activity();
        expect(BTN_SETTINGS_SDCARD_TOOLS_BACK, 3, BTN_SETTINGS_SDCARD_INFO,
               BTN_SETTINGS_SDCARD_HELP, BTN_SETTINGS_SDCARD_FORMAT, 0);
        make_s3pro_device_settings_activity();
        expect(BTN_SETTINGS_DEVICE_EXIT, 4, BTN_SETTINGS_PREFS, BTN_S3PRO_SECURITY_CENTER,
               BTN_S3PRO_DIAGNOSTICS, BTN_SETTINGS_INFO);
        make_s3pro_preferences_activity(pin || loaded);
        expect(BTN_SETTINGS_PREFS_EXIT, (pin || loaded) ? 4 : 3, BTN_SETTINGS_DISPLAY,
               BTN_SETTINGS_IDLE_TIMEOUT, BTN_SETTINGS_BLE, BTN_SETTINGS_RESET);
        make_wallet_settings_activity();
        expect(BTN_SETTINGS_WALLET_EXIT, 4, BTN_SETTINGS_XPUB_EXPORT,
               BTN_SETTINGS_REGISTERED_WALLETS, BTN_SETTINGS_BIP85, BTN_S3PRO_WALLET_SETUP);
        gui_view_node_t* network = NULL;
        make_s3pro_wallet_setup_activity(loaded ? &network : NULL);
        expect(BTN_S3PRO_WALLET_SETUP_BACK, 3, BTN_SETTINGS_TEMPORARY_WALLET_LOGIN,
               BTN_SETTINGS_BIP39_PASSPHRASE, BTN_SETTINGS_NETWORK_TYPE, 0);
        assert((network != NULL) == loaded);
        make_s3pro_authentication_activity(s3pro_pin_wallet_unlocked());
        expect(BTN_SETTINGS_AUTHENTICATION_EXIT, 3, state == 2 ? BTN_SETTINGS_CHANGE_PIN_QR :
               BTN_SETTINGS_CHANGE_PIN, BTN_SETTINGS_WALLET_ERASE_PIN, BTN_SETTINGS_OTP, 0);
    }
    assert(messages == 6);
    return 0;
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "menu.c").write_text(c)
        subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                        str(tmp / "menu.c"), "-o", str(tmp / "menu")], check=True)
        subprocess.run([str(tmp / "menu")], check=True)


def test_dispatch_gates():
    # Verify live authorization checks, not just hiding widgets.
    menu = grab(dispatch, "static void handle_settings_from(")
    assert "act = make_s3pro_options_activity();" in grab(dispatch, "static gui_activity_t* create_settings_menu(")
    for event, operation in [
        ("BTN_SETTINGS_SDCARD_SIGN", "s3pro_sd_sign_psbt"),
        ("BTN_SETTINGS_SDCARD_EXPORT_XPUB", "s3pro_sd_export_xpub"),
        ("BTN_SETTINGS_SDCARD_IMPORT_MULTISIG", "s3pro_sd_import_multisig"),
        ("BTN_SETTINGS_XPUB_EXPORT", "display_xpub_qr"),
        ("BTN_SETTINGS_REGISTERED_WALLETS", "handle_registered_wallets"),
        ("BTN_SETTINGS_BIP85", "handle_bip85_mnemonic"),
    ]:
        tail = menu.split("case " + event + ":", 1)[1]
        branch = tail.split("break;", 1)[0]
        assert "if (s3pro_require_wallet())" in branch
        assert branch.index("s3pro_require_wallet()") < branch.index(operation + "()")
    for event, operation in [
        ("BTN_SETTINGS_WALLET_ERASE_PIN", "handle_wallet_erase_pin"),
        ("BTN_SETTINGS_CHANGE_PIN_QR", "handle_change_pin_qr"),
    ]:
        branch = menu.split("case " + event + ":", 1)[1].split("break;", 1)[0]
        assert "if (s3pro_require_pin_wallet())" in branch
        assert branch.index("s3pro_require_pin_wallet()") < branch.index(operation + "()")
    for event in ("BTN_SETTINGS_OTP", "BTN_SETTINGS_OTP_NEW", "BTN_SETTINGS_OTP_VIEW",
                  "BTN_SETTINGS_OTP_NEW_QR", "BTN_SETTINGS_OTP_NEW_KB"):
        branch = menu.split("case " + event + ":", 1)[1].split("break;", 1)[0]
        assert "!s3pro_require_wallet()" in branch
    format_case = menu.split("case BTN_SETTINGS_SDCARD_FORMAT:", 1)[1].split("break;", 1)[0]
    assert "s3pro_sd_format();" in format_case and "keychain" not in format_case
    format_function = grab(storage, "void s3pro_sd_format(void)")
    assert "keychain_get()" not in format_function
    assert "BTN_SETTINGS_SDCARD_FORMAT_CONFIRM" in format_function
    assert "if (!s3pro_sd_prepared)" in format_function
    assert "gui_activity_wait_button(act, BTN_NO)" in format_function
    assert "BTN_SETTINGS_SDCARD_FORMAT_CONFIRM && (!touch_node || !held" in gui


if __name__ == "__main__":
    test_menu_factories()
    test_dispatch_gates()
    print("Unified S3 Pro menu host and authorization regression tests passed.")
