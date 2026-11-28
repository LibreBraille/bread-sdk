/* The real app.c wrapper over a fixture runtime; view and translator are unused. */
#include "app.c"
BreadView *bread_view_new(const BreadViewBackend *backend,size_t width){(void)backend;(void)width;return NULL;}
int bread_view_present(BreadView *view,const char *text,const char *speech_text,int computer,size_t pan,
 unsigned long context,unsigned long generation,uint8_t *frame,size_t *extent,size_t *occupied){
 (void)view;(void)text;(void)speech_text;(void)computer;(void)pan;(void)context;(void)generation;
 (void)frame;(void)extent;(void)occupied;return 0;}
size_t bread_view_occupied(const BreadView *view){(void)view;return 0;}
void bread_view_invalidate(BreadView *view){(void)view;}
void bread_view_free(BreadView *view){(void)view;}
int bread_view_check_text(const char *text){return text?0:-1;}
BreadTranslation *bread_translation_open(void){return NULL;}
void bread_translation_close(BreadTranslation *t){(void)t;}
int bread_translation_forward(void *t,const char *text,int computer,unsigned char **cells,size_t *count){
 (void)t;(void)text;(void)computer;(void)cells;(void)count;return 0;}
int bread_translation_backward(BreadTranslation *t,unsigned dots,uint32_t *text,size_t cap){
 (void)t;(void)dots;(void)text;(void)cap;return -1;}
long bread_translation_backward_cells(BreadTranslation *t,const uint8_t *cells,size_t count,int computer,
 uint32_t *text,size_t cap){(void)t;(void)cells;(void)count;(void)computer;(void)text;(void)cap;return -1;}
int bread_text_decode(const char *text,uint32_t **scalars,size_t *count){(void)text;*scalars=NULL;*count=0;return -1;}
int bread_translation_table(BreadTranslation *t,int computer,char table[256],int *grade){
 (void)t;(void)computer;(void)table;(void)grade;return 0;}
int bread_translation_forward_map(BreadTranslation *t,const char *table,const uint32_t *input,size_t length,size_t cursor,
 uint8_t **cells,size_t *count,int32_t *map,unsigned char *valid){
 (void)t;(void)table;(void)input;(void)length;(void)cursor;(void)map;(void)valid;*cells=NULL;*count=0;return 0;}
int app_argument(BrtRuntime *native,const char *key,char *value,size_t capacity){
 if(!native)return bread_app_argument(NULL,key,value,capacity);
 struct BreadApp app={0};app.native=native;return bread_app_argument(&app,key,value,capacity);
}
const char *app_error(void){return bread_app_error();}
static struct BreadApp state_app;
void app_state_reset(void){memset(&state_app,0,sizeof state_app);}
int app_state_argument(BrtRuntime *native,const char *key,char *value,size_t capacity){
 struct BreadApp *app=&state_app;app->native=native;
 BrtInput input;if(bread_app_poll(app,0,&input)!=1||input.kind!=BRT_INPUT_STATE)return -2;
 return bread_app_argument(app,key,value,capacity);
}
