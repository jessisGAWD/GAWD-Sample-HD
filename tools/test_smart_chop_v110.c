#include "../src/wax.c"
#include <assert.h>
static void act(pw_t*s,const char*k){set_param(s,k,"1");}
static void undo(pw_t*s){s->history_press_ms[0]=0;act(s,"history_undo");}
static void redo(pw_t*s){s->history_press_ms[1]=0;act(s,"history_redo");}
static int tuple(const history_state_t*a,int i,const history_state_t*b,int j){return a->cue[i]==b->cue[j]&&a->auto_cue[i]==b->auto_cue[j]&&a->fx[i]==b->fx[j]&&a->stretch[i]==b->stretch[j]&&a->flip[i]==b->flip[j];}
int main(int argc,char**argv){
 assert(argc==2);pw_t*s=create(NULL);assert(s);char st[8192];snprintf(st,sizeof st,"file=%s;cues=0,22050,44100,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,66000,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,88000",argv[1]);
 set_param(s,"state",st);int16_t audio[256];for(int i=0;i<600&&!s->cur;i++){render(s,audio,128);usleep(10000);}assert(s->cur);s->quiet_until=0;
 int used[]={0,1,2,16,31};for(int k=0;k<5;k++){int p=used[k];fx_set(s,p,fx_with(0,0,k+1));stretch_set(s,p,100+k*10);s->flip[p]=k%8;}
 history_clear(s);act(s,"chop_select_17");act(s,"smart_lock_toggle");assert(s->shuffle_locks==(UINT32_C(1)<<16));assert(s->undo_n==1);undo(s);assert(!s->shuffle_locks);redo(s);assert(s->shuffle_locks==(UINT32_C(1)<<16));
 history_state_t before,after;history_capture(s,&before);s->shuffle_seed=12345;act(s,"smart_shuffle");history_capture(s,&after);assert(!history_equal(&before,&after));assert(tuple(&before,16,&after,16));assert(s->undo_n==2);
 for(int i=0;i<NPADS;i++){if(before.cue[i]<0){assert(tuple(&before,i,&after,i));continue;}int matches=0;for(int j=0;j<NPADS;j++)if(tuple(&before,i,&after,j))matches++;assert(matches==1);assert(next_chop(s->cur,before.cue,before.cue[i])==next_chop(s->cur,after.cue,before.cue[i]));}
 undo(s);history_state_t now;history_capture(s,&now);assert(history_equal(&before,&now));redo(s);history_capture(s,&now);assert(history_equal(&after,&now));
 s->shuffle_locks=UINT32_MAX;int n=s->undo_n;act(s,"smart_shuffle");assert(s->undo_n==n);history_capture(s,&now);assert(!memcmp(now.cue,after.cue,sizeof now.cue));
 act(s,"clear_chops");assert(!s->shuffle_locks);for(int i=0;i<NPADS;i++)assert(s->cue[i]<0);undo(s);assert(s->shuffle_locks==UINT32_MAX);
 destroy(s);puts("PASS: cross-bank shuffle, locked slots, empty slots, complete chop settings, chronological boundaries, undo/redo, no-op, clear/undo");return 0;
}
