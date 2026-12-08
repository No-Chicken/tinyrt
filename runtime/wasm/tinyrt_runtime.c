/* WAMR is owned by one serialized worker; this module never touches LVGL. */
#include "tinyrt_runtime.h"
#define TINYRT_MIC_ABI_ONLY
#include "../../contracts/guest-v1.h"
#undef TINYRT_MIC_ABI_ONLY
#include "wasm_export.h"
#if WASM_ENABLE_AOT != 0
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable:4244) /* Pinned WAMR inline type accessors. */
#endif
#include "aot_runtime.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef union {
#ifdef _MSC_VER
    __declspec(align(16)) unsigned char alignment[16];
#else
    max_align_t alignment;
#endif
    struct { size_t size; } value;
} allocation_t;
static size_t allocated,peak_allocated;
static bool initialized, allocation_failed;
static unsigned live_instances;
size_t tinyrt_runtime_memory_used(void) { return allocated; }
size_t tinyrt_runtime_memory_peak(void) { return peak_allocated; }

#if WASM_ENABLE_AOT != 0
/* Conservative reservation covers Windows allocation granularity and ESP
 * cache-line rounding. Aliases share physical storage and count only once. */
static size_t mapping_charge(uint32_t size) { return ((size_t)size + 65535u) & ~(size_t)65535u; }
static bool mapping_reserve(void *ctx, uint32_t size)
{
    (void)ctx;
    if (!size || size > TINYRT_RUNTIME_HEAP_LIMIT) { allocation_failed=true;return false; }
    size_t charge=mapping_charge(size);
    if (allocated > TINYRT_RUNTIME_HEAP_LIMIT-charge) {
        allocation_failed=true;return false;
    }
    allocated+=charge;
    if(allocated>peak_allocated)peak_allocated=allocated;
    return true;
}
static void mapping_release(void *ctx, uint32_t size) { (void)ctx;allocated-=mapping_charge(size); }
#endif

static void *allocate(unsigned int n)
{
    if (n > TINYRT_RUNTIME_HEAP_LIMIT || allocated > TINYRT_RUNTIME_HEAP_LIMIT - n) {
        allocation_failed = true;
        return NULL;
    }
    allocation_t *h = calloc(1, sizeof(*h) + n);
    if (!h) { allocation_failed = true; return NULL; }
    h->value.size = n;
    allocated += n;
    if(allocated>peak_allocated) peak_allocated=allocated;
    return h + 1;
}
static void release(void *p)
{
    if (!p) return;
    allocation_t *h = (allocation_t *)p - 1;
    allocated -= h->value.size;
    free(h);
}
static void *usage_alloc(mem_alloc_usage_t usage, unsigned int n)
{
    (void)usage;
    return allocate(n);
}
static void usage_free(mem_alloc_usage_t usage, void *p)
{
    (void)usage;
    release(p);
}
static void *usage_realloc(mem_alloc_usage_t usage, bool mapped, void *p, unsigned int n)
{
    (void)usage;
    if (mapped) return NULL;
    if (!n) { release(p); return NULL; }
    void *next = allocate(n);
    if (next && p) {
        size_t old_size = ((allocation_t *)p - 1)->value.size;
        memcpy(next, p, old_size < n ? old_size : n);
        release(p);
    }
    return next;
}

struct tinyrt_runtime {
    uint8_t *bytes;
    wasm_module_t module;
    wasm_module_inst_t instance;
    wasm_exec_env_t env;
    wasm_function_inst_t functions[4];
    tinyrt_package_policy_t policy;
    tinyrt_runtime_host_t host;
    tinyrt_execution_guard_t guard;
    tinyrt_frame_t *frame;
    tinyrt_gfx_resources_t *gfx;
    uint32_t gfx_record_count,fb_w,fb_h,fb_scale;
    uint64_t gfx_work;
    bool gfx_open,gfx_rejected,fb_presented;
    int32_t width, height;
    uint32_t clock_interval_ms, callback, input_events, audio_requests, image_count;
    bool ready, failed, stopped, skipped, aot, edge_owned, exit_requested;
    uint32_t hardware_events, mic_flags;
    uint32_t opus_pcm_bytes;
    bool opus_decoder;
    uint32_t last_accessory_send_ms;
    bool accessory_sent, https_active, wifi_configured, link_opened, text_pending;
    uint32_t http_handles, ws_handles, sock_handles, net_total_ms, net_idle_ms;
    bool peer_opened;
    uint32_t peer_channel;
    uint32_t log_since_ms, log_count, log_dropped;
    char error[192];
};

