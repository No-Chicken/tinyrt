#ifndef TINYRT_MANAGER_H
#define TINYRT_MANAGER_H
#include "tinyrt_runtime.h"
typedef struct tinyrt_manager tinyrt_manager_t;
typedef enum {
    TINYRT_CRASH_INIT = 1, TINYRT_CRASH_EVENT, TINYRT_CRASH_RENDER, TINYRT_CRASH_STOP
} tinyrt_crash_phase_t;
typedef struct {
    tinyrt_package_id_t app;
    tinyrt_crash_phase_t phase;
    uint32_t function_index, pc; /* UINT32_MAX when the backend supplies no trap location. */
    char reason[161];
} tinyrt_crash_t;
/* Last failed guest callback, retained in RAM until replaced or manager destruction. */
tinyrt_status_t tinyrt_manager_last_crash(const tinyrt_manager_t *manager, tinyrt_crash_t *out);
#define TINYRT_MANAGER_SAVE_INTERVAL_MS 5000u
typedef struct {
    void *ctx;
    tinyrt_status_t (*load)(void *,const char *,uint32_t *,int32_t *values);
    tinyrt_status_t (*save)(void *,const char *,uint32_t,const int32_t *values);
    tinyrt_status_t (*clear)(void *,const char *);
    uint32_t (*now_ms)(void *);
    void (*debug_log)(void *,const char *app_id,const char *text,uint32_t length);
    uint32_t (*random_u32)(void *);
    const tinyrt_device_api_t *device;
    /* Zero selects the original 16-slot load/save adapter. */
    uint32_t kv_keys;
    int32_t (*blob_read)(const char *app_id,void *dst,uint32_t capacity);
    tinyrt_status_t (*save_state)(const char *id,uint32_t mask,const int32_t *values,const void *blob,uint32_t length);
    /* Level 5 的可选写入估算。仅在启动 Guest 前和成功持久化后调用。 */
    uint32_t (*blob_available)(void);
} tinyrt_manager_storage_t;
/* Adapter copies PCM before returning; stop discards queued/in-progress audio.
 * Adapter context outlives manager; callbacks never retain manager pointers. */
typedef struct {
    void *ctx;
    tinyrt_status_t (*play)(void *,const void *,uint32_t length,uint32_t sample_rate);
    void (*stop)(void *);
} tinyrt_manager_audio_t;
/* Adapter schedules bounded pulses without blocking. Stop must cancel active
 * output; manager calls it on normal stop, faults and close. */
typedef struct {
    void *ctx;
    tinyrt_status_t (*pulse)(void *,uint32_t strength,uint32_t duration_ms);
    tinyrt_status_t (*stop)(void *);
} tinyrt_manager_haptic_t;
tinyrt_status_t tinyrt_manager_set_haptic(tinyrt_manager_t *,const tinyrt_manager_haptic_t *);

typedef struct { uint64_t init_us,event_us,render_us; uint32_t init_calls,event_calls,render_calls; } tinyrt_manager_perf_t;
/* Optional monotonic microsecond clock, serialized owner only. Set before start.
 * Getter is cumulative and follows the event/render export boundaries exactly.
 * Guest composition may occur in either export; imports are included in that export.
 * Store persistence, host raster and panel transfer are excluded. */
tinyrt_status_t tinyrt_manager_set_perf_clock(tinyrt_manager_t *,void *,uint64_t (*)(void *));
void tinyrt_manager_perf(const tinyrt_manager_t *,tinyrt_manager_perf_t *);
tinyrt_status_t tinyrt_manager_set_audio(tinyrt_manager_t *,const tinyrt_manager_audio_t *);
/* Synchronous single-owner engine. Runtime system must already be initialized
 * on this owner thread; close manager before shutting down the runtime. */
tinyrt_status_t tinyrt_manager_open(const tinyrt_store_io_t *,const tinyrt_package_verifier_t *,const tinyrt_manager_storage_t *,tinyrt_manager_t **);
void tinyrt_manager_close(tinyrt_manager_t *);
/* Configure before start, while no instance is live. Context outlives manager;
 * the same guard applies separately to init/event/render/stop callbacks. */
