#ifndef USBMODE_H_
#define USBMODE_H_

#include <stdbool.h>

// Initiate an OTA fw upgrade from compressed fw and hash file
bool usbstorage_firmware_ota(const char* extra_path);

// Sign PSBT file, and write updated file
void usbstorage_sign_psbt(const char* extra_path);

// Write xpub file to usb
void usbstorage_export_xpub(const char* extra_path);

#if defined(CONFIG_BOARD_TYPE_TTGO_TDISPLAYS3PROCAMERA)
// Called exactly once, after SPI bus init and before the first LCD transaction.
void s3pro_sd_prepare(void);
void s3pro_sd_sign_psbt(void);
void s3pro_sd_export_xpub(void);
void s3pro_sd_card_info(void);
void s3pro_sd_format(void);
void s3pro_sd_import_multisig(void);
void s3pro_sd_export_multisig(const char* wallet_name);
#endif

#endif /* USBMODE_H_ */
