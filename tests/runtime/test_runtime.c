#include "tinyrt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int checks,failures;
#define CHECK(x) do { checks++; if(!(x)){failures++;printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#x);} }while(0)
static tinyrt_package_policy_t policy={1,15,2,100000};
static int32_t saved;
static int32_t get(void *c,uint32_t k,int32_t f){(void)c;(void)k;(void)f;return saved;}
static tinyrt_status_t set(void *c,uint32_t k,int32_t v){(void)c;(void)k;saved=v;return TINYRT_OK;}
static uint32_t now(void *c){(void)c;return 123;}
static tinyrt_runtime_host_t host={NULL,get,set,now};
static const char *fixture_directory=FIXTURE_DIR;
static unsigned char *bytes;static uint32_t size;
static void fixture(const char *name){char path[512];snprintf(path,sizeof(path),"%s/%s.wasm",fixture_directory,name);FILE*f=fopen(path,"rb");CHECK(f!=NULL);if(!f)exit(2);fseek(f,0,SEEK_END);size=(uint32_t)ftell(f);rewind(f);free(bytes);bytes=malloc(size);CHECK(bytes!=NULL);CHECK(fread(bytes,1,size,f)==size);fclose(f);}
static tinyrt_status_t read_bytes(void*c,uint32_t o,void*b,uint32_t n){(void)c;if(o>size||n>size-o)return TINYRT_IO_ERROR;memcpy(b,bytes+o,n);return TINYRT_OK;}
static tinyrt_status_t io_fail(void*c,uint32_t o,void*b,uint32_t n){(void)c;(void)o;(void)b;(void)n;return TINYRT_IO_ERROR;}
static void rejects(void){const char* names[]={"unknown","wasi","nomax","shared","huge","ctor","post","start","badsig","malformed","bulkfill","bulkcopy","bulkinit","datadrop","tablecopy","tablefill"};tinyrt_store_io_t io={0};io.read=read_bytes;for(unsigned i=0;i<sizeof(names)/sizeof(*names);i++){fixture(names[i]);CHECK(tinyrt_runtime_validate_wasm(NULL,&io,0,size,&policy)==TINYRT_VERIFY_FAILED);}fixture("valid");CHECK(tinyrt_runtime_validate_wasm(NULL,&io,0,size,&policy)==TINYRT_OK);io.read=io_fail;CHECK(tinyrt_runtime_validate_wasm(NULL,&io,0,size,&policy)==TINYRT_IO_ERROR);}
static void lifecycle(void){saved=0;size_t base=tinyrt_runtime_memory_used();for(int i=0;i<50;i++){fixture("valid");tinyrt_runtime_t*rt=NULL;CHECK(tinyrt_runtime_create(bytes,size,&policy,&host,&rt)==TINYRT_OK);if(!rt)continue;CHECK(tinyrt_runtime_memory_used()>base+65536);memset(bytes,0,size);CHECK(tinyrt_runtime_init(rt,466,466)==TINYRT_OK);CHECK(tinyrt_runtime_event(rt,1,10,20,0)==TINYRT_OK);static tinyrt_frame_t frame;memset(&frame,0xa5,sizeof(frame));CHECK(tinyrt_runtime_render(rt,&frame)==TINYRT_OK);CHECK(frame.count==3);CHECK(frame.commands[0].rgb==0x102030);CHECK(frame.commands[1].w==i+1);CHECK(!strcmp(frame.commands[2].text,"COUNT"));CHECK(saved==i+1);tinyrt_runtime_destroy(rt);CHECK(tinyrt_runtime_memory_used()==base);}}
/* Driver state exposes a missed reset even when the new guest initially reports
 * no credentials. Check the driver hooks directly, including cancellation order. */
