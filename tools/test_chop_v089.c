/* Regression tests for Duplicate and Stop. */
#include "../src/wax.c"
#include <assert.h>
static void wait_song(pw_t *s) {int16_t out[256];for(int i=0;i<600;i++){render(s,out,128);if(s->cur)return;usleep(10000);}assert(s->cur);}
static int filled(pw_t *s){int n=0;for(int i=0;i<NPADS;i++)n+=s->cue[i]>=0;return n;}
int main(int argc,char **argv){
 assert(argc==2);pw_t *s=create("/tmp");assert(s);char state[4096];
 snprintf(state,sizeof state,"file=%s;cues=0,22050,44100,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1",argv[1]);
 set_param(s,"state",state);wait_song(s);s->quiet_until=0;
 chop_select(s,1);set_param(s,"chop_pitch","5");set_param(s,"chop_duplicate","1");assert(filled(s)==4 && s->last_pad==3 && s->cue[3]==22050 && fx_get(s,3)==fx_get(s,1));
 set_param(s,"chop_duplicate","0");usleep(220000);set_param(s,"chop_duplicate","1");assert(filled(s)==4 && s->last_pad==3);
 usleep(450000);set_param(s,"chop_duplicate","0");set_param(s,"chop_duplicate","1");assert(filled(s)==5 && s->last_pad==4);
 long cues[NPADS];memcpy(cues,s->cue,sizeof cues);
 int16_t audio[256];chop_select(s,1);start_pad(s,1,60,127);for(int i=0;i<20;i++)render(s,audio,128);
 assert(playhead(s)>22050);set_param(s,"transport","0");assert(s->head_pos==22050 && s->ph_col==-1 && s->ph_lo==-1 && s->ph_hi==-1);for(int i=0;i<NVOICES;i++)assert(!s->v[i].on && !s->v[i].held);
 assert(!memcmp(cues,s->cue,sizeof cues));
 /* Reverse still parks at the chop's defined start, not its playback end. */
 s->flip[1]|=FLIP_REV;start_pad(s,1,60,127);render(s,audio,128);set_param(s,"stop","1");assert(s->head_pos==22050 && !memcmp(cues,s->cue,sizeof cues));
 /* No active voice after a completed audition: rewind, but preserve an explicit idle seek. */
 s->cursor_edited=0;head_position(s,30000,1,1);set_param(s,"transport","0");assert(s->head_pos==22050);
 seek_head(s,31000);set_param(s,"transport","0");assert(s->head_pos==31000);
 /* Empty pad: STOP does not invent or alter a cue. */
 chop_select(s,5);s->live_chop=1;head_position(s,32000,1,1);set_param(s,"stop","1");assert(s->head_pos==32000 && s->cue[5]<0 && !memcmp(cues,s->cue,sizeof cues));
 destroy(s);puts("PASS: duplicate echo, intentional repeat, forward/reverse stop, idle seek, empty pad, cues unchanged");return 0;
}