static bool utf8(const uint8_t *p, uint32_t n, bool allow_controls)
{
    uint32_t i = 0;
    while (i < n) {
        uint32_t c = p[i++], trailing = 0, minimum = 0;
        if (c < 0x80) { if (!allow_controls && (c < 0x20 || c == 0x7f)) return false; continue; }
        if (c >= 0xc2 && c <= 0xdf) { c &= 31; trailing = 1; minimum = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { c &= 15; trailing = 2; minimum = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { c &= 7; trailing = 3; minimum = 0x10000; }
        else return false;
        if (trailing > n - i) return false;
        while (trailing--) {
            if ((p[i] & 0xc0) != 0x80) return false;
            c = (c << 6) | (p[i++] & 63);
        }
        if (c < minimum || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) return false;
    }
    return true;
}
static tinyrt_runtime_t *context(wasm_exec_env_t e)
{
    return wasm_runtime_get_user_data(e);
}
static int32_t fail(tinyrt_runtime_t *r, const char *why)
{
    r->failed = true;
    snprintf(r->error, sizeof(r->error), "%s", why);
    wasm_runtime_set_exception(r->instance, why);
    return -1;
}
static bool level10(const tinyrt_runtime_t *r)
{
    return r->policy.min_api_level>=10;
}
/* Level 10 允许应用处理普通参数和阶段错误；内存越界仍由 fail 终止。 */
static int32_t invalid_call(tinyrt_runtime_t *r,const char *why)
{
    return level10(r) ? -1 : fail(r,why);
}
static bool media_stage(const tinyrt_runtime_t *r)
{
    return r->callback<=1 || (level10(r) && r->callback==2);
}
static bool read_stage(const tinyrt_runtime_t *r)
{
    return r->callback==1 || (level10(r) && r->callback<=2);
}
static bool permission(tinyrt_runtime_t *r, uint32_t required)
{
    if (r->policy.permissions & required) return true;
    fail(r, "host permission denied");
    return false;
}
static tinyrt_draw_command_t *command(tinyrt_runtime_t *r, uint32_t kind)
{
    if (!permission(r, TINYRT_PERMISSION_DRAW)) return NULL;
    if (!r->frame) { invalid_call(r, "draw outside render"); return NULL; }
    if (r->skipped) { invalid_call(r, "draw after skip"); return NULL; }
    if (r->frame->count >= tinyrt_limits_for_level(r->policy.min_api_level).commands) {
        invalid_call(r, "frame command limit exceeded"); return NULL;
    }
    if (r->frame->count == 0 && kind != TINYRT_DRAW_CLEAR) {
        invalid_call(r, "frame must start with clear"); return NULL;
    }
    if (r->gfx_open) { invalid_call(r,"legacy command in open raster batch"); return NULL; }
    if (r->frame->count == 0) { r->frame->pixel_bytes = 0; r->frame->gfx_bytes=0; r->frame->gfx_resources=NULL; r->frame->gfx_flags=0; r->frame->damage_count=0; }
    tinyrt_draw_command_t *c = &r->frame->commands[r->frame->count++];
    memset(c, 0, sizeof(*c));
    c->kind = kind;
    return c;
}
static int32_t draw_clear(wasm_exec_env_t e, uint32_t rgb)
{
    tinyrt_runtime_t *r = context(e);
    tinyrt_draw_command_t *c = command(r, TINYRT_DRAW_CLEAR);
    if (!c) return -1;
    c->rgb = rgb & 0xffffff;
    return 0;
}
static int32_t draw_rect(wasm_exec_env_t e, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb)
{
    tinyrt_runtime_t *r = context(e);
    if (x < 0 || y < 0 || w < 0 || h < 0 || x > r->width || y > r->height
        || w > r->width - x || h > r->height - y) return invalid_call(r, "rectangle out of bounds");
    tinyrt_draw_command_t *c = command(r, TINYRT_DRAW_RECT);
    if (!c) return -1;
    c->x = x; c->y = y; c->w = w; c->h = h; c->rgb = rgb & 0xffffff;
    return 0;
}
static int32_t draw_text(wasm_exec_env_t e, int32_t x, int32_t y, uint32_t ptr, uint32_t len, uint32_t rgb)
{
    tinyrt_runtime_t *r = context(e);
    if (x < 0 || y < 0 || x >= r->width || y >= r->height || !len || len > tinyrt_limits_for_level(r->policy.min_api_level).text_bytes)
        return invalid_call(r, "text bounds or length invalid");
    if (!wasm_runtime_validate_app_addr(r->instance, ptr, len)) return fail(r, "text memory out of bounds");
    const uint8_t *p = wasm_runtime_addr_app_to_native(r->instance, ptr);
    if (!p) return fail(r,"text memory unavailable");
    if (!utf8(p, len, false)) return invalid_call(r, "text is not displayable UTF-8");
    tinyrt_draw_command_t *c = command(r, TINYRT_DRAW_TEXT);
    if (!c) return -1;
    c->x = x; c->y = y; c->rgb = rgb & 0xffffff;
    memcpy(c->text, p, len);
    return 0;
}
static bool rectangle(tinyrt_runtime_t *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    return x >= 0 && y >= 0 && w > 0 && h > 0 && x < r->width && y < r->height
        && w <= r->width - x && h <= r->height - y;
}
static int32_t draw_round_rect(wasm_exec_env_t e, int32_t x, int32_t y, int32_t w, int32_t h,
                               int32_t radius, uint32_t rgb)
{
    tinyrt_runtime_t *r = context(e);
    if (!rectangle(r,x,y,w,h) || radius < 0 || radius > w / 2 || radius > h / 2)
        return invalid_call(r, "rounded rectangle bounds or radius invalid");
    tinyrt_draw_command_t *c = command(r,TINYRT_DRAW_ROUND_RECT);
    if (!c) return -1;
    c->x=x; c->y=y; c->w=w; c->h=h; c->radius=radius; c->rgb=rgb & 0xffffff;
    return 0;
}
static int32_t draw_arc(wasm_exec_env_t e, int32_t x, int32_t y, int32_t radius,
                       int32_t thickness, int32_t start, int32_t end, uint32_t rgb)
{
    tinyrt_runtime_t *r = context(e);
    if (radius <= 0 || thickness <= 0 || thickness > radius || start < 0 || end < start || end > 360
        || (int64_t)x-radius < 0 || (int64_t)y-radius < 0
        || (int64_t)x+radius >= r->width || (int64_t)y+radius >= r->height)
        return invalid_call(r, "arc bounds or style invalid");
    tinyrt_draw_command_t *c = command(r,TINYRT_DRAW_ARC);
    if (!c) return -1;
    c->x=x; c->y=y; c->radius=radius; c->thickness=thickness;
    c->start_angle=start; c->end_angle=end; c->rgb=rgb & 0xffffff;
    return 0;
}
static bool wrap_text_valid(const uint8_t *text, uint32_t length)
{
    if (!utf8(text, length, true)) return false;
    for (uint32_t i = 0; i < length; ++i) {
        uint8_t c = text[i];
        if ((c < 0x20 && c != '\n') || c == 0x7f) return false;
    }
    return true;
}

static int32_t draw_text_box(wasm_exec_env_t e, int32_t x, int32_t y, int32_t w, int32_t h,
                            uint32_t ptr, uint32_t len, uint32_t rgb, int32_t font, int32_t align)
{
    tinyrt_runtime_t *r = context(e);
    int32_t allowed_flags = r->policy.min_api_level >= 5 ? TINYRT_TEXT_WRAP : 0;
    if (!rectangle(r,x,y,w,h) || !len || len > tinyrt_limits_for_level(r->policy.min_api_level).text_bytes
        || font < 0 || !tinyrt_font_valid(r->policy.min_api_level, (uint32_t)font) ||
        align < 0 || (align & ~allowed_flags) > 2)
        return invalid_call(r, "text box bounds or style invalid");
    if (!wasm_runtime_validate_app_addr(r->instance,ptr,len)) return fail(r,"text memory out of bounds");
    const uint8_t *p = wasm_runtime_addr_app_to_native(r->instance,ptr);
    if (!p) return fail(r,"text memory unavailable");
    if ((align & TINYRT_TEXT_WRAP) ? !wrap_text_valid(p,len) : !utf8(p,len,false))
        return invalid_call(r,"text is not displayable UTF-8");
    tinyrt_draw_command_t *c = command(r,TINYRT_DRAW_TEXT_BOX);
    if (!c) return -1;
    c->x=x; c->y=y; c->w=w; c->h=h; c->font_px=font; c->align=align; c->rgb=rgb & 0xffffff;
    memcpy(c->text,p,len);
    return 0;
}
static int32_t image_command(tinyrt_runtime_t *r,uint32_t kind,int32_t x,int32_t y,int32_t w,int32_t h,
                             int32_t sw,int32_t sh,uint32_t ptr,uint32_t len)
{
    if (r->image_count>=tinyrt_limits_for_level(r->policy.min_api_level).images)
        return invalid_call(r,"image count limit exceeded");
    if (len>TINYRT_FRAME_MAX_PIXEL_BYTES || (r->image_count && r->frame->pixel_bytes>TINYRT_FRAME_MAX_PIXEL_BYTES-len))
        return invalid_call(r,"frame pixel byte limit exceeded");
    if (!wasm_runtime_validate_app_addr(r->instance,ptr,len)) return fail(r,"pixel memory out of bounds");
    const uint8_t *p=wasm_runtime_addr_app_to_native(r->instance,ptr);
    if (!p) return fail(r,"pixel memory unavailable");
    tinyrt_draw_command_t *c=command(r,kind);
    if (!c) return -1;
    c->x=x;c->y=y;c->w=w;c->h=h;c->source_w=sw;c->source_h=sh;
    c->pixel_offset=r->frame->pixel_bytes;
    memcpy(r->frame->pixels+c->pixel_offset,p,len);
    r->frame->pixel_bytes+=len;
    r->image_count++;
    return 0;
}
static int32_t draw_rgb565(wasm_exec_env_t e, int32_t x, int32_t y, int32_t w, int32_t h,
                           uint32_t ptr, uint32_t len)
{
    tinyrt_runtime_t *r=context(e);
    if (!permission(r,TINYRT_PERMISSION_DRAW)) return -1;
    if (!r->frame || r->skipped) return invalid_call(r,"pixels outside drawing render");
    /* Bound dimensions before multiplication; negative i32/large u32 bit
     * patterns must never wrap into a small copy length. */
    if (!rectangle(r,x,y,w,h) || w>256 || h>240 || len!=(uint32_t)w*(uint32_t)h*2u)
        return invalid_call(r,"pixel bounds or length invalid");
    return image_command(r,TINYRT_DRAW_RGB565,x,y,w,h,0,0,ptr,len);
}
static int32_t draw_skip(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if (!permission(r,TINYRT_PERMISSION_DRAW)) return -1;
    if (!r->frame || r->frame->count || r->skipped) return invalid_call(r,"skip must be the only render operation");
    r->skipped=true;return 0;
}
static int32_t draw_rgb565_scaled(wasm_exec_env_t e,int32_t x,int32_t y,int32_t w,int32_t h,
                                 int32_t sw,int32_t sh,uint32_t ptr,uint32_t len)
{
    tinyrt_runtime_t *r=context(e);
    if (!permission(r,TINYRT_PERMISSION_DRAW)) return -1;
    if (!r->frame || r->skipped) return invalid_call(r,"pixels outside drawing render");
    if (!rectangle(r,x,y,w,h) || sw<1 || sw>256 || sh<1 || sh>240 ||
        len!=(uint32_t)sw*(uint32_t)sh*2u) return invalid_call(r,"scaled pixel bounds or length invalid");
    return image_command(r,TINYRT_DRAW_RGB565_SCALED,x,y,w,h,sw,sh,ptr,len);
}
static int32_t asset_read(wasm_exec_env_t e,uint32_t offset,uint32_t ptr,uint32_t len)
{
    tinyrt_runtime_t *r=context(e);
    if (r->callback>1 || len>4096 || !r->host.asset_read) return invalid_call(r,"resource read callback or length invalid");
    if (!wasm_runtime_validate_app_addr(r->instance,ptr,len)) return fail(r,"resource destination out of bounds");
    void *p=wasm_runtime_addr_app_to_native(r->instance,ptr);
    if (!p) return fail(r,"resource destination out of bounds");
    tinyrt_status_t result=r->host.asset_read(r->host.ctx,offset,p,len);
    if (result==TINYRT_INVALID_ARGUMENT) return invalid_call(r,"resource read out of bounds or failed");
    if (result!=TINYRT_OK) return fail(r,"resource read out of bounds or failed");
    return (int32_t)len;
}
static int32_t audio_play(wasm_exec_env_t e,uint32_t offset,uint32_t length,uint32_t rate)
{
    tinyrt_runtime_t *r=context(e);
    if (!permission(r,TINYRT_PERMISSION_AUDIO)) return -1;
    if (!media_stage(r) || !length || (length&1u) || length>TINYRT_AUDIO_MAX_BYTES ||
        rate!=TINYRT_AUDIO_SAMPLE_RATE || offset>UINT32_MAX-length)
        return invalid_call(r,"audio callback, range or format invalid");
    if (r->audio_requests>=4) return 1;
    ++r->audio_requests;
    if (!r->host.audio_play) return 1;
    tinyrt_status_t result=r->host.audio_play(r->host.ctx,offset,length,rate);
    if (result==TINYRT_BUSY) return 1;
    if (result==TINYRT_INVALID_ARGUMENT) return invalid_call(r,"audio resource range or host failed");
    if (result!=TINYRT_OK) return fail(r,"audio resource range or host failed");
    return 0;
}
static int32_t haptic_pulse(wasm_exec_env_t e,uint32_t strength,uint32_t duration_ms)
{
    tinyrt_runtime_t *r=context(e);
    if (!permission(r,TINYRT_PERMISSION_HAPTIC)) return -1;
    if (!media_stage(r) || !strength || strength>100 || !duration_ms ||
        duration_ms>TINYRT_HAPTIC_MAX_DURATION_MS)
        return invalid_call(r,"haptic callback, strength or duration invalid");
    if (!r->host.haptic_pulse) return 1;
    tinyrt_status_t result=r->host.haptic_pulse(r->host.ctx,strength,duration_ms);
    if (result==TINYRT_BUSY) return 1;
    return result==TINYRT_OK ? 0 : fail(r,"haptic host failed");
}
static int32_t haptic_stop(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if (!permission(r,TINYRT_PERMISSION_HAPTIC)) return -1;
    if (!media_stage(r)) return invalid_call(r,"haptic stop callback invalid");
    if (!r->host.haptic_stop) return 1;
    tinyrt_status_t result=r->host.haptic_stop(r->host.ctx);
    if (result==TINYRT_BUSY) return 1;
    return result==TINYRT_OK ? 0 : fail(r,"haptic stop host failed");
}
static int32_t clock_interval(wasm_exec_env_t e, int32_t ms)
{
    tinyrt_runtime_t *r=context(e);
    if (!permission(r,TINYRT_PERMISSION_CLOCK)) return -1;
    if (r->callback>1 || ms<1 || ms>1000) return invalid_call(r,"clock interval or callback invalid");
    r->clock_interval_ms=(uint32_t)ms;return 0;
}
static uint32_t kv_capacity(const tinyrt_runtime_t *r)
{
    uint32_t limit = tinyrt_limits_for_level(r->policy.min_api_level).kv_keys;
    return r->host.kv_keys && r->host.kv_keys < limit ? r->host.kv_keys : limit;
}
static int32_t kv_get(wasm_exec_env_t e, uint32_t key, int32_t fallback)
{
    tinyrt_runtime_t *r = context(e);
    if (!permission(r, TINYRT_PERMISSION_STORAGE)) return -1;
    if (key >= kv_capacity(r) || !r->host.kv_get) return invalid_call(r, "key or storage callback invalid");
    return r->host.kv_get(r->host.ctx, key, fallback);
}
static int32_t app_exit(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    const tinyrt_device_api_t *d=r->host.device;
    if (r->callback != 1 || !d || !d->app_exit) return -1;
    if (r->exit_requested) return 0;
    int32_t rc=d->app_exit();
    if (rc==0) r->exit_requested=true;
    return rc;
}
static int32_t input_events(wasm_exec_env_t e, uint32_t mask)
{
    tinyrt_runtime_t *r=context(e);
    if (!permission(r,TINYRT_PERMISSION_INPUT)) return -1;
    /* MOTION=0x80 与 GAMEPAD=0x100 可以叠加在任何触摸/按键组合上。 */
    const uint32_t edge_mask = r->policy.min_api_level >= 12 ? 0x200u : 0;
    uint32_t pointer_mask = mask & ~(128u | 256u | edge_mask);
    if (r->callback > (level10(r) ? 1u : 0u) || (pointer_mask != 0 && pointer_mask != 56 && pointer_mask != 64 && pointer_mask != 120))
        return invalid_call(r,"input subscription or callback invalid");
    r->edge_owned=(mask & edge_mask) != 0;
    r->input_events=(mask & ~edge_mask) | (r->edge_owned ? 0x38u : 0u);
    return 0;
}
static int32_t kv_set(wasm_exec_env_t e, uint32_t key, int32_t value)
{
    tinyrt_runtime_t *r = context(e);
    if (!permission(r, TINYRT_PERMISSION_STORAGE)) return -1;
    if (key >= kv_capacity(r) || !r->host.kv_set) return invalid_call(r, "key or storage callback invalid");
    if (r->host.kv_set(r->host.ctx, key, value) != TINYRT_OK) return fail(r, "storage callback failed");
    return 0;
}
static uint32_t now_ms(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r = context(e);
    if (!permission(r, TINYRT_PERMISSION_CLOCK)) return 0;
    if (!r->host.now_ms) { fail(r, "clock callback missing"); return 0; }
    return r->host.now_ms(r->host.ctx);
}
/* WAMR sorts this table in place. Keep lexical order so the parallel policy
 * tables retain their association after native registration. */
/* Validate Guest memory before converting offsets into native pointers. */
static void *guest_span(tinyrt_runtime_t *r,uint32_t ptr,uint32_t size)
{
    if(!wasm_runtime_validate_app_addr(r->instance,ptr,size)) {
        fail(r,"guest buffer outside linear memory");
        return NULL;
    }
    return wasm_runtime_addr_app_to_native(r->instance,ptr);
}
static bool valid_url_after(const char *url,uint32_t length,unsigned prefix,bool strict)
{
    if(length<=prefix) return false;
    bool authority=true;
    for(unsigned i=prefix;i<length;i++) {
        unsigned char c=(unsigned char)url[i];
        if(c<=0x20 || c>=0x7f || c=='\\' || c=='#') return false;
        if(authority && (c=='/' || c=='?')) {
            if(i==prefix) return false;
            authority=false;
        }
        if(authority && (c=='@' || (strict && c=='%'))) return false;
    }
    return true;
}
static bool valid_https_url(const char *url,uint32_t length)
{
    return length>8 && !memcmp(url,"https://",8) && valid_url_after(url,length,8,true);
}
/* Level 9 accepts plain and TLS schemes; userinfo stays rejected. */
static bool valid_scheme_url(const char *url,uint32_t length,const char *plain,const char *tls)
{
    size_t a=strlen(plain),b=strlen(tls);
    if(length>b && !memcmp(url,tls,b)) return valid_url_after(url,length,(unsigned)b,false);
    if(length>a && !memcmp(url,plain,a)) return valid_url_after(url,length,(unsigned)a,false);
    return false;
}
/* Zero or more "Name: value\r\n" lines of printable ASCII. */
static bool valid_headers(const char *h,uint32_t length)
{
    uint32_t i=0;
    while(i<length) {
        uint32_t start=i;
        bool colon=false;
        while(i<length && h[i]!='\r') {
            unsigned char c=(unsigned char)h[i];
            if(c<0x20 || c>=0x7f) return false;
            if(c==':' && i>start) colon=true;
            if(!colon && (c==' ' || c=='\t')) return false;
            i++;
        }
        if(!colon || i+1>=length || h[i+1]!='\n') return false;
        i+=2;
    }
    return true;
}

/* Level 9 handles belong to the session that opened them. */
static void release_net(tinyrt_runtime_t *r)
{
    const tinyrt_device_api_t *d=r->host.device;
    for(int32_t h=1;h<32;h++) {
        uint32_t bit=1u<<h;
        if((r->http_handles&bit) && d && d->http_close) d->http_close(h);
        if((r->ws_handles&bit) && d && d->ws_close) d->ws_close(h);
        if((r->sock_handles&bit) && d && d->sock_close) d->sock_close(h);
    }
    r->http_handles=r->ws_handles=r->sock_handles=0;
}

static void release_https(tinyrt_runtime_t *r)
{
    if(r->https_active) {
        r->host.device->https_cancel();
        r->https_active=false;
    }
}

static int32_t https_cancel(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_NETWORK)) return -1;
    if(r->callback>1) return invalid_call(r,"invalid HTTPS cancel phase");
    release_https(r);
    return 0;
}

static bool wifi_hex_psk(const char *password)
{
    for(unsigned i=0;i<64;i++) {
        char c=password[i];
        if(!((c>='0' && c<='9') || (c>='A' && c<='F') || (c>='a' && c<='f'))) return false;
    }
    return true;
}