static unsigned wifi_state, wifi_resets;
static int32_t configure_session(const char *ssid,uint32_t len,const char *password,uint32_t plen) {
    CHECK(!wifi_state && len==3 && memcmp(ssid,"STA",3)==0 && !password && !plen);
    wifi_state=1;
    return 0;
}
static int32_t start_request(const char *url,uint32_t len) {
    CHECK(wifi_state==1 && len==21 && memcmp(url,"https://example.test/",21)==0);
    wifi_state=2;
    return 0;
}
static int32_t read_request(void *dst,uint32_t cap) {(void)dst;(void)cap;return -3;}
static void cancel_request(void) { CHECK(wifi_state==2); wifi_state=1; }
static void reset_session(void) { CHECK(wifi_state==1); wifi_state=0; ++wifi_resets; }

static void wifi_session_lifecycle(void) {
    const tinyrt_device_api_t device={.wifi_configure=configure_session,.wifi_reset=reset_session,
        .https_get=start_request,.https_read=read_request,.https_cancel=cancel_request};
    const tinyrt_package_policy_t app_policy={1,TINYRT_PERMISSION_WIFI_CONFIG|TINYRT_PERMISSION_NETWORK,2,100000,7};
    const tinyrt_runtime_host_t app_host={.device=&device};
    tinyrt_store_io_t io={.read=read_bytes};
    enum { UNINITIALIZED, INIT_TRAP, RENDER_TRAP, STOP, DESTROY };
    for(unsigned mode=UNINITIALIZED;mode<=DESTROY;mode++) {
        fixture(mode==INIT_TRAP ? "wifi_init_trap" : "wifi_lifetime");
        unsigned before=wifi_resets;
        CHECK(tinyrt_runtime_validate_wasm(NULL,&io,0,size,&app_policy)==TINYRT_OK);
        tinyrt_runtime_t *rt=NULL;
        CHECK(tinyrt_runtime_create(bytes,size,&app_policy,&app_host,&rt)==TINYRT_OK);
        if(!rt) continue;
        if(mode!=UNINITIALIZED) {
            tinyrt_status_t rc=tinyrt_runtime_init(rt,466,466);
            CHECK(rc==(mode==INIT_TRAP ? TINYRT_VERIFY_FAILED : TINYRT_OK));
            CHECK(wifi_state==(mode==INIT_TRAP ? 0u : 2u));
            if(mode==RENDER_TRAP) {
                static tinyrt_frame_t frame;
                CHECK(tinyrt_runtime_render(rt,&frame)==TINYRT_VERIFY_FAILED);
                CHECK(!wifi_state);
            } else if(mode==STOP) {
                CHECK(tinyrt_runtime_stop(rt)==TINYRT_OK);
                CHECK(!wifi_state);
            }
        }
        tinyrt_runtime_destroy(rt);
        CHECK(!wifi_state && wifi_resets==before+(mode!=UNINITIALIZED));
    }
}

static void divide_by_zero(void) {
    fixture("divide");
    tinyrt_runtime_t *rt=NULL;
    CHECK(tinyrt_runtime_create(bytes,size,&policy,&host,&rt)==TINYRT_OK);
    if (!rt) return;
    CHECK(tinyrt_runtime_init(rt,466,466)==TINYRT_OK);
    CHECK(tinyrt_runtime_event(rt,1,0,0,0)==TINYRT_VERIFY_FAILED);
    CHECK(strstr(tinyrt_runtime_last_error(rt),"divide by zero")!=NULL);
    tinyrt_runtime_destroy(rt);
}

static int opens, closes;
static int32_t open_link(uint32_t flags) { CHECK(flags==1); ++opens; return 0; }
static int32_t close_link(void) { ++closes; return 0; }

