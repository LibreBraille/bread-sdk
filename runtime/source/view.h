#ifndef BREAD_APP_VIEW_H
#define BREAD_APP_VIEW_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct BreadView BreadView;
typedef struct {
    void *user;
    /* Return 1 on success, 0 on failure. Allocate successful cells with malloc;
     * the view frees them. Translate the complete UTF-8 string. */
    int (*translate)(void *user,const char *text,int computer,
                     unsigned char **cells,size_t *count);
    int (*current)(void *user,unsigned long generation);
    int (*commit)(void *user,const uint8_t *cells,size_t width,
                  unsigned long generation);
    /* Native hosts implement this through their genuine native speech API
     * (for example Displayer.speakPhrase), without rewriting the braille frame. */
    void (*announce)(void *user,const char *text,unsigned long context,
                     unsigned long generation);
} BreadViewBackend;

BreadView *bread_view_new(const BreadViewBackend *backend,size_t width);
/* 1 = committed while current, 0 = deferred/failed. frame has width bytes.
 * extent counts translated cells; occupied counts only visible text cells,
 * excluding padding. pan is a translated-cell offset.
 * speech_text NULL uses text; "" suppresses speech; it can differ from the
 * visible text, for example to keep a changing value quiet.
 * Speech deduplicates by committed speech text/context/generation: panning and
 * an unchanged speech text stay quiet; changed speech text is announced again
 * in the same context.
 * All methods run on the host's UI thread. Translation/display/speech stop
 * when current() reports a stale generation or loss of focus. */
int bread_view_present(BreadView *view,const char *text,const char *speech_text,
                       int computer,size_t pan,unsigned long context,
                       unsigned long generation,
                       uint8_t *frame,size_t *extent,size_t *occupied);
/* Visible translated text cells in the frame being committed. Available to
 * backend commit callbacks; excludes padding and is zero on failure. */
size_t bread_view_occupied(const BreadView *view);
void bread_view_invalidate(BreadView *view);
void bread_view_free(BreadView *view);

/* App-neutral UTF-8 and cell-window helpers. Decode returns 0/-1, allocates
 * Unicode scalars, rejects malformed input, and maps controls to spaces.
 * Inputs over 65536 UTF-8 bytes fail explicitly. Window pads its full width. */
int bread_text_decode(const char *text,uint32_t **scalars,size_t *count);
/* 0 when bread_text_decode would accept TEXT, else -1 with errno EINVAL (NULL), E2BIG (over
 * 65536 bytes) or EILSEQ (malformed UTF-8). Allocates nothing. */
int bread_view_check_text(const char *text);
size_t bread_text_window(const unsigned char *cells,size_t count,size_t pan,
                         size_t width,unsigned char *frame);
#ifdef __cplusplus
}
#endif
#endif
