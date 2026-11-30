/* CRATE library: bounded path references, atomic persistent updates.
 * No audio file writes. Called on loader worker (or construction before threads).
 * The two MPC architectures are little endian; disk fields are fixed-width. */
#include <sys/file.h>
#include <fcntl.h>
#include <errno.h>
#define CRATE_FAV_MAX 128
#define CRATE_REC_MAX 64
#define CRATE_PIN_MAX 32
#define CRATE_QUEUE_MAX 32
enum { CRATE_DIR, CRATE_FAVORITES, CRATE_RECENT, CRATE_SHORTCUTS };
enum { CL_VIEW_FAV=1, CL_VIEW_REC, CL_VIEW_PIN, CL_TOGGLE_FAV, CL_TOGGLE_PIN, CL_ADD_REC, CL_PREF_AUTO, CL_PREF_VOL, CL_METADATA };
typedef struct {
    char magic[8];
    uint32_t nf,nr,ns,auto_preview;
    int32_t volume_tenths;
    char favorites[CRATE_FAV_MAX][BROWSER_PATH];
    char recent[CRATE_REC_MAX][BROWSER_PATH];
    char shortcuts[CRATE_PIN_MAX][BROWSER_PATH];
} crate_library_t;
typedef struct { int op, value; char path[BROWSER_PATH]; } crate_job_t;
static void cl_defaults(crate_library_t *d) {
    memset(d,0,sizeof *d); memcpy(d->magic,"GCLIB01",8); d->auto_preview=1;
}
static int cl_index(const char (*list)[BROWSER_PATH],uint32_t n,const char *path) {
    for(uint32_t i=0;i<n;i++) if(!strcmp(list[i],path)) return (int)i;
    return -1;
}
static int cl_valid_paths(const char (*list)[BROWSER_PATH],uint32_t n) {
    for(uint32_t i=0;i<n;i++) if(list[i][0]!='/' || !memchr(list[i],0,BROWSER_PATH)) return 0;
    return 1;
}
/* 1 valid/missing, 0 unreadable/corrupt. Do not overwrite corrupt user data. */
static int cl_read(const char *path,crate_library_t *d) {
    cl_defaults(d);
    if(!*path) return 1;
    FILE *f=fopen(path,"rb"); if(!f) return errno==ENOENT;
    int ok=fread(d,1,sizeof *d,f)==sizeof *d && fgetc(f)==EOF && !ferror(f);
    fclose(f);
    ok=ok && !memcmp(d->magic,"GCLIB01",8) && d->nf<=CRATE_FAV_MAX && d->nr<=CRATE_REC_MAX && d->ns<=CRATE_PIN_MAX && d->auto_preview<=1 && d->volume_tenths>=-600 && d->volume_tenths<=0 && cl_valid_paths(d->favorites,d->nf) && cl_valid_paths(d->recent,d->nr) && cl_valid_paths(d->shortcuts,d->ns);
    if(!ok) cl_defaults(d); return ok;
}
static int cl_write(const char *path,const crate_library_t *d) {
    if(!*path) return 0;
    char tmp[1100]; int n=snprintf(tmp,sizeof tmp,"%s.XXXXXX",path);
    if(n<0||n>=(int)sizeof tmp) return 0;
    int fd=mkstemp(tmp); if(fd<0) return 0;
    FILE *f=fdopen(fd,"wb"); if(!f){close(fd);unlink(tmp);return 0;}
    int ok=fwrite(d,1,sizeof *d,f)==sizeof *d && fflush(f)==0 && fsync(fd)==0;
    if(fclose(f)) ok=0;
    if(ok && rename(tmp,path)==0) return 1;
    unlink(tmp); return 0;
}
static void cl_remove(char (*list)[BROWSER_PATH],uint32_t *n,int i) {
    memmove(list+i,list+i+1,(*n-i-1)*BROWSER_PATH); memset(list+--*n,0,BROWSER_PATH);
}
/* -1 full, 0 removed, 1 added. */
static int cl_toggle(char (*list)[BROWSER_PATH],uint32_t *n,uint32_t max,const char *path) {
    int i=cl_index(list,*n,path);
    if(i>=0){cl_remove(list,n,i);return 0;}
    if(*n>=max) return -1;
    snprintf(list[(*n)++],BROWSER_PATH,"%s",path);return 1;
}
static void cl_recent(crate_library_t *d,const char *path) {
    int i=cl_index(d->recent,d->nr,path);
    if(i>=0) cl_remove(d->recent,&d->nr,i);
    if(d->nr==CRATE_REC_MAX) cl_remove(d->recent,&d->nr,d->nr-1);
    memmove(d->recent+1,d->recent,d->nr*BROWSER_PATH);d->nr++;
    snprintf(d->recent[0],BROWSER_PATH,"%s",path);
}
