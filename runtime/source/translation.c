#define _GNU_SOURCE
#include "translation.h"
#include "view.h"
#include <dbus/dbus.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
struct BreadTranslation {DBusConnection *bus;};
#define API(X) X(dbus_bus_get) X(dbus_connection_unref) X(dbus_connection_set_exit_on_disconnect) \
 X(dbus_connection_send_with_reply_and_block) X(dbus_message_new_method_call) X(dbus_message_append_args) \
 X(dbus_message_unref) X(dbus_message_get_signature) X(dbus_message_iter_init) X(dbus_message_iter_next) \
 X(dbus_message_iter_recurse) X(dbus_message_iter_get_basic) X(dbus_message_iter_get_fixed_array)
#define DECLARE(n) static __typeof__(&n) p_##n;
API(DECLARE)
#undef DECLARE
static int load(void) {
 void *lib=dlopen("libdbus-1.so.3",RTLD_NOW);if(!lib)return 0;
#define LOAD(n) do{*(void **)(&p_##n)=dlsym(lib,#n);if(!p_##n)return 0;}while(0);
 API(LOAD)
#undef LOAD
 return 1;
}
BreadTranslation *bread_translation_open(void) {
 if(!load())return NULL;
 BreadTranslation *self=calloc(1,sizeof *self);if(!self)return NULL;
 self->bus=p_dbus_bus_get(DBUS_BUS_SYSTEM,NULL);
 if(!self->bus){free(self);return NULL;}
 p_dbus_connection_set_exit_on_disconnect(self->bus,FALSE);return self;
}
void bread_translation_close(BreadTranslation *self){if(self){if(self->bus)p_dbus_connection_unref(self->bus);free(self);}}
static DBusMessage *request(const char *method) {
 return p_dbus_message_new_method_call("com.humanware.service.brailletranslator","/translator","braille.translator",method);
}
static DBusMessage *answer(BreadTranslation *self,DBusMessage *message) {
 if(!message)return NULL;
 DBusMessage *reply=p_dbus_connection_send_with_reply_and_block(self->bus,message,1000,NULL);
 p_dbus_message_unref(message);return reply;
}
int bread_translation_table(BreadTranslation *self,int computer,char table[256],int *grade) {
 if(!self||!table)return 0;
 DBusMessage *reply=answer(self,request(computer?"getComputerBrailleTranslator":"getPreferredBrailleTranslatorForDisplay"));
 int good=reply&&!strcmp(p_dbus_message_get_signature(reply),"(isbs)");
 if(good){DBusMessageIter top,fields;const char *name;dbus_int32_t level;
  /* (grade: 0 computer, 1, 2; language; computer flag; table id) */
  p_dbus_message_iter_init(reply,&top);p_dbus_message_iter_recurse(&top,&fields);p_dbus_message_iter_get_basic(&fields,&level);
  for(int i=0;i<3;i++)p_dbus_message_iter_next(&fields);
  p_dbus_message_iter_get_basic(&fields,&name);good=name&&*name&&strlen(name)<256;
  if(good){strcpy(table,name);if(grade)*grade=(int)level;}
 }
 if(reply)p_dbus_message_unref(reply);
 return good;
}
/* Every forwardW and backW is sent here, and CURSOR is clamped to 0..LENGTH so that it is never
 * negative: the service crashes on a negative backW cursor and answers a negative forwardW cursor
 * with a meaningless midpoint. The reply is (direction, 0, input->output map, the map's validity
 * flags, output, input echo, table id used, "" on failure). OUTPUT gets the output (malloc). MAP
 * and VALID, when not NULL, get entries 0..LENGTH of the map and its flags, and the reply must then
 * name TABLE as the table it used. 1 on success, else 0. */
