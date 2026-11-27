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
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
static char last_error[512];
static void fail(const char *format,...){va_list a;va_start(a,format);vsnprintf(last_error,sizeof last_error,format,a);va_end(a);}
const char *bread_picker_error(void){return last_error;}
/* Copy TEXT (LENGTH bytes) like snprintf: the full length, or -1 past INT_MAX. */
static int copy_out(const char *text,size_t length,char *buffer,size_t size){
 if(length>INT_MAX){fail("text too long");return -1;}
 if(size){size_t n=length<size-1?length:size-1;memcpy(buffer,text,n);buffer[n]=0;}
 return (int)length;
}
static int lower(int c){return c>='A'&&c<='Z'?c+32:c;}
/* stat() as glibc 2.4 has it: the reader's glibc (2.26) predates the stat symbol of 2.33. */
#if defined(__arm__)&&defined(__GLIBC__)
extern int old_xstat(int,const char*,struct stat*);
__asm__(".symver old_xstat,__xstat@GLIBC_2.4");
extern int old_lxstat(int,const char*,struct stat*);
__asm__(".symver old_lxstat,__lxstat@GLIBC_2.4");
static int file_lstat(const char *path,struct stat *s){return old_lxstat(3,path,s);}
static int file_stat(const char *path,struct stat *s){return old_xstat(3,path,s);}  /* _STAT_VER_LINUX */
#else
static int file_stat(const char *path,struct stat *s){return stat(path,s);}
static int file_lstat(const char *path,struct stat *s){return lstat(path,s);}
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
 return n?brt_translate_plural(user,id,n,buffer,size):brt_translate(user,id,0,buffer,size);
}
static int native_name_check(void *user,const char *name){return brt_file_name_check(user,name);}
static int native_devices(void *user,char *xml,size_t size){return brt_file_devices(user,xml,size);}
static int native_devices_changed(void *user){return brt_file_devices_changed(user);}
static int native_date_time(void *user,int64_t t,char *buffer,size_t size){return brt_file_date_time(user,t,buffer,size);}
static int native_encodings(void *user,int braille,size_t index,char *id,size_t id_size,char *name,size_t name_size){
 return brt_file_encodings(user,braille,index,id,id_size,name,name_size);
}
static BreadPickPlatform runtime_platform={NULL,"/mnt/user/userdata","/mnt/user/userdata/documents",
 "/mnt/profile/userprofile/filemanager_config.xml","/proc/mounts",posix_list,native_name_check,native_devices,
 native_devices_changed,native_date_time,native_translate,NULL,NULL,native_encodings};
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

/* STORAGE MEDIA: internal storage, then each medium of Baker's getDevices XML in its order, as the
 * stock editors' storage list has them. A medium is labelled with the firmware's message id for its
 * type (Mess_USB for a USB stick, not its volume label), or its volume label for another type. */
enum{MEDIA_MAX=16};
typedef struct {char root[PATH_MAX];char label[256];unsigned flags;} Medium;
/* The value of attribute NAME in the element starting at TAG (up to its '>'), XML entities
 * decoded, into OUT; 0 if absent. */
static int attribute(const char *tag,const char *name,char *out,size_t size){
 size_t n=strlen(name);const char *end=strchr(tag,'>');if(!end)end=tag+strlen(tag);
 for(const char *s=tag;s<end;s++){
  if((s[-1]!=' '&&s[-1]!='\t'&&s[-1]!='\n'&&s[-1]!='\r')||strncmp(s,name,n)||s[n]!='=')continue;
  char quote=s[n+1];if(quote!='"'&&quote!='\'')continue;
  const char *v=s+n+2;size_t k=0;
  while(v<end&&*v!=quote){
   static const struct {const char *entity;char c;} entities[]={{"&amp;",'&'},{"&lt;",'<'},{"&gt;",'>'},{"&quot;",'"'},{"&apos;",'\''}};
   char c=*v;size_t skip=1;
   if(c=='&')for(size_t e=0;e<5;e++)if(!strncmp(v,entities[e].entity,strlen(entities[e].entity))){c=entities[e].c;skip=strlen(entities[e].entity);break;}
   if(k+1<size)out[k++]=c;
   v+=skip;
  }
  if(size)out[k]=0;
  return 1;
 }
 if(size)*out=0;
 return 0;
}
/* The media now: their count (internal storage at least), or -1 when the list cannot be read
 * (then internal storage alone is in MEDIA). */
static int media_list(const BreadPickPlatform *p,Medium *media,size_t cap){
 snprintf(media[0].root,sizeof media[0].root,"%s",p->internal_root);
 snprintf(media[0].label,sizeof media[0].label,"Mess_Storage");media[0].flags=0;
 size_t n=1;
 if(!p->devices)return 1;
 int length=p->devices(p->user,NULL,0);
 if(length<0)return -1;
 char *xml=malloc((size_t)length+1);if(!xml)return -1;
 if(p->devices(p->user,xml,(size_t)length+1)!=length){free(xml);return -1;}
 for(const char *s=xml;(s=strstr(s,"<Device"))&&n<cap;s++){
  if(s[7]!=' '&&s[7]!='\t'&&s[7]!='\n'&&s[7]!='\r'&&s[7]!='/'&&s[7]!='>')continue;
  char root[PATH_MAX],type[64],label[256],read_only[8];
  attribute(s+7,"mountPoint",root,sizeof root);attribute(s+7,"type",type,sizeof type);
  attribute(s+7,"label",label,sizeof label);attribute(s+7,"readOnly",read_only,sizeof read_only);
  size_t r=strlen(root);while(r>1&&root[r-1]=='/')root[--r]=0;
  if(root[0]!='/'||r<2)continue;   /* not mounted */
  Medium *m=&media[n++];
  snprintf(m->root,sizeof m->root,"%s",root);
  const char *id=!strcmp(type,"usb")?"Mess_USB":!strcmp(type,"sdcard")?"Mess_SD":
   !strcmp(type,"nls_cartridge")?"Mess_Cartridge":!strcmp(type,"internal_memory")?"Mess_Storage":label;
  copy_out(*id?id:root,strlen(*id?id:root),m->label,sizeof m->label);
  m->flags=BREAD_PICKED_REMOVABLE|(!strcmp(read_only,"1")||!strcmp(read_only,"true")?BREAD_PICKED_READ_ONLY:0);
 }
 free(xml);return (int)n;
}
int bread_picker_storage(const BreadPickPlatform *p,size_t index,char *path,size_t path_size,char *label,
 size_t label_size,unsigned *flags){
 if((!path&&path_size)||(!label&&label_size)){fail("invalid storage query");return -1;}
 Medium *media=malloc(MEDIA_MAX*sizeof *media);if(!media){fail("out of memory");return -1;}
 int count=media_list(p,media,MEDIA_MAX);
 if(count<0&&index>0){free(media);fail("the storage media are unavailable");return -1;}
 if(count<0)count=1;
 if(index>=(size_t)count){free(media);return 0;}
 int good=copy_out(media[index].root,strlen(media[index].root),path,path_size)>=0&&
  copy_out(media[index].label,strlen(media[index].label),label,label_size)>=0;
 if(flags)*flags=media[index].flags;
 free(media);return good?1:-1;
}

/* PATH ALIASES, as the stock editors show and speak a path: the medium's label text, then the path
 * below its root ("storage/documents/a.txt"), a folder with a trailing slash ("storage/documents/"),
 * and a medium's root as the label alone ("usb"). A path on no medium is shown as it is. */
static int translate(const BreadPickPlatform *p,const char *id,unsigned long n,char *buffer,size_t size){
 int length=p->translate?p->translate(p->user,id,n,buffer,size):-1;
 if(length<0)length=copy_out(id,strlen(id),buffer,size);  /* unknown: the id as it is */
 return length;
}
/* The medium PATH is on (the longest root it is under), or -1. */
static int medium_of(const Medium *media,size_t count,const char *path){
 int best=-1;size_t best_length=0;
 for(size_t i=0;i<count;i++){
  size_t n=strlen(media[i].root);
  if(!strncmp(path,media[i].root,n)&&(path[n]=='/'||!path[n])&&(best<0||n>best_length)){best=(int)i;best_length=n;}
 }
 return best;
}
/* The alias of PATH (no trailing slash) into a new string, or NULL (out of memory). */
static char *alias_of(const BreadPickPlatform *p,const Medium *media,size_t count,const char *path,int is_dir){
 int m=medium_of(media,count,path);
 if(m<0)return strdup(path);
 const char *below=path+strlen(media[m].root);
 while(*below=='/')below++;
 int length=translate(p,media[m].label,0,NULL,0);if(length<0)return NULL;
 size_t rest=strlen(below),total=(size_t)length+(rest?1+rest+(is_dir?1:0):0);
 char *out=malloc(total+1);if(!out)return NULL;
 translate(p,media[m].label,0,out,(size_t)length+1);
 if(rest){out[length]='/';memcpy(out+length+1,below,rest);if(is_dir)out[length+1+rest]='/';}
 out[total]=0;return out;
}
int bread_picker_alias(const BreadPickPlatform *p,const char *path,char *buffer,size_t size){
 if(!path||(!buffer&&size)){fail("invalid path");return -1;}
 char *clean=strdup(path);if(!clean){fail("out of memory");return -1;}
 size_t n=strlen(clean);while(n>1&&clean[n-1]=='/')clean[--n]=0;
 Medium *media=malloc(MEDIA_MAX*sizeof *media);if(!media){free(clean);fail("out of memory");return -1;}
 int count=media_list(p,media,MEDIA_MAX);if(count<0)count=1;
 struct stat s;int is_dir=!file_stat(clean,&s)&&S_ISDIR(s.st_mode);
 char *alias=alias_of(p,media,(size_t)count,clean,is_dir);
 free(media);free(clean);
 if(!alias){fail("out of memory");return -1;}
 int result=copy_out(alias,strlen(alias),buffer,size);
 free(alias);return result;
}

