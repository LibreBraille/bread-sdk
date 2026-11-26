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
/* Back-translate COUNT cells (bit 0 dot 1 ... bit 7 dot 8) as one string, with the display table
 * (COMPUTER 0) or computer braille (1): the number of code points, copied to OUT only when they
 * fit in CAP, or -1. */
long bread_translation_backward_cells(BreadTranslation *,const uint8_t *cells,size_t count,int computer,
                                      uint32_t *out,size_t cap);
#ifdef __cplusplus
}
#endif
#endif
