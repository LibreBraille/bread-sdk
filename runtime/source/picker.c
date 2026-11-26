#define _GNU_SOURCE
#include "picker.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static char last_error[512];
static void fail(const char *format,...){va_list a;va_start(a,format);vsnprintf(last_error,sizeof last_error,format,a);va_end(a);}
const char *bread_picker_error(void){return last_error;}
static int lower(int c){return c>='A'&&c<='Z'?c+32:c;}
/* stat() as glibc 2.4 has it: the reader's glibc (2.26) predates the stat symbol of 2.33. */
#if defined(__arm__)&&defined(__GLIBC__)
extern int old_xstat(int,const char*,struct stat*);
__asm__(".symver old_xstat,__xstat@GLIBC_2.4");
static int file_stat(const char *path,struct stat *s){return old_xstat(3,path,s);}  /* _STAT_VER_LINUX */
#else
static int file_stat(const char *path,struct stat *s){return stat(path,s);}
#endif

/* THE RUNTIME'S PLATFORM: POSIX, and the native runtime for the firmware's parts. */
static int posix_list(void *user,const char *dir,BreadPickEntry **out,size_t *count){
 (void)user;*out=NULL;*count=0;
 DIR *d=opendir(dir);if(!d)return -1;
 size_t cap=0,n=0;BreadPickEntry *list=NULL;struct dirent *e;size_t dir_length=strlen(dir);
 char path[PATH_MAX];
 while((errno=0,e=readdir(d))){
  if(!strcmp(e->d_name,".")||!strcmp(e->d_name,".."))continue;
  size_t length=strlen(e->d_name);
  if(dir_length+1+length>=sizeof path)continue;   /* past PATH_MAX: skipped */
  memcpy(path,dir,dir_length);path[dir_length]='/';memcpy(path+dir_length+1,e->d_name,length+1);
  struct stat s;if(file_stat(path,&s)||!(S_ISDIR(s.st_mode)||S_ISREG(s.st_mode)))continue;
  if(n==cap){
   size_t grown=cap?cap*2:64;BreadPickEntry *more=realloc(list,grown*sizeof *more);
   if(!more){bread_picker_free_entries(list,n);closedir(d);errno=ENOMEM;return -1;}
   list=more;cap=grown;
  }
  char *name=strdup(e->d_name);if(!name){bread_picker_free_entries(list,n);closedir(d);errno=ENOMEM;return -1;}
  list[n++]=(BreadPickEntry){name,S_ISDIR(s.st_mode)!=0,(int64_t)s.st_size,(int64_t)s.st_mtim.tv_sec,s.st_mtim.tv_nsec};
 }
 int saved=errno;closedir(d);
 if(saved){bread_picker_free_entries(list,n);errno=saved;return -1;}
 *out=list;*count=n;return 0;
}
void bread_picker_free_entries(BreadPickEntry *list,size_t count){
 for(size_t i=0;i<count;i++)free(list[i].name);
 free(list);
}
static int native_translate(void *user,const char *id,unsigned long n,char *buffer,size_t size){
 (void)n;return brt_translate(user,id,0,buffer,size);
}
static int native_name_check(void *user,const char *name){return brt_file_name_check(user,name);}
static BreadPickPlatform runtime_platform={NULL,"/mnt/user/userdata","/mnt/user/userdata/documents",
 "/mnt/profile/userprofile/filemanager_config.xml","/proc/mounts",posix_list,native_name_check,NULL,
 NULL,NULL,native_translate,NULL,NULL};
#ifdef BREAD_PICKER_TESTING
const BreadPickPlatform *bread_picker_test_platform;
#endif
const BreadPickPlatform *bread_picker_platform(BrtRuntime *native){
#ifdef BREAD_PICKER_TESTING
 if(bread_picker_test_platform)return bread_picker_test_platform;
#endif
 runtime_platform.user=native;return &runtime_platform;
}

/* NAMES. The firmware's rules (fileUtil::removeIllegalChars and isLegalFileName with Keypad's
 * ExcludedCharacters defaults), for when the firmware's own are unavailable: a name trimmed to
 * nothing is empty; any of the illegal characters is refused; then the stem (the name without its
 * extension, trimmed and lower-cased) may not be empty, only dots, or one of the illegal words. */
