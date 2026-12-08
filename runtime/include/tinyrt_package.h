#ifndef TINYRT_PACKAGE_H
#define TINYRT_PACKAGE_H
#include "tinyrt_store.h"
#include <stddef.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
#define TINYRT_PACKAGE_HEADER_SIZE 256u
#define TINYRT_PACKAGE_ABI_VERSION 1u
#define TINYRT_HOST_API_LEVEL 13u
#define TINYRT_PERMISSION_DRAW 1u
#define TINYRT_PERMISSION_INPUT 2u
#define TINYRT_PERMISSION_STORAGE 4u
#define TINYRT_PERMISSION_CLOCK 8u
#define TINYRT_PERMISSION_AUDIO 16u
#define TINYRT_PERMISSION_HAPTIC 32u
#define TINYRT_PERMISSION_MIC 64u
#define TINYRT_PERMISSION_SENSOR 128u
#define TINYRT_PERMISSION_SYSTEM 256u
#define TINYRT_PERMISSION_ACCESSORY 512u
#define TINYRT_PERMISSION_NETWORK 1024u
#define TINYRT_PERMISSION_WIFI_CONFIG 2048u
#define TINYRT_PERMISSION_REMOTE_INPUT 4096u
/* Level 13: nearby badges, no router or relay server. */
#define TINYRT_PERMISSION_PEER 8192u
#define TINYRT_PERMISSION_ALL 16383u
typedef struct {
    uint32_t abi_version, permissions, max_memory_pages, instruction_budget;
    uint32_t min_api_level; /* Zero-initialized policies use the Level 1 baseline. */
} tinyrt_package_policy_t;
#define TINYRT_FRAME_MAX_COMMANDS 144u
#define TINYRT_TEXT_MAX_BYTES 255u
#define TINYRT_FRAME_MAX_IMAGES 2u
#define TINYRT_MAX_MEMORY_PAGES 20u
#define TINYRT_MAX_INSTRUCTIONS 125000u
#define TINYRT_BLOB_LEGACY_MAX_BYTES 2048u
#define TINYRT_BLOB_MAX_BYTES 8192u

typedef struct {
    uint32_t commands,text_bytes,images,memory_pages,instructions,kv_keys,blob_bytes;
} tinyrt_limits_t;

static inline tinyrt_limits_t tinyrt_limits_for_level(uint32_t level) {
    if (level>=4) {
        const tinyrt_limits_t limits={TINYRT_FRAME_MAX_COMMANDS,level>=10 ? TINYRT_TEXT_MAX_BYTES : 95u,TINYRT_FRAME_MAX_IMAGES,
                                      TINYRT_MAX_MEMORY_PAGES,TINYRT_MAX_INSTRUCTIONS,TINYRT_KV_KEYS_MAX,
                                      level>=5 ? TINYRT_BLOB_MAX_BYTES : TINYRT_BLOB_LEGACY_MAX_BYTES};
        return limits;
    }
    const tinyrt_limits_t legacy={128,63,1,16,100000,TINYRT_KV_KEYS_BASE,TINYRT_BLOB_LEGACY_MAX_BYTES};
    return legacy;
}
#define TINYRT_AOT_LOOP_POLL 1u
#define TINYRT_AOT_BOUNDS_CHECKS 2u
#define TINYRT_AOT_STACK_CHECKS 4u
#define TINYRT_AOT_REQUIRED_FLAGS 7u
typedef enum {
    TINYRT_PACKAGE_EXEC_NONE=0, TINYRT_PACKAGE_EXEC_WASM=1, TINYRT_PACKAGE_EXEC_AOT=2
} tinyrt_package_execution_t;
typedef enum {
    TINYRT_PACKAGE_FALLBACK_NONE=0, TINYRT_PACKAGE_FALLBACK_DISABLED=1,
    TINYRT_PACKAGE_FALLBACK_TARGET=2, TINYRT_PACKAGE_FALLBACK_COMPAT=3
} tinyrt_package_fallback_t;
typedef struct {
    uint32_t format_version, safety_flags;
    char target_arch[16], target_cpu[16];
    uint8_t wamr_commit[20], llvm_commit[20], patch_sha256[32], compat_id[32];
    uint8_t options_sha256[32], compiler_sha256[32], source_wasm_sha256[32];
} tinyrt_package_aot_metadata_t;
#define TINYRT_COVER_CODEC_RGB565LE_TWO_SIZES 1u
#define TINYRT_COVER_HEADER_SIZE 32u
#define TINYRT_COVER_SECTION_SIZE 133232u
typedef struct {
    uint32_t offset, size, codec;
    uint8_t sha256[32]; /* Complete section, including its 32-byte header. */
} tinyrt_package_cover_t;
#define TINYRT_FONT_SECTION_MAX_SIZE (512u * 1024u)
/* Text font selector: (family << 8) | px. Level 1..10 accept only family 0 at
 * 18/24/36/48. Level 11 accepts family 0..15 and any px in 12..96; the host
 * draws an exact packaged face or falls back to the nearest system size. */
