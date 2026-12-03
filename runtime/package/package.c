#include "tinyrt_package.h"
#include "package_crypto.h"
#include <stdbool.h>
#include <string.h>

static uint16_t get16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}
static bool all_zero(const uint8_t *p, size_t n) {
    for(size_t i=0;i<n;++i) if(p[i]) return false;
    return true;
}
static bool canonical_string(const uint8_t *s, size_t capacity, size_t *length) {
    size_t n=0;
    while(n<capacity && s[n]) ++n;
    if(!n || n==capacity || !all_zero(s+n,capacity-n)) return false;
    *length=n;
    return true;
}
static bool valid_id(const uint8_t *p) {
    size_t n;
    if(!canonical_string(p,32,&n)) return false;
    for(size_t i=0;i<n;++i) {
        uint8_t c=p[i];
        if(!((c>='a' && c<='z') || (c>='0' && c<='9') || c=='.' || c=='_' || c=='-')) return false;
    }
    return true;
}
static bool valid_title(const uint8_t *p) {
    size_t n;
    if(!canonical_string(p,64,&n)) return false;
    for(size_t i=0;i<n;) {
        uint32_t cp=p[i++], minimum;
        unsigned continuation;
        if(cp<0x80) continue;
        if(cp>=0xc2 && cp<=0xdf) {cp&=0x1f; continuation=1; minimum=0x80;}
        else if(cp>=0xe0 && cp<=0xef) {cp&=0x0f; continuation=2; minimum=0x800;}
        else if(cp>=0xf0 && cp<=0xf4) {cp&=0x07; continuation=3; minimum=0x10000;}
        else return false;
        if(continuation>n-i) return false;
        for(unsigned j=0;j<continuation;++j) {
            uint8_t c=p[i++];
            if((c&0xc0)!=0x80) return false;
            cp=(cp<<6)|(c&0x3f);
        }
        if(cp<minimum || cp>0x10ffff || (cp>=0xd800 && cp<=0xdfff)) return false;
    }
    return true;
}
static bool parse_header(const uint8_t h[256], uint32_t length, tinyrt_package_metadata_t *m) {
    uint32_t format=get16(h+8);
    if(format!=1 || memcmp(h,"TRPKG001",8) || get16(h+10)!=256 ||
       get32(h+12)!=length || !all_zero(h+188,4)) return false;
    m->format_version=format;
    m->policy.min_api_level=get32(h+184);
    if(!m->policy.min_api_level) m->policy.min_api_level=1;
    uint32_t max_sections=m->policy.min_api_level>=5?6u:4u;
    if(get32(h+16)!=256 || get32(h+20)<1 || get32(h+20)>max_sections ||
       get32(h+24)!=16 || get32(h+28)) return false;
    m->app.id.version=get32(h+32);
    m->policy.abi_version=get32(h+36); m->policy.permissions=get32(h+40);
    m->policy.max_memory_pages=get32(h+44); m->policy.instruction_budget=get32(h+48);
    m->signing_key_id=get32(h+52);
    tinyrt_limits_t limits=tinyrt_limits_for_level(m->policy.min_api_level);
    if(!m->app.id.version || m->policy.abi_version!=TINYRT_PACKAGE_ABI_VERSION ||
       (m->policy.permissions&~TINYRT_PERMISSION_ALL) || !m->policy.max_memory_pages ||
       m->policy.max_memory_pages>limits.memory_pages || !m->policy.instruction_budget ||
       m->policy.instruction_budget>limits.instructions || !valid_id(h+56) || !valid_title(h+88)) return false;
    memcpy(m->app.id.app_id,h+56,32); memcpy(m->title,h+88,64);
    m->app.package_size=length;
    return true;
}
typedef struct {uint32_t begin,end;} font_region_t;