static const char illegal_characters[]=":/\\|?*<>\"";
static const char illegal_words[]="CON,PRN,AUX,NUL,COM1,COM2,COM3,COM4,COM5,COM6,COM7,COM8,COM9,"
 "LPT1,LPT2,LPT3,LPT4,LPT5,LPT6,LPT7,LPT8,LPT9";
static int blank(int c){return c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\v'||c=='\f';}
int bread_picker_name_rule(const char *name){
 if(!name)return -1;
 size_t length=strlen(name),from=0,to=length;
 while(from<to&&blank((unsigned char)name[from]))from++;
 if(from==to)return BREAD_NAME_EMPTY;
 if(strpbrk(name,illegal_characters))return BREAD_NAME_INVALID_CHARACTER;
 /* The stem: boost's, so a name whose only dot leads it (".txt") has an empty one. */
 const char *dot=strrchr(name,'.');
 size_t stem=dot?(size_t)(dot-name):length;
 if(dot&&(!strcmp(name,".")||!strcmp(name,"..")))stem=length;
 from=0;to=stem;
 while(from<to&&blank((unsigned char)name[from]))from++;
 while(to>from&&blank((unsigned char)name[to-1]))to--;
 if(from==to)return BREAD_NAME_INVALID;
 size_t k=from;while(k<to&&name[k]=='.')k++;
 if(k==to)return BREAD_NAME_INVALID;
 for(const char *w=illegal_words;*w;){
  const char *end=strchr(w,',');size_t n=end?(size_t)(end-w):strlen(w);
  if(n==to-from){size_t i=0;while(i<n&&lower((unsigned char)name[from+i])==lower((unsigned char)w[i]))i++;if(i==n)return BREAD_NAME_INVALID;}
  w+=n;if(*w==',')w++;
 }
 return BREAD_NAME_OK;
}
int bread_picker_name(const BreadPickPlatform *p,const char *name){
 if(!name){fail("invalid file name");return -1;}
 int result=p->name_check?p->name_check(p->user,name):-1;
 return result>=0?result:bread_picker_name_rule(name);
}

/* THE SHARED SORT SETTING: FileManager.SortOrder in the file manager's settings file (0 name, 1
 * size, 2 date, 3 file type), which the stock file manager and editors read for every listing.
 * Only the first SortOrder element's text is changed (inserted before </FileManager> if there is
 * none); everything else stays byte for byte. A missing file is written in Keypad's form. The
 * file is replaced atomically, so no reader sees half of it. */
enum{SETTINGS_MAX=1<<20};
static char *read_file(const char *path,size_t *size){
 int fd=open(path,O_RDONLY|O_CLOEXEC);if(fd<0)return NULL;
 size_t cap=4096,n=0;char *data=malloc(cap+1);
 for(;data;){
  if(n==cap){
   if(cap>=SETTINGS_MAX){free(data);data=NULL;errno=EFBIG;break;}
   char *more=realloc(data,cap*2+1);if(!more){free(data);data=NULL;break;}
   data=more;cap*=2;
  }
  ssize_t r=read(fd,data+n,cap-n);
  if(r<0&&errno==EINTR)continue;
  if(r<0){free(data);data=NULL;break;}
  if(!r)break;
  n+=(size_t)r;
 }
 close(fd);
 if(data){data[n]=0;*size=n;}
 return data;
}
/* The root element's name starts at the returned pointer (after the declaration, comments and
 * processing instructions), or NULL. */
static const char *xml_root(const char *text){
 const char *s=text;
 if(!strncmp(s,"\xef\xbb\xbf",3))s+=3;
 for(;;){
  while(*s==' '||*s=='\t'||*s=='\r'||*s=='\n')s++;
  if(!strncmp(s,"<?",2)){s=strstr(s,"?>");if(!s)return NULL;s+=2;}
  else if(!strncmp(s,"<!--",4)){s=strstr(s,"-->");if(!s)return NULL;s+=3;}
  else if(*s=='<')return s+1;
  else return NULL;
 }
}
static int file_manager(const char *text){
 const char *root=xml_root(text);
 return root&&!strncmp(root,"FileManager",11)&&(root[11]=='>'||root[11]==' '||root[11]=='\t'||root[11]=='\r'||root[11]=='\n');
}
int bread_picker_sort(const BreadPickPlatform *p){
 size_t size;char *text=read_file(p->sort_file,&size);if(!text)return BREAD_SORT_NAME;
 int order=BREAD_SORT_NAME;
 const char *element=file_manager(text)?strstr(text,"<SortOrder>"):NULL;
 if(element){
  element+=11;while(*element==' '||*element=='\t'||*element=='\r'||*element=='\n')element++;
  if(*element>='0'&&*element<='3'){
   const char *end=element+1;while(*end==' '||*end=='\t'||*end=='\r'||*end=='\n')end++;
   if(!strncmp(end,"</SortOrder>",12))order=*element-'0';
  }
 }
 free(text);return order;
}
static int write_atomically(const char *path,const char *data,size_t size){
 char temporary[PATH_MAX];
 if(snprintf(temporary,sizeof temporary,"%s.XXXXXX",path)>=(int)sizeof temporary){errno=ENAMETOOLONG;return -1;}
 int fd=mkstemp(temporary);if(fd<0)return -1;
 size_t done=0;int good=fchmod(fd,0644)==0;
 while(good&&done<size){ssize_t w=write(fd,data+done,size-done);if(w<0&&errno==EINTR)continue;if(w<=0)good=0;else done+=(size_t)w;}
 good=good&&fsync(fd)==0;
 int saved=errno;
 if(close(fd))good=0;
 if(good&&rename(temporary,path)==0)return 0;
 saved=errno?errno:saved;unlink(temporary);errno=saved;return -1;
}
int bread_picker_set_sort(const BreadPickPlatform *p,int order){
 if(order<BREAD_SORT_NAME||order>BREAD_SORT_TYPE){fail("invalid sort order");return -1;}
 size_t size;char *text=read_file(p->sort_file,&size);
 if(!text&&errno!=ENOENT){fail("cannot read the file manager settings: %s",strerror(errno));return -1;}
 char value[2]={(char)('0'+order),0};
 char *out=NULL;size_t out_size=0;
 if(!text){
  static const char form[]="<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<FileManager>\n    <Path/>\n"
   "    <SortOrder>%s</SortOrder>\n    <CurrentMedia>0</CurrentMedia>\n</FileManager>\n";
  out_size=sizeof form-2;out=malloc(out_size+1);
  if(out)snprintf(out,out_size+1,form,value);
 }else{
  if(memchr(text,0,size)||!file_manager(text)){free(text);fail("the file manager settings are not a FileManager document");return -1;}
  const char *open_tag=strstr(text,"<SortOrder>"),*empty=strstr(text,"<SortOrder/>");
  const char *from,*to;char insert[64];
  if(open_tag&&(!empty||open_tag<empty)){
   const char *close_tag=strstr(open_tag,"</SortOrder>");
   if(!close_tag){free(text);fail("the file manager settings are malformed");return -1;}
   from=open_tag+11;to=close_tag;snprintf(insert,sizeof insert,"%s",value);
  }else if(empty){from=empty;to=empty+12;snprintf(insert,sizeof insert,"<SortOrder>%s</SortOrder>",value);}
  else{
   const char *end=strstr(text,"</FileManager>");
   if(!end){free(text);fail("the file manager settings are malformed");return -1;}
   from=to=end;snprintf(insert,sizeof insert,"    <SortOrder>%s</SortOrder>\n",value);
  }
  size_t head=(size_t)(from-text),tail=size-(size_t)(to-text),middle=strlen(insert);
  out_size=head+middle+tail;out=malloc(out_size+1);
  if(out){memcpy(out,text,head);memcpy(out+head,insert,middle);memcpy(out+head+middle,to,tail);out[out_size]=0;}
  free(text);
 }
 if(!out){fail("out of memory");return -1;}
 int result=write_atomically(p->sort_file,out,out_size);
 if(result)fail("cannot write the file manager settings: %s",strerror(errno));
 free(out);return result;
}
