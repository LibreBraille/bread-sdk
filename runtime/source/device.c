/* DEVICE FACTS: bread_app_device (app.h), through bread_device_query (device.h). Facts only: what
 * the firmware reports, with no decision about what an app shows. */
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