static int32_t wifi_configure(wasm_exec_env_t e,uint32_t ssid_ptr,uint32_t ssid_len,
                              uint32_t password_ptr,uint32_t password_len)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_WIFI_CONFIG)) return -1;
    if(r->callback>1) return invalid_call(r,"invalid Wi-Fi configuration phase");
    if(ssid_len>32 || (!ssid_len && password_len) || password_len>64 ||
       (password_len && password_len<8)) return -1;

    const char *ssid=ssid_len ? guest_span(r,ssid_ptr,ssid_len) : NULL;
    if(ssid_len && (!ssid || memchr(ssid,0,ssid_len))) return -1;
    const char *password=password_len ? guest_span(r,password_ptr,password_len) : NULL;
    if(password_len && (!password || memchr(password,0,password_len))) return -1;
    if(password_len==64 && !wifi_hex_psk(password)) return -1;

    const tinyrt_device_api_t *d=r->host.device;
    if(!d || !d->wifi_configure || !d->wifi_reset) return -2;
    if(!ssid_len) {
        if(!r->wifi_configured) return 0;
        release_https(r);
        release_net(r);
    } else if(r->https_active || r->http_handles || r->ws_handles || r->sock_handles) return -2;
    /* Level 13: the peer radio decides its channel at open; keep it stable. */
    if(r->peer_opened) return -2;
    int32_t result=d->wifi_configure(ssid,ssid_len,password,password_len);
    if(!result) r->wifi_configured=ssid_len!=0;
    return result;
}

static int32_t wifi_status(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_WIFI_CONFIG)) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    if(!d || !d->wifi_status) return -2;
    return r->wifi_configured ? d->wifi_status() : 0;
}

static int32_t https_get(wasm_exec_env_t e,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_NETWORK)) return -1;
    if(r->callback>1) return invalid_call(r,"invalid HTTPS request phase");
    if(!length || length>TINYRT_HTTPS_URL_MAX_BYTES) return -1;
    const char *url=guest_span(r,ptr,length);
    if(!url || !valid_https_url(url,length)) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    if(!r->wifi_configured || r->https_active || !d || !d->https_get || !d->https_read || !d->https_cancel) return -2;
    int32_t rc=d->https_get(url,length);
    r->https_active=rc==0;
    return rc;
}

static int32_t https_read(wasm_exec_env_t e,uint32_t ptr,uint32_t capacity)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_NETWORK)) return -1;
    if(r->callback>2 || !capacity || capacity>TINYRT_HTTPS_BODY_MAX_BYTES)
        return invalid_call(r,"invalid HTTPS read phase or capacity");
    if(!r->https_active) return -1;
    void *dst=guest_span(r,ptr,capacity);
    if(!dst) return -1;
    int32_t rc=r->host.device->https_read(dst,capacity);
    if(rc!=TINYRT_HTTPS_PENDING && rc!=TINYRT_HTTPS_SHORT_BUFFER) r->https_active=false;
    return rc;
}

/* Level 9 network. Invalid use returns -1 instead of trapping; only spans
 * outside linear memory trap. Handles are 1..N and private to the session. */
static bool net_ready(tinyrt_runtime_t *r)
{
    return permission(r,TINYRT_PERMISSION_NETWORK) && r->callback<=2;
}
static uint32_t net_total(const tinyrt_runtime_t *r)
{
    return r->net_idle_ms ? r->net_total_ms : TINYRT_NET_TOTAL_DEFAULT_MS;
}
static uint32_t net_idle(const tinyrt_runtime_t *r)
{
    return r->net_idle_ms ? r->net_idle_ms : TINYRT_NET_IDLE_DEFAULT_MS;
}
static bool owned(uint32_t mask,int32_t handle)
{
    return handle>0 && handle<32 && (mask&(1u<<handle));
}
/* Optional borrowed span; zero length ignores the pointer. */
static bool span(tinyrt_runtime_t *r,uint32_t ptr,uint32_t length,const void **out)
{
    *out=length ? guest_span(r,ptr,length) : NULL;
    return !length || *out;
}

static int32_t net_timeout(wasm_exec_env_t e,uint32_t total_ms,uint32_t idle_ms)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r) || total_ms>TINYRT_NET_TOTAL_MAX_MS || (total_ms && total_ms<TINYRT_NET_IDLE_MIN_MS) ||
       idle_ms<TINYRT_NET_IDLE_MIN_MS || idle_ms>TINYRT_NET_IDLE_MAX_MS) return -1;
    r->net_total_ms=total_ms;
    r->net_idle_ms=idle_ms;
    return 0;
}

static int32_t http_request(wasm_exec_env_t e,uint32_t method,uint32_t url_ptr,uint32_t url_len,
                            uint32_t headers_ptr,uint32_t headers_len,uint32_t body_ptr,uint32_t body_len)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r)) return -1;
    const bool stream=(method&TINYRT_HTTP_STREAM_BODY)!=0;
    if((method&~(TINYRT_HTTP_METHOD_MASK|TINYRT_HTTP_STREAM_BODY)) || (method&TINYRT_HTTP_METHOD_MASK)>TINYRT_HTTP_HEAD ||
       !url_len || url_len>TINYRT_HTTP_URL_MAX_BYTES || headers_len>TINYRT_HTTP_HEADERS_MAX_BYTES ||
       (!stream && body_len>TINYRT_HTTP_BODY_MAX_BYTES)) return -1;
    const void *url,*headers,*body=NULL;
    if(!span(r,url_ptr,url_len,&url) || !valid_scheme_url(url,url_len,"http://","https://")) return -1;
    if(!span(r,headers_ptr,headers_len,&headers) || (headers_len && !valid_headers(headers,headers_len))) return -1;
    if(!stream && !span(r,body_ptr,body_len,&body)) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    if(!r->wifi_configured || !d || !d->http_request || !d->http_read || !d->http_close) return -2;
    int32_t h=d->http_request(method,url,url_len,headers,headers_len,body,body_len,net_total(r),net_idle(r));
    if(h>0 && h<32) r->http_handles|=1u<<h;
    return h;
}

static int32_t http_write(wasm_exec_env_t e,int32_t h,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r) || !owned(r->http_handles,h) || length>TINYRT_NET_IO_MAX_BYTES) return -1;
    const void *data;
    if(!span(r,ptr,length,&data)) return -1;
    return r->host.device->http_write ? r->host.device->http_write(h,data,length) : -1;
}

static int32_t http_status(wasm_exec_env_t e,int32_t h)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_NETWORK) || !owned(r->http_handles,h)) return -1;
    return r->host.device->http_status ? r->host.device->http_status(h) : -2;
}

static int32_t http_read(wasm_exec_env_t e,int32_t h,uint32_t ptr,uint32_t capacity)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r) || !owned(r->http_handles,h) || !capacity || capacity>TINYRT_NET_IO_MAX_BYTES) return -1;
    void *dst=guest_span(r,ptr,capacity);
    return dst ? r->host.device->http_read(h,dst,capacity) : -1;
}

static int32_t http_header(wasm_exec_env_t e,int32_t h,uint32_t name_ptr,uint32_t name_len,uint32_t ptr,uint32_t capacity)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r) || !owned(r->http_handles,h) || !name_len || name_len>128 ||
       !capacity || capacity>TINYRT_HTTP_HEADERS_MAX_BYTES) return -1;
    const char *name=guest_span(r,name_ptr,name_len);
    void *dst=guest_span(r,ptr,capacity);
    if(!name || !dst) return -1;
    for(uint32_t i=0;i<name_len;i++) if(name[i]<=0x20 || name[i]>=0x7f || name[i]==':') return -1;
    return r->host.device->http_header ? r->host.device->http_header(h,name,name_len,dst,capacity) : -2;
}

static int32_t http_close(wasm_exec_env_t e,int32_t h)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_NETWORK) || !owned(r->http_handles,h)) return -1;
    r->host.device->http_close(h);
    r->http_handles&=~(1u<<h);
    return 0;
}

static int32_t ws_open(wasm_exec_env_t e,uint32_t url_ptr,uint32_t url_len,uint32_t headers_ptr,uint32_t headers_len)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r) || !url_len || url_len>TINYRT_HTTP_URL_MAX_BYTES || headers_len>TINYRT_HTTP_HEADERS_MAX_BYTES) return -1;
    const void *url,*headers;
    if(!span(r,url_ptr,url_len,&url) || !valid_scheme_url(url,url_len,"ws://","wss://")) return -1;
    if(!span(r,headers_ptr,headers_len,&headers) || (headers_len && !valid_headers(headers,headers_len))) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    if(!r->wifi_configured || !d || !d->ws_open || !d->ws_state || !d->ws_send || !d->ws_recv || !d->ws_close) return -2;
    int32_t h=d->ws_open(url,url_len,headers,headers_len,net_idle(r));
    if(h>0 && h<32) r->ws_handles|=1u<<h;
    return h;
}

static int32_t ws_state(wasm_exec_env_t e,int32_t h)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_NETWORK)) return -1;
    return owned(r->ws_handles,h) ? r->host.device->ws_state(h) : TINYRT_NET_IDLE;
}

static int32_t ws_send(wasm_exec_env_t e,int32_t h,uint32_t type,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r) || !owned(r->ws_handles,h) || (type!=TINYRT_WS_TEXT && type!=TINYRT_WS_BINARY) ||
       length>TINYRT_WS_MESSAGE_MAX_BYTES) return -1;
    const void *data;
    if(!span(r,ptr,length,&data)) return -1;
    return r->host.device->ws_send(h,type,data,length);
}

static int32_t ws_recv(wasm_exec_env_t e,int32_t h,uint32_t ptr,uint32_t capacity,uint32_t type_ptr)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r) || !owned(r->ws_handles,h) || !capacity || capacity>TINYRT_WS_MESSAGE_MAX_BYTES) return -1;
    void *dst=guest_span(r,ptr,capacity);
    uint8_t *type_out=guest_span(r,type_ptr,sizeof(uint32_t));
    if(!dst || !type_out) return -1;
    uint32_t type=0;
    int32_t rc=r->host.device->ws_recv(h,dst,capacity,&type);
    if(rc>=0) memcpy(type_out,&type,sizeof(type));
    return rc;
}

static int32_t ws_close(wasm_exec_env_t e,int32_t h)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_NETWORK) || !owned(r->ws_handles,h)) return -1;
    r->host.device->ws_close(h);
    r->ws_handles&=~(1u<<h);
    return 0;
}

static int32_t sock_open(wasm_exec_env_t e,uint32_t type,uint32_t host_ptr,uint32_t host_len,uint32_t port)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r) || type<TINYRT_SOCK_TCP || type>TINYRT_SOCK_UDP || !host_len ||
       host_len>TINYRT_SOCK_HOST_MAX_BYTES || !port || port>65535) return -1;
    const char *host=guest_span(r,host_ptr,host_len);
    if(!host) return -1;
    for(uint32_t i=0;i<host_len;i++) {
        char c=host[i];
        if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='-'||c==':'||c=='_')) return -1;
    }
    const tinyrt_device_api_t *d=r->host.device;
    if(!r->wifi_configured || !d || !d->sock_open || !d->sock_state || !d->sock_send || !d->sock_recv || !d->sock_close) return -2;
    int32_t h=d->sock_open(type,host,host_len,port,net_idle(r));
    if(h>0 && h<32) r->sock_handles|=1u<<h;
    return h;
}

static int32_t sock_state(wasm_exec_env_t e,int32_t h)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_NETWORK)) return -1;
    return owned(r->sock_handles,h) ? r->host.device->sock_state(h) : TINYRT_NET_IDLE;
}

static int32_t sock_send(wasm_exec_env_t e,int32_t h,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r) || !owned(r->sock_handles,h) || !length || length>TINYRT_NET_IO_MAX_BYTES) return -1;
    const void *data;
    if(!span(r,ptr,length,&data)) return -1;
    return r->host.device->sock_send(h,data,length);
}

static int32_t sock_recv(wasm_exec_env_t e,int32_t h,uint32_t ptr,uint32_t capacity)
{
    tinyrt_runtime_t *r=context(e);
    if(!net_ready(r) || !owned(r->sock_handles,h) || !capacity || capacity>TINYRT_NET_IO_MAX_BYTES) return -1;
    void *dst=guest_span(r,ptr,capacity);
    return dst ? r->host.device->sock_recv(h,dst,capacity) : -1;
}

static int32_t sock_close(wasm_exec_env_t e,int32_t h)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_NETWORK) || !owned(r->sock_handles,h)) return -1;
    r->host.device->sock_close(h);
    r->sock_handles&=~(1u<<h);
    return 0;
}

/* Level 13 PEER: nearby badges without a router or relay server. Invalid use
 * returns -1; only spans outside linear memory trap. The host filters packets
 * to this app and hides addresses behind session-local peer numbers. */