/* THE FILE PICKER. SCREEN is the browser (OPEN and FOLDER): a parentless list that keeps its Exit,
 * whose rows are rebuilt for each folder. The picker's own dialogs and messages (layers) go over
 * it with reserved ids. Each entry's row id is its index, so the answer uses the entry's bytes,
 * never its label. */
enum{ENTRY_ROWS=16382,WAIT_ABOVE=2000,LAYERS=8,MESSAGE_MS=5000};
enum{ROW_PARENT=0xFFFFFFF0u,ROW_SELECT=0xFFFFFFF1u,ROW_MEDIUM=0x80000000u};
enum{ID_CHOOSER=BREAD_PICKER_FIRST_ID,ID_MENU,ID_DIALOG,ID_QUESTION,ID_INFO,ID_MESSAGE,ID_WAIT};
enum{L_WAIT=1,L_MESSAGE,L_MENU,L_SORT,L_DRIVE,L_INFO,L_RENAME,L_RENAME_OVERWRITE,L_DELETE,L_ENCODING,L_SAVE_OVERWRITE};
enum{ENCODINGS_MAX=16};   /* select encoding's rows, at most */
typedef struct {uint32_t id,parent;int kind,then;} Layer;
typedef struct {
 uint32_t id;int folders,at_list,medium;
 char dir[PATH_MAX];                 /* the folder listed, no trailing slash, unless at_list */
 BreadPickEntry *entries;size_t count; /* what the rows show, in row order */
 Medium media[MEDIA_MAX];size_t media_count;
 size_t cursor;                      /* the focused row's display index */
 char *pending,*pending_select;      /* a large folder, listed after the wait screen shows */
} Browser;
struct BreadPicker{
 BrtRuntime *native;const BreadPickPlatform *p;uint32_t screen;unsigned mode,flags;
 char *start,*select,*folder,*name,*extension,*encoding;char **filter;
 Browser browser;
 Layer layers[LAYERS];size_t layer_count;
 int open,answered,answer,focus_known,focused;
 size_t target;                      /* the entry a menu or shortcut is about */
 char *from,*to,*typed;int from_dir;  /* a rename: the entry, its new path, the name typed */
 int change;char *change_from,*change_to;  /* the last rename or delete, until the next poll */
 char *path,*left,*chosen,*chosen_encoding;BreadPicked picked;
 char *encoding_ids[ENCODINGS_MAX],*encoding_names[ENCODINGS_MAX];size_t encoding_count;  /* select encoding's rows */
 char *mounts;time_t mounts_read;   /* the mounts file as last read, and when */
 int chooser,overwrite;char dest[PATH_MAX];  /* SAVE: the folder chooser showing; overwriting; the destination */
};
static void take_keys(BreadPicker *,Browser *);
static void free_encodings(BreadPicker *);
static int form_event(BreadPicker *,const BrtEvent *,BreadEvent *);
static void chooser_selected(BreadPicker *,Browser *);
static void close_chooser(BreadPicker *);
static void form_media(BreadPicker *);
static void edit_name(BreadPicker *);
static int build_form(BreadPicker *);
static void destination(BreadPicker *,const char *);
static char *dupe(const char *s){return s?strdup(s):NULL;}
static int lower_compare(const char *a,const char *b){
 size_t n=strlen(a),m=strlen(b),k=n<m?n:m;
 for(size_t i=0;i<k;i++){int x=lower((unsigned char)a[i]),y=lower((unsigned char)b[i]);if(x!=y)return x<y?-1:1;}
 return n<m?-1:n>m;
}
static const char *extension_of(const char *name){const char *dot=strrchr(name,'.');return dot&&dot!=name?dot+1:"";}
/* Name and extension compare bytewise after ASCII lower-casing, then by length; ties keep the
 * name order (a stable sort by name, then by key). Folders come first, by name. */
static int sort_order;
typedef struct {BreadPickEntry *e;size_t i;} Sorted;
static int compare_sorted(const void *x,const void *y){
 const Sorted *a=x,*b=y;int c=0;
 if(a->e->is_dir!=b->e->is_dir)return a->e->is_dir?-1:1;
 if(!a->e->is_dir){
  if(sort_order==BREAD_SORT_SIZE)c=a->e->size<b->e->size?-1:a->e->size>b->e->size;
  else if(sort_order==BREAD_SORT_DATE)c=a->e->mtime!=b->e->mtime?(a->e->mtime<b->e->mtime?-1:1):
   a->e->mtime_ns<b->e->mtime_ns?-1:a->e->mtime_ns>b->e->mtime_ns;
  else if(sort_order==BREAD_SORT_TYPE)c=lower_compare(extension_of(a->e->name),extension_of(b->e->name));
 }
 if(!c)c=lower_compare(a->e->name,b->e->name);
 if(!c)c=a->i<b->i?-1:a->i>b->i;
 return c;
}
static void sort_entries(BreadPickEntry *list,size_t count,int order){
 if(count<2)return;
 Sorted *s=malloc(count*sizeof *s);BreadPickEntry *copy=malloc(count*sizeof *copy);
 if(!s||!copy){free(s);free(copy);return;}
 for(size_t i=0;i<count;i++){copy[i]=list[i];s[i].e=&copy[i];s[i].i=i;}
 sort_order=order;qsort(s,count,sizeof *s,compare_sorted);
 for(size_t i=0;i<count;i++)list[i]=*s[i].e;
 free(s);free(copy);
}
/* NAME as a row label: valid UTF-8 kept, each bad byte U+FFFD; a folder after the full cell. */
static char *row_label(const char *name,int folder){
 size_t n=strlen(name);char *out=malloc(3*n+4);if(!out)return NULL;
 size_t k=0;
 if(folder){memcpy(out,"\xe2\xa3\xbf",3);k=3;}
 const unsigned char *s=(const unsigned char*)name;
 for(size_t i=0;i<n;){
  unsigned c=s[i];size_t len=c<0x80?1:(c&0xe0)==0xc0?2:(c&0xf0)==0xe0?3:(c&0xf8)==0xf0?4:0;
  int good=len&&i+len<=n;
  uint32_t v=good?(len==1?c:len==2?c&0x1f:len==3?c&0x0f:c&0x07):0;
  for(size_t j=1;good&&j<len;j++){if((s[i+j]&0xc0)!=0x80)good=0;else v=v<<6|(s[i+j]&0x3f);}
  if(good&&((len==2&&v<0x80)||(len==3&&(v<0x800||(v>=0xd800&&v<=0xdfff)))||(len==4&&(v<0x10000||v>0x10ffff))))good=0;
  if(good){memcpy(out+k,s+i,len);k+=len;i+=len;}else{memcpy(out+k,"\xef\xbf\xbd",3);k+=3;i++;}
 }
 out[k]=0;return out;
}
static int filtered(const BreadPicker *pk,const char *name){
 if(!pk->filter)return 1;
 const char *ext=strrchr(name,'.');if(!ext||ext==name)return 0;
 for(char **f=pk->filter;*f;f++)if(!lower_compare(ext+1,*f))return 1;
 return 0;
}
static void free_list(Browser *b){bread_picker_free_entries(b->entries,b->count);b->entries=NULL;b->count=0;}
/* LAYERS: the picker's own screens over the browser, newest last. */
static Layer *layer(BreadPicker *pk,uint32_t id){
 for(size_t i=0;i<pk->layer_count;i++)if(pk->layers[i].id==id)return &pk->layers[i];
 return NULL;
}
static void drop_layer(BreadPicker *pk,uint32_t id){
 Layer *l=layer(pk,id);if(!l)return;
 if(brt_destroy_container(pk->native,id)<0)fprintf(stderr,"bread picker: screen %08x: %s\n",(unsigned)id,brt_error());
 size_t i=(size_t)(l-pk->layers);
 memmove(&pk->layers[i],&pk->layers[i+1],(pk->layer_count-i-1)*sizeof *l);pk->layer_count--;
}
/* Show a layer CREATED (a brt_create_* result) as ID over PARENT. */
static int push_layer(BreadPicker *pk,uint32_t id,uint32_t parent,int kind,int then,int created){
 if(created<0){fprintf(stderr,"bread picker: %s\n",brt_error());return -1;}
 if(pk->layer_count==LAYERS||brt_show_container(pk->native,id)<0){
  fprintf(stderr,"bread picker: %s\n",brt_error());(void)brt_destroy_container(pk->native,id);return -1;
 }
 pk->layers[pk->layer_count++]=(Layer){id,parent,kind,then};
 return 0;
}
static void message(BreadPicker *pk,uint32_t parent,const char *text,int then){
 if(layer(pk,ID_MESSAGE)){(void)brt_close_container(pk->native,ID_MESSAGE);drop_layer(pk,ID_MESSAGE);}
 push_layer(pk,ID_MESSAGE,parent,L_MESSAGE,then,brt_create_message(pk->native,ID_MESSAGE,parent,text,MESSAGE_MS,0));
}
/* LISTING */
static void refresh_media(BreadPicker *pk,Browser *b){
 int n=media_list(pk->p,b->media,MEDIA_MAX);
 b->media_count=n<0?1:(size_t)n;
}
static int read_only(const Browser *b,const char *dir){
 int m=medium_of(b->media,b->media_count,dir);
 if(m>=0&&(b->media[m].flags&BREAD_PICKED_READ_ONLY))return 1;
 struct statvfs s;
 return !statvfs(dir,&s)&&(s.f_flag&ST_RDONLY);
}
static void set_rows(BreadPicker *pk,Browser *b,size_t cursor){
 size_t extra=b->at_list?0:(b->folders?2:1),n=b->at_list?b->media_count:b->count+extra;
 BrtRow *rows=calloc(n?n:1,sizeof *rows);char **labels=calloc(n?n:1,sizeof *labels);
 if(!rows||!labels){free(rows);free(labels);fprintf(stderr,"bread picker: out of memory\n");return;}
 size_t k=0;
 if(b->at_list)for(;k<b->media_count;k++)rows[k]=(BrtRow){ROW_MEDIUM+(uint32_t)k,b->media[k].label};
 else{
  for(;k<b->count;k++){labels[k]=row_label(b->entries[k].name,b->entries[k].is_dir);rows[k]=(BrtRow){(uint32_t)k,labels[k]?labels[k]:"?"};}
  rows[k++]=(BrtRow){ROW_PARENT,"Mess_GoToParent"};
  if(b->folders)rows[k++]=(BrtRow){ROW_SELECT,"Mess_SelectFolder"};
 }
 if(cursor>=n)cursor=0;
 if(brt_set_rows(pk->native,b->id,rows,n)<0||brt_set_cursor(pk->native,b->id,cursor)<0)
  fprintf(stderr,"bread picker: %s\n",brt_error());
 b->cursor=cursor;
 for(size_t i=0;i<n;i++)free(labels[i]);
 free(labels);free(rows);
}
static void show_media(BreadPicker *pk,Browser *b,size_t cursor){
 refresh_media(pk,b);free_list(b);b->at_list=1;b->dir[0]=0;b->medium=-1;
 set_rows(pk,b,cursor);
}
static size_t count_names(const char *dir){
 DIR *d=opendir(dir);if(!d)return 0;
 size_t n=0;while(readdir(d))n++;
 closedir(d);return n>2?n-2:0;
}
static void list(BreadPicker *pk,Browser *b,const char *dir,const char *select,int defer);
/* DIR could not be listed because it is gone: the nearest folder above it that exists on its
 * medium, or the storage list. */