static void link_lifetime(void)
{
    const tinyrt_device_api_t device={.link_open=open_link,.link_close=close_link};
    tinyrt_runtime_host_t app_host=host;
    app_host.device=&device;
    enum { DENIED, STOP, DESTROY, INIT_TRAP, RENDER_TRAP };
    for (unsigned mode=DENIED;mode<=RENDER_TRAP;mode++) {
        tinyrt_package_policy_t p={1,TINYRT_PERMISSION_STORAGE,2,100000,8};
        if (mode!=DENIED) p.permissions|=TINYRT_PERMISSION_REMOTE_INPUT;
        fixture(mode==INIT_TRAP ? "link_init_trap" : "link_open");
        tinyrt_runtime_t *rt=NULL;
        CHECK(tinyrt_runtime_create(bytes,size,&p,&app_host,&rt)==TINYRT_OK);
        if (!rt) continue;
        opens=closes=0;
        CHECK(tinyrt_runtime_init(rt,466,466)==(mode==INIT_TRAP?TINYRT_VERIFY_FAILED:TINYRT_OK));
        CHECK(saved==(mode==DENIED?-1:0));
        if (mode==DENIED) {
            CHECK(tinyrt_runtime_event(rt,14,0,0,0)==TINYRT_INVALID_ARGUMENT);
            CHECK(tinyrt_runtime_event(rt,15,0,0,0)==TINYRT_INVALID_ARGUMENT);
        } else if (mode==STOP) {
            CHECK(tinyrt_runtime_stop(rt)==TINYRT_OK);
            CHECK(closes==1);
        } else if (mode==RENDER_TRAP) {
            static tinyrt_frame_t frame;
            CHECK(tinyrt_runtime_render(rt,&frame)==TINYRT_VERIFY_FAILED);
            CHECK(closes==1);
        }
        tinyrt_runtime_destroy(rt);
        CHECK(opens==(mode!=DENIED) && closes==opens);
    }
}
static int32_t read_text(void *dst,uint32_t capacity)
{
    CHECK(capacity==128);
    memcpy(dst,"AB",2);
    return 2;
}

/* TEXT and EDIT carry the same source numbers: 0 pogo, 1 BLE, 2 USB cable. */
static void text_sources(void)
{
    const tinyrt_device_api_t device={.text_read=read_text};
    const tinyrt_package_policy_t p={1,TINYRT_PERMISSION_STORAGE|TINYRT_PERMISSION_REMOTE_INPUT,2,100000,8};
    tinyrt_runtime_host_t app_host=host;
    app_host.device=&device;
    fixture("text_event");
    tinyrt_runtime_t *rt=NULL;
    CHECK(tinyrt_runtime_create(bytes,size,&p,&app_host,&rt)==TINYRT_OK);
    if (!rt) return;
    CHECK(tinyrt_runtime_init(rt,466,466)==TINYRT_OK);
    for (int32_t source=0;source<=2;source++) {
        saved=-1;
        CHECK(tinyrt_runtime_event(rt,14,3,2,source)==TINYRT_OK);
        CHECK(saved==((source<<8)|2));
        CHECK(tinyrt_runtime_event(rt,TINYRT_EV_EDIT,0,0,source|TINYRT_EDIT_COMMIT)==TINYRT_OK);
    }
    saved=-1;
    CHECK(tinyrt_runtime_event(rt,14,0,2,3)==TINYRT_INVALID_ARGUMENT);
    CHECK(tinyrt_runtime_event(rt,14,0,2,-1)==TINYRT_INVALID_ARGUMENT);
    CHECK(tinyrt_runtime_event(rt,14,4,2,2)==TINYRT_INVALID_ARGUMENT);
    CHECK(tinyrt_runtime_event(rt,14,0,129,2)==TINYRT_INVALID_ARGUMENT);
    CHECK(saved==-1);
    CHECK(tinyrt_runtime_stop(rt)==TINYRT_OK);
    tinyrt_runtime_destroy(rt);
}
static void runtime_failures(void){divide_by_zero();const char*names[]={"spin","badkey","oob","overflow","noclear","badutf8"};for(unsigned i=0;i<sizeof(names)/sizeof(*names);i++){fixture(names[i]);tinyrt_runtime_t*rt=NULL;CHECK(tinyrt_runtime_create(bytes,size,&policy,&host,&rt)==TINYRT_OK);if(!rt)continue;CHECK(tinyrt_runtime_init(rt,466,466)==TINYRT_OK);static tinyrt_frame_t frame;memset(&frame,0xa5,sizeof(frame));if(i<2)CHECK(tinyrt_runtime_event(rt,1,10,20,0)==TINYRT_VERIFY_FAILED);else CHECK(tinyrt_runtime_render(rt,&frame)==TINYRT_VERIFY_FAILED&&frame.count==0);CHECK(tinyrt_runtime_last_error(rt)[0]!=0);CHECK(tinyrt_runtime_render(rt,&frame)==TINYRT_VERIFY_FAILED&&frame.count==0);tinyrt_runtime_destroy(rt);}}

