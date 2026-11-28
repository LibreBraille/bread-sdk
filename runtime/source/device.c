/* DEVICE FACTS AND THE ENCODINGS LIST: bread_app_device and bread_app_encodings (app.h), through
 * bread_device_query and bread_device_encodings (device.h). Facts only: what the firmware reports,
 * with no decision about what an app shows. */
#define _GNU_SOURCE
#include "device.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* EEPROM model ids and the firmware's internal names for them (libhwcommon's model table). */
static const struct {int id;const char *name;} models[]={{1,"_APHBT20"},{2,"_APHQT40"},{3,"_HWBT20"},{4,"_HWQT40"},
 {5,"_NLSBR20"},{6,"_HWBI40"},{7,"_HWBI20"},{0x80,"_DTBM"},{0x81,"_STREAMV3"},{0x82,"_STRATUS2"}};
int bread_device_model_id(const char *name){
 for(size_t i=0;i<sizeof models/sizeof *models;i++)if(name&&!strcmp(name,models[i].name))return models[i].id;
 return 0;
}
static void copy(char *to,size_t size,const char *from){snprintf(to,size,"%s",from?from:"");}
/* /etc/sw-versions' first line: "PRODUCT   VERSION". */
int bread_device_firmware(const char *file,char *product,size_t product_size,char *version,size_t version_size){
 copy(product,product_size,"");copy(version,version_size,"");
 FILE *f=fopen(file,"r");if(!f)return -1;
 char line[256];int good=fgets(line,sizeof line,f)!=NULL;fclose(f);
 if(!good)return -1;
 char *p=line;while(*p==' '||*p=='\t')p++;
 char *end=p;while(*end&&*end!=' '&&*end!='\t'&&*end!='\n'&&*end!='\r')end++;
 char *v=end;while(*v==' '||*v=='\t')v++;
 char *vend=v;while(*vend&&*vend!=' '&&*vend!='\t'&&*vend!='\n'&&*vend!='\r')vend++;
 *end=0;*vend=0;
 copy(product,product_size,p);copy(version,version_size,v);
 return *p?0:-1;
}
int bread_device_query(BrtRuntime *native,const char *versions,BreadDevice *device){
 if(!device||device->size<sizeof *device){bread_runtime_error("invalid device (set size to sizeof(BreadDevice))");return -1;}
 size_t size=device->size;memset(device,0,sizeof *device);device->size=size;
 if(native){
  if(brt_model_name(native,device->name,sizeof device->name)<0)device->name[0]=0;
  if(brt_system_language(native,device->language,sizeof device->language)<0)device->language[0]=0;
 }
 device->model=bread_device_model_id(device->name);
 (void)bread_device_firmware(versions?versions:"/etc/sw-versions",device->product,sizeof device->product,device->version,
  sizeof device->version);
 return 0;
}

/* THE ENCODINGS LIST: the firmware's own (brt_file_encodings: Encodings::getEncodingsMap or
 * getBrfEncodingsMap), as the file picker lists it. Each entry's key is the encoding's name, its
 * value the message id, and the map is ordered by key. Each label is the entry's message id (the
 * picker's rows), shown in the device's language. */
enum{LIST_MAX=16};   /* entries kept from the firmware's list, at most (the picker's ENCODINGS_MAX) */
/* The strings handed out: kept until the next call for the same list, or bread_device_forget. */
static struct {char *value[LIST_MAX],*label[LIST_MAX];size_t count;} lists[2];
void bread_device_forget(void){
 for(int l=0;l<2;l++){for(size_t i=0;i<lists[l].count;i++){free(lists[l].value[i]);free(lists[l].label[i]);}lists[l].count=0;}
}
int bread_device_encodings(BrtRuntime *native,int brf,BreadEncoding *out,size_t capacity){
 if(!out&&capacity){bread_runtime_error("invalid encodings request");return -1;}
 brf=brf!=0;
 char ids[LIST_MAX][128],values[LIST_MAX][128];size_t n=0;
 if(native)
  while(n<LIST_MAX&&brt_file_encodings(native,brf,n,ids[n],sizeof ids[n],values[n],sizeof values[n])==1)n++;
 for(size_t i=0;i<lists[brf].count;i++){free(lists[brf].value[i]);free(lists[brf].label[i]);}
 lists[brf].count=0;
 for(size_t i=0;i<n;i++){
  char label[256];int k=native?brt_translate(native,ids[i],0,label,sizeof label):-1;
  /* An id this firmware's catalog lacks comes back unchanged: show the value. */
  const char *shown=k>0&&strcmp(label,ids[i])?label:values[i];
  lists[brf].value[i]=strdup(values[i]);lists[brf].label[i]=strdup(shown);lists[brf].count=i+1;
  if(!lists[brf].value[i]||!lists[brf].label[i]){bread_runtime_error("out of memory");return -1;}
  if(i<capacity){out[i].value=lists[brf].value[i];out[i].label=lists[brf].label[i];}
 }
 return (int)n;
}