static void missing(BreadPicker *pk,Browser *b,const char *dir){
 char up[PATH_MAX];snprintf(up,sizeof up,"%s",dir);
 int m=medium_of(b->media,b->media_count,dir);
 for(;;){
  char *slash=strrchr(up,'/');
  if(!slash||m<0||strlen(up)<=strlen(b->media[m].root)){show_media(pk,b,m>0?(size_t)m:0);break;}
  *slash=0;
  struct stat s;if(!file_stat(up,&s)&&S_ISDIR(s.st_mode)){list(pk,b,up,NULL,0);break;}
 }
 message(pk,b->id,"Mess_MissingFolder",0);
}
static void list(BreadPicker *pk,Browser *b,const char *dir,const char *select,int defer){
 if(defer&&count_names(dir)>WAIT_ABOVE&&!layer(pk,ID_WAIT)){
  free(b->pending);free(b->pending_select);b->pending=strdup(dir);b->pending_select=dupe(select);
  if(b->pending)push_layer(pk,ID_WAIT,b->id,L_WAIT,0,brt_create_wait(pk->native,ID_WAIT,b->id,"Mess_Loading",0));
  if(b->pending&&layer(pk,ID_WAIT))return;
  free(b->pending);free(b->pending_select);b->pending=b->pending_select=NULL;
 }
 BreadPickEntry *all=NULL;size_t count=0;
 const BreadPickPlatform *p=pk->p;
 if((p->list?p->list:posix_list)(p->user,dir,&all,&count)<0){
  int saved=errno;
  if(saved==ENOENT||saved==ENOTDIR){missing(pk,b,dir);return;}
  fprintf(stderr,"bread picker: cannot list %s: %s\n",dir,strerror(saved));
  all=NULL;count=0;
 }
 size_t kept=0;
 for(size_t i=0;i<count;i++){
  BreadPickEntry *e=&all[i];
  int keep=e->name[0]!='.'&&e->name[0]!='~'&&(e->is_dir||(!b->folders&&filtered(pk,e->name)));
  if(keep)all[kept++]=*e;else free(e->name);
 }
 sort_entries(all,kept,bread_picker_sort(p));
 if(kept>ENTRY_ROWS){
  fprintf(stderr,"bread picker: %s has %zu entries; listing the first %d\n",dir,kept,ENTRY_ROWS);
  for(size_t i=ENTRY_ROWS;i<kept;i++)free(all[i].name);
  kept=ENTRY_ROWS;
 }
 free_list(b);b->entries=all;b->count=kept;b->at_list=0;
 snprintf(b->dir,sizeof b->dir,"%s",dir);
 b->medium=medium_of(b->media,b->media_count,dir);
 size_t cursor=0;
 if(select)for(size_t i=0;i<kept;i++)if(!strcmp(all[i].name,select)){cursor=i;break;}
 set_rows(pk,b,cursor);
}
/* The folder to start in: FOLDER if it is a folder on a medium, else the documents folder. */
static void start(BreadPicker *pk,Browser *b,const char *folder,const char *select){
 refresh_media(pk,b);
 char dir[PATH_MAX];snprintf(dir,sizeof dir,"%s",folder?folder:pk->p->documents);
 size_t n=strlen(dir);while(n>1&&dir[n-1]=='/')dir[--n]=0;
 struct stat s;
 if(medium_of(b->media,b->media_count,dir)<0||file_stat(dir,&s)||!S_ISDIR(s.st_mode)){
  snprintf(dir,sizeof dir,"%s",pk->p->documents);select=NULL;
  if(file_stat(dir,&s)||!S_ISDIR(s.st_mode)){show_media(pk,b,0);return;}
 }
 list(pk,b,dir,select,1);
}
static void up(BreadPicker *pk,Browser *b){
 int m=b->medium;
 if(m<0||!strcmp(b->dir,b->media[m].root)){show_media(pk,b,m>0?(size_t)m:0);return;}
 char parent[PATH_MAX];snprintf(parent,sizeof parent,"%s",b->dir);
 char *slash=strrchr(parent,'/');
 char name[NAME_MAX+1];snprintf(name,sizeof name,"%s",slash+1);
 if(slash==parent)slash[1]=0;else *slash=0;
 list(pk,b,parent,name,1);
}
static char *join(const char *dir,const char *name){
 size_t n=strlen(dir),m=strlen(name);char *out=malloc(n+m+2);if(!out)return NULL;
 memcpy(out,dir,n);size_t k=n;if(!n||dir[n-1]!='/')out[k++]='/';
 memcpy(out+k,name,m+1);return out;
}
/* ANSWERS */
static int finish(BreadPicker *pk,int answer,const char *path,const char *name,BreadEvent *out){
 Browser *b=&pk->browser;
 pk->answer=answer;
 free(pk->path);pk->path=strdup(answer&&path?path:"");
 free(pk->chosen);pk->chosen=strdup(answer&&name?name:"");
 const char *left=pk->mode==BREAD_PICK_SAVE?pk->dest:b->at_list?"":b->dir;
 free(pk->left);pk->left=strdup(left);
 pk->picked=(BreadPicked){sizeof(BreadPicked),0,(unsigned)bread_picker_sort(pk->p),0,0};
 if(answer&&pk->path){
  struct stat s;
  if(!file_stat(pk->path,&s)){pk->picked.flags|=BREAD_PICKED_EXISTS;if(!S_ISDIR(s.st_mode)){pk->picked.file_size=s.st_size;pk->picked.modified=s.st_mtime;}}
  if(pk->overwrite)pk->picked.flags|=BREAD_PICKED_OVERWRITE;
  if(medium_of(b->media,b->media_count,pk->path)>0)pk->picked.flags|=BREAD_PICKED_REMOVABLE;
  if(read_only(b,pk->mode==BREAD_PICK_SAVE?pk->dest:b->dir))pk->picked.flags|=BREAD_PICKED_READ_ONLY;
 }
 if(!pk->path||!pk->chosen||!pk->left)fprintf(stderr,"bread picker: out of memory\n");
 bread_picker_release(pk);
 pk->answered=1;
 *out=(BreadEvent){BREAD_EVENT_ANSWERED,pk->screen,0,answer};
 return 2;
}
static int activate(BreadPicker *pk,Browser *b,uint32_t row,BreadEvent *out){
 if(b->at_list){
  if(row<ROW_MEDIUM||row-ROW_MEDIUM>=b->media_count)return 0;
  char root[PATH_MAX];snprintf(root,sizeof root,"%s",b->media[row-ROW_MEDIUM].root);
  list(pk,b,root,NULL,1);return 0;
 }
 if(row==ROW_PARENT){up(pk,b);return 0;}
 if(row==ROW_SELECT){
  if(pk->mode==BREAD_PICK_SAVE){chooser_selected(pk,b);return 0;}
  const char *slash=strrchr(b->dir,'/');
  return finish(pk,1,b->dir,slash?slash+1:b->dir,out);
 }
 if(row>=b->count)return 0;
 BreadPickEntry *e=&b->entries[row];
 char *path=join(b->dir,e->name);if(!path){fprintf(stderr,"bread picker: out of memory\n");return 0;}
 int result=0;
 if(e->is_dir)list(pk,b,path,NULL,1);
 else if(!b->folders){char *name=strdup(e->name);result=finish(pk,1,path,name,out);free(name);}
 free(path);return result;
}
static void free_browser(Browser *b){free_list(b);free(b->pending);free(b->pending_select);b->pending=b->pending_select=NULL;}
int bread_picker_open(BreadPicker **out,BrtRuntime *native,const BreadPickPlatform *p,uint32_t screen,const BreadPick *request){
 *out=NULL;
 if(!request){fail("invalid file picker request");return -1;}
 if(request->size<sizeof(BreadPick)){fail("file picker request too small: this runtime's BreadPick is %zu bytes",sizeof(BreadPick));return -1;}
 for(size_t i=sizeof(BreadPick);i<request->size;i++)
  if(((const unsigned char*)request)[i]){fail("file picker request has fields this runtime does not know");return -1;}
 if(request->mode>BREAD_PICK_SAVE){fail("invalid file picker mode");return -1;}
 if(request->mode==BREAD_PICK_SAVE&&(!request->extension||!*request->extension||strchr(request->extension,'/')||strchr(request->extension,'.'))){
  fail("a file picker saving needs an extension without '/' or '.'");return -1;
 }
 if(request->flags&~(unsigned)(BREAD_PICK_MANAGE|BREAD_PICK_ENCODING|BREAD_PICK_BRAILLE)){fail("invalid file picker flags");return -1;}
 if((request->start&&request->start[0]!='/')||(request->folder&&request->folder[0]!='/')){fail("file picker folders must be absolute");return -1;}
 BreadPicker *pk=calloc(1,sizeof *pk);if(!pk){fail("out of memory");return -1;}
 pk->native=native;pk->p=p;pk->screen=screen;pk->mode=request->mode;pk->flags=request->flags;
 pk->start=dupe(request->start);pk->select=dupe(request->select);pk->folder=dupe(request->folder);
 pk->name=dupe(request->name);pk->extension=dupe(request->extension);pk->encoding=dupe(request->encoding);
 int good=(!request->start||pk->start)&&(!request->select||pk->select)&&(!request->folder||pk->folder)&&
  (!request->name||pk->name)&&(!request->extension||pk->extension)&&(!request->encoding||pk->encoding);
 if(good&&request->filter){
  size_t n=0;while(request->filter[n])n++;
  pk->filter=calloc(n+1,sizeof *pk->filter);good=pk->filter!=NULL;
  for(size_t i=0;good&&i<n;i++)good=(pk->filter[i]=strdup(request->filter[i]))!=NULL;
 }
 if(!good){bread_picker_free(pk);fail("out of memory");return -1;}
 Browser *b=&pk->browser;b->id=screen;b->folders=pk->mode==BREAD_PICK_FOLDER;b->medium=-1;
 int created=brt_create_container(native,screen,BRT_NO_PARENT,"bread picker");
 if(created<0){fail("%s",brt_error());bread_picker_free(pk);return -1;}
 int shown=-1;
 if(brt_set_can_back(native,screen,1)<0||(shown=brt_show_container(native,screen))<0){
  fail("%s",brt_error());(void)brt_destroy_container(native,screen);bread_picker_free(pk);return -1;
 }
 pk->open=1;
 if(pk->mode==BREAD_PICK_SAVE){
  destination(pk,pk->folder);
  if(build_form(pk)<0){fail("%s",brt_error());(void)brt_destroy_container(native,screen);pk->open=0;bread_picker_free(pk);return -1;}
  *out=pk;return created|shown;
 }
 if(pk->flags&BREAD_PICK_MANAGE)take_keys(pk,b);
 start(pk,b,pk->start,pk->select);
 *out=pk;return created|shown;
}
void bread_picker_release(BreadPicker *pk){
 if(!pk)return;
 while(pk->layer_count){
  uint32_t id=pk->layers[pk->layer_count-1].id;
  (void)brt_close_container(pk->native,id);drop_layer(pk,id);
 }
 if(pk->chooser){if(brt_destroy_container(pk->native,ID_CHOOSER)<0)fprintf(stderr,"bread picker: %s\n",brt_error());pk->chooser=0;}
 pk->open=0;free_browser(&pk->browser);
}
void bread_picker_free(BreadPicker *pk){
 if(!pk)return;
 bread_picker_release(pk);
 free(pk->start);free(pk->select);free(pk->folder);free(pk->name);free(pk->extension);free(pk->encoding);
 if(pk->filter)for(char **f=pk->filter;*f;f++)free(*f);
 free(pk->filter);free(pk->path);free(pk->left);free(pk->chosen);free(pk->chosen_encoding);free_encodings(pk);free(pk->mounts);
 free(pk->from);free(pk->to);free(pk->typed);free(pk->change_from);free(pk->change_to);free(pk);
}
uint32_t bread_picker_screen(const BreadPicker *pk){return pk->screen;}
int bread_picker_is_open(const BreadPicker *pk){return pk&&pk->open;}
int bread_picker_answered(const BreadPicker *pk){return pk&&pk->answered;}
int bread_picker_owns(const BreadPicker *pk,uint32_t container){
 if(!pk||!pk->open)return 0;
 if(container==pk->screen)return 1;
 if(pk->chooser&&container==ID_CHOOSER)return 1;
 for(size_t i=0;i<pk->layer_count;i++)if(pk->layers[i].id==container)return 1;
 return 0;
}
/* THE BROWSER'S MENU (BREAD_PICK_MANAGE), the stock editors' context menu, and its shortcut keys.
 * Info, rename and delete act on the row the menu was opened on; on the storage list, "go to
 * parent" or "select folder" they play the invalid-key sound. */
