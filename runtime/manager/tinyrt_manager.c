#include "tinyrt_manager.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RESOURCE_CACHE_MAX_BYTES (256u * 1024u)

struct tinyrt_manager {
    tinyrt_store_t *store;
    tinyrt_package_verifier_t verifier;
    bool require_aot_on_install;
    tinyrt_manager_storage_t storage;
    tinyrt_install_t *install;
    uint32_t received;
    tinyrt_runtime_t *runtime;
    tinyrt_execution_guard_t guard;
    void *perf_ctx;
    uint64_t (*perf_now)(void *);
    tinyrt_manager_perf_t perf;
    tinyrt_manager_audio_t audio;
    tinyrt_manager_haptic_t haptic;
    uint8_t *audio_buffer;
    uint8_t *blob;
    uint32_t blob_len,blob_capacity,blob_write_max;
    bool blob_dirty;
    tinyrt_crash_t crash;
    tinyrt_app_info_t running;
    uint32_t resource_offset,resource_size;
    uint8_t *resource_cache;
    uint32_t resource_cache_size;
    uint32_t mask;
    int32_t values[TINYRT_KV_KEYS_MAX];
    uint32_t durable_mask, last_save_ms;
    int32_t durable_values[TINYRT_KV_KEYS_MAX];
    bool save_attempted;
    tinyrt_package_metadata_t catalog[TINYRT_STORE_MAX_APPS];
    tinyrt_app_info_t scratch[TINYRT_STORE_MAX_APPS]; /* Single-owner heap workspace. */
    uint32_t catalog_count;
    bool catalog_valid;
    char error[128];
};
typedef struct {
    tinyrt_manager_t *manager;
    tinyrt_package_id_t id;
} package_reader_t;
static tinyrt_status_t package_read(void *ctx, uint32_t off, void *bytes, uint32_t size) {
    package_reader_t *r = ctx;
    return tinyrt_store_read(r->manager->store, &r->id, off, bytes, size);
}
static tinyrt_status_t inspect(tinyrt_manager_t *m, const tinyrt_app_info_t *app,
                               tinyrt_package_metadata_t *out) {
    package_reader_t reader = {m, app->id};
    tinyrt_store_io_t io = {0};
    io.ctx = &reader;
    io.read = package_read;
    tinyrt_status_t status = tinyrt_package_inspect(&m->verifier, &io, 0, app->package_size, out);
    if (status == TINYRT_OK &&
        (out->app.package_size != app->package_size || out->app.id.version != app->id.version ||
         memcmp(out->app.id.app_id, app->id.app_id, 32) || memcmp(out->app.id.sha256, app->id.sha256, 32))) {
        memset(out, 0, sizeof(*out));
        return TINYRT_VERIFY_FAILED;
    }
    return status;
}
tinyrt_status_t tinyrt_manager_open(const tinyrt_store_io_t *io, const tinyrt_package_verifier_t *v,
                                    const tinyrt_manager_storage_t *storage, tinyrt_manager_t **out) {
    if (!out)
        return TINYRT_INVALID_ARGUMENT;
    *out = NULL;
    if (!io || !v || !storage || !storage->load || !storage->save || !storage->clear || !storage->now_ms ||
        (storage->kv_keys && storage->kv_keys != TINYRT_KV_KEYS_BASE && storage->kv_keys != TINYRT_KV_KEYS_MAX))
        return TINYRT_INVALID_ARGUMENT;
    tinyrt_manager_t *m = calloc(1, sizeof(*m));
    if (!m)
        return TINYRT_NO_MEMORY;
    m->verifier = *v;
    m->require_aot_on_install=v->require_aot_on_install;
    m->verifier.require_aot_on_install=false;
    m->storage = *storage;
    if (!m->storage.kv_keys) m->storage.kv_keys = TINYRT_KV_KEYS_BASE;
    tinyrt_status_t r = tinyrt_store_open(io, tinyrt_package_verify, &m->verifier, &m->store);
    if (r != TINYRT_OK) {
        free(m);
        return r;
    }
    *out = m;
    return TINYRT_OK;
}
static void destroy_runtime(tinyrt_manager_t *m) {
    if (!m)
        return;
    if (m->runtime && m->audio.stop) m->audio.stop(m->audio.ctx);
    if (m->runtime && m->haptic.stop) (void)m->haptic.stop(m->haptic.ctx);
    free(m->blob);m->blob=NULL;m->blob_len=0;m->blob_dirty=false;
    free(m->audio_buffer);m->audio_buffer=NULL;
    tinyrt_runtime_destroy(m->runtime);
    m->runtime = NULL;
    free(m->resource_cache);
    m->resource_cache = NULL;
    m->resource_cache_size = 0;
    m->resource_offset = m->resource_size = 0;
    memset(&m->running, 0, sizeof(m->running));
    m->mask = 0;
    memset(m->values, 0, sizeof(m->values));
    m->durable_mask = 0;
    memset(m->durable_values, 0, sizeof(m->durable_values));
}
tinyrt_status_t tinyrt_manager_set_execution_guard(tinyrt_manager_t *m, const tinyrt_execution_guard_t *guard) {
    if (!m) return TINYRT_INVALID_ARGUMENT;
    if (m->runtime) return TINYRT_BUSY;
    if (guard && (!guard->arm || !guard->disarm || !guard->timeout_ms ||
                  guard->timeout_ms > TINYRT_CALLBACK_TIMEOUT_MAX_MS)) return TINYRT_INVALID_ARGUMENT;
    if (guard) m->guard = *guard;
    else memset(&m->guard, 0, sizeof(m->guard));
    return TINYRT_OK;
}
tinyrt_status_t tinyrt_manager_set_audio(tinyrt_manager_t *m,const tinyrt_manager_audio_t *audio) {
    if (!m || (audio && (!audio->play || !audio->stop))) return TINYRT_INVALID_ARGUMENT;
    if (m->runtime) return TINYRT_BUSY;
    if(audio)m->audio=*audio;
    else memset(&m->audio,0,sizeof(m->audio));
    return TINYRT_OK;
}
tinyrt_status_t tinyrt_manager_set_haptic(tinyrt_manager_t *m,const tinyrt_manager_haptic_t *haptic) {
    if (!m || (haptic && (!haptic->pulse || !haptic->stop))) return TINYRT_INVALID_ARGUMENT;
    if (m->runtime) return TINYRT_BUSY;
    if (haptic) m->haptic=*haptic;
    else memset(&m->haptic,0,sizeof(m->haptic));
    return TINYRT_OK;
}
static void refresh_blob_write_max(tinyrt_manager_t *m) {
    m->blob_write_max = m->blob_capacity;
    if (m->blob_capacity > TINYRT_BLOB_LEGACY_MAX_BYTES && m->storage.blob_available) {
        uint32_t available = m->storage.blob_available();
        if (available < m->blob_write_max) m->blob_write_max = available;
    }
}
static tinyrt_status_t persist(tinyrt_manager_t *m, bool force) {
    if (!m->blob_dirty && m->mask == m->durable_mask && !memcmp(m->values, m->durable_values, sizeof(m->values)))
        return TINYRT_OK;
    uint32_t now = m->storage.now_ms(m->storage.ctx);
    if (!force && m->save_attempted && (uint32_t)(now - m->last_save_ms) < TINYRT_MANAGER_SAVE_INTERVAL_MS)
        return TINYRT_OK;
    /* Failed attempts consume the same allowance so restarting after a storage
     * failure cannot turn ordinary callbacks into an unbounded retry loop. */
    m->save_attempted = true;
    m->last_save_ms = now;
    tinyrt_status_t r = m->blob_dirty ?
        m->storage.save_state(m->running.id.app_id,m->mask,m->values,m->blob,m->blob_len) :
        m->storage.save(m->storage.ctx, m->running.id.app_id, m->mask, m->values);
    if (r == TINYRT_OK) {
        m->blob_dirty = false;
        m->durable_mask = m->mask;
        memcpy(m->durable_values, m->values, sizeof(m->values));
        refresh_blob_write_max(m);
    }
    return r;
}
tinyrt_status_t tinyrt_manager_last_crash(const tinyrt_manager_t *m, tinyrt_crash_t *out) {
    if (!m || !out) return TINYRT_INVALID_ARGUMENT;
    if (!m->crash.phase) return TINYRT_NOT_FOUND;
    *out = m->crash;
    return TINYRT_OK;
}