static bool peer_channel_valid(uint32_t channel)
{
    return channel==0 || channel==1 || channel==6 || channel==11;
}
static void release_peer(tinyrt_runtime_t *r)
{
    if(r->peer_opened) {
        r->host.device->peer_close();
        r->peer_opened=false;
    }
}
static int32_t peer_open(wasm_exec_env_t e,uint32_t channel,uint32_t flags)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_PEER)) return -1;
    if(r->callback>1 || flags || !peer_channel_valid(channel)) return -1;
    if(r->peer_opened) return channel==r->peer_channel ? 0 : -1;
    const tinyrt_device_api_t *d=r->host.device;
    if(!d || !d->peer_open || !d->peer_send || !d->peer_recv || !d->peer_pair || !d->peer_close) return -2;
    int32_t rc=d->peer_open(channel,flags);
    if(!rc) {
        r->peer_opened=true;
        r->peer_channel=channel;
    }
    return rc;
}
static int32_t peer_send(wasm_exec_env_t e,uint32_t peer,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_PEER)) return -1;
    if(r->callback>2 || !r->peer_opened || length>TINYRT_PEER_MAX_BYTES) return -1;
    const void *data;
    if(!span(r,ptr,length,&data)) return -1;
    return r->host.device->peer_send(peer,data,length);
}
static int32_t peer_recv(wasm_exec_env_t e,uint32_t peer_ptr,uint32_t rssi_ptr,uint32_t ptr,uint32_t capacity)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_PEER)) return -1;
    if(r->callback>2 || !r->peer_opened || capacity>TINYRT_NET_IO_MAX_BYTES) return -1;
    uint8_t *peer_out=guest_span(r,peer_ptr,sizeof(uint32_t));
    uint8_t *rssi_out=peer_out ? guest_span(r,rssi_ptr,sizeof(int32_t)) : NULL;
    void *dst=NULL;
    if(!rssi_out || (capacity && !(dst=guest_span(r,ptr,capacity)))) return -1;
    uint32_t peer=0;
    int32_t rssi=0;
    int32_t rc=r->host.device->peer_recv(&peer,&rssi,dst,capacity);
    if(rc>=0 || rc==TINYRT_PEER_SHORT_BUFFER) {
        memcpy(peer_out,&peer,sizeof(peer));
        memcpy(rssi_out,&rssi,sizeof(rssi));
    }
    return rc;
}
static int32_t peer_pair(wasm_exec_env_t e,uint32_t peer,uint32_t code)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_PEER)) return -1;
    if(r->callback>1 || !r->peer_opened || !peer || code>TINYRT_PEER_CODE_MAX) return -1;
    return r->host.device->peer_pair(peer,code);
}
static int32_t peer_close(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_PEER)) return -1;
    release_peer(r);
    return 0;
}

/* Level 9 focus text, REMOTE_INPUT. Invalid use returns -1 instead of trapping. */
static bool focus_text_valid(const char *text,uint32_t length,bool multiline)
{
    uint32_t start=0;
    for(uint32_t i=0;i<=length;i++) {
        if(i<length && text[i]!='\n') continue;
        if(i<length && !multiline) return false;
        if(!utf8((const uint8_t *)text+start,i-start,false)) return false;
        start=i+1;
    }
    return true;
}

static int32_t text_focus(wasm_exec_env_t e,uint32_t flags,uint32_t max,uint32_t hint_ptr,uint32_t hint_len,
                          uint32_t text_ptr,uint32_t text_len,int32_t caret)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_REMOTE_INPUT) || r->callback>2) return -1;
    if((flags&~(TINYRT_TEXT_SECRET|TINYRT_TEXT_MULTILINE|TINYRT_TEXT_KIND_MASK)) ||
       (flags&TINYRT_TEXT_KIND_MASK)>TINYRT_TEXT_KIND_MAX || !max || max>TINYRT_FOCUS_TEXT_MAX ||
       hint_len>TINYRT_FOCUS_HINT_MAX || text_len>max || caret<-1 || caret>(int32_t)text_len) return -1;
    const void *hint,*text;
    if(!span(r,hint_ptr,hint_len,&hint) || !span(r,text_ptr,text_len,&text)) return -1;
    if((hint_len && !utf8(hint,hint_len,false)) ||
       !focus_text_valid(text,text_len,(flags&TINYRT_TEXT_MULTILINE)!=0)) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    if(!d || !d->text_focus || !d->text_blur || !d->text_set || !d->text_value) return -2;
    return d->text_focus(flags,max,hint,hint_len,text,text_len,caret);
}

static int32_t text_blur(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_REMOTE_INPUT) || r->callback>2) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    return d && d->text_blur ? d->text_blur() : 0;
}

static int32_t text_set(wasm_exec_env_t e,uint32_t ptr,uint32_t length,int32_t caret)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_REMOTE_INPUT) || r->callback>2 ||
       length>TINYRT_FOCUS_TEXT_MAX || caret<-1 || caret>(int32_t)length) return -1;
    const void *text;
    if(!span(r,ptr,length,&text) || !focus_text_valid(text,length,true)) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    return d && d->text_set ? d->text_set(text,length,caret) : -2;
}

static int32_t text_value(wasm_exec_env_t e,uint32_t ptr,uint32_t capacity)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_REMOTE_INPUT) || r->callback>2 || capacity>TINYRT_FOCUS_TEXT_MAX) return -1;
    const void *dst;
    if(!span(r,ptr,capacity,&dst)) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    return d && d->text_value ? d->text_value((void *)dst,capacity) : -2;
}

static int32_t mic_open(wasm_exec_env_t e,uint32_t rate,uint32_t flags)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_MIC)) return -1;
    if(r->callback>1 || rate!=16000 || !flags || (flags&~7u)) return invalid_call(r,"invalid microphone open");
    if(r->mic_flags) return 1;
    const tinyrt_device_api_t *d=r->host.device;
    if(!d || !d->mic_open || !d->mic_close) return -2;
    int32_t result=d->mic_open(rate,flags);
    if(!result) {
        r->mic_flags=flags;
        if(flags&TINYRT_MIC_LEVEL) r->hardware_events|=1u<<TINYRT_EV_MIC_LEVEL;
    }
    return result;
}

static int32_t release_mic(tinyrt_runtime_t *r)
{
    if(!r->mic_flags) return 0;
    int32_t result=r->host.device->mic_close();
    if(!result) {
        r->mic_flags=0;
        r->hardware_events&=~(1u<<TINYRT_EV_MIC_LEVEL);
    }
    return result;
}

static int32_t close_encoder(tinyrt_runtime_t *r)
{
    if(!r->opus_pcm_bytes) return 0;
    int32_t rc=r->host.device->opus_enc_close();
    if(!rc) r->opus_pcm_bytes=0;
    return rc;
}
static int32_t close_decoder(tinyrt_runtime_t *r)
{
    if(!r->opus_decoder) return 0;
    int32_t rc=r->host.device->opus_dec_close();
    if(!rc) r->opus_decoder=false;
    return rc;
}
static int32_t opus_enc_open(wasm_exec_env_t e,uint32_t frame_ms,uint32_t bitrate,uint32_t complexity)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_AUDIO|TINYRT_PERMISSION_MIC)) return -1;
    if(r->callback>2 || (frame_ms!=20 && frame_ms!=40 && frame_ms!=60) || complexity>10) return -1;
    if(r->opus_pcm_bytes) return 1;
    const tinyrt_device_api_t *d=r->host.device;
    if(!d || !d->opus_enc_open || !d->opus_encode || !d->opus_enc_close) return -2;
    int32_t rc=d->opus_enc_open(frame_ms,bitrate,complexity);
    if(!rc) r->opus_pcm_bytes=32u*frame_ms;
    return rc;
}
static int32_t opus_dec_open(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_AUDIO|TINYRT_PERMISSION_MIC) || r->callback>2) return -1;
    if(r->opus_decoder) return 1;
    const tinyrt_device_api_t *d=r->host.device;
    if(!d || !d->opus_dec_open || !d->opus_decode || !d->opus_dec_close) return -2;
    int32_t rc=d->opus_dec_open();
    if(!rc) r->opus_decoder=true;
    return rc;
}
static int32_t opus_process(tinyrt_runtime_t *r,bool encode,uint32_t src,uint32_t len,uint32_t dst,uint32_t cap)
{
    if(!permission(r,TINYRT_PERMISSION_AUDIO|TINYRT_PERMISSION_MIC) || r->callback>2) return -1;
    if(encode ? !r->opus_pcm_bytes : !r->opus_decoder) return -2;
    if(!cap || (encode ? len!=r->opus_pcm_bytes : (cap&1u)!=0)) return -1;
    const void *input=len ? guest_span(r,src,len) : NULL;
    void *output=guest_span(r,dst,cap);
    if(!output || (len && !input)) return -1;
    if(len && (src<=dst ? dst-src<len : src-dst<cap)) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    int32_t rc=encode ? d->opus_encode(input,len,output,cap) : d->opus_decode(input,len,output,cap);
    return rc>=0 && (uint32_t)rc>cap ? -1 : rc;
}
static int32_t opus_encode(wasm_exec_env_t e,uint32_t src,uint32_t len,uint32_t dst,uint32_t cap)
{
    return opus_process(context(e),true,src,len,dst,cap);
}
static int32_t opus_decode(wasm_exec_env_t e,uint32_t src,uint32_t len,uint32_t dst,uint32_t cap)
{
    return opus_process(context(e),false,src,len,dst,cap);
}
static int32_t opus_enc_close(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    return permission(r,TINYRT_PERMISSION_AUDIO|TINYRT_PERMISSION_MIC) ? close_encoder(r) : -1;
}
static int32_t opus_dec_close(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    return permission(r,TINYRT_PERMISSION_AUDIO|TINYRT_PERMISSION_MIC) ? close_decoder(r) : -1;
}
static void release_devices(tinyrt_runtime_t *r)
{
    close_encoder(r);
    close_decoder(r);
    if(r->link_opened) {
        r->host.device->link_close();
        r->link_opened=false;
    }
    release_https(r);
    release_net(r);
    release_peer(r);
    if(r->wifi_configured) {
        r->host.device->wifi_reset();
        r->wifi_configured=false;
    }
    release_mic(r);
}

static int32_t mic_close(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_MIC)) return -1;
    if(r->callback>1) return invalid_call(r,"invalid microphone close phase");
    return release_mic(r);
}

static int32_t mic_gain(wasm_exec_env_t e,int32_t db)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_MIC)) return -1;
    if(r->callback>1 || db<0 || db>42) return invalid_call(r,"invalid microphone gain");
    if(!r->mic_flags || !r->host.device->mic_gain) return -2;
    return r->host.device->mic_gain(db-db%6);
}

static int32_t mic_copy(wasm_exec_env_t e,uint32_t ptr,uint32_t size,uint32_t mode)
{
    tinyrt_runtime_t *r=context(e);
    const uint32_t stride=mode==TINYRT_MIC_PCM?2u:(uint32_t)sizeof(tinyrt_mic_frame_t);
    if(!permission(r,TINYRT_PERMISSION_MIC)) return -1;
    if(!read_stage(r) || !(r->mic_flags&mode) || size>4096 || size%stride)
        return invalid_call(r,"invalid microphone read");
    void *dst=size?guest_span(r,ptr,size):NULL;
    if(size && !dst) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    int32_t (*read)(void *,uint32_t)=mode==TINYRT_MIC_PCM?d->mic_read:d->mic_features;
    if(!read) return -2;
    return size?read(dst,size):0;
}
static int32_t mic_read(wasm_exec_env_t e,uint32_t ptr,uint32_t size)
{
    return mic_copy(e,ptr,size,TINYRT_MIC_PCM);
}
static int32_t mic_features(wasm_exec_env_t e,uint32_t ptr,uint32_t size)
{
    return mic_copy(e,ptr,size,TINYRT_MIC_FEATURES);
}