enum{M_INFO=1,M_RENAME,M_SORT,M_WHERE,M_DRIVE,M_DELETE,M_ENCODING,M_CLOSE};
static const char *const menu_labels[]={NULL,"Mess_CommandFileInfo","Mess_CommandRenameFileFolder",
 "Mess_CommandSortFileFolder","Mess_CommandWhereAmI","Mess_CommandSelectDrive","Mess_CommandDeleteFileFolder",
 "Mess_SelectEncoding","Mess_Close"};
static const char *const sort_labels[]={"Mess_Name","Mess_Size","Mess_Date","Mess_FileType","Mess_Close"};
/* The shortcuts as the stock editors' keymap (keymap_keypad.xml, context KeyPad) has them: the
 * braille chords (Space+dots is 0xF800|dots, Backspace dot 7; the NLS eReader adds its "fake space"
 * bit 0x2000000 to the Backspace ones), and the Mantis Q40's QWERTY keys
 * as the firmware codes them (the Linux key code, Ctrl 0x8000, Shift 0x4000). The KeyPad keymap is
 * loaded only in the stock editor, so its codes are fixed here: Ctrl+I, F2, Ctrl+Shift+V, Ctrl+W,
 * Ctrl+D and Delete. They are taken before the firmware, which would read Ctrl+I and Ctrl+W as
 * first-letter navigation and leave the others unhandled. */
static const struct {uint32_t code;int action;} shortcuts[]={
 {0xF80Au,M_INFO},{0xF857u,M_RENAME},{0xF827u,M_SORT},{0xF831u,M_WHERE},{0xF819u,M_DRIVE},{0xF876u,M_DELETE},
 {0x200F857u,M_RENAME},{0x200F876u,M_DELETE},
 {0x8017u,M_INFO},{0x003Cu,M_RENAME},{0xC02Fu,M_SORT},{0x8011u,M_WHERE},{0x8020u,M_DRIVE},{0x006Fu,M_DELETE}};
enum{SHORTCUTS=sizeof shortcuts/sizeof *shortcuts};
static int managing(const BreadPicker *pk,const Browser *b){return (pk->flags&BREAD_PICK_MANAGE)&&b->id==pk->screen;}
/* The browser's keys: each shortcut the firmware gives no global meaning (so a global key is never
 * taken). */