static void record_crash(tinyrt_manager_t *m, tinyrt_status_t status, tinyrt_crash_phase_t phase) {
    if (status != TINYRT_VERIFY_FAILED) return;
    m->crash.app = m->running.id;
    m->crash.phase = phase;
    m->crash.function_index = UINT32_MAX;
    m->crash.pc = UINT32_MAX;
    const char *reason = tinyrt_runtime_last_error(m->runtime);
    snprintf(m->crash.reason, sizeof(m->crash.reason), "%s", reason && *reason ? reason : "guest callback failed");
}

tinyrt_status_t tinyrt_manager_stop(tinyrt_manager_t *m) {
    if (!m)
        return TINYRT_INVALID_ARGUMENT;
    if (!m->runtime)
        return TINYRT_OK;
    tinyrt_status_t r = tinyrt_runtime_stop(m->runtime);
    record_crash(m, r, TINYRT_CRASH_STOP);
    const char *detail = r == TINYRT_OK ? "stop persistence failed" : tinyrt_runtime_last_error(m->runtime);
    if (r == TINYRT_OK)
        r = persist(m, true);
    if (r != TINYRT_OK)
        snprintf(m->error, sizeof(m->error), "%s (status=%d)", detail && *detail ? detail : "application stop failed", r);
    destroy_runtime(m);
    return r;
}
void tinyrt_manager_abort(tinyrt_manager_t *m) {
    if (!m)
        return;
    tinyrt_store_abort(m->install);
    m->install = NULL;
    m->received = 0;
}
void tinyrt_manager_close(tinyrt_manager_t *m) {
    if (!m)
        return;
    (void)tinyrt_manager_stop(m);
    tinyrt_manager_abort(m);
    tinyrt_store_close(m->store);
    free(m);
}
tinyrt_status_t tinyrt_manager_list(tinyrt_manager_t *m, tinyrt_package_metadata_t out[TINYRT_STORE_MAX_APPS], uint32_t *count) {
    if (!m || !out || !count)
        return TINYRT_INVALID_ARGUMENT;
    *count = 0;
    if (m->install)
        return TINYRT_BUSY;
    tinyrt_app_info_t *apps=m->scratch;
    uint32_t n = 0;
    tinyrt_status_t r = tinyrt_store_list(m->store, apps, TINYRT_STORE_MAX_APPS, &n);
    if (m->runtime) {
        /* Every cached entry was fully verified before this instance started.
         * A live WAMR instance prevents another module validation. Match the
         * durable identity, never infer metadata from an app ID alone. */
        if (!m->catalog_valid || n != m->catalog_count)
            return TINYRT_BUSY;
        for (uint32_t i = 0; r == TINYRT_OK && i < n; i++) {
            bool found = false;
            for (uint32_t j = 0; j < m->catalog_count; j++) {
                const tinyrt_app_info_t *a = &m->catalog[j].app;
                if (a->package_size == apps[i].package_size && a->id.version == apps[i].id.version &&
                    !memcmp(a->id.app_id, apps[i].id.app_id, 32) &&
                    !memcmp(a->id.sha256, apps[i].id.sha256, 32)) {
                    out[i] = m->catalog[j];
                    found = true;
                    break;
                }
            }
            if (!found)
                r = TINYRT_VERIFY_FAILED;
        }
    } else {
        m->catalog_valid = false;
        uint32_t healthy = 0;
        for (uint32_t i = 0; r == TINYRT_OK && i < n; i++) {
            r = inspect(m, &apps[i], &out[healthy]);
            if (r == TINYRT_VERIFY_FAILED || r == TINYRT_CORRUPT) {
                /* Confirm against immutable committed identity before hiding a
                 * newly damaged app. Never quarantine transient read/resource
                 * failures or inconsistent metadata from a faulty adapter. */
                tinyrt_status_t recheck = tinyrt_store_recheck(m->store, &apps[i].id);
                if (recheck == TINYRT_VERIFY_FAILED) {r = TINYRT_OK;continue;}
                if (recheck != TINYRT_OK) r = recheck;
            }
            if (r == TINYRT_OK) ++healthy;
        }
        if (r == TINYRT_OK) {
            n = healthy;
            if(out!=m->catalog) memcpy(m->catalog, out, n * sizeof(*out));
            m->catalog_count = n;
            m->catalog_valid = true;
        }
    }
    if (r == TINYRT_OK)
        *count = n;
    return r;
}
tinyrt_status_t tinyrt_manager_query(tinyrt_manager_t *m, const tinyrt_package_id_t *id,
                                     tinyrt_app_info_t *out) {
    return m ? tinyrt_store_query(m->store, id, out) : TINYRT_INVALID_ARGUMENT;
}
static tinyrt_status_t catalog_query(tinyrt_manager_t *m,const tinyrt_package_id_t *id,
                                     const tinyrt_package_metadata_t **out) {
    if(!m || !id) return TINYRT_INVALID_ARGUMENT;
    if(m->install) return TINYRT_BUSY;
    tinyrt_app_info_t app;
    tinyrt_status_t r=tinyrt_store_query(m->store,id,&app);
    if(r!=TINYRT_OK) return r;
    /* Reuse authenticated catalog by exact identity; re-list only when stale. */
    for(unsigned attempt=0;attempt<2;++attempt) {
        if(m->catalog_valid) for(uint32_t i=0;i<m->catalog_count;++i) {
            const tinyrt_package_metadata_t *p=&m->catalog[i];
            if(p->app.package_size==app.package_size && p->app.id.version==id->version &&
               !memcmp(p->app.id.app_id,id->app_id,32) && !memcmp(p->app.id.sha256,id->sha256,32)) {
                *out=p;return TINYRT_OK;
            }
        }
        if(attempt==0) {
            uint32_t count=0;r=tinyrt_manager_list(m,m->catalog,&count);
            if(r!=TINYRT_OK) return r;
        }
    }
    return TINYRT_NOT_FOUND;
}
tinyrt_status_t tinyrt_manager_cover_query(tinyrt_manager_t *m,const tinyrt_package_id_t *id,
                                          tinyrt_package_cover_t *out) {
    if(!out) return TINYRT_INVALID_ARGUMENT;
    memset(out,0,sizeof(*out));
    const tinyrt_package_metadata_t *metadata=NULL;
    tinyrt_status_t r=catalog_query(m,id,&metadata);
    if(r!=TINYRT_OK) return r;
    if(!metadata->cover.size) return TINYRT_NOT_FOUND;
    *out=metadata->cover;
    return TINYRT_OK;
}
tinyrt_status_t tinyrt_manager_cover_read(tinyrt_manager_t *m,const tinyrt_package_id_t *id,
                                         uint32_t offset,void *bytes,uint32_t size) {
    if(!bytes || !size || size>4096) return TINYRT_INVALID_ARGUMENT;
    tinyrt_package_cover_t cover;
    tinyrt_status_t r=tinyrt_manager_cover_query(m,id,&cover);
    if(r!=TINYRT_OK) return r;
    if(offset>cover.size || size>cover.size-offset) return TINYRT_INVALID_ARGUMENT;
    return tinyrt_store_read(m->store,id,cover.offset+offset,bytes,size);
}

