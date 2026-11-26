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