static void examples(void){fixture_directory=EXAMPLE_DIR;const char*names[]={"counter-v1","counter-v2","color"};saved=7;uint32_t background=0;for(unsigned i=0;i<3;i++){fixture(names[i]);tinyrt_runtime_t*rt=NULL;CHECK(tinyrt_runtime_create(bytes,size,&policy,&host,&rt)==TINYRT_OK);if(!rt)continue;CHECK(tinyrt_runtime_init(rt,466,466)==TINYRT_OK);static tinyrt_frame_t f;CHECK(tinyrt_runtime_render(rt,&f)==TINYRT_OK);CHECK(f.count==(i==2?3u:5u));if(i==0){CHECK(!strcmp(f.commands[3].text,"7"));background=f.commands[0].rgb;}if(i==1){CHECK(!strcmp(f.commands[3].text,"8"));CHECK(f.commands[0].rgb!=background);}CHECK(tinyrt_runtime_event(rt,1,30,40,0)==TINYRT_OK);CHECK(tinyrt_runtime_render(rt,&f)==TINYRT_OK);if(i<2){CHECK(saved==(int32_t)(8+i));CHECK(!strcmp(f.commands[3].text,i==0?"8":"9"));}else CHECK(f.commands[0].rgb==0x9e2a2b);tinyrt_runtime_destroy(rt);}fixture_directory=FIXTURE_DIR;}

/* Built by SDK d82a4b0 before API Level existed. Verify the whole envelope,
 * validate imports, then instantiate the original Wasm on the desktop. */
static void legacy_packages(void)
{
    const char *names[]={"flappy","pixel_quest","wave_sim"};
    const tinyrt_package_verifier_t verifier={.validate_wasm=tinyrt_runtime_validate_wasm};
    const tinyrt_store_io_t io={.read=read_bytes};
    for (unsigned i=0;i<sizeof(names)/sizeof(names[0]);i++) {
        char path[512];
        snprintf(path,sizeof(path),"%s/../legacy-0.1.0/%s.trpkg",EXAMPLE_DIR,names[i]);
        FILE *file=fopen(path,"rb");
        CHECK(file!=NULL);
        if (!file) continue;
        fseek(file,0,SEEK_END);
        size=(uint32_t)ftell(file);
        rewind(file);
        free(bytes);
        bytes=malloc(size);
        if (!bytes) exit(2);
        CHECK(fread(bytes,1,size,file)==size);
        fclose(file);
        tinyrt_package_metadata_t meta;
        tinyrt_status_t result=tinyrt_package_inspect(&verifier,&io,0,size,&meta);
        CHECK(result==TINYRT_OK);
        if (result!=TINYRT_OK) continue;
        CHECK(meta.policy.min_api_level==1 && meta.aot_size>0);
        tinyrt_runtime_t *instance=NULL;
        CHECK(tinyrt_runtime_create(bytes+meta.wasm_offset,meta.wasm_size,
                                    &meta.policy,&host,&instance)==TINYRT_OK);
        if (instance) tinyrt_runtime_destroy(instance);
    }
}

int main(void){CHECK(tinyrt_runtime_system_init()==TINYRT_OK);rejects();lifecycle();wifi_session_lifecycle();link_lifetime();text_sources();runtime_failures();fixture("valid");tinyrt_runtime_t*rt=NULL;tinyrt_package_policy_t p=policy;p.permissions=0;CHECK(tinyrt_runtime_create(bytes,size,&p,&host,&rt)==TINYRT_VERIFY_FAILED);CHECK(rt==NULL);examples();legacy_packages();free(bytes);tinyrt_runtime_system_shutdown();CHECK(tinyrt_runtime_memory_used()==0);printf("runtime checks=%d failures=%d\n",checks,failures);return failures?1:0;}
