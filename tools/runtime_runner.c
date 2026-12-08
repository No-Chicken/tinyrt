/* Desktop validation of raw Wasm. No package trust, BLE, or disk persistence. */
#include "tinyrt_runtime.h"
#include "mic_replay.h"
#include <errno.h>
#include <time.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
typedef SOCKET sim_socket_t;
#define SIM_NO_SOCKET INVALID_SOCKET
#define sim_close_socket closesocket
#else
#include <time.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sim_socket_t;
#define SIM_NO_SOCKET (-1)
#define sim_close_socket close
#endif

typedef struct { uint32_t mask; int32_t values[TINYRT_KV_KEYS_MAX]; uint32_t blob_len; uint8_t blob[TINYRT_BLOB_MAX_BYTES]; } saved_t;
static saved_t saved;
static void desktop_log(void *ctx,const char *text,uint32_t length) {
    (void)ctx;
    printf("app: %.*s\n",(int)length,text);
}
static uint32_t desktop_random(void *ctx) {
    uint32_t value;
    (void)ctx;
#ifdef _WIN32
    if(BCryptGenRandom(NULL,(PUCHAR)&value,sizeof(value),BCRYPT_USE_SYSTEM_PREFERRED_RNG)!=0) exit(1);
#else
    FILE *source=fopen("/dev/urandom","rb");
    if(!source || fread(&value,sizeof(value),1,source)!=1) exit(1);
    fclose(source);
#endif
    return value;
}
static uint32_t now_ms_value, commits, sim_locale;
static int32_t sim_imu[7]={0,0,1000,0,0,0,0};
static int32_t sim_battery[4]={100,0,1,4200};
static int32_t sim_brightness=80,sim_keep_on=0,sim_utc_offset=0,sim_time_valid=1;
static int64_t sim_epoch=946684800;
static int32_t sim_config(uint32_t hz,uint32_t mask) {(void)hz;(void)mask;return 0;}
static int32_t sim_motion(int32_t values[7]) {memcpy(values,sim_imu,sizeof(sim_imu));return 0;}
static int32_t sim_power(int32_t values[4]) {memcpy(values,sim_battery,sizeof(sim_battery));return 0;}
static void sim_sys_state(uint32_t values[3]) {
    values[0]=sim_locale;
    values[1]=50;
    values[2]=sim_battery[1] ? 1u : 0u;
}
static int32_t sim_set_brightness(int32_t pct) {sim_brightness=pct;return 0;}
static int32_t sim_set_keep_on(int32_t on) {sim_keep_on=on;return 0;}
static int32_t sim_datetime(int32_t values[9]) {
    time_t local=(time_t)(sim_epoch+now_ms_value/1000+(int64_t)sim_utc_offset*60);
    struct tm *t=gmtime(&local);
    if(!t) return -2;
    int32_t result[9]={t->tm_year+1900,t->tm_mon+1,t->tm_mday,t->tm_hour,t->tm_min,t->tm_sec,
                       t->tm_wday,sim_utc_offset,sim_time_valid};
    memcpy(values,result,sizeof(result));return sim_time_valid?0:-2;
}
/* Offline response selected by the preview operator. Advance virtual time to
 * finish the request so pending, cancellation and short reads are testable. */
static uint8_t sim_https_body[TINYRT_HTTP_BODY_MAX_BYTES];
static uint32_t sim_https_size,sim_https_start;
static bool sim_https_available,sim_https_active,sim_wifi_configured;

static int32_t sim_link_state;
static uint8_t sim_text[128];
static uint32_t sim_text_size;

static int32_t sim_link_open(uint32_t flags)
{
    if(flags!=1) return -1;
    if(!sim_link_state) sim_link_state=1;
    return 0;
}
static int32_t sim_link_close(void) { sim_link_state=0; return 0; }
static int32_t sim_link_status(void) { return sim_link_state; }
static int32_t sim_text_prompt(uint32_t field,uint32_t flags,uint32_t max,const char *label,uint32_t len)
{
    (void)field;(void)flags;(void)max;(void)label;(void)len;
    return 0;
}
static int32_t sim_text_read(void *dst,uint32_t capacity)
{
    if(capacity<sim_text_size) return -1;
    if(sim_text_size) memcpy(dst,sim_text,sim_text_size);
    return (int32_t)sim_text_size;
}
static int hex_digit(char c)
{
    if(c>='0' && c<='9') return c-'0';
    if(c>='a' && c<='f') return c-'a'+10;
    if(c>='A' && c<='F') return c-'A'+10;
    return -1;
}
static bool decode_sim_text(const char *hex)
{
    size_t length=hex ? strlen(hex) : 0;
    if(length>sizeof(sim_text)*2 || length%2) return false;
    sim_text_size=(uint32_t)(length/2);
    for(uint32_t i=0;i<sim_text_size;i++) {
        int hi=hex_digit(hex[2*i]),lo=hex_digit(hex[2*i+1]);
        if(hi<0 || lo<0) return false;
        sim_text[i]=(uint8_t)((hi<<4)|lo);
    }
    return true;
}

static int32_t sim_wifi_configure(const char *ssid,uint32_t ssid_len,const char *password,uint32_t password_len)
{
    (void)ssid;(void)password;(void)password_len;
    sim_wifi_configured=ssid_len!=0;
    return 0;
}

static void sim_wifi_reset(void)
{
    sim_wifi_configured=false;
}

static int32_t sim_wifi_status(void)
{
    if(!sim_wifi_configured) return 0;
    return sim_https_available ? 2 : 1;
}

static int32_t sim_https_get(const char *url,uint32_t length)
{
    (void)url;(void)length;
    if(!sim_https_available || !sim_wifi_configured || sim_https_active) return -2;
    sim_https_start=now_ms_value;
    sim_https_active=true;
    return 0;
}

static int32_t sim_https_read(void *dst,uint32_t capacity)
{
    if(!sim_https_active) return -1;
    if(now_ms_value==sim_https_start) return TINYRT_HTTPS_PENDING;
    if(sim_https_size>TINYRT_HTTPS_BODY_MAX_BYTES) { sim_https_active=false; return -1; }
    if(capacity<sim_https_size) return TINYRT_HTTPS_SHORT_BUFFER;
    memcpy(dst,sim_https_body,sim_https_size);
    sim_https_active=false;
    return (int32_t)sim_https_size;
}

static void sim_https_cancel(void)
{
    sim_https_active=false;
}

/* Level 9 offline network. HTTP answers 200 with the --https-response body one
 * virtual millisecond later and streams it in 1 KiB pieces; uploads are counted
 * and discarded. WebSocket and sockets are echo peers: whatever is sent comes back. */
