#define _GNU_SOURCE
#include "app.h"
#include "view.h"
#include "translation.h"
#include "picker.h"
#include "device.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct BreadApp {
 BrtRuntime *native;BreadTranslation *translation;BreadView *view;size_t width;
 uint64_t lease,epoch,view_id,frame_epoch,seen_epoch,pending_epoch,queued_epoch;
 uint32_t translation_revision;int has_translation_revision;
 unsigned flags;int has_view,started,has_frame,seen_focused,seen_root,seen_surface,cursor_visible,home_requested,has_dots;
 size_t cursor;uint32_t seen_current;
 uint8_t frame[40],dots[40];BrtInput pending[32],queued;size_t pending_read,pending_count;int has_queued;
 /* Display serials (brt_frame_serial) of the keys behind pending[] and queued, and of the input
  * bread_app_poll returned last. */
 uint64_t pending_frame,queued_frame,input_frame;
 /* bread_app_lost: inputs this file dropped since the app last asked, and the native count
  * (brt_lost) it had then. seen_overflows: the native recovered-overflow count last reported. */
 uint64_t lost,native_lost_seen,seen_overflows;
 /* Set by the first bread_app_translation_revision: report a state change when the firmware's
  * translation revision moves from seen_revision. */
 int watch_revision;uint32_t seen_revision;
 /* stack[0] is the root (container 0), and SURFACE_SCREEN marks the screens the app draws (the
  * root of a surface app, pushed surfaces). events is a ring filled by bread_app_poll. */
 int widgets;struct {uint32_t id;unsigned flags;} stack[32];size_t depth;
 BreadEvent *events;size_t event_count,event_cap,events_dropped;
 /* Value dialogs and forms answered by the last poll. They are kept until the next poll so the app
  * can read them, together with the screen they returned to (a child keeps the native runtime from
  * destroying its parent). */
 struct {uint32_t id,parent;} answered[32];size_t answered_count;
 BreadPicker *picker;   /* the file picker open on the stack, or answered until the next poll */
 int events_held;       /* bread_app_event held events for a firmware callback: keep answers until they are read */
};
enum{SURFACE_SCREEN=1u<<30}; /* internal screen flag: the app draws it (bread_app_present) */
static char last_error[512];
/* Only one native runtime can exist. A failed open still retains its allocation
 * until the documented deferred-close contract has completed. Retrying an open
 * retries that normal cleanup before constructing a replacement. */
static BreadApp *failed_open;
static char failed_error[512];
static void close_failed_open(BreadApp *self){if(bread_app_close(self)){failed_open=self;snprintf(failed_error,sizeof failed_error,"%s",last_error);}}
static void error(const char *text){snprintf(last_error,sizeof last_error,"%s",text?text:"native runtime failed");}
const char *bread_app_error(void){return last_error;}
unsigned bread_app_abi_version(void){return BREAD_APP_ABI_VERSION;}
int bread_app_cells(void){
 FILE *file=fopen("/sys/class/braille_display/brailledisplay/nb_cells","r");if(!file)return 0;
 char line[32];int width=0,good=fgets(line,sizeof line,file)!=NULL;fclose(file);if(!good)return 0;
 size_t i=0;while(line[i]>='0'&&line[i]<='9'&&width<100)width=width*10+line[i++]-'0';
 return (line[i]=='\n'||!line[i])&&(width==20||width==40)?width:0;
}
int bread_app_probe(void){
 if(!brt_probe("/usr/lib")){error(brt_error());return 0;}
 BreadTranslation *t=bread_translation_open();if(!t){error("translator connection failed");return 0;}
 unsigned char *cells=NULL;size_t count=0;
 int good=bread_translation_forward(t,"Package manager",0,&cells,&count)&&count>0;
 free(cells);bread_translation_close(t);return good;
}
static int current(void *user,unsigned long epoch){
 BreadApp *self=user;BrtState s;uint32_t revision;
 return !brt_translation_revision(self->native,&revision)&&revision==self->translation_revision&&
  !brt_state(self->native,&s)&&s.focused&&s.surface_current&&s.current==self->stack[self->depth-1].id&&
  !s.native_depth&&!s.focus_transition&&s.generation==self->lease&&(unsigned long)s.focus_epoch==epoch;
}
static int translated(void *user,const char *text,int computer,unsigned char **cells,size_t *count){
 BreadApp *self=user;return bread_translation_forward(self->translation,text,computer,cells,count);
}
static int commit(void *user,const uint8_t *cells,size_t width,unsigned long epoch){
 BreadApp *self=user;if(!current(user,epoch))return 0;
 uint8_t output[40];memcpy(output,cells,width);
 if(self->has_dots)for(size_t i=0;i<width;i++)output[i]|=self->dots[i];
 if(self->cursor_visible&&self->cursor<width)output[self->cursor]|=0xc0;
 if(self->has_frame&&self->frame_epoch==epoch&&!memcmp(self->frame,output,width))return 1;
 if(brt_surface_write(self->native,self->lease,output,width)!=1)return 0;
 memcpy(self->frame,output,width);self->frame_epoch=epoch;self->has_frame=1;return 1;
}
static void announce(void *user,const char *text,unsigned long context,unsigned long epoch){
 BreadApp *self=user;(void)context;if(current(user,epoch))(void)brt_speak(self->native,self->lease,text);
}
/* Activity 0: the number Baker passed in BREAD_ACTIVITY, -1 when there is none. The variable
 * is removed when read, so the application's children do not inherit it, and the number read is
 * kept for a retry after a failed open (until the variable is set again). */
static int activity_of(int activity){
 static int baker=-1;
 const char *s=getenv("BREAD_ACTIVITY");
 if(s){
  long v=0;int bad=!*s;
  for(;!bad&&*s;s++)if(*s<'0'||*s>'9'||(v=v*10+(*s-'0'))>65535)bad=1;
  unsetenv("BREAD_ACTIVITY");baker=bad||!v?-1:(int)v;
 }
 return activity?activity:baker;
}
/* A name or service left NULL or "": the one bread-menu's launcher passed in VARIABLE (into BUFFER),
 * else NULL. Read once and removed, as BREAD_ACTIVITY is. */