static void take_keys(BreadPicker *pk,Browser *b){
 uint32_t codes[SHORTCUTS];size_t n=0;
 static const char *const globals[]={"PlatformBaseApp","BaseApp","baker"};
 for(size_t i=0;i<SHORTCUTS;i++){
  int free_key=1;char name[96];
  for(size_t g=0;g<3&&free_key;g++)if(brt_key_command(pk->native,shortcuts[i].code,globals[g],name,sizeof name)==1)free_key=0;
  if(free_key)codes[n++]=shortcuts[i].code;
 }
 if(brt_set_keys(pk->native,b->id,codes,n,0)<0)fprintf(stderr,"bread picker: %s\n",brt_error());
}
static int menu_row(const BreadPicker *pk,int action){return action!=M_ENCODING||(pk->flags&BREAD_PICK_ENCODING);}
static void open_menu(BreadPicker *pk,Browser *b){
 BrtRow rows[M_CLOSE];size_t n=0;
 for(int a=M_INFO;a<=M_CLOSE;a++)if(menu_row(pk,a))rows[n++]=(BrtRow){(uint32_t)a,menu_labels[a]};
 push_layer(pk,ID_MENU,b->id,L_MENU,0,brt_create_ask_choice(pk->native,ID_MENU,b->id,"bread picker menu",rows,n,0));
}
/* The entry the menu or key is about (the focused row), or NULL. */
static BreadPickEntry *target(BreadPicker *pk,Browser *b){
 if(b->at_list||pk->target>=b->count)return NULL;
 return &b->entries[pk->target];
}
static void choose_drive(BreadPicker *pk,Browser *b){
 refresh_media(pk,b);
 BrtRow rows[MEDIA_MAX];
 for(size_t i=0;i<b->media_count;i++)rows[i]=(BrtRow){ROW_MEDIUM+(uint32_t)i,b->media[i].label};
 size_t initial=b->at_list?(b->cursor<b->media_count?b->cursor:0):(b->medium>0?(size_t)b->medium:0);
 push_layer(pk,ID_DIALOG,b->id,L_DRIVE,0,brt_create_ask_choice(pk->native,ID_DIALOG,b->id,"bread picker drives",rows,b->media_count,initial));
}
static void where(BreadPicker *pk,Browser *b){
 if(b->at_list){message(pk,b->id,"Mess_Storage",0);return;}
 char *alias=alias_of(pk->p,b->media,b->media_count,b->dir,1);
 if(!alias){fprintf(stderr,"bread picker: out of memory\n");return;}
 message(pk,b->id,alias,0);free(alias);
}
static int entry_action(BreadPicker *pk,Browser *b,int action);
/* SELECT ENCODING (BREAD_PICK_ENCODING): the firmware's text encodings in its order
 * (Encodings::getEncodingsMap), or with BREAD_PICK_BRAILLE its braille ones (getBrfEncodingsMap),
 * each row its message id; where the firmware has none, the ones Braille Reader 2.6 gives in
 * English. The rows' names are kept for the answer. */
static const struct {const char *id,*name;} text_encodings[]={{"Mess_UTF-16","UTF-16"},{"Mess_UTF-8","UTF-8"},
 {"Mess_Windows-1252","Windows-1252"}},braille_encodings[]={{"Mess_ISO-8859-15","ISO-8859-15"},{"Mess_DefaultBrfEncoding","UTF-8"}};
enum{ENCODING_CLOSE=100};
static void free_encodings(BreadPicker *pk){
 for(size_t i=0;i<pk->encoding_count;i++){free(pk->encoding_ids[i]);free(pk->encoding_names[i]);}
 pk->encoding_count=0;
}
static void list_encodings(BreadPicker *pk){
 int braille=(pk->flags&BREAD_PICK_BRAILLE)!=0;
 free_encodings(pk);
 char id[128],name[128];size_t n=0;
 if(pk->p->encodings)
  while(n<ENCODINGS_MAX&&pk->p->encodings(pk->p->user,braille,n,id,sizeof id,name,sizeof name)==1){
   if(!(pk->encoding_ids[n]=strdup(id))||!(pk->encoding_names[n]=strdup(name))){free(pk->encoding_ids[n]);break;}
   pk->encoding_count=++n;
  }
 if(n)return;
 size_t fixed=braille?2:3;
 for(;n<fixed;n++){
  if(!(pk->encoding_ids[n]=strdup(braille?braille_encodings[n].id:text_encodings[n].id))||
     !(pk->encoding_names[n]=strdup(braille?braille_encodings[n].name:text_encodings[n].name))){free(pk->encoding_ids[n]);break;}
  pk->encoding_count=n+1;
 }
}
static void choose_encoding(BreadPicker *pk,Browser *b){
 list_encodings(pk);
 size_t n=pk->encoding_count,initial=0;BrtRow rows[ENCODINGS_MAX+1];
 const char *current=pk->chosen_encoding?pk->chosen_encoding:pk->encoding;
 for(size_t i=0;i<n;i++){
  rows[i]=(BrtRow){(uint32_t)i,pk->encoding_ids[i]};
  if(current&&!lower_compare(current,pk->encoding_names[i]))initial=i;
 }
 rows[n]=(BrtRow){ENCODING_CLOSE,"Mess_Close"};
 push_layer(pk,ID_DIALOG,b->id,L_ENCODING,0,brt_create_ask_choice(pk->native,ID_DIALOG,b->id,"bread picker encodings",rows,n+1,initial));
}
static void encoding_chosen(BreadPicker *pk,uint32_t row){
 if(row>=pk->encoding_count)return;
 free(pk->chosen_encoding);pk->chosen_encoding=strdup(pk->encoding_names[row]);
}
static int act(BreadPicker *pk,Browser *b,int action){
 switch(action){
  case M_SORT:{
   BrtRow rows[5];for(uint32_t i=0;i<5;i++)rows[i]=(BrtRow){i,sort_labels[i]};
   push_layer(pk,ID_DIALOG,b->id,L_SORT,0,brt_create_ask_choice(pk->native,ID_DIALOG,b->id,"bread picker sort",rows,5,0));
   return 0;
  }
  case M_WHERE:where(pk,b);return 0;
  case M_DRIVE:choose_drive(pk,b);return 0;
  case M_ENCODING:choose_encoding(pk,b);return 0;
  case M_INFO:case M_RENAME:case M_DELETE:return entry_action(pk,b,action);
  default:return 0;
 }
}
static void relist(BreadPicker *pk,Browser *b,const char *select){
 if(b->at_list){show_media(pk,b,b->cursor);return;}
 char dir[PATH_MAX];snprintf(dir,sizeof dir,"%s",b->dir);
 list(pk,b,dir,select,1);
}
static int key(BreadPicker *pk,Browser *b,uint32_t code){
 for(size_t i=0;i<SHORTCUTS;i++)if(shortcuts[i].code==code)return act(pk,b,shortcuts[i].action);
 return 0;
}
/* INFO: a list of status rows (name, path, type, size, modified, attributes), then "close". */
enum{INFO_CLOSE=100};
/* A growing string: LABEL's text, ": ", then the parts appended. */
typedef struct {char *s;size_t n,cap;} Text;
static void add(Text *t,const char *s,size_t n){
 if(!t->s&&t->cap)return;   /* out of memory before */
 if(t->n+n+1>t->cap){
  size_t cap=(t->n+n+1)*2;char *more=realloc(t->s,cap);
  if(!more){free(t->s);t->s=NULL;t->cap=1;return;}
  t->s=more;t->cap=cap;
 }
 memcpy(t->s+t->n,s,n);t->n+=n;t->s[t->n]=0;
}
static void add_text(Text *t,const char *s){add(t,s,strlen(s));}
static void add_id(Text *t,const BreadPicker *pk,const char *id,unsigned long n){
 char buffer[512];int length=translate(pk->p,id,n,buffer,sizeof buffer);
 if(length<0)return;
 if((size_t)length<sizeof buffer){add(t,buffer,(size_t)length);return;}
 char *big=malloc((size_t)length+1);if(!big)return;
 translate(pk->p,id,n,big,(size_t)length+1);add(t,big,(size_t)length);free(big);
}
static void field(Text *t,const BreadPicker *pk,const char *id){t->n=0;if(t->s)t->s[0]=0;add_id(t,pk,id,0);add_text(t,": ");}
/* The user's date and time of T (the firmware's), or mm/dd/yy hh:mm:ss am in local time. */
static void add_date(Text *t,const BreadPicker *pk,int64_t when){
 char buffer[128];
 int length=pk->p->date_time?pk->p->date_time(pk->p->user,when,buffer,sizeof buffer):-1;
 if(length>=0&&(size_t)length<sizeof buffer){add(t,buffer,(size_t)length);return;}
 time_t seconds=(time_t)when;struct tm tm;
 if(!localtime_r(&seconds,&tm)||!strftime(buffer,sizeof buffer,"%m/%d/%y %I:%M:%S %p",&tm))return;
 for(char *s=buffer;*s;s++)*s=(char)lower((unsigned char)*s);
 add_text(t,buffer);
}
static void info(BreadPicker *pk,Browser *b,const BreadPickEntry *e){
 char *path=join(b->dir,e->name);if(!path){fprintf(stderr,"bread picker: out of memory\n");return;}
 struct stat s;
 if(file_stat(path,&s)){free(path);message(pk,b->id,"Mess_Error",0);return;}
 int folder=S_ISDIR(s.st_mode);
 if(brt_create_container(pk->native,ID_INFO,b->id,"bread picker info")<0){fprintf(stderr,"bread picker: %s\n",brt_error());free(path);return;}
 Text t={0};char number[32];
 char *label=row_label(e->name,0),*alias=alias_of(pk->p,b->media,b->media_count,path,folder);
 field(&t,pk,"Mess_Name");add_text(&t,label?label:"");if(t.s)brt_add_status(pk->native,ID_INFO,1,t.s,0);
 field(&t,pk,"Mess_Path");add_text(&t,alias?alias:path);if(t.s)brt_add_status(pk->native,ID_INFO,2,t.s,0);
 field(&t,pk,"Mess_Type");add_id(&t,pk,folder?"Mess_Folder":"Mess_File",2);if(t.s)brt_add_status(pk->native,ID_INFO,3,t.s,0);
 field(&t,pk,"Mess_Size");snprintf(number,sizeof number,"%lld ",(long long)s.st_size);add_text(&t,number);
 add_id(&t,pk,"Mess_Byte",(unsigned long)s.st_size);if(t.s)brt_add_status(pk->native,ID_INFO,4,t.s,0);
 field(&t,pk,"Mess_LastModDate");add_date(&t,pk,(int64_t)s.st_mtime);if(t.s)brt_add_status(pk->native,ID_INFO,5,t.s,0);
 field(&t,pk,"Mess_ReadWriteStatus");add_id(&t,pk,access(path,R_OK)?"Mess_NotReadable":"Mess_Readable",0);add_text(&t,", ");
 add_id(&t,pk,access(path,W_OK)||read_only(b,b->dir)?"Mess_NotWritable":"Mess_Writable",0);
 if(t.s)brt_add_status(pk->native,ID_INFO,6,t.s,0);
 if(!t.s)fprintf(stderr,"bread picker: out of memory\n");
 brt_insert_row(pk->native,ID_INFO,6,INFO_CLOSE,"Mess_Close");
 free(t.s);free(label);free(alias);free(path);
 push_layer(pk,ID_INFO,b->id,L_INFO,0,0);
}
/* RENAME: the firmware's value dialog with the full name, checked as Save As checks a name (an
 * illegal character is refused, not dropped), a name taken asking the overwrite question first. */