static int32_t audio_queue_free(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_AUDIO)) return -1;
    return r->host.device && r->host.device->audio_queue_free?r->host.device->audio_queue_free():-2;
}
static int32_t audio_write(wasm_exec_env_t e,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_AUDIO)) return -1;
    if(!media_stage(r) || !length || (length&1u)) return invalid_call(r,"invalid PCM callback or length");
    uint32_t limit=level10(r) ? TINYRT_AUDIO_MAX_BYTES : 8000u;
    uint32_t chunk=length>limit ? limit : length;
    const void *pcm=guest_span(r,ptr,chunk);
    if(!pcm) return -1;
    return r->host.device && r->host.device->audio_write?r->host.device->audio_write(pcm,chunk):-2;
}
static int32_t audio_tone(wasm_exec_env_t e,uint32_t freq,uint32_t ms)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_AUDIO)) return -1;
    if(!media_stage(r) || freq<20 || freq>=8000 || !ms || ms>1000) return invalid_call(r,"invalid tone");
    return r->host.device && r->host.device->audio_tone?r->host.device->audio_tone(freq,ms):-2;
}
static int32_t haptic_pattern(wasm_exec_env_t e,uint32_t ptr,uint32_t count)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_HAPTIC)) return -1;
    uint16_t steps[32];
    if(!media_stage(r) || !count || count>32) return invalid_call(r,"invalid haptic pattern");
    const void *src=guest_span(r,ptr,count*sizeof(steps[0]));
    if(!src) return -1;
    memcpy(steps,src,count*sizeof(steps[0]));
    uint32_t total=0;
    for(uint32_t i=0;i<count;i++) {
        total+=steps[i];
        if(!steps[i] || steps[i]>2000 || total>10000) return invalid_call(r,"invalid pattern duration");
    }
    return r->host.device && r->host.device->haptic_pattern?r->host.device->haptic_pattern(steps,count):-2;
}
static int32_t acc_send(wasm_exec_env_t e,uint32_t type,uint32_t ptr,uint32_t size)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_ACCESSORY)) return -1;
    if(r->callback>1 || type<0x70 || type>0x7f || size>58) return invalid_call(r,"invalid accessory frame");
    const void *src=size?guest_span(r,ptr,size):NULL;
    if(size && !src) return -1;
    if (!r->host.device || !r->host.device->acc_send || !r->host.now_ms) return -2;
    uint32_t now = r->host.now_ms(r->host.ctx);
    if (r->accessory_sent && now - r->last_accessory_send_ms < 20) return 1;
    int32_t result = r->host.device->acc_send(type,src,size);
    if (result == 0) {
        r->accessory_sent = true;
        r->last_accessory_send_ms = now;
    }
    return result;
}
static int32_t acc_read(wasm_exec_env_t e,uint32_t ptr,uint32_t capacity)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_ACCESSORY)) return -1;
    if(!read_stage(r)) return invalid_call(r,"accessory read outside event");
    uint32_t size=capacity>58?58:capacity;
    void *dst=size?guest_span(r,ptr,size):NULL;
    if(size && !dst) return -1;
    return r->host.device && r->host.device->acc_read?r->host.device->acc_read(dst,size):-2;
}
static int32_t link_open(wasm_exec_env_t e,uint32_t flags)
{
    tinyrt_runtime_t *r=context(e);
    if(!(r->policy.permissions&TINYRT_PERMISSION_REMOTE_INPUT) || flags!=1) return -1;
    if(r->callback>1) return invalid_call(r,"invalid link open phase");
    const tinyrt_device_api_t *d=r->host.device;
    if(!d || !d->link_open || !d->link_close) return -2;
    /* The host can close asynchronously after the advertising timeout. */
    int32_t rc=d->link_open(flags);
    if(!rc) r->link_opened=true;
    return rc;
}
static int32_t link_close(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_REMOTE_INPUT)) return -1;
    if(r->callback>1) return invalid_call(r,"invalid link close phase");
    if(!r->link_opened) return 0;
    int32_t rc=r->host.device->link_close();
    if(!rc) r->link_opened=false;
    return rc;
}
static int32_t link_status(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_REMOTE_INPUT)) return -1;
    if(!level10(r) && r->callback>1) return fail(r,"invalid link status phase");
    const tinyrt_device_api_t *d=r->host.device;
    return r->link_opened && d->link_status ? d->link_status() : 0;
}
static int32_t text_prompt(wasm_exec_env_t e,uint32_t field,uint32_t flags,uint32_t max,uint32_t ptr,uint32_t len)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_REMOTE_INPUT)) return -1;
    if(r->callback>1) return invalid_call(r,"invalid text prompt phase");
    if(field>3 || flags>1 || max>128 || len>32) return -1;
    const uint8_t *label=len ? guest_span(r,ptr,len) : NULL;
    if(len && (!label || !utf8(label,len,false))) return -1;
    const tinyrt_device_api_t *d=r->host.device;
    return d && d->text_prompt ? d->text_prompt(field,flags,max,(const char *)label,len) : -1;
}
static int32_t text_read(wasm_exec_env_t e,uint32_t ptr,uint32_t capacity)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_REMOTE_INPUT)) return -1;
    if(!read_stage(r) || !r->text_pending || !r->host.device || !r->host.device->text_read) return -2;
    uint32_t size=capacity>128 ? 128 : capacity;
    void *dst=size ? guest_span(r,ptr,size) : NULL;
    if(size && !dst) return -1;
    int32_t rc=r->host.device->text_read(dst,size);
    if(rc>=0) r->text_pending=false;
    return rc;
}
static int32_t blob_read(wasm_exec_env_t e,uint32_t ptr,uint32_t capacity)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_STORAGE)) return -1;
    if(capacity>tinyrt_limits_for_level(r->policy.min_api_level).blob_bytes) return -1;
    void *dst=capacity?guest_span(r,ptr,capacity):NULL;
    if(capacity && !dst) return -1;
    return r->host.blob_read?r->host.blob_read(r->host.ctx,dst,capacity):-2;
}
static int32_t blob_write(wasm_exec_env_t e,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_STORAGE)) return -1;
    if(length>tinyrt_limits_for_level(r->policy.min_api_level).blob_bytes) return -1;
    const void *src=length?guest_span(r,ptr,length):NULL;
    if(length && !src) return -1;
    return r->host.blob_write?r->host.blob_write(r->host.ctx,src,length):-2;
}
static int32_t device_read(tinyrt_runtime_t *r,uint32_t ptr,uint32_t length,
                           uint32_t count,int32_t (*read_values)(int32_t *))
{
    int32_t values[9]={0};
    uint32_t bytes=count*sizeof(values[0]);
    if(length<bytes) return invalid_call(r,"device result buffer too small");
    if(!wasm_runtime_validate_app_addr(r->instance,ptr,bytes)) return fail(r,"device result out of bounds");
    void *dst=wasm_runtime_addr_app_to_native(r->instance,ptr);
    if(!dst) return fail(r,"invalid destination");
    int32_t result=read_values?read_values(values):-2;
    if(result==0 || result==-2) memcpy(dst,values,bytes);
    return result;
}
static int32_t imu_config(wasm_exec_env_t e,uint32_t rate,uint32_t mask)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_SENSOR)) return -1;
    if(r->callback>(level10(r) ? 1u : 0u) || (rate!=15 && rate!=30 && rate!=60 && rate!=120) || (mask&~7u)) return invalid_call(r,"invalid IMU configuration");
    if(!r->host.device || !r->host.device->imu_config) return -2;
    int32_t result=r->host.device->imu_config(rate,mask);
    if(!result) {
        r->hardware_events&=~((1u<<7)|(1u<<10)|(1u<<11));
        if(mask&1u) r->hardware_events|=1u<<7;
        if(mask&2u) r->hardware_events|=1u<<10;
        if(mask&4u) r->hardware_events|=1u<<11;
    }
    return result;
}
static int32_t imu_read(wasm_exec_env_t e,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_SENSOR)) return -1;
    return device_read(r,ptr,length,7,r->host.device?r->host.device->imu_read:NULL);
}
static int32_t time_local(wasm_exec_env_t e,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_CLOCK)) return -1;
    return device_read(r,ptr,length,9,r->host.device?r->host.device->time_local:NULL);
}
static int32_t time_subscribe(wasm_exec_env_t e,uint32_t flags)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_CLOCK)) return -1;
    if(r->callback>(level10(r) ? 1u : 0u) || flags>1) return invalid_call(r,"invalid time subscription");
    if(!r->host.device || !r->host.device->time_local) return -2;
    r->hardware_events=(r->hardware_events&~(1u<<12))|(flags<<12);
    return 0;
}
static int32_t battery_info(wasm_exec_env_t e,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_SYSTEM)) return -1;
    return device_read(r,ptr,length,4,r->host.device?r->host.device->battery_info:NULL);
}
static int32_t display_brightness(wasm_exec_env_t e,int32_t percent)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_SYSTEM)) return -1;
    if(percent<10 || percent>100) {
        if(!level10(r)) return fail(r,"brightness outside 10..100");
        percent=percent<10 ? 10 : 100;
    }
    return r->host.device && r->host.device->display_brightness?r->host.device->display_brightness(percent):-2;
}
static int32_t screen_keep_on(wasm_exec_env_t e,int32_t on)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_SYSTEM)) return -1;
    if(on!=0 && on!=1) return invalid_call(r,"invalid keep-on flag");
    return r->host.device && r->host.device->screen_keep_on?r->host.device->screen_keep_on(on):-2;
}
static int32_t debug_log(wasm_exec_env_t e,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    if(!r->host.debug_log || !r->host.now_ms || !length || length>128 ||
       !wasm_runtime_validate_app_addr(r->instance,ptr,length)) return 0;
    const uint8_t *text=wasm_runtime_addr_app_to_native(r->instance,ptr);
    if(!text || !utf8(text,length,true)) return 0;
    uint32_t now=r->host.now_ms(r->host.ctx);
    if(now-r->log_since_ms>=1000) {r->log_since_ms=now;r->log_count=0;}
    if(r->log_count>=50) {++r->log_dropped;return 0;}
    ++r->log_count;
    /* Every adapter receives exactly one bounded line of valid UTF-8.
     * Remove C0, DEL, C1, and the Unicode line and paragraph separators. */
    char line[129];
    uint32_t used=0;
    for(uint32_t i=0;i<length;i++) {
        uint8_t c=text[i];
        if(c==0xc2 && i+1<length && text[i+1]<=0x9f) {
            i++; line[used++]='?';
        } else if(c==0xe2 && i+2<length && text[i+1]==0x80 &&
                  (text[i+2]==0xa8 || text[i+2]==0xa9)) {
            i+=2; line[used++]='?';
        } else line[used++]=c<0x20 || c==0x7f ? '?' : (char)c;
    }
    line[used]='\0';
    r->host.debug_log(r->host.ctx,line,used);
    return 0;
}
static uint32_t random_u32(wasm_exec_env_t e)
{
    tinyrt_runtime_t *r=context(e);
    if(!r->host.random_u32) {fail(r,"random source unavailable");return 0;}
    return r->host.random_u32(r->host.ctx);
}
static int32_t sys_info(wasm_exec_env_t e,uint32_t ptr,uint32_t length)
{
    tinyrt_runtime_t *r=context(e);
    const uint32_t w=(uint32_t)r->width,h=(uint32_t)r->height;
    /* A centered square inscribed in the circular viewport. */
    const uint32_t side=(uint32_t)((uint64_t)(w<h?w:h)*7071u/10000u);
    const tinyrt_limits_t limits=tinyrt_limits_for_level(r->policy.min_api_level);
    uint32_t fields[]={TINYRT_HOST_API_LEVEL,w,h,(w-side)/2,(h-side)/2,side,side,
        limits.memory_pages,limits.instructions,limits.text_bytes,limits.images,limits.commands,kv_capacity(r),r->log_dropped,
        0,0,0};
    const uint32_t legacy_size=9u*sizeof(uint32_t);
    if(length<legacy_size) return -1;
    uint32_t size=legacy_size;
    if (length>=52) size=52;
    if (length>=56) size=56;
    if (r->policy.min_api_level>=5 && length>=sizeof(fields)) size=sizeof(fields);
    /* Level 9 appends the Wi-Fi station MAC and two zero bytes. */
    const uint32_t v9_size=(uint32_t)sizeof(fields)+8u;
    if (r->policy.min_api_level>=9 && length>=v9_size) size=v9_size;
    if(!wasm_runtime_validate_app_addr(r->instance,ptr,size)) return fail(r,"sys_info out of bounds");
    uint8_t *dst=wasm_runtime_addr_app_to_native(r->instance,ptr);
    if(!dst) return fail(r,"sys_info out of bounds");
    if (size>=sizeof(fields) && r->host.device && r->host.device->sys_state)
        r->host.device->sys_state(fields+14);
    memcpy(dst,fields,size<sizeof(fields)?size:sizeof(fields));
    if (size==v9_size) {
        uint8_t mac[8]={0};
        if(!r->host.device || !r->host.device->wifi_mac || r->host.device->wifi_mac(mac)) memset(mac,0,sizeof(mac));
        memcpy(dst+sizeof(fields),mac,sizeof(mac));
    }
    return 0;
}
static int32_t text_measure(wasm_exec_env_t e,uint32_t ptr,uint32_t len,uint32_t font_px,
                            uint32_t max_w,uint32_t out)
{
    tinyrt_runtime_t *r=context(e);
    if(!permission(r,TINYRT_PERMISSION_DRAW)) return -1;
    if(r->callback>2 || len>tinyrt_limits_for_level(r->policy.min_api_level).text_bytes ||
       !tinyrt_font_valid(r->policy.min_api_level,font_px) || max_w>INT32_MAX)
        return invalid_call(r,"invalid text measurement arguments");
    if(!wasm_runtime_validate_app_addr(r->instance,ptr,len) ||
       !wasm_runtime_validate_app_addr(r->instance,out,3u*sizeof(int32_t)))
        return fail(r,"text measurement out of bounds");
    const uint8_t *src=wasm_runtime_addr_app_to_native(r->instance,ptr);
    void *dst=wasm_runtime_addr_app_to_native(r->instance,out);
    if(!src || !dst) return fail(r,"text measurement address invalid");
    if(!wrap_text_valid(src,len)) return invalid_call(r,"invalid UTF-8 for text measurement");
    if(!r->host.device || !r->host.device->text_measure) return -2;
    char text[TINYRT_TEXT_MAX_BYTES+1u];
    memcpy(text,src,len);
    text[len]='\0';
    int32_t values[3]={0};
    int32_t result=r->host.device->text_measure(text,len,font_px,max_w,values);
    if(!result) memcpy(dst,values,sizeof(values));
    return result;
}
static int32_t runtime_backend(wasm_exec_env_t e) { return context(e)->aot ? 1 : 0; }
#include "tinyrt_gfx_imports.inc"
static NativeSymbol natives[] = {
    { "acc_read", (void *)acc_read, "(ii)i", NULL },
    { "acc_send", (void *)acc_send, "(iii)i", NULL },
    { "app_exit", (void *)app_exit, "()i", NULL },
    { "asset_read", (void *)asset_read, "(iii)i", NULL },
    { "audio_play", (void *)audio_play, "(iii)i", NULL },
    { "audio_queue_free", (void *)audio_queue_free, "()i", NULL },
    { "audio_tone", (void *)audio_tone, "(ii)i", NULL },
    { "audio_write", (void *)audio_write, "(ii)i", NULL },
    { "battery_info", (void *)battery_info, "(ii)i", NULL },
    { "blob_read", (void *)blob_read, "(ii)i", NULL },
    { "blob_write", (void *)blob_write, "(ii)i", NULL },
    { "clock_interval", (void *)clock_interval, "(i)i", NULL },
    { "debug_log", (void *)debug_log, "(ii)i", NULL },
    { "display_brightness", (void *)display_brightness, "(i)i", NULL },
    { "draw_arc", (void *)draw_arc, "(iiiiiii)i", NULL },
    { "draw_clear", (void *)draw_clear, "(i)i", NULL },
    { "draw_rect", (void *)draw_rect, "(iiiii)i", NULL },
    { "draw_rgb565", (void *)draw_rgb565, "(iiiiii)i", NULL },
    { "draw_rgb565_scaled", (void *)draw_rgb565_scaled, "(iiiiiiii)i", NULL },
    { "draw_round_rect", (void *)draw_round_rect, "(iiiiii)i", NULL },
    { "draw_skip", (void *)draw_skip, "()i", NULL },
    { "draw_text", (void *)draw_text, "(iiiii)i", NULL },
    { "draw_text_box", (void *)draw_text_box, "(iiiiiiiii)i", NULL },
    { "fb_config", (void *)fb_config, "(iii)i", NULL },
    { "fb_present", (void *)fb_present, "(iiiiii)i", NULL },
    { "gfx_begin", (void *)gfx_begin, "(i)i", NULL },
    { "gfx_caps", (void *)gfx_caps, "()i", NULL },
    { "gfx_damage", (void *)gfx_damage, "(iiii)i", NULL },
    { "gfx_end", (void *)gfx_end, "()i", NULL },
    { "gfx_pal_upload", (void *)gfx_pal_upload, "(iiii)i", NULL },
    { "gfx_submit", (void *)gfx_submit, "(ii)i", NULL },
    { "gfx_tex_free", (void *)gfx_tex_free, "(i)i", NULL },
    { "gfx_tex_update_rows", (void *)gfx_tex_update_rows, "(iiiii)i", NULL },
    { "gfx_tex_upload", (void *)gfx_tex_upload, "(iiiiiii)i", NULL },
    { "haptic_pattern", (void *)haptic_pattern, "(ii)i", NULL },
    { "haptic_pulse", (void *)haptic_pulse, "(ii)i", NULL },
    { "haptic_stop", (void *)haptic_stop, "()i", NULL },
    { "http_close", (void *)http_close, "(i)i", NULL },
    { "http_header", (void *)http_header, "(iiiii)i", NULL },
    { "http_read", (void *)http_read, "(iii)i", NULL },
    { "http_request", (void *)http_request, "(iiiiiii)i", NULL },
    { "http_status", (void *)http_status, "(i)i", NULL },
    { "http_write", (void *)http_write, "(iii)i", NULL },
    { "https_cancel", (void *)https_cancel, "()i", NULL },
    { "https_get", (void *)https_get, "(ii)i", NULL },
    { "https_read", (void *)https_read, "(ii)i", NULL },
    { "imu_config", (void *)imu_config, "(ii)i", NULL },
    { "imu_read", (void *)imu_read, "(ii)i", NULL },
    { "input_events", (void *)input_events, "(i)i", NULL },
    { "kv_get", (void *)kv_get, "(ii)i", NULL },
    { "kv_set", (void *)kv_set, "(ii)i", NULL },
    { "link_close", (void *)link_close, "()i", NULL },
    { "link_open", (void *)link_open, "(i)i", NULL },
    { "link_status", (void *)link_status, "()i", NULL },
    { "mic_close", (void *)mic_close, "()i", NULL },
    { "mic_features", (void *)mic_features, "(ii)i", NULL },
    { "mic_gain", (void *)mic_gain, "(i)i", NULL },
    { "mic_open", (void *)mic_open, "(ii)i", NULL },
    { "mic_read", (void *)mic_read, "(ii)i", NULL },
    { "net_timeout", (void *)net_timeout, "(ii)i", NULL },
    { "now_ms", (void *)now_ms, "()i", NULL },
    { "opus_dec_close", (void *)opus_dec_close, "()i", NULL },
    { "opus_dec_open", (void *)opus_dec_open, "()i", NULL },
    { "opus_decode", (void *)opus_decode, "(iiii)i", NULL },
    { "opus_enc_close", (void *)opus_enc_close, "()i", NULL },
    { "opus_enc_open", (void *)opus_enc_open, "(iii)i", NULL },
    { "opus_encode", (void *)opus_encode, "(iiii)i", NULL },
    { "peer_close", (void *)peer_close, "()i", NULL },
    { "peer_open", (void *)peer_open, "(ii)i", NULL },
    { "peer_pair", (void *)peer_pair, "(ii)i", NULL },
    { "peer_recv", (void *)peer_recv, "(iiii)i", NULL },
    { "peer_send", (void *)peer_send, "(iii)i", NULL },
    { "random_u32", (void *)random_u32, "()i", NULL },
    { "runtime_backend", (void *)runtime_backend, "()i", NULL },
    { "screen_keep_on", (void *)screen_keep_on, "(i)i", NULL },
    { "sock_close", (void *)sock_close, "(i)i", NULL },
    { "sock_open", (void *)sock_open, "(iiii)i", NULL },
    { "sock_recv", (void *)sock_recv, "(iii)i", NULL },
    { "sock_send", (void *)sock_send, "(iii)i", NULL },
    { "sock_state", (void *)sock_state, "(i)i", NULL },
    { "sys_info", (void *)sys_info, "(ii)i", NULL },
    { "text_blur", (void *)text_blur, "()i", NULL },
    { "text_focus", (void *)text_focus, "(iiiiiii)i", NULL },
    { "text_measure", (void *)text_measure, "(iiiii)i", NULL },
    { "text_prompt", (void *)text_prompt, "(iiiii)i", NULL },
    { "text_read", (void *)text_read, "(ii)i", NULL },
    { "text_set", (void *)text_set, "(iii)i", NULL },
    { "text_value", (void *)text_value, "(ii)i", NULL },
    { "time_local", (void *)time_local, "(ii)i", NULL },
    { "time_subscribe", (void *)time_subscribe, "(i)i", NULL },
    { "wifi_configure", (void *)wifi_configure, "(iiii)i", NULL },
    { "wifi_status", (void *)wifi_status, "()i", NULL },
    { "ws_close", (void *)ws_close, "(i)i", NULL },
    { "ws_open", (void *)ws_open, "(iiii)i", NULL },
    { "ws_recv", (void *)ws_recv, "(iiii)i", NULL },
    { "ws_send", (void *)ws_send, "(iiii)i", NULL },
    { "ws_state", (void *)ws_state, "(i)i", NULL }
};
static const unsigned arity[] = { 2, 3, 0, 3, 3, 0, 2, 2, 2, 2, 2, 1, 2, 1, 7, 1, 5, 6, 8, 6, 0, 5, 9, 3, 6, 1, 0, 4, 0, 4, 2, 1, 5, 7, 2, 2, 0, 1, 5, 3, 7, 1, 3, 0, 2, 2, 2, 2, 1, 2, 2, 0, 1, 0, 0, 2, 1, 2, 2, 2, 0, 0, 0, 4, 0, 3, 4, 0, 2, 2, 4, 3, 0, 0, 1, 1, 4, 3, 3, 1, 2, 0, 7, 5, 5, 2, 3, 2, 2, 1, 4, 0, 1, 4, 4, 4, 1 };
static const uint32_t required_permission[] = { 512, 512, 0, 0, 16, 16, 16, 16, 256, 4, 4, 8, 0, 256, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 32, 32, 32, 1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024, 128, 128, 2, 4, 4, 4096, 4096, 4096, 64, 64, 64, 64, 64, 1024, 8, 80, 80, 80, 80, 80, 80, 8192, 8192, 8192, 8192, 8192, 0, 0, 256, 1024, 1024, 1024, 1024, 1024, 0, 4096, 4096, 1, 4096, 4096, 4096, 4096, 8, 8, 2048, 2048, 1024, 1024, 1024, 1024, 1024 };
static const unsigned since_level[] = { 4, 4, 12, 1, 1, 4, 4, 4, 3, 4, 4, 1, 2, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 4, 1, 1, 9, 9, 9, 9, 9, 9, 6, 6, 6, 3, 3, 1, 1, 1, 8, 8, 8, 3, 3, 3, 3, 3, 9, 1, 10, 10, 10, 10, 10, 10, 13, 13, 13, 13, 13, 2, 1, 3, 9, 9, 9, 9, 9, 2, 9, 9, 5, 8, 8, 9, 9, 3, 3, 7, 7, 9, 9, 9, 9, 9 };
static const char *exports[] = { "tinyrt_init", "tinyrt_event", "tinyrt_render", "tinyrt_stop" };
static const unsigned export_arity[] = { 2, 4, 0, 0 };