static const char *launched_as(const char *given,const char *variable,char *buffer,size_t size){
 const char *s=getenv(variable);int fits=s&&*s&&strlen(s)<size;
 if(fits)snprintf(buffer,size,"%s",s);
 unsetenv(variable);
 if(given&&*given)return given;
 return fits?buffer:NULL;
}
BreadApp *bread_app_open(const BreadAppOptions *options){
 if(failed_open){if(bread_app_close(failed_open)){snprintf(last_error,sizeof last_error,"prior failed open is still closing; original error: %.440s",failed_error);return NULL;}failed_open=NULL;}
 int activity=options?activity_of(options->activity):-1;
 char name_buffer[128],service_buffer[128];
 const char *name=options?launched_as(options->name,"BREAD_APP_NAME",name_buffer,sizeof name_buffer):NULL;
 const char *service=options?launched_as(options->service_name,"BREAD_SERVICE",service_buffer,sizeof service_buffer):NULL;
 if(!options||!name||!service||activity<=0||(options->flags&~(unsigned)BREAD_APP_WIDGETS)){error("invalid app metadata");return NULL;}
 size_t width=options->width?options->width:(size_t)bread_app_cells();
 if(width!=20&&width!=40){error("unsupported braille width");return NULL;}
 BreadApp *self=calloc(1,sizeof *self);if(!self)return NULL;self->width=width;
 self->widgets=(options->flags&BREAD_APP_WIDGETS)!=0;self->depth=1;
 if(!self->widgets)self->stack[0].flags=SURFACE_SCREEN;
 self->native=brt_open("/usr/lib",name,activity);
 if(!self->native){error(brt_error());free(self);return NULL;}
 fprintf(stderr,"shared app: claim stable service\n");
 if(brt_claim_name(self->native,service)){error(brt_error());close_failed_open(self);return NULL;}
 fprintf(stderr,"shared app: connect translator\n");
 self->translation=bread_translation_open();
 if(!self->translation){error("translator connection failed");close_failed_open(self);return NULL;}
 BreadViewBackend backend={self,translated,current,commit,announce};self->view=bread_view_new(&backend,width);
 if(!self->view){error("view creation failed");close_failed_open(self);return NULL;}
 BrtSurfaceOptions surface={0};
 fprintf(stderr,"shared app: register native surface\n");
 if((!self->widgets&&brt_set_surface(self->native,&surface))||brt_start(self->native)){error(brt_error());close_failed_open(self);return NULL;}
 self->started=1;BrtState initial;
 fprintf(stderr,"shared app: ready\n");
 if(!brt_state(self->native,&initial)){self->seen_epoch=initial.focus_epoch;self->seen_focused=initial.focused;self->seen_root=initial.root_current;
  self->seen_surface=initial.surface_current;self->seen_current=initial.current;}
 return self;
}
int bread_app_surface(BreadApp *self,uint64_t id,unsigned flags){
 if(!self)return -1;
 if(self->widgets){error("the root is a widget list (BREAD_APP_WIDGETS)");return -1;}
 if(self->has_view&&self->view_id==id&&self->flags==flags)return 0;
 BrtSurfaceOptions options={flags};int result=brt_set_surface(self->native,&options);
 if(result<0){error(brt_error());return -1;}
 if(result>0)return result;
 self->lost+=self->pending_count-self->pending_read+(self->has_queued?1:0);
 self->pending_read=self->pending_count=0;self->has_queued=0;
 self->stack[0].flags=SURFACE_SCREEN|flags;
 self->view_id=id;self->flags=flags;self->has_view=1;return result;
}
static int stacked(BreadApp *self,uint32_t screen){
 for(size_t i=0;i<self->depth;i++)if(self->stack[i].id==screen)return (int)i;
 return -1;
}
/* Destroy screen ID after the answered dialogs still kept over it, and theirs, deepest first. The
 * native runtime refuses to destroy a container with children, and a screen left behind keeps its
 * id taken. */
static int destroy(BreadApp *self,uint32_t id){
 int result=0;
 for(;;){
  size_t k=0;
  while(k<self->answered_count&&self->answered[k].parent!=id)k++;
  if(k==self->answered_count)break;
  uint32_t child=self->answered[k].id;
  self->answered[k]=self->answered[--self->answered_count];
  if(destroy(self,child)<0)result=-1;
 }
 if(brt_destroy_container(self->native,id)<0){error(brt_error());result=-1;}
 return result;
}
/* Destroy screens from the top down to index I (the firmware or bread_app_pop has already shown
 * the one below). ANSWERED is set when screen I was answered rather than popped. A value dialog,
 * form or editor there is kept until the next poll for the app to read, and anything popped is
 * destroyed at once. */
enum{KEEP_ANSWERED=1u<<31}; /* internal screen flag: kept to the next poll once answered */
enum{PICKER_SCREEN=1u<<29}; /* internal screen flag: the file picker's SCREEN */
static void picker_closed(BreadApp *self);
static void picker_forget(BreadApp *self);
static int unstack(BreadApp *self,size_t i,int answered){
 int result=0;
 while(self->depth>i){
  self->depth--;
  uint32_t id=self->stack[self->depth].id;
  if(self->stack[self->depth].flags&PICKER_SCREEN)picker_closed(self);
  if(answered&&self->depth==i&&(self->stack[i].flags&KEEP_ANSWERED)&&self->answered_count<32){
   self->answered[self->answered_count].id=id;self->answered[self->answered_count++].parent=self->stack[i-1].id;
  }else if(destroy(self,id)<0)result=-1;
 }
 return result;
}
/* Destroy every kept answered dialog, each after those answered over it. */
static void forget_answered(BreadApp *self){
 while(self->answered_count){
  size_t k=0;   /* one whose parent is not itself kept: the rest hang below it, or below another */
  for(;k+1<self->answered_count;k++){
   size_t j=0;
   while(j<self->answered_count&&self->answered[j].id!=self->answered[k].parent)j++;
   if(j==self->answered_count)break;
  }
  uint32_t id=self->answered[k].id;
  self->answered[k]=self->answered[--self->answered_count];
  if(destroy(self,id)<0)fprintf(stderr,"bread app: screen %u: %s\n",(unsigned)id,last_error);
 }
}
/* The K-th queued event, oldest first. */
static BreadEvent *queued(BreadApp *self,size_t k){return &self->events[k];}
/* A cursor move: a row focused, or a document's cursor. */
static int move(enum BreadEventKind kind){return kind==BREAD_EVENT_FOCUSED||kind==BREAD_EVENT_CURSOR;}
/* Whether queued event K is a cursor move that a later one of its kind for the same screen
 * supersedes (OUT, the event being queued, included). */
