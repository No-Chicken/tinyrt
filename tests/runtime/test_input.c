#include "tinyrt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
static unsigned checks,failures;
#define CHECK(x) do {++checks;if(!(x)){++failures;fprintf(stderr,"FAIL line%d %s\n",__LINE__,#x);}} while(0)
static tinyrt_frame_t frame;
static unsigned exit_requests;
static int32_t request_exit(void) { ++exit_requests;return 0; }
static tinyrt_runtime_t *create_level(const char *name,uint32_t permissions,uint32_t level,tinyrt_status_t expected) {
    char path[1024];uint8_t bytes[8192];snprintf(path,sizeof(path),"%s/%s.wasm",FIXTURE_DIR,name);
    FILE *f=fopen(path,"rb");if(!f)exit(2);uint32_t n=(uint32_t)fread(bytes,1,sizeof(bytes),f);fclose(f);
    tinyrt_package_policy_t policy={1,permissions,2,100000,level};tinyrt_runtime_host_t host={0};
    static const tinyrt_device_api_t device={.app_exit=request_exit};host.device=&device;tinyrt_runtime_t *r=NULL;
    CHECK(tinyrt_runtime_create(bytes,n,&policy,&host,&r)==expected);return r;
}
static tinyrt_runtime_t *create(const char *name,uint32_t permissions,tinyrt_status_t expected) {
    return create_level(name,permissions,1,expected);
}
int main(void) {
    CHECK(tinyrt_runtime_system_init()==TINYRT_OK);size_t baseline=tinyrt_runtime_memory_used();
    tinyrt_runtime_t *r=create("input_subscribed",15,TINYRT_OK);
    if(r){CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_OK);
#ifdef TINYRT_INPUT_EVENTS_MASK
        CHECK(tinyrt_runtime_input_events(r)==0x38);
#endif
        for(int kind=3;kind<=5;++kind){CHECK(tinyrt_runtime_event(r,kind,10,20,0)==TINYRT_OK);
            CHECK(tinyrt_runtime_render(r,&frame)==TINYRT_OK&&frame.commands[0].rgb==(uint32_t)kind);}
        CHECK(tinyrt_runtime_event(r,3,-1,0,0)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,4,0,466,0)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,6,0,0,0)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,7,700,0,1000)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,1,0,0,0)==TINYRT_OK);
        tinyrt_runtime_destroy(r);}
    const char *keys[]={"input_key","input_key_only"};
    const char *motion[]={"input_motion_128","input_motion_184","input_motion_192","input_motion_248"};
    for(unsigned i=0;i<4;i++) {
        r=create(motion[i],15,TINYRT_OK);if(!r)continue;
        CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_OK);
        CHECK(tinyrt_runtime_event(r,7,-700,120,1000)==TINYRT_OK);
        CHECK(tinyrt_runtime_render(r,&frame)==TINYRT_OK&&frame.commands[0].rgb==7);
        CHECK(tinyrt_runtime_event(r,7,16001,0,0)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,7,0,-16001,0)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,7,0,0,16001)==TINYRT_INVALID_ARGUMENT);
        tinyrt_runtime_destroy(r);
    }
    const char *gamepad[]={"input_gamepad_256","input_gamepad_312","input_gamepad_376","input_gamepad_384","input_gamepad_504"};
    for(unsigned i=0;i<5;i++) {
        r=create(gamepad[i],15,TINYRT_OK);if(!r)continue;
        CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_OK);
        CHECK(tinyrt_runtime_event(r,8,0xFF00FFFF,(int32_t)0x81817F7Fu,0x1FFFF)==TINYRT_OK);
        CHECK(tinyrt_runtime_render(r,&frame)==TINYRT_OK&&frame.commands[0].rgb==8);
        CHECK(tinyrt_runtime_event(r,8,0,0,0)==TINYRT_OK);
        CHECK(tinyrt_runtime_event(r,8,1<<16,0,1<<16)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,8,0x00800000,0,0)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,8,0,0,2<<16)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,8,0,0,-1)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,7,0,0,1000)==((i==3||i==4)?TINYRT_OK:TINYRT_INVALID_ARGUMENT));
        tinyrt_runtime_destroy(r);
    }
    r=create("input_motion_248",15,TINYRT_OK);
    if(r){CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_OK);
        CHECK(tinyrt_runtime_event(r,8,0,0,1<<16)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,9,0,0,0)==TINYRT_INVALID_ARGUMENT);
        tinyrt_runtime_destroy(r);}
    for(unsigned i=0;i<2;i++){r=create(keys[i],15,TINYRT_OK);if(!r)continue;
        CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_OK);
        CHECK(tinyrt_runtime_event(r,6,1,1,0)==TINYRT_OK);
        CHECK(tinyrt_runtime_render(r,&frame)==TINYRT_OK&&frame.commands[0].rgb==6);
        CHECK(tinyrt_runtime_event(r,6,1,0,0)==TINYRT_OK);
        CHECK(tinyrt_runtime_event(r,6,0,1,0)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,6,1,2,0)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_event(r,6,1,1,1)==TINYRT_INVALID_ARGUMENT);
        if(i)CHECK(tinyrt_runtime_event(r,3,1,1,0)==TINYRT_INVALID_ARGUMENT);
        tinyrt_runtime_destroy(r);}
    r=create("backend_classic",0,TINYRT_VERIFY_FAILED);
    /* Zero permissions can query backend, but this fixture also imports DRAW. */
    CHECK(!r);
    r=create("backend_classic",1,TINYRT_OK);
    if(r){CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_OK);
        CHECK(tinyrt_runtime_render(r,&frame)==TINYRT_OK&&frame.commands[0].rgb==0);
        tinyrt_runtime_destroy(r);}
    const char *defaults[]={"pixel_valid","input_disabled"};
    for(unsigned i=0;i<2;++i){r=create(defaults[i],15,TINYRT_OK);if(!r)continue;
        CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_OK);