#define SIM_NET_SLOTS 2
#define SIM_QUEUE 8u
typedef struct { uint32_t type,length; uint8_t data[TINYRT_NET_IO_MAX_BYTES]; } sim_msg_t;
typedef struct { bool used,stream,body_done; uint32_t start,offset,uploaded; } sim_http_t;
typedef struct { bool used,udp; uint32_t start,head,count,bytes; sim_msg_t queue[SIM_QUEUE]; } sim_peer_t;
static sim_http_t sim_http[SIM_NET_SLOTS+1];
static sim_peer_t sim_ws[SIM_NET_SLOTS+1],sim_sock[SIM_NET_SLOTS+1];
static int32_t sim_slot(bool used0,bool used1) { return !used0 ? 1 : !used1 ? 2 : 0; }
static int32_t sim_http_request(uint32_t method,const char *url,uint32_t url_len,const char *headers,
    uint32_t headers_len,const void *body,uint32_t body_len,uint32_t total_ms,uint32_t idle_ms)
{
    (void)url;(void)url_len;(void)headers;(void)headers_len;(void)body;(void)body_len;(void)total_ms;(void)idle_ms;
    if(!sim_https_available || !sim_wifi_configured) return -2;
    int32_t h=sim_slot(sim_http[1].used,sim_http[2].used);
    if(h) sim_http[h]=(sim_http_t){true,(method&TINYRT_HTTP_STREAM_BODY)!=0,!(method&TINYRT_HTTP_STREAM_BODY),now_ms_value,0,0};
    return h;
}
static int32_t sim_http_write(int32_t h,const void *data,uint32_t length)
{
    (void)data;
    if(!sim_http[h].stream || sim_http[h].body_done) return -1;
    if(!length) { sim_http[h].body_done=true; return 0; }
    sim_http[h].uploaded+=length;
    return (int32_t)length;
}
static int32_t sim_http_status(int32_t h)
{
    return !sim_http[h].body_done || now_ms_value==sim_http[h].start ? TINYRT_NET_PENDING : 200;
}
static int32_t sim_http_read(int32_t h,void *dst,uint32_t capacity)
{
    if(sim_http_status(h)!=200) return TINYRT_NET_PENDING;
    uint32_t left=sim_https_size-sim_http[h].offset,n=left<capacity?left:capacity;
    if(n>1024) n=1024;
    memcpy(dst,sim_https_body+sim_http[h].offset,n);
    sim_http[h].offset+=n;
    return (int32_t)n;
}
static int32_t sim_http_header(int32_t h,const char *name,uint32_t name_len,void *dst,uint32_t capacity)
{
    static const char type[]="application/octet-stream";
    if(sim_http_status(h)!=200) return TINYRT_NET_PENDING;
    static const char wanted[]="content-type";
    if(name_len!=sizeof wanted-1) return -2;
    for(uint32_t i=0;i<name_len;i++) {
        char c=name[i];
        if(c>='A' && c<='Z') c=(char)(c-'A'+'a');
        if(c!=wanted[i]) return -2;
    }
    if(capacity<sizeof type-1) return TINYRT_NET_SHORT_BUFFER;
    memcpy(dst,type,sizeof type-1);
    return (int32_t)(sizeof type-1);
}
static void sim_http_close(int32_t h) { sim_http[h].used=false; }
static int32_t sim_peer_open(sim_peer_t *peers,bool udp)
{
    if(!sim_https_available || !sim_wifi_configured) return -2;
    int32_t h=sim_slot(peers[1].used,peers[2].used);
    if(h) { memset(&peers[h],0,sizeof peers[h]);peers[h].used=true;peers[h].udp=udp;peers[h].start=now_ms_value; }
    return h;
}
static int32_t sim_peer_state(sim_peer_t *p) { return now_ms_value==p->start ? TINYRT_NET_CONNECTING : TINYRT_NET_OPEN; }
static bool sim_peer_push(sim_peer_t *p,uint32_t type,const void *data,uint32_t length)
{
    if(sim_peer_state(p)!=TINYRT_NET_OPEN || p->count==SIM_QUEUE) return false;
    sim_msg_t *m=&p->queue[(p->head+p->count++)%SIM_QUEUE];
    m->type=type;m->length=length;
    if(length) memcpy(m->data,data,length);
    return true;
}
static int32_t sim_peer_pop(sim_peer_t *p,void *dst,uint32_t capacity,uint32_t *type,bool whole)
{
    if(!p->count) return TINYRT_NET_PENDING;
    sim_msg_t *m=&p->queue[p->head];
    uint32_t n=m->length-p->bytes;
    if(whole && capacity<n) return TINYRT_NET_SHORT_BUFFER;
    if(n>capacity) n=capacity;
    if(n) memcpy(dst,m->data+p->bytes,n);
    if(type) *type=m->type;
    p->bytes+=n;
    if(p->bytes==m->length) { p->head=(p->head+1)%SIM_QUEUE;p->count--;p->bytes=0; }
    return (int32_t)n;
}
static int32_t sim_ws_open(const char *url,uint32_t url_len,const char *headers,uint32_t headers_len,uint32_t timeout_ms)
{ (void)url;(void)url_len;(void)headers;(void)headers_len;(void)timeout_ms; return sim_peer_open(sim_ws,false); }
static int32_t sim_ws_state(int32_t h) { return sim_peer_state(&sim_ws[h]); }
static int32_t sim_ws_send(int32_t h,uint32_t type,const void *data,uint32_t length)
{ return sim_peer_push(&sim_ws[h],type,data,length) ? 0 : 1; }
static int32_t sim_ws_recv(int32_t h,void *dst,uint32_t capacity,uint32_t *type)
{ return sim_peer_pop(&sim_ws[h],dst,capacity,type,true); }
static void sim_ws_close(int32_t h) { sim_ws[h].used=false; }
static int32_t sim_sock_open(uint32_t type,const char *host,uint32_t host_len,uint32_t port,uint32_t timeout_ms)
{ (void)host;(void)host_len;(void)port;(void)timeout_ms; return sim_peer_open(sim_sock,type==TINYRT_SOCK_UDP); }
static int32_t sim_sock_state(int32_t h) { return sim_peer_state(&sim_sock[h]); }
static int32_t sim_sock_send(int32_t h,const void *data,uint32_t length)
{
    if(sim_sock[h].udp && length>TINYRT_SOCK_DATAGRAM_MAX_BYTES) return -1;
    return sim_peer_push(&sim_sock[h],0,data,length) ? (int32_t)length : 0;
}
static int32_t sim_sock_recv(int32_t h,void *dst,uint32_t capacity)
{ return sim_peer_pop(&sim_sock[h],dst,capacity,NULL,sim_sock[h].udp); }
static void sim_sock_close(int32_t h) { sim_sock[h].used=false; }
/* Level 9 focus text. The runner prints each focus, set and blur so tests can
 * assert them; the "edit" command plays the phone's side. */
static bool sim_focused;
static uint32_t sim_focus_flags,sim_focus_max,sim_value_len;
static uint8_t sim_value[TINYRT_FOCUS_TEXT_MAX];
static void print_hex(const char *label,const void *data,uint32_t length)
{
    printf(" %s=",label);
    for(uint32_t i=0;i<length;i++) printf("%02x",((const uint8_t *)data)[i]);
}
static void print_focus_value(void)
{
    if(sim_focus_flags&TINYRT_TEXT_SECRET) printf(" text_len=%u",(unsigned)sim_value_len);
    else print_hex("text",sim_value,sim_value_len);
    printf("\n");
}
static int32_t sim_text_focus(uint32_t flags,uint32_t max,const char *hint,uint32_t hint_len,
                              const char *text,uint32_t text_len,int32_t caret)
{
    sim_focused=true;sim_focus_flags=flags;sim_focus_max=max;sim_value_len=text_len;
    if(text_len) memcpy(sim_value,text,text_len);
    printf("text_focus: flags=%u max=%u caret=%d",(unsigned)flags,(unsigned)max,(int)caret);
    print_hex("hint",hint,hint_len);print_focus_value();
    return sim_link_state ? 0 : -2;
}
static int32_t sim_text_blur(void)
{
    if(sim_focused) printf("text_blur\n");
    sim_focused=false;sim_value_len=0;memset(sim_value,0,sizeof(sim_value));
    return 0;
}
static int32_t sim_text_set(const char *text,uint32_t length,int32_t caret)
{
    if(!sim_focused || length>sim_focus_max) return !sim_focused ? -2 : -1;
    sim_value_len=length;
    if(length) memcpy(sim_value,text,length);
    printf("text_set: caret=%d",(int)caret);print_focus_value();
    return 0;
}
static int32_t sim_text_value(void *dst,uint32_t capacity)
{
    if(!sim_focused) return -2;
    if(capacity<sim_value_len) return TINYRT_NET_SHORT_BUFFER;
    if(sim_value_len) memcpy(dst,sim_value,sim_value_len);
    return (int32_t)sim_value_len;
}
static int32_t sim_wifi_mac(uint8_t mac[6])
{
    static const uint8_t fixed[6]={0x02,0x00,0x00,0x00,0x00,0x01};
    memcpy(mac,fixed,sizeof(fixed));
    return 0;
}