static int stale_focus(BreadApp *self,size_t k,const BreadEvent *out){
 const BreadEvent *e=queued(self,k);
 if(!move(e->kind))return 0;
 if(out->kind==e->kind&&out->screen==e->screen)return 1;
 for(size_t j=k+1;j<self->event_count;j++)
  if(queued(self,j)->kind==e->kind&&queued(self,j)->screen==e->screen)return 1;
 return 0;
}
static int picker_event(BreadApp *self,const BrtEvent *e,BreadEvent *out);
static void take(BreadApp *self,const BrtEvent *e){
 BreadEvent out={BREAD_EVENT_ACTIVATED,e->container,e->row,e->value};
 if(self->picker&&bread_picker_owns(self->picker,e->container)){if(!picker_event(self,e,&out))return;goto report;}
 int i=e->kind==BRT_EVENT_SYSTEM?0:stacked(self,e->container);if(i<0)return; /* popped by the app meanwhile */
 switch(e->kind){
  case BRT_EVENT_SYSTEM:out.kind=BREAD_EVENT_SYSTEM;break;
  case BRT_EVENT_ACTIVATED:break;
  case BRT_EVENT_EXIT:out.kind=BREAD_EVENT_BACK;break;
  case BRT_EVENT_FOCUSED:out.kind=BREAD_EVENT_FOCUSED;break;
  case BRT_EVENT_MENU:out.kind=BREAD_EVENT_MENU;break;
  case BRT_EVENT_KEY:out.kind=BREAD_EVENT_KEY;break;
  case BRT_EVENT_CHANGED:out.kind=BREAD_EVENT_CHANGED;break;
  case BRT_EVENT_CURSOR:out.kind=BREAD_EVENT_CURSOR;break;
  case BRT_EVENT_CLOSED:case BRT_EVENT_ANSWERED:
   out.kind=e->kind==BRT_EVENT_CLOSED?BREAD_EVENT_CLOSED:BREAD_EVENT_ANSWERED;
   if(i>0&&unstack(self,(size_t)i,1)<0)fprintf(stderr,"bread app: %s\n",last_error);
   break;
  default:return;
 }
 report:
 /* The cursor moving again on the same screen replaces the move of its kind still queued. */
 if(move(out.kind)&&self->event_count){
  BreadEvent *last=queued(self,self->event_count-1);
  if(last->kind==out.kind&&last->screen==out.screen){*last=out;return;}
 }
 if(self->event_count>=64){
  /* 64 queued: drop the oldest superseded cursor move, else the oldest key, else this event if it
   * is a key. Anything else is queued past 64 (closes, answers, Exit, activations, and each
   * screen's latest cursor position), so nothing that changes what the app knows is lost. */
  long drop=-1;
  for(size_t k=0;k<self->event_count&&drop<0;k++)if(stale_focus(self,k,&out))drop=(long)k;
  for(size_t k=0;k<self->event_count&&drop<0;k++)if(queued(self,k)->kind==BREAD_EVENT_KEY)drop=(long)k;
  if(drop>=0||out.kind==BREAD_EVENT_KEY){
   if(!self->events_dropped++)fprintf(stderr,"bread app: widget event queue full; dropping cursor moves and keys\n");
   self->lost++;
   if(drop<0)return;
   memmove(queued(self,(size_t)drop),queued(self,(size_t)drop+1),(self->event_count-(size_t)drop-1)*sizeof *self->events);
   self->event_count--;
  }
 }
 if(self->event_count==self->event_cap){
  size_t cap=self->event_cap?self->event_cap*2:64;
  BreadEvent *grown=realloc(self->events,cap*sizeof *grown);
  if(!grown){fprintf(stderr,"bread app: out of memory; widget event lost\n");self->lost++;return;}
  self->events=grown;self->event_cap=cap;
 }
 *queued(self,self->event_count++)=out;
}
/* Gather runtime events (activations, closes, answers). The first poll may wait MS. */
static int gather(BreadApp *self,int ms){
 /* Every event is taken now, so the screen stack never lags behind a close or an answer. */
 BrtEvent e;int r;
 while((r=brt_poll_event(self->native,ms,&e))==1){take(self,&e);ms=0;}
 return r;
}
/* The BrtSurfaceFlags SCREEN was pushed with (the root's from bread_app_surface). */
static unsigned surface_flags(BreadApp *self,uint32_t screen){
 int i=stacked(self,screen);
 return i<0||!(self->stack[i].flags&SURFACE_SCREEN)?0:self->stack[i].flags&~(unsigned)(SURFACE_SCREEN|KEEP_ANSWERED);
}
/* A typed cell (U+2800 plus dots; the firmware may also set 0x10000) as the app takes it: raw with
 * BRT_RAW_CELLS, else ' ', SELECT, BACKSPACE or its computer braille text. 1 an input, 0 none
 * now (the rest of a cell's text waits in pending[]). */