static int convert(BreadTranslation *self,const char *table,int forward,const uint32_t *input,size_t length,size_t cursor,
                   uint32_t **output,size_t *size,int32_t *map,unsigned char *valid) {
 *output=NULL;*size=0;if(!self||!table||length>262144)return 0;
 DBusMessage *message=request(forward?"forwardW":"backW");if(!message)return 0;
 const char *identifier=table;dbus_int32_t at=(dbus_int32_t)(cursor<length?cursor:length);
 int good=p_dbus_message_append_args(message,DBUS_TYPE_STRING,&identifier,DBUS_TYPE_ARRAY,DBUS_TYPE_UINT32,&input,(int)length,DBUS_TYPE_INT32,&at,DBUS_TYPE_INVALID);
 if(!good){p_dbus_message_unref(message);return 0;}
 DBusMessage *reply=answer(self,message);good=reply&&!strcmp(p_dbus_message_get_signature(reply),"(biaiabauaus)");
 if(good){DBusMessageIter top,fields,array;dbus_bool_t direction;const char *used=NULL;
  const dbus_int32_t *positions=NULL;const dbus_bool_t *flags=NULL;const uint32_t *values=NULL;int n_positions=0,n_flags=0,count=0;
  p_dbus_message_iter_init(reply,&top);p_dbus_message_iter_recurse(&top,&fields);p_dbus_message_iter_get_basic(&fields,&direction);good=direction==(dbus_bool_t)!!forward;
  p_dbus_message_iter_next(&fields);p_dbus_message_iter_next(&fields);
  p_dbus_message_iter_recurse(&fields,&array);p_dbus_message_iter_get_fixed_array(&array,&positions,&n_positions);p_dbus_message_iter_next(&fields);
  p_dbus_message_iter_recurse(&fields,&array);p_dbus_message_iter_get_fixed_array(&array,&flags,&n_flags);p_dbus_message_iter_next(&fields);
  p_dbus_message_iter_recurse(&fields,&array);p_dbus_message_iter_get_fixed_array(&array,&values,&count);
  p_dbus_message_iter_next(&fields);p_dbus_message_iter_next(&fields);p_dbus_message_iter_get_basic(&fields,&used);
  good=good&&count>=0&&count<=262144&&(count>0||length==0);
  /* Computer braille appends junk entries past LENGTH; they are not read. */
  if(good&&map)good=used&&*used&&!strcmp(used,table)&&positions&&flags&&n_positions>=0&&n_flags>=0&&
   (size_t)n_positions>length&&(size_t)n_flags>length;
  if(good){*output=malloc(((size_t)count+1)*sizeof **output);good=*output!=NULL;
   if(good){if(count)memcpy(*output,values,(size_t)count*sizeof **output);*size=(size_t)count;}
  }
  if(good&&map)for(size_t i=0;i<=length;i++){map[i]=positions[i];valid[i]=flags[i]!=0;}
 }
 if(reply)p_dbus_message_unref(reply);
 return good;
}
static int translate(BreadTranslation *self,const uint32_t *input,size_t length,int computer,int forward,uint32_t **output,size_t *size) {
 *output=NULL;*size=0;if(!self||length>262144)return 0;
 char table[256];if(!bread_translation_table(self,computer,table,NULL))return 0;
 return convert(self,table,forward,input,length,0,output,size,NULL,NULL);
}
/* N code points U+2800..U+28FF as dots in OUT; 0 if any is not a cell. */
static int dots_of(const uint32_t *values,size_t n,unsigned char *out) {
 for(size_t i=0;i<n;i++){if(values[i]<0x2800||values[i]>0x28ff)return 0;out[i]=(unsigned char)(values[i]-0x2800);}
 return 1;
}
int bread_translation_forward_map(BreadTranslation *self,const char *table,const uint32_t *input,size_t length,size_t cursor,
                                  uint8_t **cells,size_t *count,int32_t *map,unsigned char *valid) {
 *cells=NULL;*count=0;uint32_t *values;size_t n;
 if(!map||!valid||(!input&&length)||!convert(self,table,1,input,length,cursor,&values,&n,map,valid))return 0;
 unsigned char *out=malloc(n+1);
 if(!out||!dots_of(values,n,out)){free(values);free(out);return 0;}
 free(values);*cells=out;*count=n;return 1;
}
int bread_translation_forward(void *user,const char *text,int computer,unsigned char **cells,size_t *size) {
 *cells=NULL;*size=0;uint32_t *input,*values;size_t length,n;
 if(bread_text_decode(text,&input,&length))return 0;
 int good=translate(user,input,length,computer,1,&values,&n);free(input);if(!good)return 0;
 unsigned char *out=malloc(n+1);
 if(!out||!dots_of(values,n,out)){free(values);free(out);return 0;}
 free(values);*cells=out;*size=n;return 1;
}
int bread_translation_backward(BreadTranslation *self,unsigned dots,uint32_t *out,size_t cap) {
 uint32_t input=0x2800+(dots&255),*values;size_t count;
 if(!translate(self,&input,1,1,0,&values,&count))return -1;
 if(count>cap){free(values);return -1;}
 if(count)memcpy(out,values,count*sizeof *out);
 free(values);return (int)count;
}
long bread_translation_backward_cells(BreadTranslation *self,const uint8_t *cells,size_t count,int computer,
                                      uint32_t *out,size_t cap) {
 if(!count)return 0;
 if(!cells||count>262144)return -1;
 uint32_t *input=malloc(count*sizeof *input),*values;size_t n;
 if(!input)return -1;
 for(size_t i=0;i<count;i++)input[i]=0x2800+cells[i];
 int good=translate(self,input,count,computer,0,&values,&n);free(input);
 if(!good)return -1;
 if(n<=cap&&n)memcpy(out,values,n*sizeof *out);
 free(values);return (long)n;
}
