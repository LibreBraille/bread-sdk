#ifndef BREAD_DEVICE_H
#define BREAD_DEVICE_H
/* Device facts behind bread_app_device (app.h). Internal: not installed. */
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
#ifdef __cplusplus
}
#endif
#endif