static int decode_text(BreadApp *self,BrtInput *input,const BrtState *state,uint64_t frame){
 if(input->kind!=BRT_INPUT_TEXT)return 1;
 uint32_t cell=input->value&~0x10000u;
 if(cell<0x2800||cell>0x28ff)return 1;
 unsigned dots=cell-0x2800;
 if(surface_flags(self,state->current)&BRT_RAW_CELLS){input->value=cell;return 1;}
 if(!dots){input->value=' ';return 1;}
 if(dots==0x80||dots==0x40){input->kind=BRT_INPUT_COMMAND;input->command=dots==0x80?BRT_COMMAND_SELECT:BRT_COMMAND_BACKSPACE;return 1;}
 uint32_t chars[32];int count=bread_translation_backward(self->translation,dots,chars,32);if(count<=0){self->lost++;return 0;}
 BrtState after;if(brt_state(self->native,&after)||!after.focused||!after.surface_current||after.focus_epoch!=state->focus_epoch){self->lost++;return 0;}
 input->generation=after.generation;
 self->pending_read=0;self->pending_count=(size_t)count;self->pending_epoch=state->focus_epoch;self->pending_frame=frame;
 for(int i=0;i<count;i++){self->pending[i]=*input;self->pending[i].value=chars[i];}
 if(after.native_depth||after.focus_transition)return 0;
 *input=self->pending[self->pending_read++];return 1;
}
int bread_app_poll(BreadApp *self,int ms,BrtInput *input){
 if(!self||!input)return -1;
 /* An answer stays readable until the app has had its event: events held for a firmware
  * callback (bread_app_event) keep the answered screens until they are read. */
 if(!self->events_held){forget_answered(self);picker_forget(self);}
 /* Always dispatch native callbacks, including while local text or a saved key
  * waits for a modal to finish. Leave new SDK inputs queued until then. */
 int ready=0;
 if(self->has_queued||self->pending_read<self->pending_count){
  /* Held input goes out once the firmware has settled: then wait for nothing, as
   * bread_app_poll_fds says; until then the runtime wakes when a callback finishes. */
  BrtState state;
  if(!brt_state(self->native,&state)&&!state.native_depth&&!state.focus_transition)ms=0;
  int result=gather(self,ms);if(result<0)return result;
 }else ready=brt_poll_input(self->native,ms,input);
 if(ready<0)return ready;
 uint64_t frame=0;
 if(ready&&brt_input_frame(self->native,&frame))frame=0;
 if(gather(self,0)<0){error(brt_error());return -1;}
 if(self->picker)bread_picker_tick(self->picker);
 BrtState state;
 if(brt_state(self->native,&state))return -1;
 if(ready&&input->focus_epoch!=state.focus_epoch){ready=0;self->lost++;}
 if(self->has_queued&&(!state.focused||!state.surface_current||state.focus_epoch!=self->queued_epoch)){self->has_queued=0;self->lost++;}
 if(!state.focused||!state.surface_current||state.focus_epoch!=self->pending_epoch){
  self->lost+=self->pending_count-self->pending_read;self->pending_read=self->pending_count=0;
 }
 /* Opt-in state changes: the translation revision (watch_revision) and a recovered input-queue
  * overflow (BRT_RECOVER_OVERFLOW, the only source of native overflows that are not fatal). */
 uint32_t revision=0;uint64_t native_lost,overflows=self->seen_overflows;
 int revised=self->watch_revision&&!brt_translation_revision(self->native,&revision)&&revision!=self->seen_revision;
 if(brt_lost(self->native,&native_lost,&overflows))overflows=self->seen_overflows;
 int changed=state.focus_epoch!=self->seen_epoch||state.focused!=self->seen_focused||state.root_current!=self->seen_root||
    state.surface_current!=self->seen_surface||state.current!=self->seen_current||revised||overflows!=self->seen_overflows;
 /* Report a state change only once the firmware has settled (no native callback in flight, no focus
  * transition), which is when the app can draw. Reported earlier, an app that draws on STATE would
  * be refused by bread_app_present and never told again. Until then, keep the change and any key
  * for later. */
 if(changed&&(state.native_depth||state.focus_transition)){
  if(ready){self->queued=*input;self->queued_epoch=input->focus_epoch;self->queued_frame=frame;self->has_queued=1;}
  return 0;
 }
 if(changed){
  self->seen_epoch=state.focus_epoch;self->seen_focused=state.focused;self->seen_root=state.root_current;
  self->seen_surface=state.surface_current;self->seen_current=state.current;self->seen_overflows=overflows;
  if(revised)self->seen_revision=revision;
  if(ready&&state.focused&&state.surface_current){self->queued=*input;self->queued_epoch=state.focus_epoch;self->queued_frame=frame;self->has_queued=1;}
  else if(ready)self->lost++;
  self->input_frame=0;
  *input=(BrtInput){.kind=BRT_INPUT_STATE,.generation=state.generation,.focus_epoch=state.focus_epoch};return 1;
 }
 if(!state.focused||!state.surface_current){if(ready)self->lost++;return 0;}
 if(state.native_depth||state.focus_transition){
  if(ready){self->queued=*input;self->queued_epoch=input->focus_epoch;self->queued_frame=frame;self->has_queued=1;}
  return 0;
 }
 if(self->pending_read<self->pending_count){
  *input=self->pending[self->pending_read++];input->generation=state.generation;self->input_frame=self->pending_frame;return 1;
 }
 if(self->has_queued){*input=self->queued;frame=self->queued_frame;self->has_queued=0;ready=1;}
 if(!ready)return 0;
 input->generation=state.generation;
 int decoded=decode_text(self,input,&state,frame);
 if(decoded)self->input_frame=frame;
 return decoded;
}
int bread_app_state(BreadApp *self,BrtState *state){return self?brt_state(self->native,state):-1;}
int bread_app_poll_fds(BreadApp *self,struct pollfd *fds,size_t cap,int *timeout_ms){
 if(!self){error("invalid app");return -1;}
 int n=brt_poll_fds(self->native,fds,cap,timeout_ms);if(n<0){error(brt_error());return -1;}
 /* Text, a key or widget events held here go out at the next poll once the firmware has settled;
  * until then the runtime wakes when a callback finishes. */
 if(self->has_queued||self->pending_read<self->pending_count||self->event_count){
  BrtState state;if(!brt_state(self->native,&state)&&!state.native_depth&&!state.focus_transition)*timeout_ms=0;
 }
 return n;
}
int bread_app_argument(BreadApp *self,const char *key,char *value,size_t capacity){
 if(!self){error("invalid app");return -1;}
 int result=brt_focus_argument(self->native,key,value,capacity);if(result<0)error(brt_error());return result;
}
int bread_app_present(BreadApp *self,const BreadAppFrame *row,size_t *extent,size_t *occupied){
 if(extent)*extent=0;
 if(occupied)*occupied=0;
 if(!self||!row||!extent||!occupied)return 0;
 /* Text that can never be shown fails whatever the state, so the app does not retry it. */
 if(bread_view_check_text(row->text)<0){
  error(errno==E2BIG?"frame text is longer than 65536 bytes":"frame text is not valid UTF-8");return -1;
 }
 if(!(self->stack[self->depth-1].flags&SURFACE_SCREEN))return 0;
 BrtState state;if(brt_state(self->native,&state)||!state.focused||!state.surface_current||
  state.current!=self->stack[self->depth-1].id||state.native_depth||state.focus_transition)return 0;
 uint32_t revision;if(brt_translation_revision(self->native,&revision))return 0;
 if(!self->has_translation_revision||self->translation_revision!=revision){
  bread_view_invalidate(self->view);self->has_frame=0;self->translation_revision=revision;self->has_translation_revision=1;
 }
 self->lease=state.generation;self->epoch=state.focus_epoch;uint8_t frame[40];
 self->cursor_visible=row->cursor_visible;self->cursor=row->cursor;
 self->has_dots=row->dots!=NULL;if(row->dots)memcpy(self->dots,row->dots,self->width);
 return bread_view_present(self->view,row->text,row->speech_text,row->computer,row->pan,row->context,
  (unsigned long)self->epoch,frame,extent,occupied);
}
int bread_app_backtranslate(BreadApp *self,unsigned dots,uint32_t *text,size_t cap){return self?bread_translation_backward(self->translation,dots,text,cap):-1;}
int bread_app_backtranslate_cells(BreadApp *self,const uint8_t *cells,size_t count,int computer,uint32_t *text,size_t capacity){
 if(!self||(!cells&&count)||(!text&&capacity)){error("invalid back-translation");return -1;}
 long needed=bread_translation_backward_cells(self->translation,cells,count,computer!=0,text,capacity);
 if(needed<0||needed>INT_MAX){error("back-translation failed");return -1;}
 if((size_t)needed>capacity){
  snprintf(last_error,sizeof last_error,"back-translation needs %ld code points",needed);return -1;
 }
 return (int)needed;
}
int bread_app_translation_revision(BreadApp *self,uint32_t *revision){
 if(!self||!revision){error("invalid revision");return -1;}
 if(brt_translation_revision(self->native,revision)){error(brt_error());return -1;}
 if(!self->watch_revision){self->watch_revision=1;self->seen_revision=*revision;}
 return 0;
}
/* A translation and its text->cell map: map[t] is the first cell of text index t, -1 until known.
 * Each new index costs one forwardW with that index as cursor, with the table id of the first call;
 * every reply must have the same cells and agree with every entry already known (monotone). The
 * translation is borrowed from the app. */
struct BreadBraille {
 BreadTranslation *translation;char table[256];int grade,broken;uint32_t revision;
 uint32_t *text;size_t length,cursor,cursor_cell;uint8_t *cells;size_t count;
 long *map;int32_t *reply;unsigned char *valid;
};
static void braille_fail(BreadBraille *b,const char *text){b->broken=1;error(text);}
/* One forwardW with cursor AT: 1 with the cell of text index AT in CELL, checking the cells against
 * those of the first call when there was one. A position whose validity flag is false is cell 0:
 * the service flags a computed cursor position false when its answer is 0. */