/* Level 13 PEER. UDP multicast on the loopback interface stands in for ESP-NOW,
 * so runners on one computer reach each other. The datagram carries the same
 * host header idea as the badge (app hash, version) plus simulated addresses.
 * Rate limiting follows virtual time; delivery and loss follow the real OS. */
#define SIM_P2P_GROUP "239.255.77.13"
#define SIM_P2P_DEFAULT_PORT 47813u
#define SIM_P2P_HEADER 28u
#define SIM_P2P_QUEUE 16u
#define SIM_P2P_SLOTS 8u
#define SIM_P2P_PAIRED_MAX 6u
#define SIM_P2P_RATE 200u
#define SIM_P2P_BURST 20u
typedef struct { uint32_t id,last_seen,key; uint8_t mac[6]; bool used,paired; } sim_p2p_slot_t;
typedef struct { uint32_t peer,length; int32_t rssi; uint8_t data[TINYRT_PEER_MAX_BYTES]; } sim_p2p_packet_t;
static sim_socket_t sim_p2p_socket=SIM_NO_SOCKET;
static uint32_t sim_p2p_port=SIM_P2P_DEFAULT_PORT,sim_p2p_app,sim_p2p_channel,sim_p2p_next_id,sim_p2p_seen;
static uint32_t sim_p2p_tokens_milli,sim_p2p_token_ms,sim_p2p_head,sim_p2p_count;
static bool sim_p2p_disabled;
static uint8_t sim_p2p_mac[6];
static sim_p2p_slot_t sim_p2p_slots[SIM_P2P_SLOTS];
static sim_p2p_packet_t sim_p2p_queue[SIM_P2P_QUEUE];
static uint32_t sim_fnv(uint32_t hash,const void *data,size_t length)
{
    for(size_t i=0;i<length;i++) { hash^=((const uint8_t *)data)[i]; hash*=16777619u; }
    return hash;
}
static void sim_put32(uint8_t *p,uint32_t v) { p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);p[2]=(uint8_t)(v>>16);p[3]=(uint8_t)(v>>24); }
static uint32_t sim_get32(const uint8_t *p) { return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24; }
static void sim_p2p_shutdown(void)
{
    if(sim_p2p_socket!=SIM_NO_SOCKET) sim_close_socket(sim_p2p_socket);
    sim_p2p_socket=SIM_NO_SOCKET;
    memset(sim_p2p_slots,0,sizeof(sim_p2p_slots));
    sim_p2p_head=sim_p2p_count=0;
}
static void sim_p2p_close(void) { sim_p2p_shutdown(); }
static int32_t sim_p2p_open(uint32_t channel,uint32_t flags)
{
    if(flags || sim_p2p_disabled) return -2;
    sim_p2p_shutdown();
    sim_socket_t s=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    if(s==SIM_NO_SOCKET) return -2;
    int yes=1;
    unsigned char loop=1,ttl=1;
    struct sockaddr_in any={0};
    any.sin_family=AF_INET;any.sin_port=htons((uint16_t)sim_p2p_port);any.sin_addr.s_addr=htonl(INADDR_ANY);
    struct ip_mreq group={0};
    group.imr_multiaddr.s_addr=inet_addr(SIM_P2P_GROUP);
    group.imr_interface.s_addr=htonl(INADDR_LOOPBACK);
    struct in_addr local;local.s_addr=htonl(INADDR_LOOPBACK);
#ifdef _WIN32
    u_long nonblocking=1;
    bool ok=!setsockopt(s,SOL_SOCKET,SO_REUSEADDR,(const char *)&yes,sizeof(yes)) &&
            !bind(s,(struct sockaddr *)&any,sizeof(any)) && !ioctlsocket(s,FIONBIO,&nonblocking);
#else
    bool ok=!setsockopt(s,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes)) &&
            !bind(s,(struct sockaddr *)&any,sizeof(any)) && fcntl(s,F_SETFL,fcntl(s,F_GETFL)|O_NONBLOCK)!=-1;
