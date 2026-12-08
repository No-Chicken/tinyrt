#ifndef TINYRT_RUNTIME_H
#define TINYRT_RUNTIME_H
#include "tinyrt_package.h"
#include "tinyrt_gfx.h"
#ifdef __cplusplus
extern "C" {
#endif
#define TINYRT_FRAME_MAX_PIXEL_BYTES (256u * 240u * 2u)
#define TINYRT_HTTPS_URL_MAX_BYTES 512u
#define TINYRT_HTTPS_BODY_MAX_BYTES 8192u
#define TINYRT_HTTPS_PENDING (-3)
#define TINYRT_HTTPS_SHORT_BUFFER (-4)
/* Level 9 网络：句柄式 HTTP(S)、WebSocket 与 TCP/TLS/UDP 套接字。 */
#define TINYRT_NET_PENDING (-3)
#define TINYRT_NET_SHORT_BUFFER (-4)
#define TINYRT_HTTP_URL_MAX_BYTES 2048u
#define TINYRT_HTTP_HEADERS_MAX_BYTES 2048u
#define TINYRT_HTTP_BODY_MAX_BYTES 65536u
#define TINYRT_NET_IO_MAX_BYTES 65536u
#define TINYRT_HTTP_GET 0u
#define TINYRT_HTTP_POST 1u
#define TINYRT_HTTP_PUT 2u
#define TINYRT_HTTP_DELETE 3u
#define TINYRT_HTTP_PATCH 4u
#define TINYRT_HTTP_HEAD 5u
#define TINYRT_HTTP_METHOD_MASK 0xffu
#define TINYRT_HTTP_STREAM_BODY 0x100u
#define TINYRT_HTTP_MAX_HANDLES 2u
#define TINYRT_WS_MESSAGE_MAX_BYTES 65536u
#define TINYRT_WS_TEXT 1u
#define TINYRT_WS_BINARY 2u
#define TINYRT_WS_MAX_HANDLES 2u
#define TINYRT_NET_IDLE 0
#define TINYRT_NET_CONNECTING 1
#define TINYRT_NET_OPEN 2
#define TINYRT_NET_CLOSED 3
#define TINYRT_SOCK_TCP 1u
#define TINYRT_SOCK_TLS 2u
#define TINYRT_SOCK_UDP 3u
#define TINYRT_SOCK_MAX_HANDLES 2u
#define TINYRT_SOCK_HOST_MAX_BYTES 253u
#define TINYRT_SOCK_DATAGRAM_MAX_BYTES 1472u
#define TINYRT_NET_TOTAL_DEFAULT_MS 120000u
#define TINYRT_NET_IDLE_DEFAULT_MS 30000u
#define TINYRT_NET_TOTAL_MAX_MS 3600000u
#define TINYRT_NET_IDLE_MIN_MS 1000u
#define TINYRT_NET_IDLE_MAX_MS 300000u
/* Level 13 附近徽章直连：一次一包，无路由器、无中转服务器。 */
#define TINYRT_PEER_MAX_BYTES 1400u
#define TINYRT_PEER_BROADCAST 0u
#define TINYRT_PEER_CODE_MAX 999999u
#define TINYRT_PEER_PENDING (-3)
#define TINYRT_PEER_SHORT_BUFFER (-4)
/* Level 9 焦点式文本输入。 */
#define TINYRT_EV_EDIT 16
#define TINYRT_FOCUS_TEXT_MAX 256u
#define TINYRT_FOCUS_HINT_MAX 32u
#define TINYRT_TEXT_SECRET 0x01u
#define TINYRT_TEXT_MULTILINE 0x02u
#define TINYRT_TEXT_KIND_MASK 0xF0u
#define TINYRT_TEXT_KIND_MAX 0x30u
#define TINYRT_EDIT_SOURCE_MASK 0x0Fu
#define TINYRT_EDIT_COMMIT 0x100u
#define TINYRT_EDIT_CANCEL 0x200u
#define TINYRT_EDIT_FOCUS_LOST 0x400u
#define TINYRT_AUDIO_MAX_BYTES 32000u
#define TINYRT_AUDIO_SAMPLE_RATE 16000u
#define TINYRT_HAPTIC_MAX_DURATION_MS 2000u
#define TINYRT_DEFAULT_CLOCK_INTERVAL_MS 100u
#define TINYRT_RUNTIME_HEAP_LIMIT (2u * 1024u * 1024u)
typedef struct tinyrt_runtime tinyrt_runtime_t;
#define TINYRT_EXECUTION_GUARD_VERSION 1
#define TINYRT_CALLBACK_TIMEOUT_MAX_MS 3000u
#define TINYRT_INPUT_EVENTS_MASK 0x38u
#define TINYRT_TEXT_WRAP 0x10u
typedef struct {
    void *ctx;
    tinyrt_status_t (*arm)(void *, void (*cancel)(void *), void *cancel_ctx, uint32_t timeout_ms);
    void (*disarm)(void *);
    uint32_t timeout_ms;
} tinyrt_execution_guard_t;
#define TINYRT_RUNTIME_AOT_VERSION 1
typedef struct {
    const tinyrt_package_aot_profile_t *profile;
    const tinyrt_execution_guard_t *guard;
} tinyrt_runtime_aot_config_t;
typedef enum { TINYRT_DRAW_CLEAR=1, TINYRT_DRAW_RECT=2, TINYRT_DRAW_TEXT=3,
    TINYRT_DRAW_ROUND_RECT=4, TINYRT_DRAW_ARC=5, TINYRT_DRAW_TEXT_BOX=6,
    TINYRT_DRAW_RGB565=7, TINYRT_DRAW_RGB565_SCALED=8, TINYRT_DRAW_RASTER=9 } tinyrt_draw_kind_t;
typedef struct {
    uint32_t kind;
    int32_t x, y, w, h;
    uint32_t rgb;
    int32_t radius, thickness, start_angle, end_angle, font_px, align;
    int32_t source_w, source_h;
    uint32_t pixel_offset;
    char text[TINYRT_TEXT_MAX_BYTES+1u];
} tinyrt_draw_command_t;
typedef struct tinyrt_frame {
    uint32_t count;
    tinyrt_draw_command_t commands[TINYRT_FRAME_MAX_COMMANDS];
    uint32_t pixel_bytes;
    uint8_t pixels[TINYRT_FRAME_MAX_PIXEL_BYTES];
    uint32_t gfx_bytes, gfx_flags, gfx_scale, damage_count;
    tinyrt_gfx_damage_t damage[8];
    tinyrt_gfx_resources_t *gfx_resources;
    uint8_t gfx_records[TINYRT_GFX_MAX_BYTES];
} tinyrt_frame_t;
typedef struct {
    int32_t (*imu_config)(uint32_t rate,uint32_t mask);
    int32_t (*imu_read)(int32_t values[7]);
    int32_t (*time_local)(int32_t values[9]);
    int32_t (*battery_info)(int32_t values[4]);
    int32_t (*display_brightness)(int32_t percent);
    int32_t (*screen_keep_on)(int32_t on);
    int32_t (*audio_write)(const void *pcm,uint32_t length);
    int32_t (*audio_queue_free)(void);
    int32_t (*audio_tone)(uint32_t hz,uint32_t ms);
    int32_t (*haptic_pattern)(const uint16_t *steps,uint32_t count);
    int32_t (*acc_send)(uint32_t type,const void *buf,uint32_t length);
    int32_t (*acc_read)(void *buf,uint32_t capacity);
    int32_t (*mic_open)(uint32_t sample_rate,uint32_t flags);
    int32_t (*mic_read)(void *dst,uint32_t length);
    int32_t (*mic_features)(void *dst,uint32_t length);
    int32_t (*mic_gain)(int32_t db);
    int32_t (*mic_close)(void);
    /* 启动时使用当前应用字库，text 在 length 后附带 NUL。 */
    int32_t (*text_measure)(const char *text,uint32_t length,uint32_t font_px,uint32_t max_w,int32_t out[3]);
    /* locale、volume、flags，布局与 sys_info v5 一致。 */
    void (*sys_state)(uint32_t out[3]);
    /* Nonblocking. Copy URL before returning. A successful read consumes the
     * complete body. Cancel invalidates pending work before the next request. */
    int32_t (*https_get)(const char *url,uint32_t length);
    int32_t (*https_read)(void *dst,uint32_t capacity);
    void (*https_cancel)(void);
    /* Borrowed spans, without terminators. Copy into session RAM before returning.
     * Both lengths zero clear the session. On failure preserve the previous profile.
     * Reset discards the owning session's profile even if a cancelled worker is
     * retiring. It must never wait for network I/O or persist credentials. */
    int32_t (*wifi_configure)(const char *ssid,uint32_t ssid_len,const char *password,uint32_t password_len);
    int32_t (*wifi_status)(void);
    void (*wifi_reset)(void);
    int32_t (*link_open)(uint32_t flags);
    int32_t (*link_close)(void);
    int32_t (*link_status)(void);
    /* Borrowed label span; copy synchronously. text_read consumes one TEXT event. */
    int32_t (*text_prompt)(uint32_t field,uint32_t flags,uint32_t max,const char *label,uint32_t label_len);
    int32_t (*text_read)(void *dst,uint32_t capacity);
    /* Level 9. Borrowed spans; copy before returning and never wait for network I/O.
     * Open calls return a handle 1..N, 0 when every slot is busy, -1 invalid, -2
     * unavailable. headers is zero or more "Name: value\r\n" lines. Timeouts come
     * from net_timeout: total 0 means unlimited, idle bounds each wait. Reads copy
     * buffered data and return TINYRT_NET_PENDING when nothing has arrived yet. */
    int32_t (*http_request)(uint32_t method,const char *url,uint32_t url_len,const char *headers,
                            uint32_t headers_len,const void *body,uint32_t body_len,uint32_t total_ms,uint32_t idle_ms);
    /* STREAM_BODY only: bytes accepted, 0 when full; length 0 ends the body. */
    int32_t (*http_write)(int32_t handle,const void *data,uint32_t length);
    int32_t (*http_status)(int32_t handle);
    /* Bytes, 0 at end of body, PENDING, or -1 after a failure once drained. */
    int32_t (*http_read)(int32_t handle,void *dst,uint32_t capacity);
    /* Final response header, case-insensitive: length, PENDING, -2 absent, SHORT_BUFFER. */
    int32_t (*http_header)(int32_t handle,const char *name,uint32_t name_len,void *dst,uint32_t capacity);
    void (*http_close)(int32_t handle);
    int32_t (*ws_open)(const char *url,uint32_t url_len,const char *headers,uint32_t headers_len,uint32_t timeout_ms);
    int32_t (*ws_state)(int32_t handle);
    /* Whole message: 0 queued, 1 not open or queue full. */
    int32_t (*ws_send)(int32_t handle,uint32_t type,const void *data,uint32_t length);
    /* Whole message and type, PENDING, SHORT_BUFFER (kept), or -1 once closed and drained. */
    int32_t (*ws_recv)(int32_t handle,void *dst,uint32_t capacity,uint32_t *type);
    void (*ws_close)(int32_t handle);
    int32_t (*sock_open)(uint32_t type,const char *host,uint32_t host_len,uint32_t port,uint32_t timeout_ms);
    int32_t (*sock_state)(int32_t handle);
    /* TCP/TLS: bytes accepted, 0 when full. UDP: whole datagram or 0. -1 closed. */
    int32_t (*sock_send)(int32_t handle,const void *data,uint32_t length);
    /* TCP/TLS: stream bytes. UDP: one datagram, SHORT_BUFFER keeps it. */
    int32_t (*sock_recv)(int32_t handle,void *dst,uint32_t capacity);
    void (*sock_close)(int32_t handle);
    /* Level 9 focus text. One focus per session; the host keeps the latest
     * whole value and mirrors it to linked editors. Borrowed spans: copy before
     * returning. focus: 0, -1 invalid, -2 no bonded editor (local focus still valid). */
    int32_t (*text_focus)(uint32_t flags,uint32_t max,const char *hint,uint32_t hint_len,
                          const char *text,uint32_t text_len,int32_t caret);
    int32_t (*text_blur)(void);
    int32_t (*text_set)(const char *text,uint32_t length,int32_t caret);
    /* Current whole value: bytes, -4 short buffer, -2 no focus. */
    int32_t (*text_value)(void *dst,uint32_t capacity);
    /* Station MAC; returns 0 and fills six bytes, or -2. */
    int32_t (*wifi_mac)(uint8_t mac[6]);
    /* Level 10：每会话一个编码器和一个解码器，同步使用借用的缓冲区。 */
    int32_t (*opus_enc_open)(uint32_t frame_ms,uint32_t bitrate,uint32_t complexity);
    int32_t (*opus_encode)(const void *pcm,uint32_t pcm_len,void *packet,uint32_t capacity);
    int32_t (*opus_enc_close)(void);
    int32_t (*opus_dec_open)(void);
    int32_t (*opus_decode)(const void *packet,uint32_t packet_len,void *pcm,uint32_t capacity);
    int32_t (*opus_dec_close)(void);
    /* Level 12: schedule normal stop after the event callback returns. */
    int32_t (*app_exit)(void);
    /* Level 13 PEER. The host owns the radio, filters packets to the current app
     * and hands the guest session-local peer numbers 1.. instead of addresses.
     * open/close never wait for the radio: open returns 0 when the start is
     * accepted, -2 unavailable. channel 0 means the host default.
     * send: peer 0 broadcasts; 0 queued, 1 busy (starting, rate limit or queue
     * full), -1 invalid, -2 unknown peer or radio failed.
     * recv: one packet, bytes or PENDING; SHORT_BUFFER keeps it; -2 radio failed.
     * pair: derive a link key from a code both screens show; 0, -1, -2 no slot.
     * Borrowed spans; copy before returning. */
    int32_t (*peer_open)(uint32_t channel,uint32_t flags);
    int32_t (*peer_send)(uint32_t peer,const void *data,uint32_t length);
    int32_t (*peer_recv)(uint32_t *peer,int32_t *rssi,void *dst,uint32_t capacity);
    int32_t (*peer_pair)(uint32_t peer,uint32_t code);
    void (*peer_close)(void);
} tinyrt_device_api_t;

typedef struct {
    void *ctx;
    int32_t (*kv_get)(void *, uint32_t key, int32_t fallback);
    tinyrt_status_t (*kv_set)(void *, uint32_t key, int32_t value);
    uint32_t (*now_ms)(void *);
    /* Current verified package resources only. At most 4096 bytes per call;
     * no directory lookup, mutation, or unrelated package access. */
    tinyrt_status_t (*asset_read)(void *,uint32_t offset,void *,uint32_t length);
    /* Must validate the current resource range and own any queued copy.
     * BUSY means dropped/unavailable without poisoning the guest. */
    tinyrt_status_t (*audio_play)(void *,uint32_t offset,uint32_t length,uint32_t sample_rate);
    /* Optional nonblocking haptics; BUSY means unavailable. */
    tinyrt_status_t (*haptic_pulse)(void *,uint32_t strength,uint32_t duration_ms);
    tinyrt_status_t (*haptic_stop)(void *);
    void (*debug_log)(void *,const char *text,uint32_t length);
    uint32_t (*random_u32)(void *);
    const tinyrt_device_api_t *device;
    int32_t (*blob_read)(void *ctx,void *dst,uint32_t capacity);
    int32_t (*blob_write)(void *ctx,const void *src,uint32_t length);
    /* Zero lets a direct runtime host support the full package quota. */
    uint32_t kv_keys;
} tinyrt_runtime_host_t;
/* All APIs are serialized by ONE owner thread. ESP-IDF owner MUST be a
 * pthread, not a raw FreeRTOS task (WAMR port calls pthread_self). Call init
 * once on that thread, destroy every instance before shutdown. Validator uses
 * the same thread and initialized runtime. No API may run from the LVGL task.
 * Host callbacks must be bounded RAM operations, never NVS commit or waits.
 * Guest calls can mutate host RAM; caller checkpoints/rolls back on failure. */
tinyrt_status_t tinyrt_runtime_system_init(void);
void tinyrt_runtime_system_shutdown(void);
/* Tracked allocator bytes, including module copy, plus AOT mapping reservations
 * rounded conservatively to 64 KiB per mapping. Excludes caller package/prefetch
 * buffers, caller frames, system thread/lock overhead and allocator headers.
 * Owner-thread telemetry only; reservations can exceed physical mapping bytes. */
size_t tinyrt_runtime_memory_used(void);
/* High-water tracked bytes/reservations since the most recent system init;
 * retained after shutdown for diagnostics, reset by the next fresh init. */
size_t tinyrt_runtime_memory_peak(void);
tinyrt_status_t tinyrt_runtime_validate_wasm(void *, const tinyrt_store_io_t *,
    uint32_t absolute_wasm_offset, uint32_t wasm_size, const tinyrt_package_policy_t *);
/* Copies bytes; does not execute guest code. Requires ABI exports/signatures,
 * bounded memory and imports; rejects implicit initialization entry points. */
tinyrt_status_t tinyrt_runtime_create(const void *, uint32_t,
    const tinyrt_package_policy_t *, const tinyrt_runtime_host_t *, tinyrt_runtime_t **);
/* AOT is an explicit build-time opt-in. The host profile and metadata must come
 * from the package verifier, never from an unchecked caller. Machine code safety
 * depends on compilation by the pinned toolchain, which the store checks.
 * Config requires a deadline guard; AOT uses it instead of instruction counts.
 * The validator context is a tinyrt_runtime_aot_config_t; validation does not
 * execute guest code. Creation copies guard configuration and module bytes. */
bool tinyrt_runtime_aot_supported(void);
tinyrt_status_t tinyrt_runtime_validate_aot(void *, const tinyrt_store_io_t *,
    uint32_t absolute_aot_offset, uint32_t aot_size, const tinyrt_package_policy_t *,
    const tinyrt_package_aot_metadata_t *);
tinyrt_status_t tinyrt_runtime_create_aot(const void *, uint32_t,
    const tinyrt_package_policy_t *, const tinyrt_runtime_host_t *,
    const tinyrt_runtime_aot_config_t *, const tinyrt_package_aot_metadata_t *, tinyrt_runtime_t **);
/* Set before init; NULL disables the optional Wasm deadline guard. AOT requires
 * a guard and rejects NULL. A configured
 * guard arms once per callback with an absolute timeout (1..3000 ms), never on
 * host imports. Successful arm must be paired with synchronous disarm that
 * waits for all cancellation callbacks before returning. Failed arm must leave
 * no callback pending. Context must outlive this runtime. */
tinyrt_status_t tinyrt_runtime_set_execution_guard(tinyrt_runtime_t *, const tinyrt_execution_guard_t *);
/* The guard's cancel callback uses this atomic-only operation. A supervising
 * thread may call it only while the owner keeps the runtime alive through the
 * arm/disarm interval. All other runtime APIs remain owner-thread-only. */
void tinyrt_runtime_request_cancel(tinyrt_runtime_t *);
tinyrt_status_t tinyrt_runtime_init(tinyrt_runtime_t *, int32_t width, int32_t height);
tinyrt_status_t tinyrt_runtime_event(tinyrt_runtime_t *, int32_t kind, int32_t x, int32_t y, int32_t arg);
/* Optional ()i export; absent is a no-op. Once successfully initialized, call
 * at most once under the normal callback budget. No drawing; no calls after
 * failure. Owner checkpoints/rolls back RAM KV and must destroy afterwards. */
tinyrt_status_t tinyrt_runtime_stop(tinyrt_runtime_t *);
/* Raster output storage must be zero initialized before its first use.
 * Reusing a previously returned raster frame automatically releases its resource
 * snapshot; copied/queued frames must retain separately and release on retirement.
 * Draws directly into caller-owned, exclusively writable, unpublished storage.
 * The pointer is borrowed only during this call. Publish only TINYRT_OK frames
 * with count > 0; only commands[0..count) and pixels[0..pixel_bytes) are valid.
 * Unused tails are untouched. draw_skip changes only count to zero; retain the
 * previous display. Every failure with non-NULL out also sets count to zero;
 * other output contents are unspecified and are not rolled back. Guest failure
 * poisons the instance: only last_error/destroy remain valid. Every render
 * starts a fresh frame; first command must clear it, no retained guest pointer. */
tinyrt_status_t tinyrt_runtime_render(tinyrt_runtime_t *, tinyrt_frame_t *);
/* Current scheduling request, 1..1000 ms; NULL/not running returns 100 ms.
 * Host schedules one next callback after completion; no catch-up loop. */
uint32_t tinyrt_runtime_clock_interval_ms(const tinyrt_runtime_t *);
/* Optional PRESS=3/MOVE=4/CANCEL=5 subscription bits; zero for legacy, stopped,
 * failed or uninitialized instances. RELEASE=1 and CLOCK=2 remain unchanged. */
uint32_t tinyrt_runtime_input_events(const tinyrt_runtime_t *);
/* Edge ownership is a routing option, not event kind 9 (MIC_LEVEL). */
bool tinyrt_runtime_edge_owned(const tinyrt_runtime_t *);
const char *tinyrt_runtime_last_error(const tinyrt_runtime_t *);
void tinyrt_runtime_destroy(tinyrt_runtime_t *);
#ifdef __cplusplus
}
#endif
#endif
