/* Host-side source tests. Compile with the same engine include path as wax.c. */
#include "../src/wax.c"
#include <assert.h>
static void wait_song(pw_t *s) {
    int16_t out[256];
    for(int i=0;i<600;i++) {render(s,out,128); if(s->cur)return;usleep(10000);}
    assert(s->cur);
}
int main(int argc,char **argv) {
    assert(argc==2); assert(!strcmp(PKEY[P_CHOP_STRETCH],"chop_stretch")); assert(!strcmp(PKEY[P_CHOP_SELECT16],"chop_select_16"));
    pw_t *s=create("/tmp"); assert(s); char state[8192], buf[128],initial[4096];
    snprintf(initial,sizeof initial,"file=%s;cues=0,22050,44100,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1",argv[1]);
    set_param(s,"state",initial);wait_song(s);s->quiet_until=0;
    assert(fx_get(s,0)==0 && stretch_percent(s,0)==100);
    voice_t a,b; voice_setup(s,&a,s->cur,0,22050,0,PLAY_TO_NEXT,0,0);voice_setup(s,&b,s->cur,0,22050,0,PLAY_TO_NEXT,0,-1);
    assert(!memcmp(&a,&b,sizeof a));
    set_param(s,"chop_pitch","-3");set_param(s,"chop_volume","-6");set_param(s,"chop_attack","120");set_param(s,"chop_release","250");set_param(s,"chop_stretch","135");
    voice_setup(s,&a,s->cur,0,22050,0,PLAY_HOLD,1,0);voice_setup(s,&b,s->cur,0,22050,0,PLAY_HOLD,1,1);
    assert(a.stretch && fabs(a.p-pow(2,-3./12))<1e-6 && fabs(a.gain-pow(10,-6./20))<1e-6 && a.fade_in==5292 && fabs(a.rel_step-1./11025)<1e-8);
    assert(b.gain==1 && b.fade_in==44 && fx_get(s,1)==0);
    float l[128],rr[128];assert(voice_render(s,&a,s->cur,l,rr,128)==128); assert(a.fade_in==5292-128);
    set_param(s,"flip_rev","1"); set_param(s,"chop_duplicate","1");assert(s->last_pad==3 && s->cue[3]==0 && fx_get(s,3)==fx_get(s,0) && s->flip[3]==s->flip[0] && stretch_percent(s,3)==135);
    set_param(s,"chop_select_05","1"); assert(s->last_pad==4 && s->cue[4]<0);
    set_param(s,"chop_select_02","1"); assert(s->last_pad==1);get_param(s,"chop_pitch",buf,sizeof buf);assert(!strcmp(buf,"0"));
    select_bank(s,1);s->cue[16]=66000;chop_select(s,16);set_param(s,"chop_pitch","7");assert(fx_value(fx_get(s,16),0)==7);
    get_param(s,"state",state,sizeof state);assert(strstr(state,"chopfx="));uint32_t fx0=fx_get(s,0),fx16=fx_get(s,16);destroy(s);
    s=create("/tmp");set_param(s,"state",state);wait_song(s);s->quiet_until=0;assert(fx_get(s,0)==fx0 && fx_get(s,3)==fx0 && fx_get(s,16)==fx16 && stretch_percent(s,3)==135 && s->cue[3]==0);
    chop_select(s,0);set_param(s,"chop_reset","1");assert(fx_get(s,0)==0 && stretch_percent(s,0)==100 && s->cue[0]==0 && fx_get(s,3)==fx0);
    get_param(s,"chop_release_display",buf,sizeof buf);assert(!strcmp(buf,"GLOBAL"));
    destroy(s);s=create("/tmp");set_param(s,"state",initial);wait_song(s);assert(fx_get(s,0)==0 && fx_get(s,16)==0);destroy(s);
    puts("PASS: neutral voice, independent pitch/gain/attack/release, bank B, safe selection, duplicate, reset, save/recall and legacy state");return 0;
}