static bool add_font_region(font_region_t *regions, uint32_t *count, uint32_t data_start,
                            uint32_t section_size, uint32_t offset, uint32_t length)
{
    if ((offset&3u) || offset<data_start || offset>section_size || length>section_size-offset)
        return false;
    if (!length) return true;
    uint32_t end=offset+length;
    for (uint32_t i=0;i<*count;++i)
        if (offset<regions[i].end && regions[i].begin<end) return false;
    regions[(*count)++]=(font_region_t){offset,end};
    return true;
}

static tinyrt_status_t inspect_font_glyphs(const tinyrt_store_io_t *io,uint32_t base,
                                          const uint8_t face[32],uint32_t px)
{
    uint32_t count=get32(face+8),unicode=get32(face+12),descriptors=get32(face+16);
    uint32_t bitmap=get32(face+20),bitmap_end=bitmap+get32(face+24),previous=0;
    uint8_t codes[48u*4u],glyphs[48u*12u];
    for (uint32_t index=0;index<count;) {
        uint32_t batch=count-index;
        if (batch>48) batch=48;
        tinyrt_status_t r=io->read(io->ctx,base+unicode+index*4u,codes,batch*4u);
        if (r!=TINYRT_OK) return r;
        r=io->read(io->ctx,base+descriptors+index*12u,glyphs,batch*12u);
        if (r!=TINYRT_OK) return r;
        for (uint32_t i=0;i<batch;++i) {
            uint32_t cp=get32(codes+i*4u);
            const uint8_t *glyph=glyphs+i*12u;
            uint32_t offset=get32(glyph),width=glyph[6],height=glyph[7];
            uint32_t bytes=(width*height+1u)/2u;
            if (cp<=previous || cp<0x20 || cp>0x10ffff || (cp>=0xd800 && cp<=0xdfff) ||
                get16(glyph+10) || width>2u*px || height>2u*px ||
                offset<bitmap || offset>bitmap_end || bytes>bitmap_end-offset)
                return TINYRT_VERIFY_FAILED;
            previous=cp;
        }
        index+=batch;
    }
    return TINYRT_OK;
}

static tinyrt_status_t inspect_font(const tinyrt_store_io_t *io,uint32_t base,uint32_t size,uint32_t level)
{
    uint8_t header[32];
    if(size<sizeof(header) || size>TINYRT_FONT_SECTION_MAX_SIZE) return TINYRT_VERIFY_FAILED;
    tinyrt_status_t r=io->read(io->ctx,base,header,sizeof(header));
    if(r!=TINYRT_OK) return r;
    /* Schema 1: 1..4 faces from 18/24/36/48. Schema 2 (Level 11): 1..16 faces,
     * each keyed by (family, px) and carrying its own code point set. */
    uint32_t schema=get16(header+8),faces=get32(header+16),data_start=32u+faces*32u;
    uint32_t max_faces=schema==2 ? TINYRT_FONT_FACES_MAX : 4u;
    if(memcmp(header,"TRFNT001",8) || (schema!=1 && (schema!=2 || level<11)) || get16(header+10)!=4 ||
       get32(header+12)!=32 || !faces || faces>max_faces || get32(header+20)!=32 ||
       !all_zero(header+24,8) || data_start>size)
        return TINYRT_VERIFY_FAILED;
    font_region_t regions[TINYRT_FONT_FACES_MAX*3u];
    uint32_t count=0,previous_key=0;
    for(uint32_t i=0;i<faces;++i) {
        uint8_t face[32];
        r=io->read(io->ctx,base+32u+i*32u,face,sizeof(face));
        if(r!=TINYRT_OK) return r;
        uint32_t px=get16(face),family=get16(face+6),glyphs=get32(face+8);
        bool size_ok=schema==1 ? (px==18 || px==24 || px==36 || px==48) && !family
                               : px>=TINYRT_FONT_PX_MIN && px<=TINYRT_FONT_PX_MAX && family<=TINYRT_FONT_FAMILY_MAX;
        uint32_t key=(family<<8)|px;
        if(!size_ok || key<=previous_key ||
           !get16(face+2) || !glyphs || glyphs>8000 || get32(face+28) ||
           !add_font_region(regions,&count,data_start,size,get32(face+12),4u*glyphs) ||
           !add_font_region(regions,&count,data_start,size,get32(face+16),12u*glyphs) ||
           !add_font_region(regions,&count,data_start,size,get32(face+20),get32(face+24)))
            return TINYRT_VERIFY_FAILED;
        r=inspect_font_glyphs(io,base,face,px);
        if(r!=TINYRT_OK) return r;
        previous_key=key;
    }
    return TINYRT_OK;
}