enum{THEN_NONE=0,THEN_RENAME,THEN_EDIT};
static void rename_dialog(BreadPicker *pk,Browser *b,const char *text){
 push_layer(pk,ID_DIALOG,b->id,L_RENAME,0,brt_create_value(pk->native,ID_DIALOG,b->id,"Mess_Rename",text,
  "Mess_Confirm","Mess_Cancel",0));
}
static void rename_entry(BreadPicker *pk,Browser *b,const BreadPickEntry *e){
 if(read_only(b,b->dir)){message(pk,b->id,"Mess_ReadOnly",THEN_NONE);return;}
 free(pk->from);pk->from=join(b->dir,e->name);
 free(pk->typed);pk->typed=strdup(e->name);
 pk->from_dir=e->is_dir;
 if(!pk->from||!pk->typed){fprintf(stderr,"bread picker: out of memory\n");return;}
 rename_dialog(pk,b,e->name);
}
/* Record a change for bread_app_file_change and the event that reports it. */
static int changed(BreadPicker *pk,int kind,const char *from,const char *to,BreadEvent *out){
 free(pk->change_from);free(pk->change_to);
 pk->change_from=strdup(from);pk->change_to=strdup(to?to:"");pk->change=kind;
 *out=(BreadEvent){BREAD_EVENT_FILE,pk->screen,(uint32_t)kind,0};
 return 1;
}
static int do_rename(BreadPicker *pk,Browser *b,const char *to,BreadEvent *out){
 const BreadPickPlatform *p=pk->p;
 int (*move)(void*,const char*,const char*)=p->rename;
 int result;
 /* A change of case only goes through another name: the file system may not see case. */
 const char *slash=strrchr(pk->from,'/'),*to_slash=strrchr(to,'/');
 if(slash&&to_slash&&!lower_compare(slash+1,to_slash+1)&&strcmp(slash+1,to_slash+1)){
  char *middle=malloc(strlen(pk->from)+16);
  if(!middle){fprintf(stderr,"bread picker: out of memory\n");return 0;}
  sprintf(middle,"%s.bread-rename",pk->from);
  result=move?move(p->user,pk->from,middle):rename(pk->from,middle);
  if(!result){result=move?move(p->user,middle,to):rename(middle,to);if(result){int saved=errno;(void)(move?move(p->user,middle,pk->from):rename(middle,pk->from));errno=saved;}}
  free(middle);
 }else result=move?move(p->user,pk->from,to):rename(pk->from,to);
 if(result){
  int saved=errno;
  fprintf(stderr,"bread picker: rename %s: %s\n",pk->from,strerror(saved));
  message(pk,b->id,saved==EROFS?"Mess_ReadOnly":"Mess_Error",THEN_NONE);return 0;
 }
 relist(pk,b,NULL);
 return changed(pk,BREAD_FILE_RENAMED,pk->from,to,out);
}
/* The name the user confirmed (pk->typed). */
static int renamed(BreadPicker *pk,Browser *b,BreadEvent *out){
 const char *name=pk->typed;
 int check=bread_picker_name(pk->p,name);
 if(check==BREAD_NAME_EMPTY){free(pk->typed);pk->typed=strdup("");message(pk,b->id,"Mess_InvalidName",THEN_RENAME);return 0;}
 if(check==BREAD_NAME_INVALID_CHARACTER){message(pk,b->id,"Mess_InvalidCharacter",THEN_RENAME);return 0;}
 if(check!=BREAD_NAME_OK){message(pk,b->id,"Mess_InvalidName",THEN_RENAME);return 0;}
 /* No extension given: a file keeps its own. */
 const char *old=strrchr(pk->from,'/')+1,*old_dot=strrchr(old,'.'),*dot=strrchr(name,'.');
 char *full;
 if(!pk->from_dir&&old_dot&&old_dot!=old&&(!dot||dot==name)){
  full=malloc(strlen(name)+strlen(old_dot)+1);if(full)sprintf(full,"%s%s",name,old_dot);
 }else full=strdup(name);
 if(!full){fprintf(stderr,"bread picker: out of memory\n");return 0;}
 char *dir=strdup(pk->from);if(!dir){free(full);return 0;}
 *strrchr(dir,'/')=0;
 char *to=join(*dir?dir:"/",full);free(dir);free(full);
 if(!to){fprintf(stderr,"bread picker: out of memory\n");return 0;}
 if(!strcmp(to,pk->from)){free(to);return 0;}   /* unchanged */
 free(pk->to);pk->to=to;
 struct stat a,t;
 if(!file_stat(to,&t)&&!(!file_stat(pk->from,&a)&&a.st_dev==t.st_dev&&a.st_ino==t.st_ino)){
  if(pk->from_dir||S_ISDIR(t.st_mode)){message(pk,b->id,"Mess_FileFolderNameAlreadyExists",THEN_RENAME);return 0;}
  push_layer(pk,ID_QUESTION,b->id,L_RENAME_OVERWRITE,0,
   brt_create_question(pk->native,ID_QUESTION,b->id,"Mess_PasteOverwrite","Mess_Yes","Mess_No",0));
  return 0;
 }
 return do_rename(pk,b,to,out);
}
/* DELETE: the firmware's question, cursor on it; a folder goes with everything in it. */
static int remove_tree(const char *path){
 struct stat s;
 if(file_lstat(path,&s))return -1;
 if(!S_ISDIR(s.st_mode))return unlink(path);
 DIR *d=opendir(path);if(!d)return -1;
 struct dirent *e;int result=0;
 while(!result&&(e=readdir(d))){
  if(!strcmp(e->d_name,".")||!strcmp(e->d_name,".."))continue;
  char *child=join(path,e->d_name);if(!child){errno=ENOMEM;result=-1;break;}
  result=remove_tree(child);free(child);
 }
 int saved=errno;closedir(d);
 if(result){errno=saved;return -1;}
 return rmdir(path);
}
static void delete_entry(BreadPicker *pk,Browser *b,const BreadPickEntry *e){
 if(read_only(b,b->dir)){message(pk,b->id,"Mess_ReadOnly",THEN_NONE);return;}
 free(pk->from);pk->from=join(b->dir,e->name);pk->from_dir=e->is_dir;
 if(!pk->from){fprintf(stderr,"bread picker: out of memory\n");return;}
 push_layer(pk,ID_QUESTION,b->id,L_DELETE,0,
  brt_create_question(pk->native,ID_QUESTION,b->id,"Mess_ConfirmDeletionQuestion","Mess_Confirm","Mess_Cancel",0));
}
static int deleted(BreadPicker *pk,Browser *b,int confirmed,BreadEvent *out){
 if(!confirmed){relist(pk,b,NULL);message(pk,b->id,"Mess_Canceled",THEN_NONE);return 0;}
 const BreadPickPlatform *p=pk->p;
 int result=p->remove?p->remove(p->user,pk->from,pk->from_dir):pk->from_dir?remove_tree(pk->from):unlink(pk->from);
 if(result){
  int saved=errno;
  fprintf(stderr,"bread picker: delete %s: %s\n",pk->from,strerror(saved));
  message(pk,b->id,saved==EROFS?"Mess_ReadOnly":"Mess_Error",THEN_NONE);return 0;
 }
 relist(pk,b,NULL);
 char text[256];
 if(translate(p,"Mess_Deleted",0,text,sizeof text)>=0&&brt_say(pk->native,text)<0)fprintf(stderr,"bread picker: %s\n",brt_error());
 return changed(pk,BREAD_FILE_DELETED,pk->from,NULL,out);
}
static int entry_action(BreadPicker *pk,Browser *b,int action){
 BreadPickEntry *e=target(pk,b);
 if(!e){if(brt_feedback(pk->native,8)<0)fprintf(stderr,"bread picker: %s\n",brt_error());return 0;}
 switch(action){
  case M_INFO:info(pk,b,e);return 0;
  case M_RENAME:rename_entry(pk,b,e);return 0;
  case M_DELETE:delete_entry(pk,b,e);return 0;
  default:if(brt_feedback(pk->native,8)<0)fprintf(stderr,"bread picker: %s\n",brt_error());return 0;
 }
}
/* A layer closed or answered (already dropped): what follows from it. */
static int layer_done(BreadPicker *pk,const Layer *l,const BrtEvent *e,BreadEvent *out){
 Browser *b=&pk->browser;
 int answered=e->kind==BRT_EVENT_ANSWERED;
 switch(l->kind){
  case L_MENU:return answered?act(pk,b,(int)e->row):0;
  case L_MESSAGE:
   if(l->then==THEN_RENAME)rename_dialog(pk,b,pk->typed?pk->typed:"");
   else if(l->then==THEN_EDIT)edit_name(pk);
   return 0;
  case L_SAVE_OVERWRITE:
   if(answered&&e->value==1&&pk->to){pk->overwrite=1;char *path=strdup(pk->to),*name=strdup(pk->typed?pk->typed:"");int r=finish(pk,1,path,name,out);free(path);free(name);return r;}
   edit_name(pk);return 0;
  case L_RENAME:return answered&&e->value==1&&pk->typed?renamed(pk,b,out):0;
  case L_ENCODING:if(answered)encoding_chosen(pk,e->row);return 0;
  case L_DELETE:return deleted(pk,b,answered&&e->value==1,out);
  case L_RENAME_OVERWRITE:
   if(answered&&e->value==1&&pk->to)return do_rename(pk,b,pk->to,out);
   rename_dialog(pk,b,pk->typed?pk->typed:"");return 0;
  case L_SORT:
   if(answered&&e->row<4){
    if(bread_picker_set_sort(pk->p,(int)e->row)<0)fprintf(stderr,"bread picker: %s\n",last_error);
    relist(pk,b,NULL);
   }
   return 0;
  case L_DRIVE:
   if(answered&&e->row>=ROW_MEDIUM&&e->row-ROW_MEDIUM<b->media_count){
    char root[PATH_MAX];snprintf(root,sizeof root,"%s",b->media[e->row-ROW_MEDIUM].root);
    list(pk,b,root,NULL,1);
   }
   return 0;
  default:return 0;
 }
}
int bread_picker_take(BreadPicker *pk,const BrtEvent *e,BreadEvent *out){
 Browser *b=&pk->browser;
 if(pk->mode==BREAD_PICK_SAVE&&e->container==pk->screen)return form_event(pk,e,out);
 if(e->container==b->id&&(pk->mode!=BREAD_PICK_SAVE||pk->chooser)){
  switch(e->kind){
   case BRT_EVENT_FOCUSED:b->cursor=e->value<0?0:(size_t)e->value;return 0;
   case BRT_EVENT_ACTIVATED:return activate(pk,b,e->row,out);
   case BRT_EVENT_MENU:
    if(!managing(pk,b))return 0;
    pk->target=e->value<0?SIZE_MAX:(size_t)e->value;open_menu(pk,b);return 0;
   case BRT_EVENT_KEY:
    if(!managing(pk,b))return 0;
    pk->target=b->cursor;return key(pk,b,(uint32_t)e->value);
   case BRT_EVENT_EXIT:
    if(!b->at_list){up(pk,b);return 0;}
    if(pk->mode==BREAD_PICK_SAVE){close_chooser(pk);return 0;}
    return finish(pk,0,NULL,NULL,out);
   default:return 0;
  }
 }
 Layer *l=layer(pk,e->container);
 if(l&&l->kind==L_INFO&&e->kind==BRT_EVENT_ACTIVATED&&e->row==INFO_CLOSE){
  (void)brt_close_container(pk->native,l->id);drop_layer(pk,l->id);return 0;
 }
 if(!l||(e->kind!=BRT_EVENT_CLOSED&&e->kind!=BRT_EVENT_ANSWERED))return 0;
 if(l->kind==L_RENAME&&e->kind==BRT_EVENT_ANSWERED&&e->value==1){
  int length=brt_value_text(pk->native,l->id,NULL,0);
  char *text=length>=0?malloc((size_t)length+1):NULL;
  if(text&&brt_value_text(pk->native,l->id,text,(size_t)length+1)==length){free(pk->typed);pk->typed=text;}else free(text);
 }
 Layer done=*l;drop_layer(pk,done.id);
 return layer_done(pk,&done,e,out);
}
/* HOTPLUG. Baker's deviceDetect signal, or else (unwatched) the mounts file read at most once a
 * second, says a medium came or went; the media are then fetched afresh. */
