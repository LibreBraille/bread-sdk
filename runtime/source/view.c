#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "view.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define BREAD_TEXT_LIMIT 65536u
#define BREAD_CELL_LIMIT 262144u
struct BreadView {
    BreadViewBackend backend;
    size_t width,count,occupied;
    char *text,*spoken;
    unsigned char *cells;
    int computer,has_generation,has_context,announced;
    unsigned long generation,context;
};

/* Decode TEXT into RESULT (NULL: only validate): the number of scalars, or -1 with errno. */
static long scan(const char *text,uint32_t *result) {
    const unsigned char *p=(const unsigned char *)text;size_t n=0;
    while(*p) {
        uint32_t scalar=*p++;unsigned extra=0;
        if(scalar>=0xc2&&scalar<=0xdf){scalar&=31;extra=1;}
        else if(scalar>=0xe0&&scalar<=0xef){scalar&=15;extra=2;}
        else if(scalar>=0xf0&&scalar<=0xf4){scalar&=7;extra=3;}
        else if(scalar>=128){errno=EILSEQ;return -1;}
        for(unsigned i=0;i<extra;i++) {
            if((*p&0xc0)!=0x80){errno=EILSEQ;return -1;}
            scalar=(scalar<<6)|(*p++&63);
        }
        if((extra==1&&scalar<0x80)||(extra==2&&scalar<0x800)||
           (extra==3&&scalar<0x10000)||scalar>0x10ffff||
           (scalar>=0xd800&&scalar<=0xdfff)){errno=EILSEQ;return -1;}
        if(scalar<32||(scalar>=0x7f&&scalar<=0x9f))scalar=' ';
        if(result)result[n]=scalar;
        n++;
    }
    return (long)n;
}
int bread_text_decode(const char *text,uint32_t **out,size_t *count) {
    if(!text||!out||!count){errno=EINVAL;return -1;}
    *out=NULL;*count=0;
    size_t length=strlen(text);
    if(length>BREAD_TEXT_LIMIT){errno=E2BIG;return -1;}
    uint32_t *result=malloc((length+1)*sizeof(*result));if(!result)return -1;
    long n=scan(text,result);
    if(n<0){free(result);return -1;}
    *out=result;*count=(size_t)n;return 0;
}
int bread_view_check_text(const char *text) {
    if(!text){errno=EINVAL;return -1;}
    if(strnlen(text,BREAD_TEXT_LIMIT+1)>BREAD_TEXT_LIMIT){errno=E2BIG;return -1;}
    return scan(text,NULL)<0?-1:0;
}
size_t bread_text_window(const unsigned char *cells,size_t count,size_t pan,
                         size_t width,unsigned char *frame) {
    if(!width)return 0;
    if(!frame||(!cells&&count)){errno=EINVAL;return 0;}
    memset(frame,0,width);
    if(pan>=count)return 0;
    size_t occupied=count-pan;if(occupied>width)occupied=width;
    memcpy(frame,cells+pan,occupied);return occupied;
}
void bread_view_invalidate(BreadView *view) {
    if(!view)return;
    free(view->text);free(view->cells);free(view->spoken);
    view->text=NULL;view->cells=NULL;view->spoken=NULL;view->count=0;view->occupied=0;
    view->has_generation=0;view->has_context=0;view->announced=0;
}
BreadView *bread_view_new(const BreadViewBackend *backend,size_t width) {
    if(!backend||!backend->translate||!backend->current||!backend->commit||
       (width!=20&&width!=40)){errno=EINVAL;return NULL;}
    BreadView *view=calloc(1,sizeof(*view));if(!view)return NULL;
    view->backend=*backend;view->width=width;return view;
}
void bread_view_free(BreadView *view) {
    if(!view)return;
    bread_view_invalidate(view);free(view);
}
size_t bread_view_occupied(const BreadView *view) {return view?view->occupied:0;}
static int is_current(BreadView *view,unsigned long generation) {
    /* A frame lease can expire for an ordinary key or an in-flight native
     * handler without changing this view's focus epoch. Defer that frame, but
     * retain its translation/speech cache. A new epoch is handled explicitly
     * by bread_view_present, and explicit invalidation remains available. */
    return view->backend.current(view->backend.user,generation)!=0;
}
static int translate(BreadView *view,const char *text,int computer,
                     unsigned long generation,unsigned char **cells,size_t *count) {
    *cells=NULL;*count=0;
    if(!is_current(view,generation))return 0;
    /* Validate complete text before invoking a native translator. The native
     * host can reuse bread_text_decode to obtain normalized scalar input. */
    uint32_t *scalars=NULL;size_t n=0;
    if(bread_text_decode(text,&scalars,&n)<0)return 0;
    free(scalars);
    if(!n)return 1; /* empty text: no cells (a frame drawn by its dot overlay alone) */
    int good=view->backend.translate(view->backend.user,text,computer,cells,count);
    int current=is_current(view,generation);
    if(!good||!current||*count>BREAD_CELL_LIMIT||(*count&&!*cells)||(!*count&&n)) {
        free(*cells);*cells=NULL;*count=0;return 0;
    }
    return 1;
}
int bread_view_present(BreadView *view,const char *text,const char *speech_text,
                       int computer,size_t pan,unsigned long context,
                       unsigned long generation,
                       uint8_t *frame,size_t *extent,size_t *occupied) {
    if(extent)*extent=0;
    if(occupied)*occupied=0;
    if(view)view->occupied=0;
    if(!view||!text||!frame||!extent||!occupied){errno=EINVAL;return 0;}
    memset(frame,0,view->width);
    if(!is_current(view,generation))return 0;
    if(!view->has_generation||view->generation!=generation) {
        bread_view_invalidate(view);view->generation=generation;view->has_generation=1;
    }
    computer=computer!=0;
    if(!view->text||strcmp(view->text,text)||view->computer!=computer) {
        unsigned char *cells=NULL;size_t count=0;
        if(!translate(view,text,computer,generation,&cells,&count))return 0;
        char *copy=strdup(text);if(!copy){free(cells);return 0;}
        free(view->text);free(view->cells);
        view->text=copy;view->cells=cells;view->count=count;view->computer=computer;
    }
    unsigned char next[40]={0};
    size_t used=bread_text_window(view->cells,view->count,pan,view->width,next);
    if(!is_current(view,generation))return 0;
    view->occupied=used;
    if(!view->backend.commit(view->backend.user,next,view->width,generation)){view->occupied=0;return 0;}
    if(!is_current(view,generation)){view->occupied=0;return 0;}
    memcpy(frame,next,view->width);*extent=view->count;*occupied=used;
    const char *spoken=speech_text?speech_text:text;
    int changed=!view->spoken||strcmp(view->spoken,spoken);
    if(!view->has_context||view->context!=context||changed)view->announced=0;
    view->context=context;view->has_context=1;
    if(changed) {
        char *copy=strdup(spoken);
        if(!copy)return 1; /* The committed frame is valid; retry speech later. */
        free(view->spoken);view->spoken=copy;
    }
    if(!view->announced&&*spoken&&view->backend.announce) {
        if(!is_current(view,generation)){view->occupied=0;*extent=0;*occupied=0;memset(frame,0,view->width);return 0;}
        view->backend.announce(view->backend.user,spoken,context,generation);view->announced=1;
    }
    return 1;
}