static int braille_ask(BreadBraille *b,size_t at,long *cell){
 uint8_t *cells;size_t count;
 if(!bread_translation_forward_map(b->translation,b->table,b->text,b->length,at,&cells,&count,b->reply,b->valid)){
  error("braille translation failed");return 0;
 }
 if(b->cells&&(count!=b->count||memcmp(cells,b->cells,count))){free(cells);braille_fail(b,"braille translation changed between calls");return 0;}
 if(!b->cells){b->cells=cells;b->count=count;}else free(cells);
 if(b->valid[0]&&b->reply[0]){braille_fail(b,"braille positions do not start at cell 0");return 0;}
 if(b->valid[b->length]&&(b->reply[b->length]<0||(size_t)b->reply[b->length]!=b->count)){
  braille_fail(b,"braille positions do not end at the last cell");return 0;
 }
 *cell=at==0?0:at==b->length?(long)b->count:b->valid[at]?(long)b->reply[at]:0;
 return 1;
}
/* Whether CELL for text index T agrees with every known entry: in 0..count, and monotone. */
static int braille_consistent(const BreadBraille *b,size_t t,long cell){
 if(cell<0||(size_t)cell>b->count)return 0;
 for(size_t j=0;j<=b->length;j++){
  long known=b->map[j];if(known<0)continue;
  if((j<t&&known>cell)||(j>t&&known<cell)||(j==t&&known!=cell))return 0;
 }
 return 1;
}
BreadBraille *bread_app_braille(BreadApp *self,const char *text,size_t size,unsigned flags,size_t cursor){
 if(!self||(!text&&size)||(flags&~(unsigned)BREAD_BRAILLE_COMPUTER)){error("invalid braille request");return NULL;}
 if(size>65536){error("braille text is longer than 65536 bytes");return NULL;}
 if(size&&memchr(text,0,size)){error("braille text contains NUL");return NULL;}
 char *copy=malloc(size+1);if(!copy){error("out of memory");return NULL;}
 if(size)memcpy(copy,text,size);
 copy[size]=0;
 BreadBraille *b=calloc(1,sizeof *b);
 if(!b){free(copy);error("out of memory");return NULL;}
 b->translation=self->translation;
 if(bread_text_decode(copy,&b->text,&b->length)){free(copy);free(b);error("braille text is not valid UTF-8");return NULL;}
 free(copy);
 b->map=malloc((b->length+1)*sizeof *b->map);b->reply=malloc((b->length+1)*sizeof *b->reply);b->valid=malloc(b->length+1);
 if(!b->map||!b->reply||!b->valid){bread_app_braille_free(b);error("out of memory");return NULL;}
 for(size_t i=0;i<=b->length;i++)b->map[i]=-1;
 /* The revision before translating: if the table changes meanwhile, the app sees it as stale. */
 if(brt_translation_revision(self->native,&b->revision)){error(brt_error());bread_app_braille_free(b);return NULL;}
 if(!bread_translation_table(self->translation,(flags&BREAD_BRAILLE_COMPUTER)!=0,b->table,&b->grade)){
  error("the braille translator named no table");bread_app_braille_free(b);return NULL;
 }
 b->cursor=cursor<b->length?cursor:b->length;
 long cell=0;
 if(b->length){
  if(!braille_ask(b,b->cursor,&cell)){bread_app_braille_free(b);return NULL;}
  size_t k=0;while(k<=b->length&&b->valid[k])k++;
  if(k>b->length){ /* every entry computed (computer braille): the whole map in one call */
   for(size_t i=0;i<=b->length;i++){
    if(b->reply[i]<0||(size_t)b->reply[i]>b->count||(i&&b->reply[i]<b->map[i-1])){
     error("braille positions are not monotone");bread_app_braille_free(b);return NULL;
    }
    b->map[i]=b->reply[i];
   }
  }
 }else b->cells=calloc(1,1);
 if(!b->cells){error("out of memory");bread_app_braille_free(b);return NULL;}
 b->map[0]=0;b->map[b->length]=(long)b->count;
 if(!braille_consistent(b,b->cursor,cell)){error("braille positions are not monotone");bread_app_braille_free(b);return NULL;}
 b->map[b->cursor]=cell;b->cursor_cell=(size_t)cell;
 return b;
}
const uint8_t *bread_app_braille_cells(const BreadBraille *b,size_t *count){
 if(count)*count=b?b->count:0;
 return b?b->cells:NULL;
}
size_t bread_app_braille_length(const BreadBraille *b){return b?b->length:0;}
size_t bread_app_braille_cursor_cell(const BreadBraille *b){return b?b->cursor_cell:0;}
int bread_app_braille_grade(const BreadBraille *b){return b?b->grade:-1;}
uint32_t bread_app_braille_revision(const BreadBraille *b){return b?b->revision:0;}
int bread_app_braille_exact(const BreadBraille *b){return b?1:0;}
long bread_app_braille_cell_of(BreadBraille *b,size_t index){
 if(!b){error("invalid braille");return -1;}
 if(b->broken){error("braille positions are inconsistent; translate again");return -1;}
 if(index>b->length){error("text index out of range");return -1;}
 if(b->map[index]>=0)return b->map[index];
 long cell;if(!braille_ask(b,index,&cell))return -1;
 if(!braille_consistent(b,index,cell)){braille_fail(b,"braille positions are not monotone");return -1;}
 b->map[index]=cell;return cell;
}
/* The first text index whose cell is at least CELL (at most count), or -1. The search starts
 * between the known entries around CELL, so known positions cost no call. */