tinyrt_status_t tinyrt_manager_font_query(tinyrt_manager_t *m,const tinyrt_package_id_t *id,
                                         tinyrt_package_font_t *out) {
    if(!out) return TINYRT_INVALID_ARGUMENT;
    memset(out,0,sizeof(*out));
    const tinyrt_package_metadata_t *metadata=NULL;
    tinyrt_status_t r=catalog_query(m,id,&metadata);
    if(r!=TINYRT_OK) return r;
    if(!metadata->font.size) return TINYRT_NOT_FOUND;
    *out=metadata->font;
    return TINYRT_OK;
}
tinyrt_status_t tinyrt_manager_font_read(tinyrt_manager_t *m,const tinyrt_package_id_t *id,
                                        uint32_t offset,void *bytes,uint32_t size) {
    if(!bytes || !size || size>4096) return TINYRT_INVALID_ARGUMENT;
    tinyrt_package_font_t font;
    tinyrt_status_t r=tinyrt_manager_font_query(m,id,&font);
    if(r!=TINYRT_OK) return r;
    if(offset>font.size || size>font.size-offset) return TINYRT_INVALID_ARGUMENT;
    return tinyrt_store_read(m->store,id,font.offset+offset,bytes,size);
}

tinyrt_status_t tinyrt_manager_list_quarantined(tinyrt_manager_t *m, tinyrt_app_info_t out[TINYRT_STORE_MAX_APPS], uint32_t *count) {
    if (!m || !out || !count)
        return TINYRT_INVALID_ARGUMENT;
    *count = 0;
    if (m->install)
        return TINYRT_BUSY;
    return tinyrt_store_list_quarantined(m->store, out, TINYRT_STORE_MAX_APPS, count);
}
tinyrt_status_t tinyrt_manager_begin(tinyrt_manager_t *m, const tinyrt_app_info_t *a) {
    if (!m || !a || !a->package_size || a->package_size > TINYRT_STORE_MAX_PACKAGE_SIZE)
        return TINYRT_INVALID_ARGUMENT;
    if (m->install)
        return TINYRT_BUSY;
    tinyrt_app_info_t found, *apps=m->scratch;
    uint32_t count = 0;
    tinyrt_status_t r = tinyrt_store_query(m->store, &a->id, &found);
    if (r == TINYRT_OK)
        return found.package_size == a->package_size ? TINYRT_ALREADY_INSTALLED : TINYRT_CONFLICT;
    if (r != TINYRT_NOT_FOUND && r != TINYRT_VERIFY_FAILED)
        return r;
    r = tinyrt_store_list(m->store, apps, TINYRT_STORE_MAX_APPS, &count);
    if (r != TINYRT_OK)
        return r;
    uint32_t quarantined_count = 0;
    r = tinyrt_store_list_quarantined(m->store, apps + count, TINYRT_STORE_MAX_APPS - count, &quarantined_count);
    if (r != TINYRT_OK)
        return r;
    count += quarantined_count;
    /* Any different package for an installed app ID replaces it, including
     * same-version rebuilds and downgrades; app data is kept across updates. */
    bool update = false;
    for (uint32_t i = 0; i < count; i++)
        if (!strcmp(apps[i].id.app_id, a->id.app_id))
            update = true;
    if (!update && count >= TINYRT_STORE_MAX_APPS)
        return TINYRT_NO_SPACE;
    r = tinyrt_manager_stop(m);
    if (r != TINYRT_OK)
        return r;
    /* Clear before NEW install, not after. Interrupted uninstall cleanup or a
     * failed prior first install can never expose old data after reinstallation. */
    if (!update) {
        r = m->storage.clear(m->storage.ctx, a->id.app_id);
        if (r != TINYRT_OK)
            return r;
    }
    m->catalog_valid = false;
    r = tinyrt_store_begin(m->store, a, &m->install);
    if (r == TINYRT_OK)
        m->received = 0;
    return r;
}
tinyrt_status_t tinyrt_manager_write(tinyrt_manager_t *m, const void *bytes, uint32_t size) {
    if (!m || !m->install)
        return TINYRT_INVALID_ARGUMENT;
    tinyrt_status_t r = tinyrt_store_write(m->install, m->received, bytes, size);
    if (r == TINYRT_OK)
        m->received += size;
    return r;
}
tinyrt_status_t tinyrt_manager_finish(tinyrt_manager_t *m) {
    if (!m || !m->install)
        return TINYRT_INVALID_ARGUMENT;
    tinyrt_package_verifier_t verifier=m->verifier;
    verifier.require_aot_on_install=m->require_aot_on_install;
    tinyrt_status_t r=tinyrt_store_commit_with_context(m->install,&verifier);
    tinyrt_manager_abort(m);
    return r;
}
tinyrt_status_t tinyrt_manager_uninstall(tinyrt_manager_t *m, const tinyrt_package_id_t *id) {
    if (!m)
        return TINYRT_INVALID_ARGUMENT;
    if (m->install)
        return TINYRT_BUSY;
    tinyrt_app_info_t a;
    tinyrt_status_t r = tinyrt_store_query(m->store, id, &a);
    if (r == TINYRT_VERIFY_FAILED) {
        tinyrt_app_info_t *quarantined=m->scratch;uint32_t count = 0;
        r = tinyrt_store_list_quarantined(m->store, quarantined, TINYRT_STORE_MAX_APPS, &count);
        if (r != TINYRT_OK)
            return r;
        r = TINYRT_NOT_FOUND;
        for (uint32_t i = 0; i < count; ++i)
            if (quarantined[i].id.version == id->version && !strcmp(quarantined[i].id.app_id, id->app_id) &&
                !memcmp(quarantined[i].id.sha256, id->sha256, 32)) {
                a = quarantined[i];r = TINYRT_OK;break;
            }
    }
    if (r != TINYRT_OK)
        return r;
    r = tinyrt_manager_stop(m);
    if (r != TINYRT_OK)
        return r;
    m->catalog_valid = false;
    r = tinyrt_store_uninstall(m->store, a.id.app_id);
    /* Catalog commit determines uninstall. New installation always clears data
     * again, so a cleanup failure cannot make stale data observable. */
    if (r == TINYRT_OK)
        (void)m->storage.clear(m->storage.ctx, a.id.app_id);
    return r;
}
static int32_t host_get(void *ctx, uint32_t key, int32_t fallback) {
    tinyrt_manager_t *m = ctx;
    return key < m->storage.kv_keys && (m->mask & (1u << key)) ? m->values[key] : fallback;
}
static tinyrt_status_t host_set(void *ctx, uint32_t key, int32_t value) {
    tinyrt_manager_t *m = ctx;
    if (key >= m->storage.kv_keys)
        return TINYRT_INVALID_ARGUMENT;
    m->mask |= 1u << key;
    m->values[key] = value;
    return TINYRT_OK;
}
static int32_t load_blob(tinyrt_manager_t *m) {
    if(m->blob) return 0;
    if(!m->storage.blob_read) return -2;
    uint8_t *buffer=malloc(m->blob_capacity);
    if(!buffer) return -2;
    int32_t size=m->storage.blob_read(m->running.id.app_id,buffer,m->blob_capacity);
    if(size<0 || (uint32_t)size>m->blob_capacity) {free(buffer);return size<0?size:-1;}
    m->blob=buffer;m->blob_len=(uint32_t)size;
    return 0;
}
static int32_t host_blob_read(void *ctx,void *dst,uint32_t capacity) {
    tinyrt_manager_t *m=ctx;
    int32_t result=load_blob(m);
    if(result<0) return result;
    if(capacity<m->blob_len) return -2;
    if(m->blob_len) memcpy(dst,m->blob,m->blob_len);
    return (int32_t)m->blob_len;
}
static int32_t host_blob_write(void *ctx,const void *src,uint32_t size) {
    tinyrt_manager_t *m=ctx;
    if(!m->storage.save_state || size>m->blob_capacity) return -2;
    int32_t result=load_blob(m);
    if(result<0) return result;
    if(size!=m->blob_len || (size && memcmp(m->blob,src,size))) {
        if(size>m->blob_write_max) return -2;
        if(size) memcpy(m->blob,src,size);
        m->blob_len=size;m->blob_dirty=true;
    }
    return (int32_t)size;
}
static void host_log(void *ctx,const char *text,uint32_t length) {
    tinyrt_manager_t *m=ctx;
    if(m->storage.debug_log) m->storage.debug_log(m->storage.ctx,m->running.id.app_id,text,length);
}
static uint32_t host_random(void *ctx) {
    tinyrt_manager_t *m=ctx;
    return m->storage.random_u32(m->storage.ctx);
}
static uint32_t host_now(void *ctx) {
    tinyrt_manager_t *m = ctx;
    return m->storage.now_ms(m->storage.ctx);
}
static tinyrt_status_t host_resource(void *ctx,uint32_t off,void *bytes,uint32_t length) {
    tinyrt_manager_t *m=ctx;
    if ((!bytes && length) || off>m->resource_size || length>m->resource_size-off || length>4096)
        return TINYRT_INVALID_ARGUMENT;
    if (!length) return TINYRT_OK;
    /* 本实例持有只读快照；安装或卸载会先停止实例，guest 资源读取错误会使其销毁。 */
    if (off <= m->resource_cache_size && length <= m->resource_cache_size - off) {
        memcpy(bytes, m->resource_cache + off, length);
        return TINYRT_OK;
    }
    return tinyrt_store_read(m->store,&m->running.id,m->resource_offset+off,bytes,length);
}
static tinyrt_status_t host_haptic_pulse(void *ctx,uint32_t strength,uint32_t duration_ms) {
    tinyrt_manager_t *m=ctx;
    return m->haptic.pulse ? m->haptic.pulse(m->haptic.ctx,strength,duration_ms) : TINYRT_BUSY;
}
static tinyrt_status_t host_haptic_stop(void *ctx) {
    tinyrt_manager_t *m=ctx;
    return m->haptic.stop ? m->haptic.stop(m->haptic.ctx) : TINYRT_BUSY;
}
static tinyrt_status_t host_audio(void *ctx,uint32_t off,uint32_t length,uint32_t rate) {
    tinyrt_manager_t *m=ctx;
    if (!length || length>TINYRT_AUDIO_MAX_BYTES || (length&1u) || rate!=TINYRT_AUDIO_SAMPLE_RATE ||
        off>m->resource_size || length>m->resource_size-off) return TINYRT_INVALID_ARGUMENT;
    if (!m->audio.play || !m->audio_buffer) return TINYRT_BUSY;
    tinyrt_status_t result=tinyrt_store_read(m->store,&m->running.id,m->resource_offset+off,m->audio_buffer,length);
    if(result!=TINYRT_OK)return result;
    return m->audio.play(m->audio.ctx,m->audio_buffer,length,rate);
}
static tinyrt_status_t fail_runtime(tinyrt_manager_t *m, tinyrt_status_t r) {
    const char *detail = m->runtime ? tinyrt_runtime_last_error(m->runtime) : NULL;
    snprintf(m->error, sizeof(m->error), "%s (status=%d)", detail && *detail ? detail : "application failed",
             r);
    destroy_runtime(m); /* A poisoned instance must never receive another call. */
    return r;
}
tinyrt_status_t tinyrt_manager_set_perf_clock(tinyrt_manager_t *m,void *ctx,uint64_t (*clock)(void *)) {
    if(!m)return TINYRT_INVALID_ARGUMENT;
    if(m->runtime)return TINYRT_BUSY;
    m->perf_ctx=ctx;m->perf_now=clock;memset(&m->perf,0,sizeof(m->perf));return TINYRT_OK;
}
void tinyrt_manager_perf(const tinyrt_manager_t *m,tinyrt_manager_perf_t *out) {
    if(!out)return;
    if(m)*out=m->perf;else memset(out,0,sizeof(*out));
}
static uint64_t perf_begin(tinyrt_manager_t *m) {return m->perf_now?m->perf_now(m->perf_ctx):0;}
static uint64_t perf_elapsed(tinyrt_manager_t *m,uint64_t start) {
    uint64_t end=perf_begin(m);return end>=start?end-start:0;
}
static tinyrt_status_t finish_call(tinyrt_manager_t *m, tinyrt_frame_t *out) {
    uint64_t begin=perf_begin(m);
    tinyrt_status_t r = tinyrt_runtime_render(m->runtime, out);
    record_crash(m, r, TINYRT_CRASH_RENDER);
    m->perf.render_us+=perf_elapsed(m,begin);m->perf.render_calls++;
    if (r == TINYRT_OK)
        r = persist(m, false);
    if (r != TINYRT_OK) {
        out->count = 0;
        return fail_runtime(m, r);
    }
    return TINYRT_OK;
}
tinyrt_status_t tinyrt_manager_start(tinyrt_manager_t *m, const tinyrt_package_id_t *id, int32_t width,
                                     int32_t height, tinyrt_frame_t *out) {
    if (!out)
        return TINYRT_INVALID_ARGUMENT;
    out->count = 0;
    if (!m || width <= 0 || height <= 0)
        return TINYRT_INVALID_ARGUMENT;
    if (m->install)
        return TINYRT_BUSY;
    tinyrt_app_info_t a;
    tinyrt_status_t r = tinyrt_store_query(m->store, id, &a);
    if (r != TINYRT_OK)
        return r;
    r = tinyrt_manager_stop(m);
    if (r != TINYRT_OK)
        return r;
    m->error[0] = 0;
    tinyrt_package_metadata_t *all=m->catalog, meta = {0};
    uint32_t count = 0;
    r = tinyrt_manager_list(m, all, &count);
    if (r != TINYRT_OK)
        return r;
    bool found = false;
    for (uint32_t i = 0; i < count; i++)
        if (!memcmp(&all[i].app.id, &a.id, sizeof(a.id))) {
            meta = all[i];
            found = true;
            break;
        }
    if (!found) {
        /* Listing may have just discovered corruption and quarantined the
         * requested identity. Preserve that diagnostic for direct launches. */
        r = tinyrt_store_query(m->store, id, &a);
        return r == TINYRT_OK ? TINYRT_VERIFY_FAILED : r;
    }
    bool aot=meta.execution_kind==TINYRT_PACKAGE_EXEC_AOT;
    if(!aot && meta.execution_kind!=TINYRT_PACKAGE_EXEC_WASM)return TINYRT_VERIFY_FAILED;
    if(aot && (!m->guard.arm || !m->verifier.aot_profile || !m->verifier.aot_profile->enabled))
        return TINYRT_INVALID_ARGUMENT;
    uint32_t module_size=aot?meta.aot_size:meta.wasm_size;
    uint32_t module_offset=aot?meta.aot_offset:meta.wasm_offset;
    uint8_t *module = malloc(module_size);
    if (!module)
        return TINYRT_NO_MEMORY;
    r = tinyrt_store_read(m->store, id, module_offset, module, module_size);
    tinyrt_runtime_host_t host = {m, host_get, host_set, host_now, host_resource, host_audio, host_haptic_pulse, host_haptic_stop,host_log,m->storage.random_u32?host_random:NULL,m->storage.device,host_blob_read,host_blob_write,m->storage.kv_keys};
    m->resource_offset=meta.assets_offset;m->resource_size=meta.assets_size;
    m->blob_capacity=tinyrt_limits_for_level(meta.policy.min_api_level).blob_bytes;
    m->blob_write_max=m->blob_capacity;
    if (r == TINYRT_OK) {
        if(aot) {
            tinyrt_runtime_aot_config_t config={m->verifier.aot_profile,&m->guard};
            r=tinyrt_runtime_create_aot(module,module_size,&meta.policy,&host,&config,&meta.aot,&m->runtime);
        } else r = tinyrt_runtime_create(module, module_size, &meta.policy, &host, &m->runtime);
    }
    free(module);
    if (r != TINYRT_OK)
        return fail_runtime(m, r);
    if (m->guard.arm) {
        r = tinyrt_runtime_set_execution_guard(m->runtime, &m->guard);
        if (r != TINYRT_OK) return fail_runtime(m, r);
    }
    m->running = a;
    if ((meta.policy.permissions&TINYRT_PERMISSION_AUDIO) && m->audio.play) {
        m->audio_buffer=malloc(TINYRT_AUDIO_MAX_BYTES);
        if(!m->audio_buffer)return fail_runtime(m,TINYRT_NO_MEMORY);
    }
    r = m->storage.load(m->storage.ctx, a.id.app_id, &m->mask, m->values);
    if (r != TINYRT_OK)
        return fail_runtime(m, r);
    m->durable_mask = m->mask;
    memcpy(m->durable_values, m->values, sizeof(m->values));
    /* 缓存仅属于本次已认证实例；先满足运行时必需分配，再尝试可选缓存。
     * 前缀之外（如较大的音效）继续通过存储读取，不改变资源 ABI。 */
    uint32_t cache_size = m->resource_size;
    if (cache_size > RESOURCE_CACHE_MAX_BYTES) cache_size = RESOURCE_CACHE_MAX_BYTES;
    if (cache_size) {
        m->resource_cache = malloc(cache_size);
        if (m->resource_cache) {
            r = tinyrt_store_read(m->store, &m->running.id, m->resource_offset,
                                  m->resource_cache, cache_size);
            if (r != TINYRT_OK) return fail_runtime(m, r);
            m->resource_cache_size = cache_size;
        }
    }
    if (meta.policy.permissions & TINYRT_PERMISSION_STORAGE) refresh_blob_write_max(m);
    uint64_t begin=perf_begin(m);
    r = tinyrt_runtime_init(m->runtime, width, height);
    record_crash(m, r, TINYRT_CRASH_INIT);
    m->perf.init_us+=perf_elapsed(m,begin);m->perf.init_calls++;
    if (r != TINYRT_OK)
        return fail_runtime(m, r);
    return finish_call(m, out);
}
tinyrt_status_t tinyrt_manager_event(tinyrt_manager_t *m, int32_t kind, int32_t x, int32_t y, int32_t arg,
                                     tinyrt_frame_t *out) {
    if (!out)
        return TINYRT_INVALID_ARGUMENT;
    out->count = 0;
    if (!m)
        return TINYRT_INVALID_ARGUMENT;
    if (!m->runtime)
        return TINYRT_NOT_FOUND;
    uint64_t begin=perf_begin(m);
    tinyrt_status_t r = tinyrt_runtime_event(m->runtime, kind, x, y, arg);
    record_crash(m, r, TINYRT_CRASH_EVENT);
    m->perf.event_us+=perf_elapsed(m,begin);m->perf.event_calls++;
    if (r != TINYRT_OK)
        return fail_runtime(m, r);
    return finish_call(m, out);
}
const char *tinyrt_manager_error(const tinyrt_manager_t *m) {
    return m ? m->error : "invalid manager";
}

