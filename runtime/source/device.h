#ifndef BREAD_DEVICE_H
#define BREAD_DEVICE_H
/* Device facts and the encodings list behind bread_app_device and bread_app_encodings (app.h).
 * Internal: not installed. */
#include "app.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Set bread_app_error's text (app.c). */
void bread_runtime_error(const char *text);
/* VERSIONS is the sw-versions file (NULL: /etc/sw-versions); NATIVE may be NULL (no firmware: no
 * model name, no language). */
int bread_device_model_id(const char *name);
int bread_device_firmware(const char *file,char *product,size_t product_size,char *version,size_t version_size);
int bread_device_query(BrtRuntime *native,const char *versions,BreadDevice *device);
/* The firmware's own list (brt_file_encodings), at most 16 entries; 0 with no NATIVE, or where that
 * call is unavailable. */
int bread_device_encodings(BrtRuntime *native,int brf,BreadEncoding *out,size_t capacity);
/* Free the strings bread_device_encodings handed out. */
void bread_device_forget(void);
#ifdef __cplusplus
}
#endif
#endif
