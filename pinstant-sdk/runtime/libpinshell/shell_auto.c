#include "version_parse.h"
/* SPDX-License-Identifier: MIT
 * One foreground-owned automatic update. No busy hook, yields, or game ABI
 * callbacks; every filesystem/decompression/hash slice is at most4KiB.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <pinstant/pin.h>
#include <pinstant/pin_shell.h>
#include <pinstant/pinsys.h>
#include <pinstant/pin_auto_update.h>
#include <pinstant/pin_version.h>
#include "pinshell_int.h"
#include "pinsys_int.h"
#define A (__pin_abi)
#define META_MAX (128u*1024u)
#define PACKAGE_MAX (256u*1024u*1024u)
#define PART PINSYS_CACHE "/auto-download.part"
enum { AS_NONE,AS_DETAIL,AS_MANIFEST,AS_BASE,AS_PLAN,AS_DOWNLOAD,AS_HASH,AS_STAGE,AS_COMMIT };
static struct {
    int enabled,idle,paused,state,store,from,to,fd,done,error,progress,engine,ordinary;
    unsigned quota; uint32_t stores; uint64_t next,retry,recovery_retry,bytes,total;
    int cursor; char id[65],title[64],sid[40],base[128],token[128],channel[8];
    char url[2048],headers[160],sha[65],expected_sha[65];uint64_t expected_size;
    const char *skip_reason;
    char *meta;size_t used;http_req request;sha256_ctx hash;
    struct pinsys_auto_stage *stage;
} U={.enabled=1,.fd=-1};
static int auto_id_ok(const char *id){size_t n=strlen(id);if(!n||n>64)return 0;for(size_t i=0;i<n;i++)if(!((id[i]>='a'&&id[i]<='z')||(id[i]>='A'&&id[i]<='Z')||(id[i]>='0'&&id[i]<='9')||id[i]=='.'||id[i]=='_'||id[i]=='-'))return 0;return strcmp(id,".")&&strcmp(id,"..");}
static void cancel(void)
{
    http_cancel(&U.request); /* no callback: context remains static */
    if(U.fd>=0){A->fs_close(U.fd);U.fd=-1;}
    if(U.stage){pinsys_auto_stage_close(U.stage);U.stage=0;}
    if(U.state>=AS_DOWNLOAD)A->fs_remove(PIN_ROOT_CARD,PART);
    free(U.meta);U.meta=0;U.used=0;U.state=AS_NONE;U.progress=-1;
}
void pin_shell_auto_games_pause(void){if(U.state)pin_log("auto games: paused %s before launch",U.id);U.paused=1;cancel();}
void pin_shell_auto_games_resume(void){U.paused=0;U.next=psa_now_ms()+1000;U.cursor=0;}
void pin_shell_auto_games_idle(int on){U.idle=!!on;if(!on)cancel();}
void pin_shell_auto_games_set(int on){U.enabled=!!on;pin_log("auto games: %s",on?"enabled":"disabled");if(!on)cancel();else U.next=psa_now_ms()+5000;}
void ps_auto_manual(void){cancel();U.next=psa_now_ms()+60000;}
int ps_auto_manual_step(void)
{
    ps_auto_manual();int r=pinsys_auto_recover_step();
    if(r<0)pinsys_fail(PINSYS_E_CONFLICT,"Previous automatic update needs storage recovery");
    return r;
}
int pin_shell_auto_games_status(char *out,int cap,int *progress)
{
    int active=U.state>=AS_BASE;if(progress)*progress=U.progress;
    if(out&&cap>0){out[0]=0;if(active)snprintf(out,(size_t)cap,"Updating %.52s",U.title);}
    return active;
}
static int safe(void)
{
    if(!U.enabled||!U.idle||U.paused||ps_in_job||ps_store_busy()||!ps_card_ready()||!ps_net_online())return 0;
    if(A->size>=offsetof(struct pin_abi,job_status)+sizeof A->job_status&&A->job_status){
        struct pin_job_status job;memset(&job,0,sizeof job);job.size=sizeof job;
        if(A->job_status(&job)<0||job.state==PIN_JOB_RUNNING)return 0;
    }
    return 1;
}
static int snapshot_safe(const char *id,int engine)
{
    char ram[65];int n=psa_app_suspended(ram);if(n<0)return 0;
    if(n==1&&(engine||!strcmp(ram,id)))return 0;
    /* Includes disk snapshots. Unknown/overflow is deliberately not safe.
     * Only queried at selection/commit, never once per streamed chunk. */
    if(A->size<offsetof(struct pin_abi,app_suspend_list)+sizeof A->app_suspend_list||!A->app_suspend_list)return 0;
    struct pin_suspend_entry entries[49];n=A->app_suspend_list(entries,49,0);
    if(n<0||n>49)return 0;
    for(int i=0;i<n;i++)if(engine||!strcmp(entries[i].id,id))return 0;
    return 1;
}
static int identity(void)
{
    struct pinsys_store s;
    return pinsys_stores_generation()==U.stores&&
        !pinsys_store_get(U.store,&s)&&s.enabled&&!strcmp(s.id,U.sid)&&!strcmp(s.url,U.base);
}
static int disk_identity(void)
{
    char sid[40],oldurl[128];
    return identity()&&!pinsys_game_origin_info(U.id,sid,oldurl)&&!strcmp(sid,U.sid)&&pinsys_installed_version(U.id)==U.from;
}
static size_t space(http_req *r){(void)r;return U.quota;}
static int data(http_req *r,const void *p,size_t n)
{
    (void)r;if(n>U.quota)return -1;U.quota-=(unsigned)n;
    if(U.state==AS_DOWNLOAD){if(n>U.total-U.bytes||A->fs_write(U.fd,p,n)!=(int64_t)n)return -1;U.bytes+=n;U.progress=(int)(U.bytes*1000/U.total);}
    else {if(n>META_MAX-U.used)return -1;memcpy(U.meta+U.used,p,n);U.used+=n;U.meta[U.used]=0;}
    return 0;
}
static int response(http_req *r){return r->status==200&&(!r->content_length||r->content_length<0||(uint64_t)r->content_length<=(U.state==AS_DOWNLOAD?U.total:META_MAX))?0:-1;}
static void done(http_req *r,int err){U.error=err?err:(r->status==200?0:-1);U.done=1;}
static int get(const char *path,int state)
{
    free(U.meta);U.meta=0;U.used=0;U.done=0;U.error=0;U.state=state;
    if(state!=AS_DOWNLOAD){U.meta=malloc(META_MAX+1);if(!U.meta)return -1;U.meta[0]=0;}
    /* Package links must be relative to the authenticated origin. Do not send
     * the origin bearer to an unrelated CDN or follow a scheme-relative URL. */
    if(path[0]!='/'||path[1]=='/'||strchr(path,'\r')||strchr(path,'\n'))return -1;
    if(snprintf(U.url,sizeof U.url,"%s%s",U.base,path)>=(int)sizeof U.url)return -1;
    http_req_init(&U.request,"GET",U.url);U.request.headers=U.headers;U.request.bearer=U.token;
    U.request.max_retries=-1;U.request.on_headers=response;U.request.on_data=data;U.request.rx_space=space;U.request.on_done=done;
    return http_request(&U.request);
}
static int origin(const char *js,json_tok_t *t,int n)
{
    int o=json_obj_get(js,t,n,0,"origin");char id[40];
    return o>=0&&!json_get_str(js,t,n,o,"store_id",id,sizeof id)&&!strcmp(id,U.sid);
}
static int str(const char *js,json_tok_t *t,int n,int o,const char *key,const char *s)
{int k=json_obj_get(js,t,n,o,key);return k>=0&&json_streq(js,&t[k],s);}
static int nonresident(const char *js,json_tok_t *t,int n)
{
    int key=json_obj_get(js,t,n,0,"background"),on=0;
    if(key>=0&&(json_bool(js,&t[key],&on)||on))return 0;
    char category[48],presentation[24];json_get_str(js,t,n,0,"category",category,sizeof category);
    for(char *p=category;*p;p++)if(*p>='A'&&*p<='Z')*p=(char)(*p-'A'+'a');
    if(!strcmp(category,"screen savers")||!strcmp(category,"screensaver"))return 0;
    json_get_str(js,t,n,0,"presentation",presentation,sizeof presentation);
    return !presentation[0]||!strcmp(presentation,"modal")||!strcmp(presentation,"micro")||!strcmp(presentation,"fullscreen");
}
static int parse_detail(json_tok_t *t,int n)
{
    U.skip_reason="catalog identity";
    if(!origin(U.meta,t,n)||!str(U.meta,t,n,0,"id",U.id))return -1;
    int a=json_obj_get(U.meta,t,n,0,"versions"),found=0;int64_t v;
    for(int i=0;a>=0&&i<t[a].size;i++){int o=json_arr_get(t,n,a,i);char ch[8];
        if(json_get_int(U.meta,t,n,o,"version",&v)||v!=U.from)continue;
        if(!str(U.meta,t,n,o,"status","published")||json_get_str(U.meta,t,n,o,"channel",ch,sizeof ch)||(strcmp(ch,"stable")&&strcmp(ch,"dev"))){U.skip_reason="base status/channel";return 1;}
        snprintf(U.channel,sizeof U.channel,"%s",ch);found++;}
    if(found!=1){U.skip_reason="base version unknown";return 1;}
    U.to=U.from;
    U.skip_reason="no newer same-channel";
    for(int i=0;i<t[a].size;i++){int o=json_arr_get(t,n,a,i);int64_t sz;
        if(json_get_int(U.meta,t,n,o,"version",&v)||v<=U.to||v>INT_MAX||!str(U.meta,t,n,o,"status","published")||!str(U.meta,t,n,o,"channel",U.channel))continue;
        char minimum[40];if(json_get_str(U.meta,t,n,o,"sdk_min",minimum,sizeof minimum)||(!pinsys_sdk_minimum_ok(minimum)&&strcmp(minimum,"1.0.0"))){U.skip_reason="SDK minimum";continue;}
        if(json_get_int(U.meta,t,n,o,"size",&sz)||sz<=0||sz>PACKAGE_MAX||(json_get_str(U.meta,t,n,o,"sha256",U.expected_sha,sizeof U.expected_sha)||strlen(U.expected_sha)!=64))return -1;
        U.to=(int)v;U.expected_size=(uint64_t)sz;}
    if(U.to==U.from)return 1;
    pin_log("auto games: %s v%d -> v%d (%s)",U.id,U.from,U.to,U.channel);
    snprintf(U.headers,sizeof U.headers,"X-Pinstant-ABI: %u.%u\r\nX-Pinstant-Channel: %s\r\n",A->abi_major,A->abi_minor,U.channel);
    U.skip_reason="base manifest";
    char path[160];snprintf(path,sizeof path,"/api/v1/games/%s/versions/%d/manifest",U.id,U.from);
    return get(path,AS_MANIFEST);
}
static int parse_plan(json_tok_t *t,int n)
{
    int64_t v,sz;int o=json_obj_get(U.meta,t,n,0,"full");char path[1600],hash[65];int b=0,k=json_obj_get(U.meta,t,n,0,"withdrawn_from");
    if(!origin(U.meta,t,n)||!str(U.meta,t,n,0,"id",U.id)||!str(U.meta,t,n,0,"channel",U.channel)||k<0||json_bool(U.meta,&t[k],&b)||b||
       json_get_int(U.meta,t,n,0,"latest",&v)||v!=U.to||json_get_int(U.meta,t,n,o,"version",&v)||v!=U.to||
       json_get_int(U.meta,t,n,o,"size",&sz)||sz<=0||(uint64_t)sz!=U.expected_size||
       (json_get_str(U.meta,t,n,o,"sha256",hash,sizeof hash)||strlen(hash)!=64)||strcmp(hash,U.expected_sha)||
       json_get_str(U.meta,t,n,o,"url",path,sizeof path)<0||pinsys_needs_console_update(U.meta,t,n,0))return -1;
    U.total=(uint64_t)sz;U.bytes=0;snprintf(U.sha,sizeof U.sha,"%s",hash);
    U.fd=A->fs_open(PIN_ROOT_CARD,PART,PIN_O_WRITE|PIN_O_CREATE|PIN_O_TRUNC);if(U.fd<0)return -1;
    return get(path,AS_DOWNLOAD);
}
/* Called before http_poll, including when another caller drives pinsys_poll.
 * At most4KiB may reach our callbacks in one ordinary frame/idle slice. */