tinyrt_status_t tinyrt_manager_set_execution_guard(tinyrt_manager_t *,const tinyrt_execution_guard_t *);
/* Opaque inventory revision; same semantics as tinyrt_store_generation. */
tinyrt_status_t tinyrt_manager_generation(tinyrt_manager_t *,uint64_t *);
tinyrt_status_t tinyrt_manager_stats(tinyrt_manager_t *,tinyrt_store_stats_t *);
uint32_t tinyrt_manager_clock_interval_ms(const tinyrt_manager_t *);
uint32_t tinyrt_manager_input_events(const tinyrt_manager_t *);
bool tinyrt_manager_edge_owned(const tinyrt_manager_t *);
/* Runtime allocator telemetry (not the separately allocated manager/store).
 * NULL returns zero. Limit is TINYRT_RUNTIME_HEAP_LIMIT. */
size_t tinyrt_manager_memory_used(const tinyrt_manager_t *);
size_t tinyrt_manager_memory_peak(const tinyrt_manager_t *);
tinyrt_status_t tinyrt_manager_list(tinyrt_manager_t *,tinyrt_package_metadata_t out[TINYRT_STORE_MAX_APPS],uint32_t *count);
/* Diagnostic committed identities, never runnable metadata. Uninstall accepts
 * these exact identities; begin permits identical-package repair or an upgrade. */
tinyrt_status_t tinyrt_manager_list_quarantined(tinyrt_manager_t *,tinyrt_app_info_t out[TINYRT_STORE_MAX_APPS],uint32_t *count);
tinyrt_status_t tinyrt_manager_query(tinyrt_manager_t *,const tinyrt_package_id_t *,tinyrt_app_info_t *);
/* Authenticated optional cover metadata; absent cover returns NOT_FOUND.
 * Single-owner APIs, unavailable during install. Read exact ranges <=4096 bytes;
 * offsets are relative to the complete cover section, including its header. */
tinyrt_status_t tinyrt_manager_cover_query(tinyrt_manager_t *,const tinyrt_package_id_t *,tinyrt_package_cover_t *);
tinyrt_status_t tinyrt_manager_cover_read(tinyrt_manager_t *,const tinyrt_package_id_t *,uint32_t offset,void *,uint32_t size);
tinyrt_status_t tinyrt_manager_font_query(tinyrt_manager_t *,const tinyrt_package_id_t *,tinyrt_package_font_t *);
tinyrt_status_t tinyrt_manager_font_read(tinyrt_manager_t *,const tinyrt_package_id_t *,uint32_t offset,void *,uint32_t size);

tinyrt_status_t tinyrt_manager_begin(tinyrt_manager_t *,const tinyrt_app_info_t *);
tinyrt_status_t tinyrt_manager_write(tinyrt_manager_t *,const void *,uint32_t size);
tinyrt_status_t tinyrt_manager_finish(tinyrt_manager_t *);
void tinyrt_manager_abort(tinyrt_manager_t *);
tinyrt_status_t tinyrt_manager_uninstall(tinyrt_manager_t *,const tinyrt_package_id_t *);
/* start/event borrow caller-owned, exclusively writable, unpublished output
 * only for this call, following tinyrt_runtime_render's storage contract.
 * Publish only TINYRT_OK with count > 0, after persistence has also succeeded.
 * Failure with non-NULL output sets count to zero; remaining contents may have
 * changed. Keep the previously displayed frame in separate owned storage. */
tinyrt_status_t tinyrt_manager_start(tinyrt_manager_t *,const tinyrt_package_id_t *,int32_t width,int32_t height,tinyrt_frame_t *);
tinyrt_status_t tinyrt_manager_event(tinyrt_manager_t *,int32_t kind,int32_t x,int32_t y,int32_t arg,tinyrt_frame_t *);
/* KV setters change RAM. Successful init/event+render coalesce changes into at
 * most one save attempt per interval across all apps on this manager. The first
 * changed callback may save immediately; later unchanged callbacks also flush
 * pending data when due. now_ms must be monotonic modulo uint32_t; callbacks
 * must occur within one complete wrap for the timing bound to remain meaningful.
 * Guest faults/save errors discard unsaved RAM and destroy the instance.
 * Normal stop: bounded optional guest callback, then persist changed KV without
 * rendering. All outcomes destroy the instance; failure leaves durable KV
 * unchanged if the storage adapter provides transactional save. Idempotent.
 * Stop is an explicit host-controlled exception to the interval. It updates the
 * same timer; repeated host stop/start or manager recreation is not rate-limited.
 * Power loss can lose pending data; flush timing also depends on host scheduling.
 * close attempts stop but cannot report failure; call stop first if required. */
tinyrt_status_t tinyrt_manager_stop(tinyrt_manager_t *);
const char *tinyrt_manager_error(const tinyrt_manager_t *);
#endif
