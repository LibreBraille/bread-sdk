#ifndef BREAD_NATIVE_TRANSLATION_H
#define BREAD_NATIVE_TRANSLATION_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct BreadTranslation BreadTranslation;
BreadTranslation *bread_translation_open(void);
void bread_translation_close(BreadTranslation *);
int bread_translation_forward(void *,const char *,int,unsigned char **,size_t *);
int bread_translation_backward(BreadTranslation *,unsigned dots,uint32_t *,size_t);
#ifdef __cplusplus
}
#endif
#endif