#endif
    ok=ok && !setsockopt(s,IPPROTO_IP,IP_ADD_MEMBERSHIP,(const char *)&group,sizeof(group)) &&
         !setsockopt(s,IPPROTO_IP,IP_MULTICAST_IF,(const char *)&local,sizeof(local)) &&
         !setsockopt(s,IPPROTO_IP,IP_MULTICAST_LOOP,(const char *)&loop,sizeof(loop)) &&
         !setsockopt(s,IPPROTO_IP,IP_MULTICAST_TTL,(const char *)&ttl,sizeof(ttl));
    if(!ok) { sim_close_socket(s); return -2; }
    sim_p2p_socket=s;
    sim_p2p_channel=channel ? channel : 1u;
    /* A random locally administered unicast address per open, like the badge. */
    for(unsigned i=0;i<6;i+=2) { uint32_t v=desktop_random(NULL); sim_p2p_mac[i]=(uint8_t)v; sim_p2p_mac[i+1]=(uint8_t)(v>>8); }
    sim_p2p_mac[0]=(uint8_t)((sim_p2p_mac[0]&0xFEu)|0x02u);
    sim_p2p_tokens_milli=SIM_P2P_BURST*1000u;sim_p2p_token_ms=now_ms_value;
    return 0;
}
static sim_p2p_slot_t *sim_p2p_find_id(uint32_t id)
{
    for(unsigned i=0;i<SIM_P2P_SLOTS;i++) if(sim_p2p_slots[i].used && sim_p2p_slots[i].id==id) return &sim_p2p_slots[i];
    return NULL;
}
/* Unknown senders take a free slot or the least recently seen unpaired one. */
static sim_p2p_slot_t *sim_p2p_learn(const uint8_t mac[6])
{
    sim_p2p_slot_t *victim=NULL;
    for(unsigned i=0;i<SIM_P2P_SLOTS;i++) {
        sim_p2p_slot_t *slot=&sim_p2p_slots[i];
        if(slot->used && !memcmp(slot->mac,mac,6)) { slot->last_seen=++sim_p2p_seen; return slot; }
        if(!slot->used) { if(!victim || victim->used) victim=slot; }
        else if(!slot->paired && (!victim || (victim->used && slot->last_seen<victim->last_seen))) victim=slot;
    }
    if(!victim) return NULL;
    memset(victim,0,sizeof(*victim));
    victim->used=true;victim->id=++sim_p2p_next_id;victim->last_seen=++sim_p2p_seen;
    memcpy(victim->mac,mac,6);
    return victim;
}
static void sim_p2p_drain(void)
{
    uint8_t datagram[SIM_P2P_HEADER+TINYRT_PEER_MAX_BYTES+1];
    static const uint8_t broadcast[6]={0xff,0xff,0xff,0xff,0xff,0xff};
    while(sim_p2p_socket!=SIM_NO_SOCKET) {
        int n=(int)recv(sim_p2p_socket,(char *)datagram,(int)sizeof(datagram),0);
        if(n<0) {
#ifdef _WIN32
            if(WSAGetLastError()==WSAEMSGSIZE) continue;
#endif
            break;
        }
        if(n<(int)SIM_P2P_HEADER || n>(int)(SIM_P2P_HEADER+TINYRT_PEER_MAX_BYTES)) continue;
        const uint8_t *src=datagram+12,*dst=datagram+18;
        bool encrypted=(datagram[9]&1u)!=0;
        if(memcmp(datagram,"TRP",3) || datagram[3]!=1 || sim_get32(datagram+4)!=sim_p2p_app ||
           datagram[8]!=sim_p2p_channel || !memcmp(src,sim_p2p_mac,6) ||
           (memcmp(dst,broadcast,6) && memcmp(dst,sim_p2p_mac,6))) continue;
        sim_p2p_slot_t *slot=sim_p2p_learn(src);
        if(!slot) continue;
        bool unicast=memcmp(dst,broadcast,6)!=0;
        /* Encrypted frames need our matching key; paired peers' clear unicast is dropped. */
        if(encrypted ? !slot->paired || sim_get32(datagram+24)!=slot->key : (unicast && slot->paired)) continue;
        if(sim_p2p_count==SIM_P2P_QUEUE) continue;
        sim_p2p_packet_t *packet=&sim_p2p_queue[(sim_p2p_head+sim_p2p_count++)%SIM_P2P_QUEUE];
        packet->peer=slot->id;packet->rssi=-40;packet->length=(uint32_t)n-SIM_P2P_HEADER;
        if(packet->length) memcpy(packet->data,datagram+SIM_P2P_HEADER,packet->length);
    }
}
static int32_t sim_p2p_send(uint32_t peer,const void *data,uint32_t length)
{
    if(sim_p2p_socket==SIM_NO_SOCKET) return -2;
    sim_p2p_slot_t *slot=NULL;
    if(peer && !(slot=sim_p2p_find_id(peer))) return -2;
    uint32_t elapsed=now_ms_value-sim_p2p_token_ms;
    sim_p2p_token_ms=now_ms_value;
    uint64_t tokens=(uint64_t)sim_p2p_tokens_milli+(uint64_t)elapsed*SIM_P2P_RATE;
    sim_p2p_tokens_milli=(uint32_t)(tokens>SIM_P2P_BURST*1000u ? SIM_P2P_BURST*1000u : tokens);
    if(sim_p2p_tokens_milli<1000u) return 1;
    uint8_t datagram[SIM_P2P_HEADER+TINYRT_PEER_MAX_BYTES]={'T','R','P',1};
    sim_put32(datagram+4,sim_p2p_app);
    datagram[8]=(uint8_t)sim_p2p_channel;
    datagram[9]=slot && slot->paired ? 1u : 0u;
    memcpy(datagram+12,sim_p2p_mac,6);
    if(slot) memcpy(datagram+18,slot->mac,6); else memset(datagram+18,0xff,6);
    sim_put32(datagram+24,slot && slot->paired ? slot->key : 0u);
    if(length) memcpy(datagram+SIM_P2P_HEADER,data,length);
    struct sockaddr_in to={0};
    to.sin_family=AF_INET;to.sin_port=htons((uint16_t)sim_p2p_port);to.sin_addr.s_addr=inet_addr(SIM_P2P_GROUP);
    int sent=(int)sendto(sim_p2p_socket,(const char *)datagram,(int)(SIM_P2P_HEADER+length),0,(struct sockaddr *)&to,sizeof(to));
    if(sent!=(int)(SIM_P2P_HEADER+length)) return 1;
    sim_p2p_tokens_milli-=1000u;
    return 0;
}
static int32_t sim_p2p_recv(uint32_t *peer,int32_t *rssi,void *dst,uint32_t capacity)
{
    if(sim_p2p_socket==SIM_NO_SOCKET) return -2;
    sim_p2p_drain();
    if(!sim_p2p_count) return TINYRT_PEER_PENDING;
    sim_p2p_packet_t *packet=&sim_p2p_queue[sim_p2p_head];
    *peer=packet->peer;*rssi=packet->rssi;
    if(capacity<packet->length) return TINYRT_PEER_SHORT_BUFFER;
    if(packet->length) memcpy(dst,packet->data,packet->length);
    sim_p2p_head=(sim_p2p_head+1)%SIM_P2P_QUEUE;sim_p2p_count--;
    return (int32_t)packet->length;
}
static int32_t sim_p2p_pair(uint32_t peer,uint32_t code)
{
    sim_p2p_slot_t *slot=sim_p2p_find_id(peer);
    if(!slot) return -2;
    unsigned paired=0;
    for(unsigned i=0;i<SIM_P2P_SLOTS;i++) paired+=sim_p2p_slots[i].used && sim_p2p_slots[i].paired;
    if(!slot->paired && paired>=SIM_P2P_PAIRED_MAX) return -2;
    uint8_t seed[8];sim_put32(seed,sim_p2p_app);sim_put32(seed+4,code);
    slot->key=sim_fnv(2166136261u,seed,sizeof(seed));slot->paired=true;
    return 0;
}