static tinyrt_status_t inspect_localized_titles(const tinyrt_store_io_t *io,uint32_t base,
                                                 uint32_t size,tinyrt_package_metadata_t *metadata)
{
    uint8_t record[TINYRT_LOCALIZED_TITLE_SECTION_SIZE];
    if(size!=sizeof(record)) return TINYRT_VERIFY_FAILED;
    tinyrt_status_t status=io->read(io->ctx,base,record,sizeof(record));
    if(status!=TINYRT_OK) return status;
    if(memcmp(record,"TRTITLE1",8)) return TINYRT_VERIFY_FAILED;
    bool any=false;
    for(unsigned i=0;i<3;++i) {
        const uint8_t *title=record+8+64*i;
        if(title[0]) {
            if(!valid_title(title)) return TINYRT_VERIFY_FAILED;
            any=true;
        } else if(!all_zero(title,64)) return TINYRT_VERIFY_FAILED;
    }
    if(!any) return TINYRT_VERIFY_FAILED;
    memcpy(metadata->localized_titles,record+8,sizeof(metadata->localized_titles));
    return TINYRT_OK;
}

static tinyrt_status_t parse_sections(const tinyrt_store_io_t *io,uint32_t base,
    uint32_t length,uint32_t count,tinyrt_package_metadata_t *m) {
    uint32_t cursor=256+16*count,previous=0;
    uint32_t max_kind=m->policy.min_api_level>=5?7u:4u;
    if(cursor>length) return TINYRT_VERIFY_FAILED;
    for(uint32_t i=0;i<count;++i) {
        uint8_t entry[16],padding[3];
        tinyrt_status_t r=io->read(io->ctx,base+256+16*i,entry,sizeof(entry));
        if(r!=TINYRT_OK) return r;
        uint32_t kind=get32(entry),off=get32(entry+8),size=get32(entry+12);
        uint32_t pad=(4-(cursor&3u))&3u;
        if(kind<=previous || kind==6 || kind>max_kind || get32(entry+4) || pad>length-cursor ||
           off!=cursor+pad || !size || off>length || size>length-off) return TINYRT_VERIFY_FAILED;
        if(pad) {
            r=io->read(io->ctx,base+cursor,padding,pad);
            if(r!=TINYRT_OK) return r;
            if(!all_zero(padding,pad)) return TINYRT_VERIFY_FAILED;
        }
        if(kind==1) {
            if(size<=8) return TINYRT_VERIFY_FAILED;
            m->wasm_offset=off;m->wasm_size=size;
        } else if(kind==2) {
            if(size<=256) return TINYRT_VERIFY_FAILED;
            m->aot_offset=off+256;m->aot_size=size-256;
        } else if(kind==3) {m->assets_offset=off;m->assets_size=size;}
        else if(kind==4) {
            uint8_t cover[32];
            if(size!=TINYRT_COVER_SECTION_SIZE) return TINYRT_VERIFY_FAILED;
            r=io->read(io->ctx,base+off,cover,sizeof(cover));
            if(r!=TINYRT_OK) return r;
            if(memcmp(cover,"TRCOV001",8) || get16(cover+8)!=1 ||
               get16(cover+10)!=TINYRT_COVER_CODEC_RGB565LE_TWO_SIZES || get32(cover+12)!=32 ||
               get16(cover+16)!=210 || get16(cover+18)!=210 ||
               get16(cover+20)!=150 || get16(cover+22)!=150 ||
               get32(cover+24)!=88200 || get32(cover+28)!=45000) return TINYRT_VERIFY_FAILED;
            m->cover.offset=off;m->cover.size=size;m->cover.codec=get16(cover+10);
        } else if(kind==5) {
            r=inspect_font(io,base+off,size,m->policy.min_api_level);
            if(r!=TINYRT_OK) return r;
            m->font.offset=off;m->font.size=size;
        } else {
            r=inspect_localized_titles(io,base+off,size,m);
            if(r!=TINYRT_OK) return r;
        }
        previous=kind;cursor=off+size;
    }
    return cursor==length && (m->wasm_size || m->aot_size)?TINYRT_OK:TINYRT_VERIFY_FAILED;
}