static long braille_lower(BreadBraille *b,size_t cell){
 size_t low=0,high=b->length; /* cell_of(length) == count >= CELL */
 for(size_t j=0;j<=b->length;j++){
  long known=b->map[j];if(known<0)continue;
  if((size_t)known<cell){if(j+1>low)low=j+1;}else if(j<high)high=j;
 }
 while(low<high){
  size_t middle=low+(high-low)/2;long at=bread_app_braille_cell_of(b,middle);if(at<0)return -1;
  if((size_t)at>=cell)high=middle;else low=middle+1;
 }
 return (long)low;
}
long bread_app_braille_text_of(BreadBraille *b,size_t cell,size_t *first,size_t *last){
 if(!b){error("invalid braille");return -1;}
 if(b->broken){error("braille positions are inconsistent; translate again");return -1;}
 if(cell>b->count){error("cell out of range");return -1;}
 long at=braille_lower(b,cell);if(at<0)return -1;
 size_t from=(size_t)at,to=b->length;
 if(cell<b->count&&(first||last)){
  /* The cell's group: the last index whose cell is at most CELL, back to the first index with the
   * same cell. */
  long after=braille_lower(b,cell+1);if(after<0)return -1;
  to=(size_t)after-1; /* after >= 1, since cell_of(0) == 0 <= CELL */
  long start=bread_app_braille_cell_of(b,to);if(start<0)return -1;
  long begin=braille_lower(b,(size_t)start);if(begin<0)return -1;
  from=(size_t)begin;
 }
 if(first)*first=from;
 if(last)*last=to;
 return at;
}
void bread_app_braille_free(BreadBraille *b){
 if(!b)return;
 free(b->text);free(b->cells);free(b->map);free(b->reply);free(b->valid);free(b);
}
uint64_t bread_app_frame_serial(BreadApp *self){
 uint64_t frame=0;if(self&&brt_frame_serial(self->native,&frame))frame=0;return frame;
}
uint64_t bread_app_input_frame(BreadApp *self){return self?self->input_frame:0;}
uint64_t bread_app_lost(BreadApp *self){
 if(!self)return 0;
 uint64_t native=self->native_lost_seen;if(brt_lost(self->native,&native,NULL))native=self->native_lost_seen;
 uint64_t lost=native-self->native_lost_seen+self->lost;self->native_lost_seen=native;self->lost=0;return lost;
}
int bread_app_speak(BreadApp *self,const char *text){
 if(!self||!text){error("invalid speech");return -1;}
 int result=brt_say(self->native,text);if(result<0)error(brt_error());return result;
}
int bread_app_speak_after(BreadApp *self,const char *text){
 if(!self||!text){error("invalid speech");return -1;}
 int result=brt_say_after(self->native,text);if(result<0)error(brt_error());return result;
}
int bread_app_feedback(BreadApp *self,int feedback){
 if(!self){error("invalid feedback");return -1;}
 int result=brt_feedback(self->native,feedback);if(result<0)error(brt_error());return result;
}
int bread_app_home(BreadApp *self){return self?brt_home(self->native):-1;}
int bread_app_focus(BreadApp *self,int activity){return self?brt_focus(self->native,activity):-1;}
static int failed(int result){if(result<0)error(brt_error());return result;}
static int over(BreadApp *self,uint32_t screen,unsigned flags,int created){
 if(failed(created)<0)return -1;
 int shown=failed(brt_show_container(self->native,screen));
 if(shown<0){(void)brt_destroy_container(self->native,screen);return -1;}
 self->stack[self->depth].id=screen;self->stack[self->depth].flags=flags;self->depth++;
 return created|shown;
}
static int room(BreadApp *self,uint32_t screen){
 if(!self)return 0;
 if(screen>=BREAD_PICKER_FIRST_ID&&screen<=BREAD_PICKER_LAST_ID){error("reserved screen id");return 0;}
 if(self->depth==sizeof self->stack/sizeof *self->stack){error("too many screens");return 0;}
 return 1;
}
static uint32_t top(BreadApp *self){return self->stack[self->depth-1].id;}
int bread_app_push(BreadApp *self,uint32_t screen,unsigned flags){
 if(!room(self,screen))return -1;
 if(flags&~(unsigned)BREAD_SCREEN_MANUAL_BACK){error("invalid screen flags");return -1;}
 /* With a parent, the firmware itself closes the screen to it on Exit. Without one it is a root
  * like screen 0, whose Exit the firmware takes as leaving the app unless the list keeps it
  * (can_back), in which case it arrives as BREAD_EVENT_BACK. The setting dies with the screen. */
 uint32_t parent=flags&BREAD_SCREEN_MANUAL_BACK?BRT_NO_PARENT:top(self);
 int created=brt_create_container(self->native,screen,parent,"bread screen");
 if(created>=0&&(flags&BREAD_SCREEN_MANUAL_BACK)&&brt_set_can_back(self->native,screen,1)<0){
  error(brt_error());(void)brt_destroy_container(self->native,screen);return -1;
 }
 return over(self,screen,flags,created);
}
int bread_app_push_surface(BreadApp *self,uint32_t screen,unsigned flags){
 if(!room(self,screen))return -1;
 if(flags&~127u){error("invalid surface flags");return -1;}
 return over(self,screen,SURFACE_SCREEN|flags,brt_create_surface(self->native,screen,top(self),flags));
}
int bread_app_message(BreadApp *self,uint32_t screen,const char *text,unsigned timeout_ms,int feedback){
 if(!room(self,screen))return -1;
 return over(self,screen,0,brt_create_message(self->native,screen,top(self),text,timeout_ms,feedback));
}
int bread_app_ask(BreadApp *self,uint32_t screen,const char *question,const char *confirm,const char *cancel,int feedback){
 if(!room(self,screen))return -1;
 return over(self,screen,0,brt_create_question(self->native,screen,top(self),question,confirm,cancel,feedback));
}
int bread_app_ask_choice(BreadApp *self,uint32_t screen,const BrtRow *rows,size_t count,size_t initial){
 if(!room(self,screen))return -1;
 return over(self,screen,0,brt_create_ask_choice(self->native,screen,top(self),"bread choice",rows,count,initial));
}
int bread_app_document(BreadApp *self,uint32_t screen,const char *text){
 if(!room(self,screen))return -1;
 return over(self,screen,0,brt_create_document(self->native,screen,top(self),"bread document",text));
}
int bread_app_wait(BreadApp *self,uint32_t screen,const char *message,unsigned flags){
 if(!room(self,screen))return -1;
 return over(self,screen,0,brt_create_wait(self->native,screen,top(self),message,flags));
}
int bread_app_value(BreadApp *self,uint32_t screen,const char *label,const char *initial,const char *confirm,
 const char *cancel,unsigned flags){
 if(!room(self,screen))return -1;
 return over(self,screen,KEEP_ANSWERED,brt_create_value(self->native,screen,top(self),label,initial,confirm,cancel,flags));
}
int bread_app_form(BreadApp *self,uint32_t screen,const char *title,const char *confirm,const char *cancel){
 if(!room(self,screen))return -1;
 return over(self,screen,KEEP_ANSWERED,brt_create_form(self->native,screen,top(self),title,confirm,cancel));
}
int bread_app_editor(BreadApp *self,uint32_t screen,const char *label,const char *initial){
 if(!room(self,screen))return -1;
 return over(self,screen,KEEP_ANSWERED,brt_create_editor(self->native,screen,top(self),label,initial));
}
int bread_app_pop(BreadApp *self,uint32_t screen){
 if(!self)return -1;
 int i=stacked(self,screen);
 if(i<=0){error(i?"unknown screen":"the root screen cannot be popped");return -1;}
 if(failed(brt_show_container(self->native,self->stack[i-1].id))<0)return -1;
 return unstack(self,(size_t)i,0);
}
uint32_t bread_app_top(BreadApp *self){return self?top(self):0;}
int bread_app_event(BreadApp *self,BreadEvent *event){
 if(!self||!event)return -1;
 if(self->events_dropped){
  fprintf(stderr,"bread app: %zu widget events dropped\n",self->events_dropped);self->events_dropped=0;
 }
 if(!self->event_count)return 0;
 /* Taken at once (the stack never lags), but handed out only once the firmware has settled: inside
  * a firmware callback it refuses the app's speech and sounds, so an app answering an event then
  * would go unheard. The app is woken when the callback finishes, as for held keys. Anything that
  * woke it meanwhile (a timer, its own descriptors, the runtime's own housekeeping) leaves the
  * events where they are. */
 BrtState state;
 if(!brt_state(self->native,&state)&&(state.native_depth||state.focus_transition)){self->events_held=1;return 0;}
 *event=self->events[0];
 memmove(self->events,self->events+1,--self->event_count*sizeof *self->events);
 if(!self->event_count)self->events_held=0;
 return 1;
}
#define NATIVE(call) return self?failed(call):-1
int bread_app_rows(BreadApp *self,uint32_t screen,const BrtRow *rows,size_t count){NATIVE(brt_set_rows(self->native,screen,rows,count));}
int bread_app_label(BreadApp *self,uint32_t screen,size_t row,const char *text){NATIVE(brt_set_label(self->native,screen,row,text));}
int bread_app_cursor(BreadApp *self,uint32_t screen,size_t row){NATIVE(brt_set_cursor(self->native,screen,row));}
int bread_app_can_back(BreadApp *self,uint32_t screen,int can_back){NATIVE(brt_set_can_back(self->native,screen,can_back));}
int bread_app_keys(BreadApp *self,uint32_t screen,const uint32_t *codes,size_t count,unsigned flags){NATIVE(brt_set_keys(self->native,screen,codes,count,flags));}
int bread_app_key_command(BreadApp *self,uint32_t code,const char *context,char *buffer,size_t size){NATIVE(brt_key_command(self->native,code,context,buffer,size));}
int bread_app_input_command(BreadApp *self,const BrtInput *input,const char *context,char *buffer,size_t size){NATIVE(brt_input_command(self->native,input,context,buffer,size));}
int bread_app_system(BreadApp *self,int kind,const BrtSystemDialog *dialog,uint32_t *id){NATIVE(brt_system_dialog(self->native,kind,dialog,id));}
int bread_app_system_close(BreadApp *self,uint32_t id){NATIVE(brt_system_close(self->native,id));}
int bread_app_insert_row(BreadApp *self,uint32_t screen,size_t index,uint32_t id,const char *label){NATIVE(brt_insert_row(self->native,screen,index,id,label));}
int bread_app_remove_row(BreadApp *self,uint32_t screen,size_t index){NATIVE(brt_remove_row(self->native,screen,index));}
int bread_app_move_row(BreadApp *self,uint32_t screen,size_t from,size_t to){NATIVE(brt_move_row(self->native,screen,from,to));}
int bread_app_add_toggle(BreadApp *self,uint32_t screen,uint32_t id,const char *label,const char *on,const char *off,int initial){NATIVE(brt_add_toggle(self->native,screen,id,label,on,off,initial));}
int bread_app_set_toggle(BreadApp *self,uint32_t screen,uint32_t id,int state){NATIVE(brt_set_toggle(self->native,screen,id,state));}
int bread_app_toggle_state(BreadApp *self,uint32_t screen,uint32_t id){NATIVE(brt_toggle_state(self->native,screen,id));}
int bread_app_add_text(BreadApp *self,uint32_t screen,uint32_t id,const char *label,const char *initial,unsigned flags){NATIVE(brt_add_text(self->native,screen,id,label,initial,flags));}
int bread_app_set_text(BreadApp *self,uint32_t screen,uint32_t id,const char *value){NATIVE(brt_set_text(self->native,screen,id,value));}
int bread_app_text_value(BreadApp *self,uint32_t screen,uint32_t id,char *buffer,size_t size){NATIVE(brt_text_value(self->native,screen,id,buffer,size));}
int bread_app_add_choice(BreadApp *self,uint32_t screen,uint32_t id,const char *label,const char *const *options,size_t count,size_t initial){NATIVE(brt_add_choice(self->native,screen,id,label,options,count,initial));}
int bread_app_set_choice(BreadApp *self,uint32_t screen,uint32_t id,size_t index){NATIVE(brt_set_choice(self->native,screen,id,index));}
int bread_app_choice_value(BreadApp *self,uint32_t screen,uint32_t id){NATIVE(brt_choice_value(self->native,screen,id));}
int bread_app_add_status(BreadApp *self,uint32_t screen,uint32_t id,const char *text,unsigned flags){NATIVE(brt_add_status(self->native,screen,id,text,flags));}
int bread_app_set_status(BreadApp *self,uint32_t screen,uint32_t id,const char *text,int announce){NATIVE(brt_set_status(self->native,screen,id,text,announce));}
int bread_app_add_progress(BreadApp *self,uint32_t screen,uint32_t id,const char *label,unsigned flags){NATIVE(brt_add_progress(self->native,screen,id,label,flags));}
int bread_app_update_progress(BreadApp *self,uint32_t screen,uint32_t id,unsigned done,unsigned total,const char *step){NATIVE(brt_update_progress(self->native,screen,id,done,total,step));}
int bread_app_set_wait(BreadApp *self,uint32_t screen,const char *message){NATIVE(brt_set_wait(self->native,screen,message));}
int bread_app_progress(BreadApp *self,uint32_t screen,unsigned done,unsigned total){NATIVE(brt_set_progress(self->native,screen,done,total));}
int bread_app_step(BreadApp *self,uint32_t screen,const char *text){NATIVE(brt_set_step(self->native,screen,text));}
int bread_app_toast(BreadApp *self,const char *text,int feedback,unsigned flags){NATIVE(brt_toast(self->native,text,feedback,flags));}
int bread_app_translate(BreadApp *self,const char *id,int speech,char *buffer,size_t size){NATIVE(brt_translate(self->native,id,speech,buffer,size));}
int bread_app_value_text(BreadApp *self,uint32_t screen,char *buffer,size_t size){NATIVE(brt_value_text(self->native,screen,buffer,size));}
int bread_app_editor_text(BreadApp *self,uint32_t screen,char *buffer,size_t size){NATIVE(brt_editor_text(self->native,screen,buffer,size));}
#undef NATIVE
int bread_app_close(BreadApp *self){
 if(!self)return 0;
 if(self->native){
  BrtState state;
  if(self->started){
   if(brt_state(self->native,&state))return -1;
   if(state.focused||state.focus_transition){
    if(!self->home_requested&&brt_home(self->native)==1)self->home_requested=1;
    return 1; /* Poll until the genuine native pause handshake has completed. */
   }
  }
  int closed=brt_try_close(self->native);if(closed)return closed;
 }
 if(self->picker)bread_picker_free(self->picker);
 bread_device_forget();
 bread_view_free(self->view);bread_translation_close(self->translation);free(self->events);free(self);return 0;
}
/* A document reports Exit as BACK and is never closed by the firmware, like a screen pushed with
 * BREAD_SCREEN_MANUAL_BACK, but it has a parent, which the native document needs. */