#ifdef TINYRT_INPUT_EVENTS_MASK
        CHECK(tinyrt_runtime_input_events(r)==0);
#endif
        CHECK(tinyrt_runtime_event(r,3,0,0,0)==TINYRT_INVALID_ARGUMENT);
        tinyrt_runtime_destroy(r);}
    r=create_level("edge_512",67,12,TINYRT_OK);
    if(r){
        CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_OK);
        CHECK(tinyrt_runtime_edge_owned(r));
        CHECK(tinyrt_runtime_input_events(r)==0x38);
        CHECK(tinyrt_runtime_event(r,9,0,0,0)==TINYRT_INVALID_ARGUMENT);
        CHECK(tinyrt_runtime_stop(r)==TINYRT_OK && !tinyrt_runtime_edge_owned(r));
        tinyrt_runtime_destroy(r);
    }
    r=create_level("edge_1024",3,12,TINYRT_OK);
    if(r){CHECK(tinyrt_runtime_init(r,466,466)!=TINYRT_OK);tinyrt_runtime_destroy(r);}
    CHECK(!create_level("exit_event",3,11,TINYRT_VERIFY_FAILED));
    r=create_level("exit_event",3,12,TINYRT_OK);
    if(r){CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_OK);
        CHECK(tinyrt_runtime_render(r,&frame)==TINYRT_OK && frame.count==1);
        CHECK(tinyrt_runtime_event(r,1,20,20,0)==TINYRT_OK && exit_requests==1);
        CHECK(tinyrt_runtime_render(r,&frame)==TINYRT_OK && frame.count==0);
        CHECK(tinyrt_runtime_event(r,1,22,21,0)==TINYRT_OK && exit_requests==1);
        CHECK(tinyrt_runtime_stop(r)==TINYRT_OK);
        tinyrt_runtime_destroy(r);}
    const char *bad[]={"input_bad_1","input_bad_8","input_bad_16","input_bad_32","input_bad_55","input_bad_65",
                       "input_bad_264","input_bad_512","input_bad_-1"};
    for(unsigned i=0;i<9;++i){r=create(bad[i],15,TINYRT_OK);if(!r)continue;
        CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_VERIFY_FAILED);tinyrt_runtime_destroy(r);}
    const char *stages[]={"input_event","input_render","input_stop"};
    for(unsigned i=0;i<3;++i){r=create(stages[i],15,TINYRT_OK);if(!r)continue;
        CHECK(tinyrt_runtime_init(r,466,466)==TINYRT_OK);
        if(i==0)CHECK(tinyrt_runtime_event(r,2,0,0,0)==TINYRT_VERIFY_FAILED);
        if(i==1)CHECK(tinyrt_runtime_render(r,&frame)==TINYRT_VERIFY_FAILED&&frame.count==0);
        if(i==2)CHECK(tinyrt_runtime_stop(r)==TINYRT_VERIFY_FAILED);
        tinyrt_runtime_destroy(r);}
    CHECK(!create("input_subscribed",13,TINYRT_VERIFY_FAILED));
    CHECK(tinyrt_runtime_memory_used()==baseline);tinyrt_runtime_system_shutdown();
    printf("INPUT checks=%u failures=%u\n",checks,failures);return failures?1:0;
}