static bool valid_target(const uint8_t *p) {
    size_t n;
    if(!canonical_string(p,16,&n)) return false;
    for(size_t i=0;i<n;++i)
        if(!((p[i]>='a' && p[i]<='z') || (p[i]>='0' && p[i]<='9') || p[i]=='_' || p[i]=='-')) return false;
    return true;
}
static tinyrt_status_t inspect_aot(const tinyrt_package_verifier_t *v,
    const tinyrt_store_io_t *io,uint32_t off,tinyrt_package_metadata_t *m) {
    const tinyrt_package_aot_profile_t *p=v->aot_profile;
    uint8_t raw[256];
    tinyrt_status_t r=io->read(io->ctx,off+m->aot_offset-256,raw,sizeof(raw));
    if(r!=TINYRT_OK) return r;
    if(get16(raw)!=1 || get16(raw+2)!=256 || !get32(raw+4) ||
       get32(raw+8)!=TINYRT_AOT_REQUIRED_FLAGS || !all_zero(raw+12,4) ||
       !valid_target(raw+16) || !valid_target(raw+32) || !all_zero(raw+248,8)) return TINYRT_VERIFY_FAILED;
    for(uint32_t pos=48;pos<88;pos+=20) if(all_zero(raw+pos,20)) return TINYRT_VERIFY_FAILED;
    for(uint32_t pos=88;pos<248;pos+=32) if(all_zero(raw+pos,32)) return TINYRT_VERIFY_FAILED;
    tinyrt_package_aot_metadata_t *a=&m->aot;
    a->format_version=get32(raw+4);a->safety_flags=get32(raw+8);
    memcpy(a->target_arch,raw+16,16);memcpy(a->target_cpu,raw+32,16);
    memcpy(a->wamr_commit,raw+48,20);memcpy(a->llvm_commit,raw+68,20);
    memcpy(a->patch_sha256,raw+88,32);memcpy(a->compat_id,raw+120,32);
    memcpy(a->options_sha256,raw+152,32);memcpy(a->compiler_sha256,raw+184,32);
    memcpy(a->source_wasm_sha256,raw+216,32);
    if(!p || !p->enabled) m->fallback_reason=TINYRT_PACKAGE_FALLBACK_DISABLED;
    else {
        if(!valid_target((const uint8_t *)p->target_arch) || !valid_target((const uint8_t *)p->target_cpu) ||
           !p->format_version || all_zero(p->compat_id,32) || !v->validate_aot) return TINYRT_INVALID_ARGUMENT;
        if(memcmp(p->target_arch,a->target_arch,16) || memcmp(p->target_cpu,a->target_cpu,16))
            m->fallback_reason=TINYRT_PACKAGE_FALLBACK_TARGET;
        else if(p->format_version!=a->format_version || memcmp(p->compat_id,a->compat_id,32))
            m->fallback_reason=TINYRT_PACKAGE_FALLBACK_COMPAT;
        else m->execution_kind=TINYRT_PACKAGE_EXEC_AOT;
    }
    if(v->require_aot_on_install && m->execution_kind!=TINYRT_PACKAGE_EXEC_AOT)
        return m->fallback_reason==TINYRT_PACKAGE_FALLBACK_COMPAT ? TINYRT_ERR_AOT_COMPAT : TINYRT_ERR_AOT_TARGET;
    if(m->execution_kind!=TINYRT_PACKAGE_EXEC_AOT && !m->wasm_size) return TINYRT_VERIFY_FAILED;
    return TINYRT_OK;
}
static tinyrt_status_t validation_status(tinyrt_status_t r) {
    return (r==TINYRT_OK || r==TINYRT_IO_ERROR || r==TINYRT_NO_MEMORY || r==TINYRT_BUSY ||
            r==TINYRT_INVALID_ARGUMENT)?r:TINYRT_VERIFY_FAILED;
}