int bread_app_doc(BreadApp *self,uint32_t screen,unsigned flags){
 if(!room(self,screen))return -1;
 return over(self,screen,0,brt_create_doc(self->native,screen,top(self),flags));
}
int bread_app_doc_set_text(BreadApp *self,uint32_t screen,const char *text,size_t size,size_t cursor,size_t display){
 return self?failed(brt_doc_set_text(self->native,screen,text,size,cursor,display)):-1;
}
char *bread_app_doc_text(BreadApp *self,uint32_t screen,size_t *size){
 if(!self){error("invalid app");return NULL;}
 char *text=brt_doc_text(self->native,screen,size);if(!text)error(brt_error());return text;
}
/* BreadDocState is BrtDocState, field for field (both append-only). */
_Static_assert(sizeof(BreadDocState)==sizeof(BrtDocState)&&offsetof(BreadDocState,crlf)==offsetof(BrtDocState,crlf)&&
 offsetof(BreadDocState,display_end)==offsetof(BrtDocState,display_end),"BreadDocState layout");
int bread_app_doc_state(BreadApp *self,uint32_t screen,BreadDocState *state){
 return self?failed(brt_doc_state(self->native,screen,(BrtDocState *)state)):-1;
}
int bread_app_doc_set_cursor(BreadApp *self,uint32_t screen,size_t cursor,size_t display){
 return self?failed(brt_doc_set_cursor(self->native,screen,cursor,display)):-1;
}
int bread_app_doc_select(BreadApp *self,uint32_t screen,size_t start,size_t end){
 return self?failed(brt_doc_select(self->native,screen,start,end)):-1;
}
int bread_app_doc_replace(BreadApp *self,uint32_t screen,const char *text,size_t size){
 return self?failed(brt_doc_replace(self->native,screen,text,size)):-1;
}
int bread_app_doc_set_changed(BreadApp *self,uint32_t screen,int changed){
 return self?failed(brt_doc_set_changed(self->native,screen,changed)):-1;
}
int bread_app_doc_set_flags(BreadApp *self,uint32_t screen,unsigned flags,unsigned mask){
 return self?failed(brt_doc_set_flags(self->native,screen,flags,mask)):-1;
}
int bread_app_doc_command(BreadApp *self,uint32_t screen,int command){
 return self?failed(brt_doc_command(self->native,screen,command)):-1;
}
int bread_app_doc_brf(BreadApp *self,uint32_t screen,int cells,int lines){
 return self?failed(brt_doc_brf(self->native,screen,cells,lines)):-1;
}
int bread_app_doc_paginate(BreadApp *self,uint32_t screen,int paginate){
 return self?failed(brt_doc_paginate(self->native,screen,paginate)):-1;
}
int bread_app_doc_position(BreadApp *self,uint32_t screen,int *page,int *line,int *column){
 return self?failed(brt_doc_position(self->native,screen,page,line,column)):-1;
}
int bread_app_perkins(BreadApp *self,int on){
 return self?failed(brt_perkins(self->native,on)):-1;
}
int bread_app_doc_filter(BreadApp *self,uint32_t screen,unsigned dots){
 return self?failed(brt_doc_filter(self->native,screen,dots)):-1;
}
_Static_assert(sizeof(BreadBookmark)==sizeof(BrtBookmark)&&offsetof(BreadBookmark,position)==offsetof(BrtBookmark,position),"BreadBookmark layout");
int bread_app_doc_bookmark(BreadApp *self,uint32_t screen,int number,size_t position){
 return self?failed(brt_doc_bookmark(self->native,screen,number,position)):-1;
}
int bread_app_doc_bookmark_go(BreadApp *self,uint32_t screen,int number){
 return self?failed(brt_doc_bookmark_go(self->native,screen,number)):-1;
}
int bread_app_doc_bookmark_remove(BreadApp *self,uint32_t screen,int number){
 return self?failed(brt_doc_bookmark_remove(self->native,screen,number)):-1;
}
int bread_app_doc_bookmarks(BreadApp *self,uint32_t screen,BreadBookmark *list,size_t capacity){
 return self?failed(brt_doc_bookmarks(self->native,screen,(BrtBookmark *)list,capacity)):-1;
}
int bread_app_doc_set_bookmarks(BreadApp *self,uint32_t screen,const BreadBookmark *list,size_t count){
 return self?failed(brt_doc_set_bookmarks(self->native,screen,(const BrtBookmark *)list,count)):-1;
}
/* FILE HELPERS AND THE FILE PICKER (picker.c). */
static int picker_failed(int result){if(result<0)error(bread_picker_error());return result;}
int bread_app_file_name(BreadApp *self,const char *name){
 if(!self){error("invalid app");return -1;}
 return picker_failed(bread_picker_name(bread_picker_platform(self->native),name));
}
int bread_app_file_sort(BreadApp *self){
 if(!self){error("invalid app");return -1;}
 return bread_picker_sort(bread_picker_platform(self->native));
}
int bread_app_set_file_sort(BreadApp *self,int order){
 if(!self){error("invalid app");return -1;}
 return picker_failed(bread_picker_set_sort(bread_picker_platform(self->native),order));
}
int bread_app_storage(BreadApp *self,size_t index,char *path,size_t path_size,char *label,size_t label_size,unsigned *flags){
 if(!self){error("invalid app");return -1;}
 return picker_failed(bread_picker_storage(bread_picker_platform(self->native),index,path,path_size,label,label_size,flags));
}
int bread_app_file_alias(BreadApp *self,const char *path,char *buffer,size_t size){
 if(!self){error("invalid app");return -1;}
 return picker_failed(bread_picker_alias(bread_picker_platform(self->native),path,buffer,size));
}
/* The picker's SCREEN leaves the stack (answered, popped, or a screen below it popped). */
static void picker_closed(BreadApp *self){
 if(!self->picker)return;
 bread_picker_release(self->picker);
 if(!bread_picker_answered(self->picker)){bread_picker_free(self->picker);self->picker=NULL;}
}
/* At each poll: an answered picker's result is gone. */
static void picker_forget(BreadApp *self){
 if(self->picker&&!bread_picker_is_open(self->picker)){bread_picker_free(self->picker);self->picker=NULL;}
 else if(self->picker)bread_picker_forget_change(self->picker);
}
/* An event for the picker's screens: 1 OUT to report, 0 nothing. On its answer SCREEN is popped, as
 * an answered dialog is. */