static int media_moved(BreadPicker *pk){
 const BreadPickPlatform *p=pk->p;
 int signalled=p->devices_changed?p->devices_changed(p->user):-1;
 if(signalled>0)return 1;
 if(!p->mounts||(signalled==0&&!pk->mounts))return 0;
 time_t now=time(NULL);
 if(pk->mounts&&now==pk->mounts_read)return 0;
 pk->mounts_read=now;
 size_t size;char *text=read_file(p->mounts,&size);if(!text)return 0;
 int moved=pk->mounts&&strcmp(pk->mounts,text);
 free(pk->mounts);pk->mounts=text;
 return moved;
}
/* The media changed under browser B: the storage list is rebuilt with the cursor on its medium; a
 * browser on a medium that is gone goes to the storage list, on internal storage, closing
 * everything over it. */
static void follow_media(BreadPicker *pk,Browser *b){
 char was[PATH_MAX]="";
 if(b->at_list&&b->cursor<b->media_count)snprintf(was,sizeof was,"%s",b->media[b->cursor].root);
 refresh_media(pk,b);
 if(b->at_list){
  size_t cursor=0;
  for(size_t i=0;i<b->media_count;i++)if(!strcmp(b->media[i].root,was))cursor=i;
  set_rows(pk,b,cursor);
 }else{
  int m=medium_of(b->media,b->media_count,b->dir);
  if(m<0||(m==0&&b->medium>0)){
   while(pk->layer_count){uint32_t id=pk->layers[pk->layer_count-1].id;(void)brt_close_container(pk->native,id);drop_layer(pk,id);}
   show_media(pk,b,0);return;
  }
  b->medium=m;
 }
 /* "select drive" showing: its rows again, the cursor on its medium. */
 Layer *drive=layer(pk,ID_DIALOG);
 if(drive&&drive->kind==L_DRIVE){(void)brt_close_container(pk->native,ID_DIALOG);drop_layer(pk,ID_DIALOG);choose_drive(pk,b);}
}
/* SAVE AS (BREAD_PICK_SAVE): SCREEN is the stock form, "filename" (a text field, editing when it
 * opens), "save", "cancel", "change path", and the destination folder's alias; "change path" is a
 * FOLDER browser of its own (ID_CHOOSER) starting at START. */