tinyrt_status_t tinyrt_runtime_system_init(void)
{
    if (initialized) return TINYRT_OK;
    peak_allocated=allocated;
    allocation_failed = false;
    RuntimeInitArgs args = { 0 };
    args.mem_alloc_type = Alloc_With_Allocator;
    args.mem_alloc_option.allocator.malloc_func = (void *)usage_alloc;
    args.mem_alloc_option.allocator.realloc_func = (void *)usage_realloc;
    args.mem_alloc_option.allocator.free_func = (void *)usage_free;
    args.native_module_name = "tinyrt";
    args.native_symbols = natives;
    args.n_native_symbols = (uint32_t)(sizeof(natives) / sizeof(*natives));
    if (!wasm_runtime_full_init(&args)) return TINYRT_NO_MEMORY;
#if WASM_ENABLE_AOT != 0
    wasm_runtime_set_aot_mapping_budget(mapping_reserve,mapping_release,NULL);
#endif
    initialized = true;
    return TINYRT_OK;
}
void tinyrt_runtime_system_shutdown(void)
{
    if (initialized && !live_instances) {
        wasm_runtime_destroy();
#if WASM_ENABLE_AOT != 0
        wasm_runtime_set_aot_mapping_budget(NULL,NULL,NULL);
#endif
        initialized = false;
    }
}

/* Preflight only reads bounded section envelopes and memory/table limits. The
 * complete instruction/type/data validation is always performed by WAMR. */
