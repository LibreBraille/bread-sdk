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
/* The table the firmware uses for the display (COMPUTER 0) or its computer braille table (1): 1
 * with its id in TABLE and its grade (0 computer braille, 1, 2) in GRADE (may be NULL), 0 when the
 * service fails or names no table. */
int bread_translation_table(BreadTranslation *,int computer,char table[256],int *grade);
/* One forwardW of LENGTH scalars INPUT with TABLE and CURSOR, which is clamped to 0..LENGTH: 1 with
 * the cells (dots, malloc) in CELLS and COUNT, and entries 0..LENGTH of the reply's input->cell map
 * and of its validity flags in MAP and VALID (LENGTH+1 elements each); 0 on failure, including a
 * reply that names another table or none, or has a map shorter than LENGTH+1. */
int bread_translation_forward_map(BreadTranslation *,const char *table,const uint32_t *input,size_t length,size_t cursor,
                                  uint8_t **cells,size_t *count,int32_t *map,unsigned char *valid);
/* Back-translate COUNT cells (bit 0 dot 1 ... bit 7 dot 8) as one string, with the display table
 * (COMPUTER 0) or computer braille (1): the number of code points, copied to OUT only when they
 * fit in CAP, or -1. */
long bread_translation_backward_cells(BreadTranslation *,const uint8_t *cells,size_t count,int computer,
                                      uint32_t *out,size_t cap);
#ifdef __cplusplus
}
#endif
#endif