void ps_auto_before_http(void)
{
    U.quota=0;if(U.state&&(!safe()||!identity()))cancel();
    if(U.state)U.quota=4096;
}
static int candidate(void)
{
    struct pin_app_info app;struct pinsys_store s;char sid[40],url[128];
    if(U.cursor>=pin_shell_app_count()){U.cursor=0;U.next=psa_now_ms()+900000;ps_bridge_sweep_end();return 0;}
    if(!U.cursor)ps_bridge_sweep_begin(); /* bridged games: once a day per bridge (shell_bridge.c) */
    if(pin_shell_app_get(U.cursor++,&app)||(strcmp(app.type,"game")&&strcmp(app.type,"engine")&&strcmp(app.type,"app")&&strcmp(app.type,"bridge"))||!auto_id_ok(app.id))return 0;
    U.ordinary=!strcmp(app.type,"app");
    U.engine=!strcmp(app.type,"engine");if(!snapshot_safe(app.id,U.engine))return 0;
    if(!strcmp(app.type,"engine")){
        int needed=0;for(int i=0;i<pin_shell_app_count();i++){
            struct pin_app_info game;if(pin_shell_app_get(i,&game)||strcmp(game.type,"game")||!game.format[0])continue;
            const char *p=app.provides;size_t len=strlen(game.format);
            while(*p){const char *e=strchr(p,',');size_t z=e?(size_t)(e-p):strlen(p);if(z==len&&!memcmp(p,game.format,len))needed=1;if(!e)break;p=e+1;}
        }if(!needed)return 0;
    }
    if(pinsys_game_origin_info(app.id,sid,url)||!sid[0])return 0;
    int found=-1;for(int i=0;i<pinsys_store_count();i++)if(!pinsys_store_get(i,&s)&&s.enabled&&!strcmp(s.id,sid)){if(found>=0)return 0;found=i;}
    if(found<0||pinsys_store_get(found,&s))return 0;
    if(!ps_bridge_sweep_allows(found))return 0;
    U.from=pinsys_installed_version(app.id);if(U.from<=0)return 0;
    U.store=found;U.stores=pinsys_stores_generation();snprintf(U.sid,sizeof U.sid,"%s",sid);snprintf(U.base,sizeof U.base,"%s",s.url);
    snprintf(U.token,sizeof U.token,"%s",pinsys_store_token(found));snprintf(U.id,sizeof U.id,"%s",app.id);snprintf(U.title,sizeof U.title,"%s",app.title);
    snprintf(U.headers,sizeof U.headers,"%s",pinsys_abi_header());char path[180];snprintf(path,sizeof path,"/api/v1/games/%s",U.id);
    /* A bridge knows a newer version's size and hash only once it has built the
     * package: ask it to, but only when its source is past what is installed. */
    if(pinsys_store_is_bridge(found))snprintf(path,sizeof path,"/api/v1/games/%s?prepare=newer&from=%d",U.id,U.from);
    pin_log("auto games: checking %s v%d",U.id,U.from);
    return get(path,AS_DETAIL)<0?-1:1;
}
void ps_auto_poll(void)
{
    uint64_t now=psa_now_ms();
    if(!safe()){if(U.state)cancel();return;}
    if(U.state&&!identity())goto fail;
    if(!U.state){
        if(now<U.next||now<U.recovery_retry)return;
        int r=pinsys_auto_recover_step();if(r<0){U.recovery_retry=now+60000;pinsys_auto_recover_retry();return;}if(!r)return;
        if(candidate()<0)goto fail;return;
    }
    if(U.state==AS_BASE||U.state==AS_STAGE){
        int r=pinsys_auto_stage_step(U.stage);if(r<0){U.skip_reason=U.state==AS_BASE?"installed files differ":"package policy/integrity";if(r==PINSYS_E_FORMAT||r==PINSYS_E_VERIFY||r==PINSYS_E_CONSOLE||r==PINSYS_E_OLDER||r==PIN_E_BUSY)goto skip;goto fail;}U.progress=pinsys_auto_stage_progress(U.stage);
        if(U.state==AS_BASE&&r==1){char path[180];snprintf(path,sizeof path,"/api/v1/games/%s/update?from=%d&channel=%s",U.id,U.from,U.channel);if(get(path,AS_PLAN)<0)goto fail;}
        else if(U.state==AS_STAGE&&r==2)U.state=AS_COMMIT;return;
    }
    if(U.state==AS_HASH){char buf[4096];int64_t n=A->fs_read(U.fd,buf,sizeof buf);if(n<0)goto fail;
        if(n){sha256_update(&U.hash,buf,(size_t)n);return;}
        uint8_t digest[32];char hex[65];sha256_final(&U.hash,digest);sha256_hex(digest,hex);int e=A->fs_close(U.fd);U.fd=-1;
        if(e<0)goto fail;if(strcmp(hex,U.sha)||pinsys_auto_stage_package(U.stage,PART,U.to)<0)goto skip;U.state=AS_STAGE;return;
    }
    if(U.state==AS_COMMIT){if(!safe()||!disk_identity()||!snapshot_safe(U.id,U.engine)||pinsys_auto_stage_commit(U.stage)<0)goto fail;pin_log("auto games: committed %s v%d",U.id,U.to);ps_bridge_forget(U.id);cancel();ps_apps_rescan();U.next=now+1000;return;}
    if(!U.done)return;
    if(U.error)goto fail;
    if(U.state==AS_DOWNLOAD){int e=A->fs_sync(U.fd),c=A->fs_close(U.fd);U.fd=-1;if(e<0||c<0||U.bytes!=U.total)goto fail;
        U.fd=A->fs_open(PIN_ROOT_CARD,PART,PIN_O_READ);if(U.fd<0)goto fail;sha256_init(&U.hash);U.state=AS_HASH;return;}
    json_tok_t *t=malloc(sizeof *t*8192);int n=t?json_parse(U.meta,U.used,t,8192):-1,r=-1;
    if(n>0&&t[0].type==JSON_OBJ){
        if(U.state==AS_DETAIL)r=parse_detail(t,n);
        else if(U.state==AS_PLAN){U.skip_reason="update plan mismatch";r=parse_plan(t,n);}
        else if(U.state==AS_MANIFEST&&origin(U.meta,t,n)&&(!U.ordinary||nonresident(U.meta,t,n))){
            U.stage=pinsys_auto_stage_open(U.id,U.from);
            pinsys_auto_stage_origin(U.stage,U.base);
            if(U.stage&&!pinsys_auto_stage_trust(U.stage,U.meta)){U.state=AS_BASE;U.progress=0;r=0;}
        }
    }
    free(t);if(r<0)goto skip;if(r==1)goto skip;return;
skip:
    pin_log("auto: skip %.36s: %.22s",U.id,U.skip_reason?U.skip_reason:"policy/integrity");
    cancel();U.next=now+250;return;
fail:
    pin_log("auto games: deferred %s at step %d",U.id,U.state);
    cancel();U.next=now+60000; /* bounded retry, no modal error or toast */
}