#define TINYRT_FONT_PX_MIN 12u
#define TINYRT_FONT_PX_MAX 96u
#define TINYRT_FONT_FAMILY_MAX 15u
#define TINYRT_FONT_FACES_MAX 16u
#define TINYRT_FONT_PX(font) ((uint32_t)(font) & 0xffu)
#define TINYRT_FONT_FAMILY(font) (((uint32_t)(font) >> 8) & 0xffu)
static inline bool tinyrt_font_valid(uint32_t level, uint32_t font) {
    uint32_t px = TINYRT_FONT_PX(font), family = TINYRT_FONT_FAMILY(font);
    if (level < 11u)
        return font == 18u || font == 24u || font == 36u || font == 48u;
    return !(font >> 16) && family <= TINYRT_FONT_FAMILY_MAX &&
           px >= TINYRT_FONT_PX_MIN && px <= TINYRT_FONT_PX_MAX;
}
#define TINYRT_LOCALIZED_TITLE_SECTION_SIZE 200u
typedef struct {
    uint32_t offset, size;
    uint8_t sha256[32]; /* Complete TRFNT001 section. */
} tinyrt_package_font_t;
typedef struct {
    tinyrt_app_info_t app;
    char title[64];
    uint32_t wasm_offset, wasm_size, assets_offset, assets_size, signing_key_id;
    tinyrt_package_policy_t policy;
    uint32_t format_version, aot_offset, aot_size;
    tinyrt_package_aot_metadata_t aot;
    tinyrt_package_cover_t cover;
    tinyrt_package_execution_t execution_kind;
    tinyrt_package_fallback_t fallback_reason;
    tinyrt_package_font_t font;
    char localized_titles[3][64]; /* zh、ja、ko；空槽使用 title。 */
} tinyrt_package_metadata_t;
/* Required: validate ABI exports, structure, imports and memory without running
 * guest code. Offset is absolute in io.
 * Preserve IO_ERROR, NO_MEMORY, BUSY and host configuration/lifecycle
 * INVALID_ARGUMENT. Invalid guest bytes must return VERIFY_FAILED. */
typedef tinyrt_status_t (*tinyrt_package_wasm_validate_fn)(
    void *, const tinyrt_store_io_t *, uint32_t, uint32_t,
    const tinyrt_package_policy_t *);
typedef struct {
    bool enabled;
    uint32_t format_version;
    char target_arch[16], target_cpu[16];
    uint8_t compat_id[32];
} tinyrt_package_aot_profile_t;
/* Metadata states build claims, not machine-code proof; provenance is checked
 * off-device. Only called for a compatible module; never execute guest code. */
typedef tinyrt_status_t (*tinyrt_package_aot_validate_fn)(
    void *, const tinyrt_store_io_t *, uint32_t, uint32_t,
    const tinyrt_package_policy_t *, const tinyrt_package_aot_metadata_t *);
typedef struct {
    tinyrt_package_wasm_validate_fn validate_wasm;
    void *wasm_ctx;
    const tinyrt_package_aot_profile_t *aot_profile; /* Host-owned; NULL disables AOT. */
    tinyrt_package_aot_validate_fn validate_aot;
    void *aot_ctx;
    bool require_aot_on_install;
} tinyrt_package_verifier_t;
/* io must remain immutable for this synchronous call. Reads <=1024 bytes.
 * Metadata offsets are package-relative. Output is zero on failure.
 * Header bytes 192..255 and key_id are ignored; no signature is checked. */
tinyrt_status_t tinyrt_package_inspect(const tinyrt_package_verifier_t *,
    const tinyrt_store_io_t *, uint32_t, uint32_t, tinyrt_package_metadata_t *);
/* Context is a tinyrt_package_verifier_t; directly usable by tinyrt_store_open. */
tinyrt_status_t tinyrt_package_verify(void *, const tinyrt_store_io_t *,
    uint32_t, uint32_t, tinyrt_app_info_t *);
#ifdef __cplusplus
}
#endif
#endif
