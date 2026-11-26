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
/* Every forwardW and backW is sent here, and CURSOR is clamped to 0..LENGTH so that it is never
 * negative: the service crashes on a negative backW cursor and answers a negative forwardW cursor
 * with a meaningless midpoint. The reply is (direction, 0, input->output map, the map's validity
 * flags, output, input echo, table id used, "" on failure). OUTPUT gets the output (malloc). 1 on
 * success, else 0. */
static int convert(BreadTranslation *self,const char *table,int forward,const uint32_t *input,size_t length,size_t cursor,
                   uint32_t **output,size_t *size) {
 *output=NULL;*size=0;if(!self||!table||length>262144)return 0;
 DBusMessage *message=request(forward?"forwardW":"backW");if(!message)return 0;
 const char *identifier=table;dbus_int32_t at=(dbus_int32_t)(cursor<length?cursor:length);
 int good=p_dbus_message_append_args(message,DBUS_TYPE_STRING,&identifier,DBUS_TYPE_ARRAY,DBUS_TYPE_UINT32,&input,(int)length,DBUS_TYPE_INT32,&at,DBUS_TYPE_INVALID);
 if(!good){p_dbus_message_unref(message);return 0;}
 DBusMessage *reply=answer(self,message);good=reply&&!strcmp(p_dbus_message_get_signature(reply),"(biaiabauaus)");
 if(good){DBusMessageIter top,fields,array;dbus_bool_t direction;
  p_dbus_message_iter_init(reply,&top);p_dbus_message_iter_recurse(&top,&fields);p_dbus_message_iter_get_basic(&fields,&direction);good=direction==(dbus_bool_t)!!forward;
  if(good){for(int i=0;i<4;i++)p_dbus_message_iter_next(&fields);p_dbus_message_iter_recurse(&fields,&array);
   const uint32_t *values;int count;p_dbus_message_iter_get_fixed_array(&array,&values,&count);
   good=count>=0&&count<=262144&&(count>0||length==0);
   if(good){*output=malloc(((size_t)count+1)*sizeof **output);good=*output!=NULL;
    if(good){if(count)memcpy(*output,values,(size_t)count*sizeof **output);*size=(size_t)count;}
   }
  }
 }
 if(reply)p_dbus_message_unref(reply);
 return good;
}
static int translate(BreadTranslation *self,const uint32_t *input,size_t length,int computer,int forward,uint32_t **output,size_t *size) {
 *output=NULL;*size=0;if(!self || length>262144)return 0;
 DBusMessage *reply=answer(self,request(computer?"getComputerBrailleTranslator":"getPreferredBrailleTranslatorForDisplay"));
 char table[256];int good=reply&&!strcmp(p_dbus_message_get_signature(reply),"(isbs)");
 if(good){DBusMessageIter top,fields;const char *name;
  p_dbus_message_iter_init(reply,&top);p_dbus_message_iter_recurse(&top,&fields);
  for(int i=0;i<3;i++)p_dbus_message_iter_next(&fields);
  p_dbus_message_iter_get_basic(&fields,&name);good=name&&*name&&strlen(name)<sizeof table;
  if(good)strcpy(table,name);
 }
 if(reply)p_dbus_message_unref(reply);
 return good&&convert(self,table,forward,input,length,0,output,size);
}
int bread_translation_forward(void *user,const char *text,int computer,unsigned char **cells,size_t *size) {
 *cells=NULL;*size=0;uint32_t *input,*values;size_t length,n;
 if(bread_text_decode(text,&input,&length))return 0;
 int good=translate(user,input,length,computer,1,&values,&n);free(input);if(!good)return 0;
 unsigned char *out=malloc(n+1);if(!out){free(values);return 0;}
 for(size_t i=0;i<n;i++){if(values[i]<0x2800||values[i]>0x28ff){free(values);free(out);return 0;}out[i]=(unsigned char)(values[i]-0x2800);}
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