static uint32_t sim_audio_bytes,sim_audio_ms,sim_audio_capacity;
static int32_t sim_queue_free(void) {
    uint32_t elapsed=now_ms_value-sim_audio_ms;
    sim_audio_ms=now_ms_value;
    if(elapsed>=sim_audio_capacity/32u) sim_audio_bytes=0;
    else if(sim_audio_bytes>elapsed*32) sim_audio_bytes-=elapsed*32;
    else sim_audio_bytes=0;
    return (int32_t)(sim_audio_capacity-sim_audio_bytes);
}
static int32_t sim_write_audio(const void *pcm,uint32_t len) {
    (void)pcm;uint32_t room=(uint32_t)sim_queue_free();
    if(!room)return -2;
    if(len>room)len=room;
    sim_audio_bytes+=len;
    mic_replay_playback(now_ms_value,(sim_audio_bytes+31)/32);
    return (int32_t)len;
}
static int32_t sim_tone(uint32_t freq,uint32_t ms) {(void)freq;mic_replay_playback(now_ms_value,ms);return 0;}
static int32_t sim_pattern(const uint16_t *steps,uint32_t count) {(void)steps;(void)count;return 0;}
static int32_t sim_blob_read(void *ctx,void *dst,uint32_t size) {
    (void)ctx;if(size<saved.blob_len)return -2;
    if(saved.blob_len)memcpy(dst,saved.blob,saved.blob_len);
    return (int32_t)saved.blob_len;
}
static int32_t sim_blob_write(void *ctx,const void *src,uint32_t size) {
    (void)ctx;if(size>sizeof(saved.blob))return -2;
    if(size)memcpy(saved.blob,src,size);
    saved.blob_len=size;return (int32_t)size;
}
static int32_t sim_acc_send(uint32_t type,const void *src,uint32_t size) {(void)type;(void)src;(void)size;return -2;}
static int32_t sim_acc_read(void *dst,uint32_t size) {(void)dst;(void)size;return -2;}
static int32_t sim_mic_open(uint32_t rate,uint32_t flags) {
    (void)rate; return mic_replay_open(now_ms_value,flags);
}
static int32_t sim_mic_gain(int32_t db) {return mic_replay_gain(now_ms_value,db);}
static bool sim_exit_requested;
static int32_t sim_app_exit(void) { sim_exit_requested=true;return 0; }
static const tinyrt_device_api_t sim_device={
    .app_exit=sim_app_exit,
    .imu_config=sim_config,.imu_read=sim_motion,.time_local=sim_datetime,.battery_info=sim_power,
    .display_brightness=sim_set_brightness,.screen_keep_on=sim_set_keep_on,.audio_write=sim_write_audio,
    .audio_queue_free=sim_queue_free,.audio_tone=sim_tone,.haptic_pattern=sim_pattern,
    .acc_send=sim_acc_send,.acc_read=sim_acc_read,
    .link_open=sim_link_open,.link_close=sim_link_close,.link_status=sim_link_status,
    .text_prompt=sim_text_prompt,.text_read=sim_text_read,
    .wifi_configure=sim_wifi_configure,.wifi_status=sim_wifi_status,.wifi_reset=sim_wifi_reset,
    .https_get=sim_https_get,.https_read=sim_https_read,.https_cancel=sim_https_cancel,
    .http_request=sim_http_request,.http_write=sim_http_write,.http_status=sim_http_status,
    .http_read=sim_http_read,.http_header=sim_http_header,.http_close=sim_http_close,
    .ws_open=sim_ws_open,.ws_state=sim_ws_state,.ws_send=sim_ws_send,.ws_recv=sim_ws_recv,.ws_close=sim_ws_close,
    .sock_open=sim_sock_open,.sock_state=sim_sock_state,.sock_send=sim_sock_send,.sock_recv=sim_sock_recv,
    .sock_close=sim_sock_close,.wifi_mac=sim_wifi_mac,
    .text_focus=sim_text_focus,.text_blur=sim_text_blur,.text_set=sim_text_set,.text_value=sim_text_value,
    .mic_open=sim_mic_open,.mic_close=mic_replay_close,.mic_gain=sim_mic_gain,
    .mic_read=mic_replay_pcm,.mic_features=mic_replay_features,.sys_state=sim_sys_state,
    .peer_open=sim_p2p_open,.peer_send=sim_p2p_send,.peer_recv=sim_p2p_recv,.peer_pair=sim_p2p_pair,
    .peer_close=sim_p2p_close
};
static uint32_t clock_interval_value=TINYRT_DEFAULT_CLOCK_INTERVAL_MS;
static uint64_t next_clock_deadline=UINT64_MAX;
static tinyrt_frame_t frame;
static uint32_t last_frame_count;
static bool capture_pixels;
static uint16_t raster_surface[466u*466u];
static uint32_t raster_bytes;
static uint8_t *resources;
static uint32_t resources_size;
static tinyrt_status_t read_resource(void *ctx,uint32_t off,void *out,uint32_t length) {
    (void)ctx;
    if(off>resources_size || length>resources_size-off || length>4096)return TINYRT_INVALID_ARGUMENT;
    if(length)memcpy(out,resources+off,length);
    return TINYRT_OK;
}
/* Desktop preview validates audio resource ranges but intentionally stays silent. */
static tinyrt_status_t play_audio(void *ctx,uint32_t offset,uint32_t length,uint32_t rate) {
    (void)ctx;
    if(offset>resources_size || length>resources_size-offset) return TINYRT_INVALID_ARGUMENT;
    mic_replay_playback(now_ms_value,(length/2*1000+rate-1)/rate);
    return TINYRT_OK;
}
static double milliseconds(void) {
#ifdef _WIN32
    LARGE_INTEGER n, f; QueryPerformanceCounter(&n); QueryPerformanceFrequency(&f);
    return (double)n.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
#endif
}
static int32_t get_value(void *ctx, uint32_t key, int32_t fallback) {
    (void)ctx;
    return key < TINYRT_KV_KEYS_MAX && (saved.mask & (1u << key)) ? saved.values[key] : fallback;
}
static tinyrt_status_t set_value(void *ctx, uint32_t key, int32_t value) {
    (void)ctx;
    if (key >= TINYRT_KV_KEYS_MAX) return TINYRT_INVALID_ARGUMENT;
    saved.mask |= 1u << key; saved.values[key] = value; return TINYRT_OK;
}
static uint32_t now(void *ctx) { (void)ctx; return now_ms_value; }
static void json_string(const char *s) {
    putchar('"');
    for (const unsigned char *p=(const unsigned char *)s; *p; ++p) {
        if (*p=='"' || *p=='\\') { putchar('\\'); putchar(*p); }
        else if (*p<32) printf("\\u%04x",(unsigned)*p);
        else putchar(*p);
    }
    putchar('"');
}
static uint32_t pixel_crc32(const uint8_t *bytes,uint32_t size) {
    uint32_t value=UINT32_MAX;
    for(uint32_t i=0;i<size;++i){value^=bytes[i];
        for(unsigned j=0;j<8;++j)value=(value>>1)^(UINT32_C(0xedb88320)&(0u-(value&1u)));}
    return ~value;
}
static void emit(const char *phase, tinyrt_status_t status, const char *error, double elapsed) {
    printf("{\"phase\":"); json_string(phase);
    printf(",\"status\":%d,\"now_ms\":%" PRIu32 ",\"commits\":%" PRIu32
        ",\"heap_bytes\":%zu,\"elapsed_ms\":%.6f,\"error\":",(int)status,now_ms_value,
        commits,tinyrt_runtime_memory_used(),elapsed); json_string(error);
    printf(",\"kv\":[");
    uint32_t keys = saved.mask >> TINYRT_KV_KEYS_BASE ? TINYRT_KV_KEYS_MAX : TINYRT_KV_KEYS_BASE;
    for (uint32_t k=0;k<keys;++k) {
        if (k) putchar(',');
        if (saved.mask & (1u << k)) printf("%" PRId32,saved.values[k]); else printf("null");
    }
    uint32_t pixel_bytes=status==TINYRT_OK && strcmp(phase,"shutdown") && frame.count ? frame.pixel_bytes:0;
    printf("],\"clock_interval_ms\":%" PRIu32 ",\"pixel_bytes\":%" PRIu32
        ",\"pixel_crc32\":%" PRIu32 ",\"frame\":[",clock_interval_value,pixel_bytes,pixel_crc32(frame.pixels,pixel_bytes));
    if (status==TINYRT_OK && strcmp(phase,"shutdown")) {
        for (uint32_t k=0;k<frame.count;++k) {
            const tinyrt_draw_command_t *c=&frame.commands[k];
            if (k) putchar(',');
            printf("{\"source_w\":%" PRId32 ",\"source_h\":%" PRId32 ",\"kind\":%" PRIu32 ",\"x\":%" PRId32 ",\"y\":%" PRId32
                ",\"w\":%" PRId32 ",\"h\":%" PRId32 ",\"rgb\":%" PRIu32
                ",\"radius\":%" PRId32 ",\"thickness\":%" PRId32
                ",\"start_angle\":%" PRId32 ",\"end_angle\":%" PRId32
                ",\"font_px\":%" PRId32 ",\"align\":%" PRId32 ",\"text\":",
                c->source_w,c->source_h,c->kind,c->x,c->y,c->w,c->h,c->rgb,c->radius,c->thickness,
                c->start_angle,c->end_angle,c->font_px,c->align);
            json_string(c->text);
            if (c->kind==TINYRT_DRAW_RGB565 || c->kind==TINYRT_DRAW_RGB565_SCALED)
                printf(",\"pixel_offset\":%" PRIu32,c->pixel_offset);
            putchar('}');
        }
    }
    printf("]");
    if(capture_pixels){printf(",\"pixels_hex\":\"");for(uint32_t i=0;i<pixel_bytes;++i)printf("%02x",frame.pixels[i]);putchar('"');}
    if(capture_pixels && raster_bytes && frame.count && frame.commands[0].kind==TINYRT_DRAW_RASTER) {
        printf(",\"raster_pixels_hex\":\"");
        for(uint32_t i=0;i<466u*466u;i++)printf("%02x%02x",raster_surface[i]&255u,raster_surface[i]>>8);putchar('"');
    }
    printf("}\n"); fflush(stdout);
}
static int parse_u32(const char *s, uint32_t *out) {
    if (!s || !*s) return 0;
    for (const char *p=s;*p;++p) if (*p<'0' || *p>'9') return 0;
    errno=0; char *end=NULL; unsigned long long value=strtoull(s,&end,10);
    if (errno || !end || *end || value>UINT32_MAX) return 0;
    *out=(uint32_t)value; return 1;
}
static int parse_mg(const char *s, int32_t *out) {
    if (!s || !*s) return 0;
    errno=0; char *end=NULL; long value=strtol(s,&end,10);
    if (errno || !end || *end || value < -16000 || value > 16000) return 0;
    *out=(int32_t)value; return 1;
}
static int parse_range(const char *s, long low, long high, int32_t *out) {
    if (!s || !*s) return 0;
    errno=0; char *end=NULL; long value=strtol(s,&end,10);
    if (errno || !end || *end || value < low || value > high) return 0;
    *out=(int32_t)value; return 1;
}
static tinyrt_status_t cycle(tinyrt_runtime_t *rt, const char *phase, int init,
                            int32_t kind, int32_t x, int32_t y, int32_t arg) {
    if (sim_exit_requested) return TINYRT_OK;
    saved_t before=saved; double start=milliseconds();
    tinyrt_status_t result=init ? tinyrt_runtime_init(rt,x,y) : tinyrt_runtime_event(rt,kind,x,y,arg);
    if (result==TINYRT_OK && !sim_exit_requested) { tinyrt_frame_release(&frame); result=tinyrt_runtime_render(rt,&frame); }
    if (result==TINYRT_OK && frame.count && frame.commands[0].kind==TINYRT_DRAW_RASTER) {
        uint32_t count=frame.count;frame.count=1;
        for(uint32_t strip_y=0;strip_y<466;strip_y+=32) { uint32_t rows=466-strip_y;if(rows>32)rows=32;
            if(tinyrt_gfx_render_strip(&frame,raster_surface+strip_y*466,466,466,466,strip_y,rows,NULL,NULL)!=0) {result=TINYRT_VERIFY_FAILED;break;} }
        frame.count=count;raster_bytes=result==TINYRT_OK ? sizeof(raster_surface):0;
    }
    if (result==TINYRT_OK && frame.count) last_frame_count=frame.count;
    if (result!=TINYRT_OK) saved=before;
    else if (memcmp(&saved,&before,sizeof(saved))) ++commits;
    clock_interval_value=tinyrt_runtime_clock_interval_ms(rt);
    if (result==TINYRT_OK && (init || kind==2))
        next_clock_deadline=(uint64_t)now_ms_value+clock_interval_value;
    emit(phase,result,result==TINYRT_OK ? "" : tinyrt_runtime_last_error(rt),milliseconds()-start);
    return result;
}
static tinyrt_status_t advance_mic(tinyrt_runtime_t *rt,uint32_t target)
{
    mic_level_t level;
    int result;
    while((result=mic_replay_advance(target,&level))>0) {
        now_ms_value=level.t_ms;
        tinyrt_status_t status=cycle(rt,"mic_level",0,TINYRT_EV_MIC_LEVEL,level.peak,level.rms,level.flags);
        if(status!=TINYRT_OK) return status;
    }
    now_ms_value=target;
    return result<0?TINYRT_VERIFY_FAILED:TINYRT_OK;
}