tinyrt_status_t tinyrt_package_inspect(const tinyrt_package_verifier_t *v,
    const tinyrt_store_io_t *io,uint32_t off,uint32_t length,tinyrt_package_metadata_t *out) {
    if(!out) return TINYRT_INVALID_ARGUMENT;
    memset(out,0,sizeof(*out));
    if(!v || !io || !io->read ||
       (!v->validate_wasm && !v->validate_aot) || length>UINT32_MAX-off)
        return TINYRT_INVALID_ARGUMENT;
    if(length<256 || length>TINYRT_STORE_MAX_PACKAGE_SIZE) return TINYRT_VERIFY_FAILED;
    uint8_t header[256],digest[32];
    tinyrt_status_t r=io->read(io->ctx,off,header,sizeof(header));
    if(r!=TINYRT_OK) return r;
    tinyrt_package_metadata_t m={0};
    /* Check the level first: a newer package may use permission bits or
     * limits this host does not know, and must report "update firmware". */
    if(!memcmp(header,"TRPKG001",8) && get32(header+184)>TINYRT_HOST_API_LEVEL)
        return TINYRT_ERR_API_LEVEL;
    if(!parse_header(header,length,&m)) return TINYRT_VERIFY_FAILED;
    if(m.policy.min_api_level>TINYRT_HOST_API_LEVEL) return TINYRT_ERR_API_LEVEL;
    if(m.policy.min_api_level<7 && (m.policy.permissions&TINYRT_PERMISSION_WIFI_CONFIG)) return TINYRT_VERIFY_FAILED;
    if(m.policy.min_api_level<8 && (m.policy.permissions&TINYRT_PERMISSION_REMOTE_INPUT)) return TINYRT_VERIFY_FAILED;
    if(m.policy.min_api_level<6 && (m.policy.permissions&TINYRT_PERMISSION_NETWORK)) return TINYRT_VERIFY_FAILED;
    if(m.policy.min_api_level<4 && (m.policy.permissions&TINYRT_PERMISSION_ACCESSORY)) return TINYRT_VERIFY_FAILED;
    if(m.policy.min_api_level<3 && (m.policy.permissions&(TINYRT_PERMISSION_MIC|TINYRT_PERMISSION_SENSOR|TINYRT_PERMISSION_SYSTEM))) return TINYRT_VERIFY_FAILED;
    r=parse_sections(io,off,length,get32(header+20),&m);
    if(r!=TINYRT_OK) return r;
    m.execution_kind=TINYRT_PACKAGE_EXEC_WASM;
    if(m.wasm_size && !v->validate_wasm) return TINYRT_INVALID_ARGUMENT;
    if(v->require_aot_on_install && !m.aot_size) return TINYRT_ERR_AOT_MISSING;
    if(m.aot_size) {
        r=inspect_aot(v,io,off,&m);
        if(r!=TINYRT_OK) return r;
    }
    tr_package_hash_t *whole=NULL,*payload=NULL,*source=NULL,*cover=NULL,*font=NULL;
    r=tr_package_hash_new(&whole);
    if(r==TINYRT_OK) r=tr_package_hash_new(&payload);
    if(r==TINYRT_OK && m.aot_size && m.wasm_size) r=tr_package_hash_new(&source);
    if(r==TINYRT_OK && m.cover.size) r=tr_package_hash_new(&cover);
    if(r==TINYRT_OK && m.font.size) r=tr_package_hash_new(&font);
    if(r==TINYRT_OK) r=tr_package_hash_update(whole,header,sizeof(header));
    uint8_t block[1024];
    for(uint32_t pos=256;r==TINYRT_OK && pos<length;) {
        uint32_t n=length-pos;
        if(n>sizeof(block)) n=(uint32_t)sizeof(block);
        r=io->read(io->ctx,off+pos,block,n);
        if(r==TINYRT_OK) r=tr_package_hash_update(whole,block,n);
        if(r==TINYRT_OK) r=tr_package_hash_update(payload,block,n);
        if(r==TINYRT_OK && source && pos<m.wasm_offset+m.wasm_size && pos+n>m.wasm_offset) {
            uint32_t begin=pos>m.wasm_offset?pos:m.wasm_offset;
            uint32_t end=pos+n<m.wasm_offset+m.wasm_size?pos+n:m.wasm_offset+m.wasm_size;
            r=tr_package_hash_update(source,block+begin-pos,end-begin);
        }
        if(r==TINYRT_OK && cover && pos<m.cover.offset+m.cover.size && pos+n>m.cover.offset) {
            uint32_t begin=pos>m.cover.offset?pos:m.cover.offset;
            uint32_t end=pos+n<m.cover.offset+m.cover.size?pos+n:m.cover.offset+m.cover.size;
            r=tr_package_hash_update(cover,block+begin-pos,end-begin);
        }
        if(r==TINYRT_OK && font && pos<m.font.offset+m.font.size && pos+n>m.font.offset) {
            uint32_t begin=pos>m.font.offset?pos:m.font.offset;
            uint32_t end=pos+n<m.font.offset+m.font.size?pos+n:m.font.offset+m.font.size;
            r=tr_package_hash_update(font,block+begin-pos,end-begin);
        }
        pos+=n;
    }
    if(r==TINYRT_OK) r=tr_package_hash_finish(payload,digest);
    if(r==TINYRT_OK && memcmp(digest,header+152,32)) r=TINYRT_VERIFY_FAILED;
    if(r==TINYRT_OK) r=tr_package_hash_finish(whole,m.app.id.sha256);
    if(r==TINYRT_OK && source) {
        r=tr_package_hash_finish(source,digest);
        if(r==TINYRT_OK && memcmp(digest,m.aot.source_wasm_sha256,32)) r=TINYRT_VERIFY_FAILED;
    }
    if(r==TINYRT_OK && cover) r=tr_package_hash_finish(cover,m.cover.sha256);
    if(r==TINYRT_OK && font) r=tr_package_hash_finish(font,m.font.sha256);
    tr_package_hash_free(font);
    tr_package_hash_free(cover);tr_package_hash_free(source);tr_package_hash_free(payload); tr_package_hash_free(whole);
    if(r!=TINYRT_OK) return r;
    if(m.wasm_size) r=validation_status(v->validate_wasm(v->wasm_ctx,io,off+m.wasm_offset,m.wasm_size,&m.policy));
    if(r==TINYRT_OK && m.execution_kind==TINYRT_PACKAGE_EXEC_AOT)
        r=validation_status(v->validate_aot(v->aot_ctx,io,off+m.aot_offset,m.aot_size,&m.policy,&m.aot));
    if(r!=TINYRT_OK) return r;
    *out=m;
    return TINYRT_OK;
}
tinyrt_status_t tinyrt_package_verify(void *ctx,const tinyrt_store_io_t *io,
    uint32_t off,uint32_t length,tinyrt_app_info_t *out) {
    if(!out) return TINYRT_INVALID_ARGUMENT;
    memset(out,0,sizeof(*out));
    tinyrt_package_metadata_t metadata;
    tinyrt_status_t r=tinyrt_package_inspect(ctx,io,off,length,&metadata);
    if(r==TINYRT_OK) *out=metadata.app;
    return r;
}