typedef struct { const uint8_t *p, *end; } reader_t;
static bool u32(reader_t *r, uint32_t *out)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < 5; i++) {
        if (r->p == r->end) return false;
        uint8_t b = *r->p++;
        if (i == 4 && (b & 0xf0)) return false;
        value |= (uint32_t)(b & 127) << (7 * i);
        if (!(b & 128)) { *out = value; return true; }
    }
    return false;
}
static bool policy_valid(const tinyrt_package_policy_t *p)
{
    return p && (p->min_api_level>=13 || !(p->permissions&TINYRT_PERMISSION_PEER))
        && (p->min_api_level>=8 || !(p->permissions&TINYRT_PERMISSION_REMOTE_INPUT))
        && (p->min_api_level>=7 || !(p->permissions&TINYRT_PERMISSION_WIFI_CONFIG))
        && (p->min_api_level>=6 || !(p->permissions&TINYRT_PERMISSION_NETWORK))
        && (p->min_api_level>=4 || !(p->permissions&TINYRT_PERMISSION_ACCESSORY)) && (p->min_api_level>=3 || !(p->permissions&(TINYRT_PERMISSION_MIC|TINYRT_PERMISSION_SENSOR|TINYRT_PERMISSION_SYSTEM))) && p->abi_version == 1 && !(p->permissions & ~TINYRT_PERMISSION_ALL)
        && p->max_memory_pages >= 1 && p->max_memory_pages <= tinyrt_limits_for_level(p->min_api_level).memory_pages
        && p->instruction_budget >= 1 && p->instruction_budget <= tinyrt_limits_for_level(p->min_api_level).instructions;
}
static bool preflight(const uint8_t *bytes, uint32_t size, const tinyrt_package_policy_t *p)
{
    static const uint8_t magic[] = { 0, 'a', 's', 'm', 1, 0, 0, 0 };
    if (!policy_valid(p) || size < 8 || size > TINYRT_STORE_MAX_PACKAGE_SIZE || memcmp(bytes, magic, 8)) return false;
    reader_t r = { bytes + 8, bytes + size };
    bool memory_found = false;
    while (r.p < r.end) {
        uint8_t id = *r.p++;
        uint32_t length;
        if (!u32(&r, &length) || length > (size_t)(r.end - r.p)) return false;
        reader_t s = { r.p, r.p + length };
        r.p += length;
        if (id == 8) return false;
        if (id == 5) {
            uint32_t count, flags, initial, maximum;
            if (memory_found || !u32(&s, &count) || count != 1 || !u32(&s, &flags) || flags != 1
                || !u32(&s, &initial) || !u32(&s, &maximum) || initial > maximum
                || !initial || maximum > p->max_memory_pages || s.p != s.end) return false;
            memory_found = true;
        } else if (id == 4) {
            uint32_t count;
            if (!u32(&s, &count) || count > 1) return false;
            if (count) {
                uint32_t flags, initial, maximum;
                if (s.p == s.end || *s.p++ != 0x70 || !u32(&s, &flags) || flags != 1
                    || !u32(&s, &initial) || !u32(&s, &maximum) || initial > maximum || maximum > 1024) return false;
            }
            if (s.p != s.end) return false;
        }
    }
    return memory_found;
}
static bool signature(wasm_func_type_t type, unsigned parameters)
{
    if (wasm_func_type_get_param_count(type) != parameters || wasm_func_type_get_result_count(type) != 1
        || wasm_func_type_get_result_valkind(type, 0) != WASM_I32) return false;
    for (unsigned i = 0; i < parameters; i++)
        if (wasm_func_type_get_param_valkind(type, i) != WASM_I32) return false;
    return true;
}
static bool module_policy(wasm_module_t module, const tinyrt_package_policy_t *policy)
{
    int32_t count = wasm_runtime_get_import_count(module);
    if (count < 0 || (unsigned)count > sizeof(natives) / sizeof(*natives)) return false;
    for (int32_t i = 0; i < count; i++) {
        wasm_import_t import;
        memset(&import, 0, sizeof(import));
        wasm_runtime_get_import_type(module, i, &import);
        if (import.kind != WASM_IMPORT_EXPORT_KIND_FUNC || !import.linked || strcmp(import.module_name, "tinyrt")) return false;
        unsigned j;
        for (j = 0; j < sizeof(natives) / sizeof(*natives); j++)
            if (!strcmp(import.name, natives[j].symbol)) break;
        if (j == sizeof(natives) / sizeof(*natives) || !signature(import.u.func_type, arity[j])
            || since_level[j] > (policy->min_api_level ? policy->min_api_level : 1u)
            || (required_permission[j] && !(policy->permissions & required_permission[j])
                && strcmp(import.name,"link_open"))) return false;
    }
    unsigned found = 0;
    count = wasm_runtime_get_export_count(module);
    if (count < 0 || count > 64) return false;
    for (int32_t i = 0; i < count; i++) {
        wasm_export_t ex;
        memset(&ex, 0, sizeof(ex));
        wasm_runtime_get_export_type(module, i, &ex);
        if (!strcmp(ex.name, "__post_instantiate") || !strcmp(ex.name, "__wasm_call_ctors") || !strcmp(ex.name, "_initialize")) return false;
        for (unsigned j = 0; j < sizeof(exports) / sizeof(*exports); j++) {
            if (strcmp(ex.name, exports[j])) continue;
            if (ex.kind != WASM_IMPORT_EXPORT_KIND_FUNC || !signature(ex.u.func_type, export_arity[j])) return false;
            found |= 1u << j;
        }
    }
    return (found & 7u) == 7u; /* tinyrt_stop is optional; validate it when present. */
}
static tinyrt_status_t load_module(uint8_t *bytes, uint32_t size, const tinyrt_package_policy_t *p,
                                  wasm_module_t *module, char *error, uint32_t error_size)
{
    if (!preflight(bytes, size, p)) return TINYRT_VERIFY_FAILED;
    allocation_failed = false;
    *module = wasm_runtime_load(bytes, size, error, error_size);
    if (!*module) return allocation_failed ? TINYRT_NO_MEMORY : TINYRT_VERIFY_FAILED;
    if (!module_policy(*module, p)) {
        wasm_runtime_unload(*module);
        *module = NULL;
        return TINYRT_VERIFY_FAILED;
    }
    return TINYRT_OK;
}
bool tinyrt_runtime_aot_supported(void) {
#if WASM_ENABLE_AOT != 0
    return true;
#else
    return false;
#endif
}
static bool guard_valid(const tinyrt_execution_guard_t *g)
{
    return g && g->arm && g->disarm && g->timeout_ms && g->timeout_ms<=TINYRT_CALLBACK_TIMEOUT_MAX_MS;
}
static bool aot_target_valid(const char value[16])
{
    unsigned i=0;
    for(;i<16 && value[i];++i)
        if(!((value[i]>='a' && value[i]<='z') || (value[i]>='0' && value[i]<='9')
             || value[i]=='_' || value[i]=='-'))return false;
    if(!i || i==16)return false;
    for(;i<16;++i)if(value[i])return false;
    return true;
}
static bool aot_config_valid(const tinyrt_runtime_aot_config_t *config)
{
#if WASM_ENABLE_AOT != 0
    uint8_t stack_marker;
    uintptr_t low=(uintptr_t)os_thread_get_stack_boundary(), current=(uintptr_t)&stack_marker;
    if(!low || low>=current || current-low<=WASM_STACK_GUARD_SIZE)return false;
#endif
    if(!tinyrt_runtime_aot_supported() || !config || !config->profile || !config->profile->enabled
       || config->profile->format_version!=5 || !guard_valid(config->guard)
       || !aot_target_valid(config->profile->target_arch) || !aot_target_valid(config->profile->target_cpu))return false;
    for(unsigned i=0;i<sizeof(config->profile->compat_id);++i)if(config->profile->compat_id[i])return true;
    return false;
}
static bool aot_metadata_matches(const tinyrt_runtime_aot_config_t *config,
                                  const tinyrt_package_aot_metadata_t *meta)
{
    const tinyrt_package_aot_profile_t *p=config->profile;
    return meta && meta->format_version==p->format_version && meta->safety_flags==TINYRT_AOT_REQUIRED_FLAGS
        && !memcmp(meta->target_arch,p->target_arch,sizeof(p->target_arch))
        && !memcmp(meta->target_cpu,p->target_cpu,sizeof(p->target_cpu))
        && !memcmp(meta->compat_id,p->compat_id,sizeof(p->compat_id));
}
#if WASM_ENABLE_AOT != 0
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static bool aot_preflight(const uint8_t *bytes,uint32_t size,const tinyrt_package_aot_metadata_t *meta)
{
    /* Relocatable little-endian target info, no unsupported feature flags or
     * XIP borrowing. The WAMR loader also verifies machine/ABI compatibility. */
    static const uint8_t magic[]={0,'a','o','t'};
    return size>=64 && size<=TINYRT_STORE_MAX_PACKAGE_SIZE && !memcmp(bytes,magic,4)
        && le32(bytes+4)==meta->format_version && le32(bytes+8)==0 && le32(bytes+12)==48
        && bytes[20]==1 && bytes[21]==0 && !le32(bytes+32) && !le32(bytes+36)
        && !le32(bytes+40) && !le32(bytes+44) && bytes[63]==0
        && !memcmp(bytes+48,meta->target_arch,16);
}
static bool aot_module_policy(wasm_module_t module,const tinyrt_package_policy_t *policy)
{
    const AOTModule *m=(const AOTModule *)module;
    if(m->import_memory_count || m->import_table_count || m->import_global_count || m->memory_count!=1
       || m->table_count>1 || m->start_func_index!=UINT32_MAX || m->is_indirect_mode)return false;
    const AOTMemory *mem=&m->memories[0];
    if(mem->flags!=1 || !mem->num_bytes_per_page
       || !mem->init_page_count || mem->init_page_count>mem->max_page_count
       || (uint64_t)mem->num_bytes_per_page*mem->max_page_count>(uint64_t)policy->max_memory_pages*65536u)return false;
    if(m->table_count) {
        const AOTTableType *t=&m->tables[0].table_type;
        if(t->flags!=1 || t->elem_type!=0x70 || t->init_size>t->max_size || t->max_size>1024)return false;
    }
    return module_policy(module,policy);
}
#endif
static tinyrt_status_t load_aot_module(uint8_t *bytes,uint32_t size,const tinyrt_package_policy_t *policy,
    const tinyrt_package_aot_metadata_t *meta,wasm_module_t *module,char *error,uint32_t error_size)
{
#if WASM_ENABLE_AOT != 0
    if(!aot_preflight(bytes,size,meta))return TINYRT_VERIFY_FAILED;
    allocation_failed=false;
    *module=wasm_runtime_load(bytes,size,error,error_size);
    if(!*module)return allocation_failed?TINYRT_NO_MEMORY:TINYRT_VERIFY_FAILED;
    if(!aot_module_policy(*module,policy)) {
        wasm_runtime_unload(*module);*module=NULL;return TINYRT_VERIFY_FAILED;
    }
    return TINYRT_OK;
#else
    (void)bytes;(void)size;(void)policy;(void)meta;(void)module;(void)error;(void)error_size;
    return TINYRT_INVALID_ARGUMENT;
#endif
}
tinyrt_status_t tinyrt_runtime_validate_wasm(void *ctx, const tinyrt_store_io_t *io,
    uint32_t offset, uint32_t size, const tinyrt_package_policy_t *policy)
{
    (void)ctx;
    if (policy && policy->min_api_level > TINYRT_HOST_API_LEVEL) return TINYRT_ERR_API_LEVEL;
    if (!initialized || !io || !io->read || !policy_valid(policy)) return TINYRT_INVALID_ARGUMENT;
    if (live_instances) return TINYRT_BUSY;
    if (size < 8 || size > TINYRT_STORE_MAX_PACKAGE_SIZE || offset > UINT32_MAX - size) return TINYRT_VERIFY_FAILED;
    uint8_t *bytes = allocate(size);
    if (!bytes) return TINYRT_NO_MEMORY;
    tinyrt_status_t status = TINYRT_OK;
    for (uint32_t pos = 0; pos < size;) {
        uint32_t n = size - pos;
        if (n > 1024) n = 1024;
        status = io->read(io->ctx, offset + pos, bytes + pos, n);
        if (status != TINYRT_OK) break;
        pos += n;
    }
    wasm_module_t module = NULL;
    char error[192];
    if (status == TINYRT_OK) status = load_module(bytes, size, policy, &module, error, sizeof(error));
    if (module) wasm_runtime_unload(module);
    release(bytes);
    return status;
}
tinyrt_status_t tinyrt_runtime_validate_aot(void *ctx,const tinyrt_store_io_t *io,
    uint32_t offset,uint32_t size,const tinyrt_package_policy_t *policy,const tinyrt_package_aot_metadata_t *meta)
{
    const tinyrt_runtime_aot_config_t *config=ctx;
    if (policy && policy->min_api_level > TINYRT_HOST_API_LEVEL) return TINYRT_ERR_API_LEVEL;
    if(!initialized || !io || !io->read || !policy_valid(policy) || !aot_config_valid(config))return TINYRT_INVALID_ARGUMENT;
    if(live_instances)return TINYRT_BUSY;
    if(size<64 || size>TINYRT_STORE_MAX_PACKAGE_SIZE || offset>UINT32_MAX-size
       || !aot_metadata_matches(config,meta))return TINYRT_VERIFY_FAILED;
    uint8_t *bytes=allocate(size);if(!bytes)return TINYRT_NO_MEMORY;
    tinyrt_status_t status=TINYRT_OK;
    for(uint32_t pos=0;pos<size;) {
        uint32_t n=size-pos;if(n>1024)n=1024;
        status=io->read(io->ctx,offset+pos,bytes+pos,n);if(status!=TINYRT_OK)break;pos+=n;
    }
    wasm_module_t module=NULL;char error[192];
    if(status==TINYRT_OK)status=load_aot_module(bytes,size,policy,meta,&module,error,sizeof(error));
    if(module)wasm_runtime_unload(module);
    release(bytes);return status;
}
void tinyrt_runtime_destroy(tinyrt_runtime_t *r)
{
    if (!r) return;
    release_devices(r);
    tinyrt_gfx_resources_release(r->gfx);
    if (r->env) wasm_runtime_destroy_exec_env(r->env);
    if (r->instance) wasm_runtime_deinstantiate(r->instance);
    if (r->module) wasm_runtime_unload(r->module);
    release(r->bytes);
    release(r);
    live_instances--;
}
static tinyrt_status_t create_runtime(const void *bytes, uint32_t size,
    const tinyrt_package_policy_t *policy, const tinyrt_runtime_host_t *host,
    const tinyrt_runtime_aot_config_t *aot_config,const tinyrt_package_aot_metadata_t *meta,tinyrt_runtime_t **out)
{
    if (!out) return TINYRT_INVALID_ARGUMENT;
    *out = NULL;
    if (policy && policy->min_api_level > TINYRT_HOST_API_LEVEL) return TINYRT_ERR_API_LEVEL;
    if (!initialized || !bytes || !host || !policy_valid(policy)) return TINYRT_INVALID_ARGUMENT;
    if (live_instances) return TINYRT_BUSY;
    if(aot_config) {
        if(!aot_config_valid(aot_config))return TINYRT_INVALID_ARGUMENT;
        if(!aot_metadata_matches(aot_config,meta) || size<64 || size>TINYRT_STORE_MAX_PACKAGE_SIZE)return TINYRT_VERIFY_FAILED;
    } else if (!preflight(bytes, size, policy)) return TINYRT_VERIFY_FAILED;
    tinyrt_runtime_t *r = allocate((unsigned int)sizeof(*r));
    if (!r) return TINYRT_NO_MEMORY;
    live_instances++;
    r->policy = *policy;
    r->host = *host;
    r->aot=aot_config!=NULL;
    if(aot_config)r->guard=*aot_config->guard;
    r->clock_interval_ms=TINYRT_DEFAULT_CLOCK_INTERVAL_MS;r->callback=UINT32_MAX;
    r->bytes = allocate(size);
    if (!r->bytes) { tinyrt_runtime_destroy(r); return TINYRT_NO_MEMORY; }
    memcpy(r->bytes, bytes, size);
    tinyrt_status_t status = aot_config
        ? load_aot_module(r->bytes,size,policy,meta,&r->module,r->error,sizeof(r->error))
        : load_module(r->bytes, size, policy, &r->module, r->error, sizeof(r->error));
    if (status != TINYRT_OK) { tinyrt_runtime_destroy(r); return status; }
    allocation_failed = false;
    r->instance = wasm_runtime_instantiate(r->module, 8192, 0, r->error, sizeof(r->error));
    if (r->instance) r->env = wasm_runtime_create_exec_env(r->instance, 8192);
    if (!r->instance || !r->env) {
        status = allocation_failed ? TINYRT_NO_MEMORY : TINYRT_VERIFY_FAILED;
        tinyrt_runtime_destroy(r);
        return status;
    }
    wasm_runtime_set_user_data(r->env, r);
    for (unsigned i = 0; i < sizeof(exports) / sizeof(*exports); i++)
        r->functions[i] = wasm_runtime_lookup_function(r->instance, exports[i]);
    *out = r;
    return TINYRT_OK;
}
tinyrt_status_t tinyrt_runtime_create(const void *bytes,uint32_t size,const tinyrt_package_policy_t *policy,
    const tinyrt_runtime_host_t *host,tinyrt_runtime_t **out)
{
    return create_runtime(bytes,size,policy,host,NULL,NULL,out);
}
tinyrt_status_t tinyrt_runtime_create_aot(const void *bytes,uint32_t size,const tinyrt_package_policy_t *policy,
    const tinyrt_runtime_host_t *host,const tinyrt_runtime_aot_config_t *config,
    const tinyrt_package_aot_metadata_t *meta,tinyrt_runtime_t **out)
{
    if(!config) { if(out)*out=NULL;return TINYRT_INVALID_ARGUMENT; }
    return create_runtime(bytes,size,policy,host,config,meta,out);
}
tinyrt_status_t tinyrt_runtime_set_execution_guard(tinyrt_runtime_t *r, const tinyrt_execution_guard_t *guard)
{
    if (!r || r->ready || r->failed || r->callback != UINT32_MAX) return TINYRT_INVALID_ARGUMENT;
    if ((r->aot && !guard) || (guard && !guard_valid(guard))) return TINYRT_INVALID_ARGUMENT;
    if (guard) r->guard = *guard;
    else memset(&r->guard, 0, sizeof(r->guard));
    return TINYRT_OK;
}
void tinyrt_runtime_request_cancel(tinyrt_runtime_t *r)
{
    if (r) wasm_runtime_request_exec_env_termination(r->env);
}
static void cancel_callback(void *ctx)
{
    tinyrt_runtime_request_cancel(ctx);
}
static tinyrt_status_t invoke(tinyrt_runtime_t *r, unsigned function, uint32_t argc, uint32_t *argv)
{
    if (r->failed) return TINYRT_VERIFY_FAILED;
#if WASM_ENABLE_AOT != 0
    if(r->aot) {
        uint8_t stack_marker;
        uintptr_t low=(uintptr_t)os_thread_get_stack_boundary(),current=(uintptr_t)&stack_marker;
        if(!low || low>=current || current-low<=WASM_STACK_GUARD_SIZE) {
            release_devices(r);
            r->failed=true;snprintf(r->error,sizeof(r->error),"native stack boundary unavailable");
            return TINYRT_INVALID_ARGUMENT;
        }
    }
#endif
    if (r->guard.arm) {
        tinyrt_status_t status = r->guard.arm(r->guard.ctx, cancel_callback, r, r->guard.timeout_ms);
        if (status != TINYRT_OK) {
            r->failed = true;
            release_devices(r);
            snprintf(r->error, sizeof(r->error), "callback guard could not start");
            return status;
        }
    }
    if(!r->aot)wasm_runtime_set_instruction_count_limit(r->env, r->policy.instruction_budget);
    r->callback=function;
    r->audio_requests=0;
    bool ok = wasm_runtime_call_wasm(r->env, r->functions[function], argc, argv);
    if (r->guard.disarm) r->guard.disarm(r->guard.ctx);
    r->callback=UINT32_MAX;
    if (wasm_runtime_is_exec_env_terminated(r->env)) {
        r->failed = true;
        snprintf(r->error, sizeof(r->error), "guest callback cancelled");
    }
    if (!ok || r->failed || (int32_t)argv[0] != 0) {
        release_devices(r);
        const char *exception = wasm_runtime_get_exception(r->instance);
        if (!r->failed) snprintf(r->error, sizeof(r->error), "%s", exception ? exception : "guest returned failure");
        r->failed = true;
        return TINYRT_VERIFY_FAILED;
    }
    return TINYRT_OK;
}
tinyrt_status_t tinyrt_runtime_init(tinyrt_runtime_t *r, int32_t width, int32_t height)
{
    if (!r || r->ready || width < 1 || height < 1 || width > 4096 || height > 4096) return TINYRT_INVALID_ARGUMENT;
    r->width = width; r->height = height;
    uint32_t argv[] = { (uint32_t)width, (uint32_t)height };
    tinyrt_status_t status = invoke(r, 0, 2, argv);
    if (status == TINYRT_OK) r->ready = true;
    return status;
}
tinyrt_status_t tinyrt_runtime_event(tinyrt_runtime_t *r, int32_t kind, int32_t x, int32_t y, int32_t arg)
{
    if (!r || !r->ready || r->stopped || kind < 1 || kind > TINYRT_EV_EDIT) return TINYRT_INVALID_ARGUMENT;
    if (r->failed) return TINYRT_VERIFY_FAILED;
    /* An accepted exit leaves only the normal stop callback to run. */
    if (r->exit_requested) return TINYRT_OK;
    if(kind==7 && (r->hardware_events&(1u<<7))) {
        if(!(r->policy.permissions&TINYRT_PERMISSION_SENSOR)) return TINYRT_INVALID_ARGUMENT;
    } else if (kind!=2 && kind<=8 && !(r->policy.permissions&TINYRT_PERMISSION_INPUT)) return TINYRT_INVALID_ARGUMENT;
    if(kind==TINYRT_EV_MIC_LEVEL && (!(r->policy.permissions&TINYRT_PERMISSION_MIC) ||
        x<0 || x>32767 || y<0 || y>32767 || (uint32_t)arg>65535)) return TINYRT_INVALID_ARGUMENT;
    if ((kind==10 || kind==11) && !(r->policy.permissions&TINYRT_PERMISSION_SENSOR)) return TINYRT_INVALID_ARGUMENT;
    if (kind==12 && !(r->policy.permissions&TINYRT_PERMISSION_CLOCK)) return TINYRT_INVALID_ARGUMENT;
    if(kind==13 && !(r->policy.permissions&TINYRT_PERMISSION_ACCESSORY)) return TINYRT_INVALID_ARGUMENT;
    if (kind>=14 && !(r->policy.permissions&TINYRT_PERMISSION_REMOTE_INPUT)) return TINYRT_INVALID_ARGUMENT;
    if (kind==14 && ((uint32_t)x>3 || (uint32_t)y>128 || (uint32_t)arg>1)) return TINYRT_INVALID_ARGUMENT;
    if (kind==15 && ((uint32_t)x>3 || y || arg)) return TINYRT_INVALID_ARGUMENT;
    if (kind==TINYRT_EV_EDIT && (x<-1 || x>(int32_t)TINYRT_FOCUS_TEXT_MAX || y<0 || y>(int32_t)TINYRT_FOCUS_TEXT_MAX ||
        ((uint32_t)arg&~(TINYRT_EDIT_SOURCE_MASK|TINYRT_EDIT_COMMIT|TINYRT_EDIT_CANCEL|TINYRT_EDIT_FOCUS_LOST))))
        return TINYRT_INVALID_ARGUMENT;
    if (kind >= 3 && kind<13 && !((r->input_events|r->hardware_events) & (1u << kind))) return TINYRT_INVALID_ARGUMENT;
    if ((kind == 1 || kind == 3 || kind == 4) && (x < 0 || y < 0 || x >= r->width || y >= r->height)) return TINYRT_INVALID_ARGUMENT;
    if (kind == 6 && (x != 1 || (y != 0 && y != 1) || arg != 0)) return TINYRT_INVALID_ARGUMENT;
    if (kind == 7 && (x < -16000 || x > 16000 || y < -16000 || y > 16000 || arg < -16000 || arg > 16000)) return TINYRT_INVALID_ARGUMENT;
    /* GAMEPAD：HOME 与保留位（bit16..23）由宿主剥离，flags 只有 CONNECTED。 */
    if (kind == 8 && (((uint32_t)x & 0x00FF0000u) || ((uint32_t)arg >> 17))) return TINYRT_INVALID_ARGUMENT;
    if (kind == 2 && !(r->policy.permissions & TINYRT_PERMISSION_CLOCK)) return TINYRT_INVALID_ARGUMENT;
    uint32_t argv[] = { (uint32_t)kind, (uint32_t)x, (uint32_t)y, (uint32_t)arg };
    r->text_pending=kind==14;
    tinyrt_status_t result=invoke(r,1,4,argv);
    if(!level10(r)) r->text_pending=false;
    return result;
}
tinyrt_status_t tinyrt_runtime_stop(tinyrt_runtime_t *r)
{
    if (!r) return TINYRT_INVALID_ARGUMENT;
    if (r->failed) return TINYRT_VERIFY_FAILED;
    if (!r->ready) return TINYRT_INVALID_ARGUMENT;
    if (r->stopped) return TINYRT_OK;
    r->stopped = true;
    release_devices(r);
    if (!r->functions[3]) return TINYRT_OK;
    uint32_t argv[1] = { 0 };
    return invoke(r,3,0,argv);
}
tinyrt_status_t tinyrt_runtime_render(tinyrt_runtime_t *r, tinyrt_frame_t *out)
{
    if (!out) return TINYRT_INVALID_ARGUMENT;
    /* Raster callers initialize their frame once; legacy skip still changes
     * only count, including arbitrary legacy output tails. */
    if(out->commands[0].kind==TINYRT_DRAW_RASTER && out->gfx_bytes && out->gfx_bytes<=TINYRT_GFX_MAX_BYTES)tinyrt_frame_release(out);
    out->count = 0;
    if (!r || !r->ready || r->stopped) return TINYRT_INVALID_ARGUMENT;
    if (r->failed) return TINYRT_VERIFY_FAILED;
    if (r->exit_requested) return TINYRT_OK;
    r->skipped = false;
    r->gfx_open=false;r->gfx_rejected=false;
    r->image_count=0;
    r->frame = out;
    uint32_t argv[1] = { 0 };
    tinyrt_status_t status = invoke(r, 2, 0, argv);
    r->text_pending=false;
    r->frame = NULL;
    if (r->gfx_rejected || r->gfx_open) { if(out->count && out->commands[0].kind==TINYRT_DRAW_RASTER)tinyrt_frame_release(out); out->count=0;return TINYRT_INVALID_ARGUMENT; }
    if (status == TINYRT_OK && !out->count && !r->skipped) {
        release_devices(r);
        fail(r, "empty frame");
        status = TINYRT_VERIFY_FAILED;
    }
    if (status != TINYRT_OK) { if(out->count && out->commands[0].kind==TINYRT_DRAW_RASTER)tinyrt_frame_release(out);out->count = 0; }
    return status;
}
uint32_t tinyrt_runtime_clock_interval_ms(const tinyrt_runtime_t *r)
{
    return r && r->ready && !r->failed && !r->stopped ? r->clock_interval_ms : TINYRT_DEFAULT_CLOCK_INTERVAL_MS;
}
bool tinyrt_runtime_edge_owned(const tinyrt_runtime_t *r)
{
    return r && r->ready && !r->failed && !r->stopped && r->edge_owned;
}
uint32_t tinyrt_runtime_input_events(const tinyrt_runtime_t *r)
{
    return r && r->ready && !r->failed && !r->stopped ? (r->input_events|r->hardware_events) : 0;
}
const char *tinyrt_runtime_last_error(const tinyrt_runtime_t *r)
{
    return r ? r->error : "invalid runtime";
}