static tinyrt_status_t stop_instance(tinyrt_runtime_t **rt, const char *phase) {
    saved_t before=saved; double start=milliseconds(); char error[192]="";
    tinyrt_status_t result=*rt ? tinyrt_runtime_stop(*rt) : TINYRT_OK;
    if (result!=TINYRT_OK) {
        saved=before;
        snprintf(error,sizeof(error),"%s",tinyrt_runtime_last_error(*rt));
    } else if (memcmp(&saved,&before,sizeof(saved))) ++commits;
    tinyrt_frame_release(&frame);
    tinyrt_runtime_destroy(*rt); *rt=NULL; frame.count=0;last_frame_count=0;raster_bytes=0;
    next_clock_deadline=UINT64_MAX;
    clock_interval_value=TINYRT_DEFAULT_CLOCK_INTERVAL_MS;
    if (phase || result!=TINYRT_OK) emit(phase ? phase : "stop",result,error,milliseconds()-start);
    return result;
}
static int usage(void) {
    fprintf(stderr,"Usage: tinyrt-run app.wasm [--min-api-level level] [--pages pages] [--budget instructions] [--permissions mask] [--assets resources.bin] [--mic input.wav] [--https-response body.bin] [--locale en|zh|ja|ko]\n"
        "       [--peer-app id] [--peer-port 1024..65535] [--peer-off 1]\n"
        "stdin: advance <0..60000_ms> | capture | pointer <kind> <x> <y> | key 1 <0|1> | motion <ax_mg> <ay_mg> <az_mg>\n"
        "       mic_level <peak> <rms> <flags> | link <0..3> | text <source> <field> [UTF-8 hex]\n"
        "       gamepad <buttons> <lx> <ly> <rx> <ry> <lt> <rt> <connected 0|1>\n"
        "       time <uint32_ms> | tick <uint32_ms> | touch <x> <y> | stop | restart | reboot\n"
        "advance uses the guest clock interval and monotonic virtual time; capture does not run callbacks.\n"
        "KV is RAM-only. stop/restart/EOF stop normally; reboot forces teardown.\n"
        "Level 13 peers use UDP multicast " SIM_P2P_GROUP " on loopback; runners with the same\n"
        "--peer-app (default: Wasm file name) and port reach each other.\n");
    return 2;
}
int main(int argc, char **argv) {
    if (argc<2 || !strcmp(argv[1],"--help")) return usage();
    tinyrt_package_policy_t policy={1,15,2,100000,1};
    for (int i=2;i<argc;i+=2) {
        uint32_t value;
        if(i+1<argc && !strcmp(argv[i],"--https-response")) {
            FILE *body=fopen(argv[i+1],"rb");
            if(!body) return usage();
            sim_https_size=(uint32_t)fread(sim_https_body,1,sizeof(sim_https_body),body);
            int extra=fgetc(body);
            bool ok=extra==EOF && !ferror(body);
            fclose(body);
            if(!ok) return usage();
            sim_https_available=true;
            continue;
        }
        if(i+1<argc && !strcmp(argv[i],"--mic")) {
            if(!mic_replay_file(argv[i+1])) {
                fprintf(stderr,"Expected one valid 16000 Hz mono PCM16 WAV and valid capture metadata if present\n"); return 2;
            }
            continue;
        }
        if(i+1<argc && !strcmp(argv[i],"--locale")) {
            const char *locales[]={"en","zh","ja","ko"};
            for(value=0;value<sizeof(locales)/sizeof(locales[0]);++value)
                if(!strcmp(argv[i+1],locales[value])) break;
            if(value==sizeof(locales)/sizeof(locales[0])) return usage();
            sim_locale=value;
            continue;
        }
        if(i+1<argc && !strcmp(argv[i],"--peer-app")) {
            if(!argv[i+1][0] || strlen(argv[i+1])>32) return usage();
            sim_p2p_app=sim_fnv(2166136261u,argv[i+1],strlen(argv[i+1]));
            continue;
        }
        if(i+1<argc && !strcmp(argv[i],"--assets")) {
            FILE *asset=fopen(argv[i+1],"rb");
            if(!asset)return 2;
            resources=malloc(TINYRT_STORE_MAX_PACKAGE_SIZE+1);
            if(!resources){fclose(asset);return 2;}
            size_t n=fread(resources,1,TINYRT_STORE_MAX_PACKAGE_SIZE+1,asset);
            int bad=ferror(asset);fclose(asset);
            if(bad || n>TINYRT_STORE_MAX_PACKAGE_SIZE){free(resources);return 2;}
            resources_size=(uint32_t)n;continue;
        }
        if (i+1>=argc || !parse_u32(argv[i+1],&value)) return usage();
        if (!strcmp(argv[i],"--pages") && value>=1) policy.max_memory_pages=value;
        else if (!strcmp(argv[i],"--budget") && value>=1) policy.instruction_budget=value;
        else if (!strcmp(argv[i],"--min-api-level") && value>=1 && value<=TINYRT_HOST_API_LEVEL) policy.min_api_level=value;
        else if (!strcmp(argv[i],"--permissions") && value<=TINYRT_PERMISSION_ALL) policy.permissions=value;
        else if (!strcmp(argv[i],"--peer-port") && value>=1024 && value<=65535) sim_p2p_port=value;
        else if (!strcmp(argv[i],"--peer-off") && value==1) sim_p2p_disabled=true;
        else return usage();
    }
    tinyrt_limits_t limits=tinyrt_limits_for_level(policy.min_api_level);
    sim_audio_capacity=policy.min_api_level>=10 ? TINYRT_AUDIO_MAX_BYTES : 8000u;
    if (policy.max_memory_pages>limits.memory_pages || policy.instruction_budget>limits.instructions) return usage();
    if(!sim_p2p_app) {
        const char *base=argv[1];
        for(const char *p=argv[1];*p;++p) if(*p=='/' || *p=='\\') base=p+1;
        size_t n=strlen(base);
        if(n>5 && !strcmp(base+n-5,".wasm")) n-=5;
        sim_p2p_app=sim_fnv(2166136261u,base,n);
    }
#ifdef _WIN32
    WSADATA wsa;
    if(WSAStartup(MAKEWORD(2,2),&wsa)) sim_p2p_disabled=true;
#endif
    FILE *f=fopen(argv[1],"rb");
    if (!f) { fprintf(stderr,"Cannot open Wasm file\n"); return 2; }
    if (fseek(f,0,SEEK_END)) { fclose(f); return 2; }
    long length=ftell(f);
    if (length<8 || length>TINYRT_STORE_MAX_PACKAGE_SIZE || fseek(f,0,SEEK_SET)) { fclose(f); return 2; }
    unsigned char *bytes=malloc((size_t)length);
    if (!bytes) { fclose(f); return 2; }
    size_t count=fread(bytes,1,(size_t)length,f); int close_result=fclose(f);
    if (count!=(size_t)length || close_result) { free(bytes); return 2; }
    int exit_code=0;
    if (tinyrt_runtime_system_init()!=TINYRT_OK) { free(bytes); return 1; }
    tinyrt_runtime_host_t host={NULL,get_value,set_value,now,read_resource,play_audio,NULL,NULL,desktop_log,desktop_random,&sim_device,sim_blob_read,sim_blob_write};
    tinyrt_runtime_t *rt=NULL;
    tinyrt_status_t result=tinyrt_runtime_create(bytes,(uint32_t)length,&policy,&host,&rt);
    if (result!=TINYRT_OK) { emit("create",result,"Wasm load rejected",0); exit_code=1; goto done; }
    if (cycle(rt,"init",1,0,466,466,0)!=TINYRT_OK) { exit_code=1; goto done; }
    char line[1024];
    while (fgets(line,sizeof(line),stdin)) {
        if (!strchr(line,'\n') && !feof(stdin)) { exit_code=usage(); break; }
        char *op=strtok(line," \t\r\n");
        if (!op) continue;
        char *a=strtok(NULL," \t\r\n"), *b=strtok(NULL," \t\r\n"), *extra=strtok(NULL," \t\r\n");
        uint32_t x=0,y=0;
        /* No guest callbacks between orderly exit and the next launch. Keep
         * virtual time and captures available to preview scripts. */
        if(sim_exit_requested && !rt) {
            if(!strcmp(op,"restart") || !strcmp(op,"reboot")) sim_exit_requested=false;
            else if ((!strcmp(op,"advance") || !strcmp(op,"time")) && parse_u32(a,&x) && !b) {
                now_ms_value=x;continue;
            } else if(strcmp(op,"capture")) continue;
        }
        if(!strcmp(op,"link")) {
            int32_t state;
            if(!parse_range(a,0,3,&state) || b) {exit_code=usage();break;}
            if(!rt || !sim_link_state || state==sim_link_state) continue;
            sim_link_state=state;
            result=cycle(rt,op,0,15,state,0,0);
        } else if(!strcmp(op,"edit")) {
            /* edit <flags 0..7: 1 COMMIT 2 CANCEL 4 FOCUS_LOST> <caret -1..256> <hex value or -> */
            int32_t flags,caret;
            uint8_t value[TINYRT_FOCUS_TEXT_MAX];
            size_t hex=extra ? strlen(extra) : 0;
            bool keep=extra && !strcmp(extra,"-");
            if(!parse_range(a,0,7,&flags) || !parse_range(b,-1,(int32_t)TINYRT_FOCUS_TEXT_MAX,&caret) || !extra ||
               strtok(NULL," \t\r\n") || (!keep && (hex%2 || hex/2>sizeof(value)))) {exit_code=usage();break;}
            for(size_t i=0;!keep && i<hex/2;i++) {
                int hi=hex_digit(extra[2*i]),lo=hex_digit(extra[2*i+1]);
                if(hi<0 || lo<0) {exit_code=usage();break;}
                value[i]=(uint8_t)((hi<<4)|lo);
            }
            if(exit_code) break;
            if(!rt || !sim_focused || !(policy.permissions&TINYRT_PERMISSION_REMOTE_INPUT)) continue;
            if(!keep) {
                if(hex/2>sim_focus_max) continue;
                sim_value_len=(uint32_t)(hex/2);
                memcpy(sim_value,value,sim_value_len);
            }
            result=cycle(rt,op,0,TINYRT_EV_EDIT,caret,(int32_t)sim_value_len,1|(flags<<8));
        } else if(!strcmp(op,"text")) {
            int32_t source,field;
            if(!parse_range(a,0,1,&source) || !parse_range(b,0,3,&field) ||
               strtok(NULL," \t\r\n") || !decode_sim_text(extra)) {exit_code=usage();break;}
            if(rt && (policy.permissions&TINYRT_PERMISSION_REMOTE_INPUT) && (!source || sim_link_state==3))
                result=cycle(rt,op,0,14,field,(int32_t)sim_text_size,source);
            memset(sim_text,0,sizeof(sim_text));
            sim_text_size=0;
        } else if (!strcmp(op,"battery")) {
            char *volts=strtok(NULL," \t\r\n");
            if(!parse_range(a,0,100,&sim_battery[0]) || !parse_range(b,0,1,&sim_battery[1]) ||
               !parse_range(extra,0,1,&sim_battery[2]) || !parse_range(volts,0,6000,&sim_battery[3]) ||
               strtok(NULL," \t\r\n")) {exit_code=usage();break;}
            continue;
        } else if(!strcmp(op,"rtc")) {
            uint32_t epoch;
            if(!parse_u32(a,&epoch) || !parse_range(b,-840,840,&sim_utc_offset) ||
               !parse_range(extra,0,1,&sim_time_valid) || strtok(NULL," \t\r\n")) {exit_code=usage();break;}
            sim_epoch=(int64_t)epoch-now_ms_value/1000;
            if(rt && sim_time_valid && (tinyrt_runtime_input_events(rt)&(1u<<12))) result=cycle(rt,"minute",0,12,0,0,0);
        } else if(!strcmp(op,"mic_level")) {
            int32_t peak,rms,flags;
            if(!parse_range(a,0,32767,&peak) || !parse_range(b,0,32767,&rms) ||
               !parse_range(extra,0,65535,&flags) || strtok(NULL," \t\r\n")) {exit_code=usage();break;}
            if(rt && (tinyrt_runtime_input_events(rt)&(1u<<TINYRT_EV_MIC_LEVEL)))
                result=cycle(rt,op,0,TINYRT_EV_MIC_LEVEL,peak,rms,flags);
        } else if(!strcmp(op,"gyro") || !strcmp(op,"gesture")) {
            bool gyro=!strcmp(op,"gyro");
            int32_t gx,gy,gz;
            if(!parse_range(a,gyro?-20480:1,gyro?20480:5,&gx) ||
               !parse_range(b,-20480,20480,&gy) || !parse_range(extra,-20480,20480,&gz) ||
               strtok(NULL," \t\r\n")) {exit_code=usage();break;}
            if(gyro){sim_imu[3]=gx;sim_imu[4]=gy;sim_imu[5]=gz;sim_imu[6]=(int32_t)now_ms_value;}
            int32_t kind=gyro?10:11;
            if(rt && (tinyrt_runtime_input_events(rt)&(1u<<kind))) result=cycle(rt,op,0,kind,gx,gy,gz);
        } else if (!strcmp(op,"capture") && !a) {
            uint32_t count_before=frame.count;frame.count=last_frame_count;
            capture_pixels=true;emit("capture",TINYRT_OK,"",0);capture_pixels=false;frame.count=count_before;
            continue;
        } else if (!strcmp(op,"advance") && parse_u32(a,&x) && !b && rt && x<=60000 && x>=now_ms_value) {
            /* Match svc_apps event_owner: automatic delivery respects the
             * manifest. Explicit tick remains a strict runtime diagnostic. */
            int64_t previous_minute=(sim_epoch+now_ms_value/1000)/60;
            while (!sim_exit_requested && (policy.permissions&TINYRT_PERMISSION_CLOCK) && next_clock_deadline<=x) {
                result=advance_mic(rt,(uint32_t)next_clock_deadline);
                if(result!=TINYRT_OK) break;
                result=cycle(rt,"tick",0,2,0,0,(int32_t)now_ms_value);
                if (result!=TINYRT_OK) break;
            }
            if(result==TINYRT_OK) result=advance_mic(rt,x);
            if(result==TINYRT_OK) {
                if(sim_time_valid && (sim_epoch+x/1000)/60!=previous_minute &&
                   (tinyrt_runtime_input_events(rt)&(1u<<12))) result=cycle(rt,"minute",0,12,0,0,0);
            }
        } else if (!strcmp(op,"time") && parse_u32(a,&x) && !b) {
            if(mic_replay_advance(x,NULL)<0) {exit_code=1;break;}
            now_ms_value=x;
            /* Raw time is an explicit clock warp; do not later run old deadlines. */
            next_clock_deadline=rt ? (uint64_t)x+clock_interval_value : UINT64_MAX;
            continue;
        } else if (!strcmp(op,"pointer") && parse_u32(a,&x) && parse_u32(b,&y) && extra) {
            uint32_t py;char *tail=strtok(NULL," \t\r\n");
            if(x<1 || x>5 || x==2 || y>=466 || !parse_u32(extra,&py) || py>=466 || tail){exit_code=usage();break;}
            if(rt && (!(policy.permissions&TINYRT_PERMISSION_INPUT) ||
                      (x>=3 && !(tinyrt_runtime_input_events(rt)&(1u<<x))))) continue;
            result=cycle(rt,"pointer",0,(int32_t)x,(int32_t)y,(int32_t)py,0);
        } else if (!strcmp(op,"key") && parse_u32(a,&x) && parse_u32(b,&y) && !extra && x==1 && y<=1) {
            if(rt && (!(policy.permissions&TINYRT_PERMISSION_INPUT) ||
                      !(tinyrt_runtime_input_events(rt)&(1u<<6)))) continue;
            result=cycle(rt,"key",0,6,(int32_t)x,(int32_t)y,0);
        } else if (!strcmp(op,"motion")) {
            int32_t ax,ay,az;
            if (!parse_mg(a,&ax) || !parse_mg(b,&ay) || !parse_mg(extra,&az) || strtok(NULL," \t\r\n")) { exit_code=usage();break; }
            sim_imu[0]=ax;sim_imu[1]=ay;sim_imu[2]=az;sim_imu[6]=(int32_t)now_ms_value;
            if(rt && !(tinyrt_runtime_input_events(rt)&128u)) continue;
            result=cycle(rt,"motion",0,7,ax,ay,az);
        } else if (!strcmp(op,"gamepad")) {
            /* gamepad <buttons> <lx> <ly> <rx> <ry> <lt> <rt> <connected>，与宿主打包方式相同。 */
            int32_t v[7];uint32_t buttons;char *rest[5]={b,extra,NULL,NULL,NULL};
            for(unsigned i=2;i<5;i++)rest[i]=strtok(NULL," \t\r\n");
            int ok=parse_u32(a,&buttons) && !(buttons&0x00FF0000u);
            for(unsigned i=0;ok && i<7;i++) {
                char *token=i<5?rest[i]:strtok(NULL," \t\r\n");
                ok=parse_range(token,i<4?-127:0,i<4?127:(i<6?255:1),&v[i]);
            }
            if (!ok || strtok(NULL," \t\r\n")) { exit_code=usage();break; }
            if (rt && (!(policy.permissions&TINYRT_PERMISSION_INPUT) || !(tinyrt_runtime_input_events(rt)&256u))) continue;
            int32_t sticks=(int32_t)((uint32_t)(uint8_t)v[0]|(uint32_t)(uint8_t)v[1]<<8|(uint32_t)(uint8_t)v[2]<<16|(uint32_t)(uint8_t)v[3]<<24);
            result=cycle(rt,"gamepad",0,8,(int32_t)buttons,sticks,v[4]|v[5]<<8|v[6]<<16);
        } else if (!strcmp(op,"tick") && parse_u32(a,&x) && !b) {
            result=advance_mic(rt,x);
            if(result!=TINYRT_OK) {exit_code=1;break;}
            int32_t signed_now; memcpy(&signed_now,&x,sizeof(x));
            result=cycle(rt,"tick",0,2,0,0,signed_now);
        } else if (!strcmp(op,"touch") && parse_u32(a,&x) && parse_u32(b,&y) && !extra && x<466 && y<466) {
            result=cycle(rt,"touch",0,1,(int32_t)x,(int32_t)y,0);
        } else if ((!strcmp(op,"restart") || !strcmp(op,"reboot")) && !a) {
            if (!strcmp(op,"reboot")) {
                now_ms_value=0; tinyrt_frame_release(&frame);tinyrt_runtime_destroy(rt); rt=NULL;
                frame.count=0;last_frame_count=0;next_clock_deadline=UINT64_MAX;
            } else if (stop_instance(&rt,NULL)!=TINYRT_OK) { exit_code=1; break; }
            result=tinyrt_runtime_create(bytes,(uint32_t)length,&policy,&host,&rt);
            if (result==TINYRT_OK) result=cycle(rt,op,1,0,466,466,0);
            else emit("create",result,"Wasm reload rejected",0);
        } else if (!strcmp(op,"stop") && !a) {
            result=stop_instance(&rt,"stop");
        } else { exit_code=usage(); break; }
        if (result==TINYRT_OK && sim_exit_requested && rt) result=stop_instance(&rt,"stop");
        if (result!=TINYRT_OK) { exit_code=1; break; }
    }
    if (ferror(stdin)) exit_code=2;
done:
    if (!exit_code && rt && stop_instance(&rt,NULL)!=TINYRT_OK) exit_code=1;
    tinyrt_runtime_destroy(rt); tinyrt_runtime_system_shutdown(); mic_replay_shutdown(); free(bytes);free(resources);
    sim_p2p_shutdown();
#ifdef _WIN32
    WSACleanup();
#endif
    if (tinyrt_runtime_memory_used()) exit_code=1;
    emit("shutdown",TINYRT_OK,"",0);
    return exit_code;
}