tinyrt_status_t tinyrt_manager_generation(tinyrt_manager_t *m,uint64_t *out) {
    if(!out) return TINYRT_INVALID_ARGUMENT;
    *out=0;
    return m ? tinyrt_store_generation(m->store,out) : TINYRT_INVALID_ARGUMENT;
}

tinyrt_status_t tinyrt_manager_stats(tinyrt_manager_t *m,tinyrt_store_stats_t *out) {
    return tinyrt_store_stats(m?m->store:NULL,out);
}

uint32_t tinyrt_manager_clock_interval_ms(const tinyrt_manager_t *m) {
    return tinyrt_runtime_clock_interval_ms(m?m->runtime:NULL);
}
bool tinyrt_manager_edge_owned(const tinyrt_manager_t *m) {
    return m && tinyrt_runtime_edge_owned(m->runtime);
}
uint32_t tinyrt_manager_input_events(const tinyrt_manager_t *m) {
    return tinyrt_runtime_input_events(m?m->runtime:NULL);
}

size_t tinyrt_manager_memory_used(const tinyrt_manager_t *m) {
    return m?tinyrt_runtime_memory_used():0;
}
size_t tinyrt_manager_memory_peak(const tinyrt_manager_t *m) {
    return m?tinyrt_runtime_memory_peak():0;
}