enum{FORM_FIELD=1,FORM_SAVE,FORM_CANCEL,FORM_CHANGE,FORM_FOLDER};
static void edit_name(BreadPicker *pk){
 if(brt_edit_field(pk->native,pk->screen,FORM_FIELD)<0)fprintf(stderr,"bread picker: %s\n",brt_error());
}
static void form_message(BreadPicker *pk,const char *text){message(pk,pk->screen,text,THEN_EDIT);}
static void label_destination(BreadPicker *pk){
 Browser *b=&pk->browser;
 char *alias=alias_of(pk->p,b->media,b->media_count,pk->dest,1);
 if(brt_set_label(pk->native,pk->screen,FORM_FOLDER-1,alias?alias:pk->dest)<0)fprintf(stderr,"bread picker: %s\n",brt_error());
 free(alias);
}
/* The destination: FOLDER, else the documents folder. */
static void destination(BreadPicker *pk,const char *folder){
 Browser *b=&pk->browser;
 refresh_media(pk,b);
 snprintf(pk->dest,sizeof pk->dest,"%s",folder&&*folder?folder:pk->p->documents);
 size_t n=strlen(pk->dest);while(n>1&&pk->dest[n-1]=='/')pk->dest[--n]=0;
 struct stat s;
 if(medium_of(b->media,b->media_count,pk->dest)<0||file_stat(pk->dest,&s)||!S_ISDIR(s.st_mode))
  snprintf(pk->dest,sizeof pk->dest,"%s",pk->p->documents);
}
static int build_form(BreadPicker *pk){
 BrtRuntime *n=pk->native;uint32_t id=pk->screen;
 Browser *b=&pk->browser;
 char *alias=alias_of(pk->p,b->media,b->media_count,pk->dest,1);
 int good=brt_add_text(n,id,FORM_FIELD,"Mess_Filename",pk->name?pk->name:"",0)>=0&&
  brt_insert_row(n,id,1,FORM_SAVE,"Mess_Save")>=0&&brt_insert_row(n,id,2,FORM_CANCEL,"Mess_Cancel")>=0&&
  brt_insert_row(n,id,3,FORM_CHANGE,"Mess_ChangePath")>=0&&brt_insert_row(n,id,4,FORM_FOLDER,alias?alias:pk->dest)>=0&&
  brt_edit_field(n,id,FORM_FIELD)>=0;
 free(alias);
 return good?0:-1;
}
static void open_chooser(BreadPicker *pk){
 Browser *b=&pk->browser;
 if(pk->chooser)return;
 int created=brt_create_container(pk->native,ID_CHOOSER,BRT_NO_PARENT,"bread picker folders");
 if(created<0||brt_set_can_back(pk->native,ID_CHOOSER,1)<0||brt_show_container(pk->native,ID_CHOOSER)<0){
  fprintf(stderr,"bread picker: %s\n",brt_error());if(created>=0)(void)brt_destroy_container(pk->native,ID_CHOOSER);return;
 }
 pk->chooser=1;b->id=ID_CHOOSER;b->folders=1;b->cursor=0;
 start(pk,b,pk->start,NULL);
}
/* Back to the form: the chooser and everything over it go. */
static void close_chooser(BreadPicker *pk){
 if(!pk->chooser)return;
 if(brt_show_container(pk->native,pk->screen)<0)fprintf(stderr,"bread picker: %s\n",brt_error());
 for(size_t i=pk->layer_count;i-->0;)if(pk->layers[i].parent==ID_CHOOSER||pk->layers[i].id==ID_WAIT){
  uint32_t id=pk->layers[i].id;(void)brt_close_container(pk->native,id);drop_layer(pk,id);
 }
 if(brt_destroy_container(pk->native,ID_CHOOSER)<0)fprintf(stderr,"bread picker: %s\n",brt_error());
 pk->chooser=0;free_browser(&pk->browser);pk->browser.at_list=0;
}
static void chooser_selected(BreadPicker *pk,Browser *b){
 snprintf(pk->dest,sizeof pk->dest,"%s",b->dir);
 close_chooser(pk);label_destination(pk);edit_name(pk);
}
/* "save", or Enter in the field: the name checked as the stock Save As checks it. */
static int save(BreadPicker *pk,BreadEvent *out){
 Browser *b=&pk->browser;
 int length=brt_text_value(pk->native,pk->screen,FORM_FIELD,NULL,0);
 char *name=length>=0?malloc((size_t)length+1):NULL;
 if(!name||brt_text_value(pk->native,pk->screen,FORM_FIELD,name,(size_t)length+1)!=length){free(name);fprintf(stderr,"bread picker: %s\n",brt_error());return 0;}
 int check=bread_picker_name(pk->p,name),result=0;
 struct stat s;
 if(check==BREAD_NAME_EMPTY){(void)brt_set_text(pk->native,pk->screen,FORM_FIELD,"");form_message(pk,"Mess_FileNameCannotBeEmpty");}
 else if(check==BREAD_NAME_INVALID_CHARACTER)form_message(pk,"Mess_InvalidCharacter");
 else if(check!=BREAD_NAME_OK)form_message(pk,"Mess_InvalidName");
 else if(file_stat(pk->dest,&s)||!S_ISDIR(s.st_mode))form_message(pk,"Mess_MissingFolder");
 else if(read_only(b,pk->dest))form_message(pk,"Mess_ReadOnly");
 else{
  size_t n=strlen(name),e=strlen(pk->extension);
  int has=n>e+1&&name[n-e-1]=='.'&&!lower_compare(name+n-e,pk->extension);
  char *full=malloc(n+e+2);
  if(full){memcpy(full,name,n+1);if(!has){full[n]='.';memcpy(full+n+1,pk->extension,e+1);}}
  char *path=full?join(pk->dest,full):NULL;
  if(!path)fprintf(stderr,"bread picker: out of memory\n");
  else if(!file_stat(path,&s)&&S_ISDIR(s.st_mode))form_message(pk,"Mess_FileFolderNameAlreadyExists");
  else if(!file_stat(path,&s)){
   free(pk->to);pk->to=strdup(path);free(pk->typed);pk->typed=strdup(full);
   push_layer(pk,ID_QUESTION,pk->screen,L_SAVE_OVERWRITE,0,
    brt_create_question(pk->native,ID_QUESTION,pk->screen,"Mess_PasteOverwrite","Mess_Yes","Mess_No",0));
  }else result=finish(pk,1,path,full,out);
  free(path);free(full);
 }
 free(name);return result;
}
static int form_event(BreadPicker *pk,const BrtEvent *e,BreadEvent *out){
 if(e->kind==BRT_EVENT_EXIT)return finish(pk,0,NULL,NULL,out);
 if(e->kind!=BRT_EVENT_ACTIVATED)return 0;
 switch(e->row){
  case FORM_FIELD:case FORM_SAVE:return save(pk,out);
  case FORM_CANCEL:return finish(pk,0,NULL,NULL,out);
  case FORM_CHANGE:case FORM_FOLDER:open_chooser(pk);return 0;
  default:return 0;
 }
}
/* The media changed: the chooser follows them as a browser does; a destination on a medium that
 * is gone becomes the documents folder, with "missing folder". */
static void form_media(BreadPicker *pk){
 Browser *b=&pk->browser;
 if(pk->chooser)follow_media(pk,b);else refresh_media(pk,b);
 if(medium_of(b->media,b->media_count,pk->dest)<0){
  snprintf(pk->dest,sizeof pk->dest,"%s",pk->p->documents);label_destination(pk);
  if(!pk->chooser){
   while(pk->layer_count){uint32_t id=pk->layers[pk->layer_count-1].id;(void)brt_close_container(pk->native,id);drop_layer(pk,id);}
   form_message(pk,"Mess_MissingFolder");
  }
 }
}
void bread_picker_tick(BreadPicker *pk){
 if(!pk->open)return;
 Browser *b=&pk->browser;
 int browsing=pk->mode!=BREAD_PICK_SAVE||pk->chooser;
 if(media_moved(pk)){if(pk->mode==BREAD_PICK_SAVE)form_media(pk);else follow_media(pk,b);}
 if(b->pending){
  char *dir=b->pending,*select=b->pending_select;b->pending=b->pending_select=NULL;
  list(pk,b,dir,select,0);
  if(layer(pk,ID_WAIT)){(void)brt_close_container(pk->native,ID_WAIT);drop_layer(pk,ID_WAIT);}
  free(dir);free(select);
 }
 /* Back in focus: the folder may have changed meanwhile; keep the cursor on the same entry. */
 BrtState s;
 if(!brt_state(pk->native,&s)){
  if(browsing&&pk->focus_known&&s.focused&&!pk->focused&&!pk->layer_count&&!b->at_list){
   char name[NAME_MAX+1]="";
   if(b->cursor<b->count)snprintf(name,sizeof name,"%s",b->entries[b->cursor].name);
   char dir[PATH_MAX];snprintf(dir,sizeof dir,"%s",b->dir);
   list(pk,b,dir,*name?name:NULL,0);
  }
  pk->focus_known=1;pk->focused=s.focused;
 }
}
int bread_picker_path(const BreadPicker *pk,char *buffer,size_t size){
 if(!pk->answered||!pk->path){fail("no file picker answer to read");return -1;}
 return copy_out(pk->path,strlen(pk->path),buffer,size);
}
int bread_picker_picked(const BreadPicker *pk,BreadPicked *picked){
 if(!pk->answered){fail("no file picker answer to read");return -1;}
 if(!picked||picked->size<sizeof(BreadPicked)){fail("invalid BreadPicked size");return -1;}
 size_t size=picked->size;*picked=pk->picked;picked->size=size;return 0;
}
int bread_picker_text(const BreadPicker *pk,int what,char *buffer,size_t size){
 if(!pk->answered){fail("no file picker answer to read");return -1;}
 if(what<BREAD_PICKED_FOLDER||what>BREAD_PICKED_ENCODING){fail("invalid picked text");return -1;}
 const char *text=what==BREAD_PICKED_FOLDER?pk->left:what==BREAD_PICKED_NAME?pk->chosen:
  pk->chosen_encoding?pk->chosen_encoding:pk->encoding?pk->encoding:"";
 if(!text){fail("out of memory");return -1;}
 return copy_out(text,strlen(text),buffer,size);
}
int bread_picker_change(const BreadPicker *pk,char *from,size_t from_size,char *to,size_t to_size){
 if(!pk->change)return 0;
 if((!from&&from_size)||(!to&&to_size)){fail("invalid file change query");return -1;}
 if(!pk->change_from||!pk->change_to){fail("out of memory");return -1;}
 if(copy_out(pk->change_from,strlen(pk->change_from),from,from_size)<0||copy_out(pk->change_to,strlen(pk->change_to),to,to_size)<0)return -1;
 return pk->change;
}
void bread_picker_forget_change(BreadPicker *pk){
 pk->change=0;free(pk->change_from);free(pk->change_to);pk->change_from=pk->change_to=NULL;
}