static int picker_event(BreadApp *self,const BrtEvent *e,BreadEvent *out){
 int result=bread_picker_take(self->picker,e,out);
 if(result==2){
  int i=stacked(self,bread_picker_screen(self->picker));
  if(i>0){
   if(brt_show_container(self->native,self->stack[i-1].id)<0)fprintf(stderr,"bread app: %s\n",brt_error());
   if(unstack(self,(size_t)i,0)<0)fprintf(stderr,"bread app: %s\n",last_error);
  }
 }
 return result!=0;
}
int bread_app_pick_file(BreadApp *self,uint32_t screen,const BreadPick *request){
 if(!room(self,screen))return -1;
 if(self->picker&&bread_picker_is_open(self->picker)){error("a file picker is already open");return -1;}
 if(self->depth+5>sizeof self->stack/sizeof *self->stack){error("too many screens");return -1;}
 if(stacked(self,screen)>=0){error("duplicate screen id");return -1;}
 BreadPicker *picker;
 int result=bread_picker_open(&picker,self->native,bread_picker_platform(self->native),screen,request);
 if(result<0){error(bread_picker_error());return -1;}
 if(self->picker)bread_picker_free(self->picker);
 self->picker=picker;
 self->stack[self->depth].id=screen;self->stack[self->depth].flags=PICKER_SCREEN;self->depth++;
 return result;
}
/* The answered picker of SCREEN, or NULL (with the error). */
static BreadPicker *answered_picker(BreadApp *self,uint32_t screen){
 if(!self){error("invalid app");return NULL;}
 if(!self->picker||!bread_picker_answered(self->picker)||bread_picker_screen(self->picker)!=screen){
  error("no file picker answer to read");return NULL;
 }
 return self->picker;
}
int bread_app_picked_path(BreadApp *self,uint32_t screen,char *buffer,size_t size){
 BreadPicker *picker=answered_picker(self,screen);
 return picker?picker_failed(bread_picker_path(picker,buffer,size)):-1;
}
int bread_app_picked(BreadApp *self,uint32_t screen,BreadPicked *picked){
 BreadPicker *picker=answered_picker(self,screen);
 return picker?picker_failed(bread_picker_picked(picker,picked)):-1;
}
int bread_app_picked_text(BreadApp *self,uint32_t screen,int what,char *buffer,size_t size){
 BreadPicker *picker=answered_picker(self,screen);
 return picker?picker_failed(bread_picker_text(picker,what,buffer,size)):-1;
}
int bread_app_file_change(BreadApp *self,uint32_t screen,char *from,size_t from_size,char *to,size_t to_size){
 if(!self){error("invalid app");return -1;}
 if(!self->picker||bread_picker_screen(self->picker)!=screen)return 0;
 return picker_failed(bread_picker_change(self->picker,from,from_size,to,to_size));
}
/* DEVICE FACTS AND THE ENCODINGS LIST (device.c). */
void bread_runtime_error(const char *text){error(text);}
int bread_app_device(BreadApp *self,BreadDevice *device){
 if(!self){error("invalid app");return -1;}
 return bread_device_query(self->native,NULL,device);
}
int bread_app_encodings(BreadApp *self,int brf,BreadEncoding *out,size_t capacity){
 if(!self){error("invalid app");return -1;}
 return bread_device_encodings(self->native,brf,out,capacity);
}
