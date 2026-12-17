/* CDCEMU2000 UART/2: bounded line protocol, confirmed AVRCP telemetry. */
#include "sink_avrcp.h"
#include "sink_uart_control.h"
#include "sink_private_data.h"
#include "sink_events.h"
#include "sink_devicemanager.h"
#include "sink_slc.h"
#include "sink_a2dp.h"
#include "sink_statemanager.h"
#include "sink_avrcp_browsing.h"
#include <stdlib.h>
#include <stream.h>
#include <source.h>
#include <sink.h>
#include <message.h>
#include <string.h>

#define UART_LINE_MAX 63
#define UART_RETRY 1
#define UART_UNKNOWN 0xffffffffUL
#define UART_PEER_UNKNOWN 0xffff
#define META_FIELDS 3
#define META_LIMIT 96
#define META_CHUNK 24
#define EVT_LINK 1
#define EVT_STATUS 2
#define EVT_TIME 4
#define EVT_TRACK 8
#define EVT_META 16

typedef struct {
    uint16 charset, original, stored;
    bool present;
    uint8 text[META_LIMIT];
} MetaField;
typedef struct {
    bool connected, track_seen;
    uint16 status, events;
    uint32 position, duration, track_hi, track_lo;
    bool want_meta, want_status, busy, stale, started, bad, truncated;
    uint16 header_used, remaining, attrs_left, field;
    uint8 header[8];
    MetaField meta[META_FIELDS];
    uint16 result, emit_field, emit_offset;
} Peer;

static TaskData uart_task;
static Sink uart_sink;
static Source uart_source;
static char line[UART_LINE_MAX+1], tx[180];
static uint16 used, tx_len, tx_sent, tx_claim, tx_offset;
static bool invalid_line;
static Peer peer[MAX_AVRCP_CONNECTIONS];

#define UART_SEEK_TIMEOUT 2
#define UART_POLL 3
#define UART_BROWSE_TIMEOUT 4
#define BROWSE_ROWS 5
#define BROWSE_NAME 48
#define CFM_QUEUE 8
typedef struct { uint16 index,kind,status,tag; bool tagged; } PeerCfm;
typedef struct { uint16 type,charset,name_len,original; uint32 hi,lo; uint8 name[BROWSE_NAME]; } BrowseRow;
static PeerCfm cfms[CFM_QUEUE];
static uint16 cfm_read,cfm_count,cfm_dropped;
static bool name_wait,name_emit;
static bdaddr name_address;
static uint16 name_status,name_len;
static uint8 name_data[32];
static bool browse_busy,browse_emit,active_emit,state_emit;
static uint16 browse_index,browse_count,browse_row,browse_status;
static BrowseRow browse_rows[BROWSE_ROWS];
static uint16 last_active=0xffff,last_state=0xffff,seek_mode,seek_index;
static uint16 call_primary=0xffff,call_secondary=0xffff;
static bool call_emit;
static bool current_tagged,seek_tagged;
static uint16 current_tag,seek_tag;


static void retry(void)
{
    if (uart_sink && uart_source)
    {
        MessageCancelAll(&uart_task, UART_RETRY);
        MessageSendLater(&uart_task, UART_RETRY, NULL, 20);
    }
}
static void reply(const char *s)
{
    tx_len = strlen(s); tx_sent = 0;
    if (tx_len >= sizeof(tx)) tx_len = 0;
    else memcpy(tx,s,tx_len);
}
static void appendChar(char c)
{
    if (tx_len < sizeof(tx)) tx[tx_len++] = c;
}
static void appendText(const char *s)
{
    while (*s) appendChar(*s++);
}
static void appendNum(uint32 n)
{
    char digits[10];
    uint16 i=0;
    if (n == UART_UNKNOWN) { appendChar('?'); return; }
    do { digits[i++]='0'+(n%10); n/=10; } while(n && i<sizeof(digits));
    while(i) appendChar(digits[--i]);
}
static void endLine(void) { appendText("\r\n"); }
static void eventPrefix(const char *s,uint16 index)
{
    reply("EVT "); appendText(s); appendChar(' '); appendNum(index);
}
static bool flushReply(void)
{
    uint16 n;
    uint8 *dest;
    if (tx_sent >= tx_len) { tx_len=tx_sent=0; return TRUE; }
    if (!tx_claim)
    {
        n=SinkSlack(uart_sink);
        if (!n) return FALSE;
        if (n>tx_len-tx_sent) n=tx_len-tx_sent;
        if (n>32) n=32;
        tx_offset=SinkClaim(uart_sink,n);
        if(tx_offset==0xffff) return FALSE;
        tx_claim=n;
    }
    dest=SinkMap(uart_sink);
    if(!dest) return FALSE;
    memcpy(dest+tx_offset,tx+tx_sent,tx_claim);
    if(!SinkFlush(uart_sink,tx_claim)) return FALSE;
    tx_sent+=tx_claim; tx_claim=0;
    if(tx_sent==tx_len) { tx_len=tx_sent=0; return TRUE; }
    return FALSE;
}
static const char *statusName(uint16 s)
{
    switch(s) {
        case 0:return "STOPPED"; case 1:return "PLAYING"; case 2:return "PAUSED";
        case 3:return "FWD_SEEK"; case 4:return "REV_SEEK"; case 255:return "ERROR";
        default:return "UNKNOWN";
    }
}
void sinkUartPeerStatus(uint16 index,uint16 status)
{
    if(index>=MAX_AVRCP_CONNECTIONS) return;
    {
        peer[index].status=status; peer[index].events|=EVT_STATUS; retry();
    }
}
void sinkUartPeerTime(uint16 index,uint32 position,uint32 duration,bool has_duration)
{
    Peer *p;
    if(index>=MAX_AVRCP_CONNECTIONS) return;
    p=&peer[index]; p->position=position;
    if(has_duration) p->duration=duration;
    p->events|=EVT_TIME; retry();
}
void sinkUartPeerReset(uint16 index)
{
    bool was_connected;
    if(index>=MAX_AVRCP_CONNECTIONS) return;
    was_connected=peer[index].connected;
    memset(&peer[index],0,sizeof(Peer));
    peer[index].status=UART_PEER_UNKNOWN;
    peer[index].position=peer[index].duration=UART_UNKNOWN;
    if(was_connected) { peer[index].events=EVT_LINK; retry(); }
}
void sinkUartPeerConnected(uint16 index)
{
    if(index>=MAX_AVRCP_CONNECTIONS) return;
    sinkUartPeerReset(index);
    peer[index].connected=TRUE; peer[index].events=EVT_LINK; retry();
}
void sinkUartPeerReady(uint16 index)
{
    if(index>=MAX_AVRCP_CONNECTIONS || !peer[index].connected) return;
    peer[index].want_status=TRUE;
    if(!peer[index].track_seen || peer[index].track_hi!=UART_UNKNOWN || peer[index].track_lo!=UART_UNKNOWN)
        peer[index].want_meta=TRUE;
    retry();
}
void sinkUartPeerTrack(uint16 index,uint32 hi,uint32 lo,bool changed)
{
    Peer *p;
    if(index>=MAX_AVRCP_CONNECTIONS) return;
    p=&peer[index];
    if(!changed && p->track_seen && p->track_hi==hi && p->track_lo==lo) return;
    p->track_seen=TRUE; p->track_hi=hi; p->track_lo=lo;
    p->position=p->duration=UART_UNKNOWN;
    p->events=(p->events&~EVT_META)|EVT_TRACK|EVT_TIME;
    p->result=0;
    p->want_meta=(hi!=UART_UNKNOWN || lo!=UART_UNKNOWN);
    p->want_status=TRUE;
    if(p->busy) p->stale=TRUE;
    retry();
}
static void clearMetadata(Peer *p)
{
    memset(p->meta,0,sizeof(p->meta)); p->header_used=0; p->remaining=0;
    p->attrs_left=0; p->field=META_FIELDS; p->started=FALSE;
    p->bad=FALSE; p->truncated=FALSE; p->stale=FALSE;
}
static bool startMeta(uint16 index)
{
    Peer *p=&peer[index];
    if(p->busy) return FALSE;
    if(!sinkAvrcpUartRequestMetadata(index)) return FALSE;
    clearMetadata(p); p->result=0; p->busy=TRUE; p->events&=~EVT_META; return TRUE;
}
static void finishMeta(Peer *p,uint16 result)
{
    p->busy=FALSE; p->started=FALSE;
    if(!p->stale) {
        p->result=result; p->emit_field=0; p->emit_offset=0;
        p->events|=EVT_META;
    }
    p->stale=FALSE; retry();
}
void sinkUartPeerMetaFail(uint16 index)
{
    if(index<MAX_AVRCP_CONNECTIONS && peer[index].busy)
        finishMeta(&peer[index],3);
}
void sinkUartPeerMetaPacket(uint16 index,uint16 packet,uint16 count,const uint8 *data,uint16 size)
{
    Peer *p;
    uint16 i;
    if(index>=MAX_AVRCP_CONNECTIONS) return;
    p=&peer[index]; if(!p->busy) return;
    if(packet==0 || packet==1) {
        if(p->started) p->bad=TRUE;
        else { p->started=TRUE; p->attrs_left=count; }
    } else if((packet!=2 && packet!=3) || !p->started) p->bad=TRUE;
    if(size && !data) p->bad=TRUE;
    for(i=0;i<size && !p->bad;i++) {
        uint8 c=data[i];
        if(!p->attrs_left) { p->bad=TRUE; break; }
        if(!p->remaining) {
            p->header[p->header_used++]=c;
            if(p->header_used==8) {
                uint32 aid=((uint32)p->header[0]<<24)|((uint32)p->header[1]<<16)|
                           ((uint32)p->header[2]<<8)|p->header[3];
                p->remaining=((uint16)p->header[6]<<8)|p->header[7];
                p->field=META_FIELDS; p->header_used=0;
                if(aid>=1 && aid<=META_FIELDS) {
                    MetaField *m=&p->meta[(uint16)aid-1];
                    p->field=(uint16)aid-1; m->present=TRUE;
                    m->charset=((uint16)p->header[4]<<8)|p->header[5];
                    m->original=p->remaining; m->stored=0;
                    if(m->original>META_LIMIT) p->truncated=TRUE;
                }
                if(!p->remaining) p->attrs_left--;
            }
        } else {
            if(p->field<META_FIELDS) {
                MetaField *m=&p->meta[p->field];
                if(m->stored<META_LIMIT) m->text[m->stored++]=c;
            }
            if(!--p->remaining) p->attrs_left--;
        }
    }
    if(packet==0 || packet==3) {
        if(p->bad || p->attrs_left || p->remaining || p->header_used) finishMeta(p,3);
        else finishMeta(p,p->truncated?2:1);
    }
}
static void serviceRequests(void)
{
    uint16 i;
    for(i=0;i<MAX_AVRCP_CONNECTIONS;i++) {
        Peer *p=&peer[i];
        if(!p->connected) continue;
        if(p->want_status) { p->want_status=FALSE; sinkAvrcpUartQueryPlayStatus(i); }
        if(p->want_meta && !p->busy) {
            p->want_meta=FALSE;
            if(!startMeta(i)) { p->result=3; p->emit_field=META_FIELDS; p->events|=EVT_META; }
        }
    }
}
static bool nextMetadataEvent(uint16 index)
{
    static const char hex[]="0123456789ABCDEF";
    Peer *p=&peer[index];
    uint16 n,j;
    MetaField *m;
    if(p->result==3) p->emit_field=META_FIELDS;
    while(p->emit_field<META_FIELDS && !p->meta[p->emit_field].present)
        p->emit_field++;
    if(p->emit_field>=META_FIELDS) {
        eventPrefix("META_END",index); appendChar(' ');
        appendText(p->result==1?"OK":(p->result==2?"TRUNCATED":"ERROR"));
        endLine(); p->events&=~EVT_META; return TRUE;
    }
    m=&p->meta[p->emit_field]; n=m->stored-p->emit_offset;
    if(n>META_CHUNK) n=META_CHUNK;
    eventPrefix("META",index);
    appendChar(' '); appendNum(p->emit_field+1);
    appendChar(' '); appendNum(m->charset);
    appendChar(' '); appendNum(p->emit_offset);
    appendChar(' '); appendNum(m->original);
    appendChar(' ');
    if(!n) appendChar('-');
    for(j=0;j<n;j++) {
        uint8 c=m->text[p->emit_offset+j];
        appendChar(hex[(c>>4)&15]); appendChar(hex[c&15]);
    }
    endLine(); p->emit_offset+=n;
    if(p->emit_offset>=m->stored) { p->emit_offset=0; p->emit_field++; }
    return TRUE;
}
static bool nextEvent(void)
{
    uint16 i;
    for(i=0;i<MAX_AVRCP_CONNECTIONS;i++) {
        Peer *p=&peer[i];
        if(p->events&EVT_LINK) {
            p->events&=~EVT_LINK; eventPrefix("LINK",i); appendText(p->connected?" UP":" DOWN"); endLine(); return TRUE;
        }
        if(p->events&EVT_TRACK) {
            p->events&=~EVT_TRACK; eventPrefix("TRACK",i);
            appendText((p->track_hi==UART_UNKNOWN && p->track_lo==UART_UNKNOWN)?" NONE":" CHANGED"); endLine(); return TRUE;
        }
        if(p->events&EVT_STATUS) {
            p->events&=~EVT_STATUS; eventPrefix("STATUS",i); appendChar(' '); appendText(statusName(p->status)); endLine(); return TRUE;
        }
        if(p->events&EVT_TIME) {
            p->events&=~EVT_TIME; eventPrefix("TIME",i); appendChar(' '); appendNum(p->position);
            appendChar(' '); appendNum(p->duration); endLine(); return TRUE;
        }
        if(p->events&EVT_META) return nextMetadataEvent(i);
    }
    return FALSE;
}

static void appendHex(uint32 v,uint16 n)
{
    static const char h[]="0123456789ABCDEF";
    while(n) { --n; appendChar(h[(v>>(n*4))&15]); }
}
static void appendMac(const bdaddr *a)
{
    appendHex(a->nap,4); appendHex(a->uap,2); appendHex(a->lap,6);
}
static bool parseNum(const char *s,uint16 *n)
{
    uint32 v=0;
    if(!*s) return FALSE;
    while(*s) {
        if(*s<'0'||*s>'9') return FALSE;
        v=v*10+(*s++-'0'); if(v>65535) return FALSE;
    }
    *n=(uint16)v; return TRUE;
}
static bool parseUid(const char *s,avrcp_browse_uid *uid)
{
    uint16 i; uint32 n=0;
    if(strlen(s)!=16) return FALSE;
    for(i=0;i<16;i++) {
        char c=s[i]; uint16 d;
        if(c>='0'&&c<='9') d=c-'0';
        else if(c>='A'&&c<='F') d=c-'A'+10;
        else if(c>='a'&&c<='f') d=c-'a'+10;
        else return FALSE;
        n=(n<<4)|d;
        if(i==7) { uid->msb=n; n=0; }
    }
    uid->lsb=n; return TRUE;
}
static uint16 read16(const uint8 *d) { return ((uint16)d[0]<<8)|d[1]; }
static uint32 read32(const uint8 *d) { return ((uint32)d[0]<<24)|((uint32)d[1]<<16)|((uint32)d[2]<<8)|d[3]; }
bool sinkUartGetCurrentTag(uint16 *tag)
{
    *tag=current_tag; return current_tagged;
}
void sinkUartPeerAck(uint16 index,uint16 tag,uint16 control,uint16 status)
{
    uint16 slot;
    if(cfm_count==CFM_QUEUE) { if(cfm_dropped!=0xffff) cfm_dropped++; retry(); return; }
    slot=(cfm_read+cfm_count)%CFM_QUEUE;
    cfms[slot].index=index; cfms[slot].kind=control; cfms[slot].status=status;
    cfms[slot].tag=tag; cfms[slot].tagged=TRUE; cfm_count++; retry();
}
void sinkUartPeerCfm(uint16 index,uint16 kind,uint16 status)
{
    uint16 slot;
    if(cfm_count==CFM_QUEUE) { if(cfm_dropped!=0xffff) cfm_dropped++; retry(); return; }
    slot=(cfm_read+cfm_count)%CFM_QUEUE;
    cfms[slot].index=index; cfms[slot].kind=kind; cfms[slot].status=status; cfms[slot].tagged=FALSE;
    cfm_count++; retry();
}
void sinkUartActiveChanged(uint16 index)
{
    last_active=index; active_emit=TRUE; retry();
}
void sinkUartBrowsePacket(uint16 index,uint16 status,const uint8 *data,uint16 size)
{
    uint16 off=0;
    if(!browse_busy||index!=browse_index) return;
    browse_busy=FALSE; MessageCancelAll(&uart_task,UART_BROWSE_TIMEOUT);
    browse_status=status; browse_count=0; browse_row=0;
    if(status==avrcp_success) {
        while(off<size && browse_count<BROWSE_ROWS) {
            uint16 type,len,hdr,n;
            const uint8 *d;
            BrowseRow *r;
            if(!data || size-off<3) { browse_status=0xffff; break; }
            type=data[off]; len=read16(data+off+1); off+=3;
            if(len>size-off) { browse_status=0xffff; break; }
            d=data+off; off+=len;
            if(type==1) hdr=28;
            else if(type==2) hdr=14;
            else if(type==3) hdr=13;
            else continue;
            if(len<hdr) { browse_status=0xffff; break; }
            r=&browse_rows[browse_count]; memset(r,0,sizeof(*r)); r->type=type;
            if(type==1) { r->lo=read16(d); r->charset=read16(d+24); n=read16(d+26); }
            else {
                r->hi=read32(d); r->lo=read32(d+4);
                if(type==2) { r->charset=read16(d+10); n=read16(d+12); }
                else { r->charset=read16(d+9); n=read16(d+11); }
            }
            if(n>len-hdr) { browse_status=0xffff; break; }
            r->original=n; r->name_len=n>BROWSE_NAME?BROWSE_NAME:n;
            memcpy(r->name,d+hdr,r->name_len); browse_count++;
        }
    }
    browse_emit=TRUE; retry();
}
static bool nextExtraEvent(void)
{
    uint16 i;
    if(cfm_dropped) { reply("EVT CFM_DROPPED "); appendNum(cfm_dropped); endLine(); cfm_dropped=0; return TRUE; }
    if(cfm_count) {
        PeerCfm *c=&cfms[cfm_read]; eventPrefix(c->tagged?"ACK":"CFM",c->index);
        if(c->tagged) { appendChar(' '); appendNum(c->tag); }
        appendChar(' '); appendNum(c->kind); appendChar(' '); appendNum(c->status); endLine();
        cfm_read=(cfm_read+1)%CFM_QUEUE; cfm_count--; return TRUE;
    }
    if(active_emit) { reply("EVT ACTIVE "); appendNum(last_active); endLine(); active_emit=FALSE; return TRUE; }
    if(state_emit) { reply("EVT STATE "); appendNum(last_state); endLine(); state_emit=FALSE; return TRUE; }
    if(call_emit) { reply("EVT CALLSTATE "); appendNum(call_primary); appendChar(' '); appendNum(call_secondary); endLine(); call_emit=FALSE; return TRUE; }
    if(name_emit) {
        reply("EVT NAME "); appendMac(&name_address); appendChar(' '); appendNum(name_status); appendChar(' ');
        if(!name_len) appendChar('-');
        for(i=0;i<name_len;i++) appendHex(name_data[i],2);
        endLine(); name_emit=FALSE; return TRUE;
    }
    if(browse_emit) {
        if(browse_row<browse_count) {
            BrowseRow *r=&browse_rows[browse_row++];
            eventPrefix("BITEM",browse_index); appendChar(' '); appendNum(r->type); appendChar(' ');
            appendHex(r->hi,8); appendHex(r->lo,8); appendChar(' '); appendNum(r->charset);
            appendChar(' '); appendNum(r->original); appendChar(' ');
            if(!r->name_len) appendChar('-');
            for(i=0;i<r->name_len;i++) appendHex(r->name[i],2);
            endLine(); return TRUE;
        }
        eventPrefix("BEND",browse_index); appendChar(' '); appendNum(browse_status); endLine();
        browse_emit=FALSE; return TRUE;
    }
    return FALSE;
}
static bool connectedTo(const bdaddr *addr)
{
    uint16 idx; hfp_link_priority h;
    return sinkAvrcpGetIndexFromBdaddr(addr,&idx,TRUE) ||
           getA2dpIndexFromBdaddr(addr,&idx) || slcGetLinkFromBdAddress(addr,&h);
}
static void userEvent(MessageId id)
{
    MessageSend(sinkGetMainTask(),id,NULL);
    reply("OK DISPATCHED\r\n");
}
static bool stopSeek(void)
{
    MessageCancelAll(&uart_task,UART_SEEK_TIMEOUT);
    if(seek_mode && sinkAvrcpIsConnected(seek_index)) {
        bool saved_tagged=current_tagged, ok;
        uint16 saved_tag=current_tag;
        current_tagged=seek_tagged; current_tag=seek_tag;
        ok=sinkAvrcpUartReleaseSeek(seek_index,seek_mode==1);
        current_tagged=saved_tagged; current_tag=saved_tag;
        if(!ok) { MessageSendLater(&uart_task,UART_SEEK_TIMEOUT,NULL,50); return FALSE; }
    }
    seek_mode=0; return TRUE;
}
static uint16 queryCall(hfp_link_priority link)
{
    hfp_call_state state;
    if(HfpLinkGetCallState(link,&state)) return (uint16)state;
    return 0xffff;
}
static void updateCalls(void)
{
    uint16 a=queryCall(hfp_primary_link), b=queryCall(hfp_secondary_link);
    if(a!=call_primary || b!=call_secondary) {
        call_primary=a; call_secondary=b; call_emit=TRUE;
    }
}
static bool incomingCall(uint16 state)
{
    return state==hfp_call_state_incoming || state==hfp_call_state_incoming_held || state==hfp_call_state_twc_incoming;
}
static bool executeExtra(const char *cmd)
{
    uint16 n,index,i; bool ok=FALSE;
    sink_attributes attr; typed_bdaddr addr;
    if(!strcmp(cmd,"VERSION")) { reply("VERSION UART/3\r\n"); return TRUE; }
    if(!strcmp(cmd,"CAPS")) { reply("CAPS PLAYBACK META TIME MULTIPOINT PDL NAME PAIR VOLUME SEEK SETTINGS HFP BROWSE TAGS SNAPSHOT\r\n"); return TRUE; }
    if(!strcmp(cmd,"PAIR ON")) { userEvent(EventUsrEnterPairing); return TRUE; }
    if(!strcmp(cmd,"PAIR OFF")) { userEvent(EventUsrCancelPairing); return TRUE; }
    if(!strcmp(cmd,"RECONNECT")) { userEvent(EventUsrEstablishSLC); return TRUE; }
    if(!strcmp(cmd,"VOL UP")) { userEvent(EventUsrMainOutVolumeUp); return TRUE; }
    if(!strcmp(cmd,"VOL DOWN")) { userEvent(EventUsrMainOutVolumeDown); return TRUE; }
    if(!strcmp(cmd,"VOL?")) {
        reply("VOL "); appendNum(sinkVolumeGetCurrentVolumeAsScaledPercentage()/VOLUME_PERCENTAGE_SCALING_FACTOR); endLine(); return TRUE;
    }
    if(!strncmp(cmd,"VOL ",4)) {
        if(!parseNum(cmd+4,&n)||n>100) reply("ERR RANGE\r\n");
        else { sinkVolumeSetCurrentVolumeAsScaledPercentage((scaled_volume_percentage_t)(n*VOLUME_PERCENTAGE_SCALING_FACTOR)); reply("OK DISPATCHED\r\n"); }
        return TRUE;
    }
    if(!strcmp(cmd,"MUTE ON")) { userEvent(EventUsrMainOutMuteOn); return TRUE; }
    if(!strcmp(cmd,"MUTE OFF")) { userEvent(EventUsrMainOutMuteOff); return TRUE; }
    if(!strcmp(cmd,"MUTE?")) { reply(VolumeAllOutputsMuted()?"MUTE ALL ON\r\n":"MUTE ALL OFF\r\n"); return TRUE; }
    if(!strncmp(cmd,"CALL ",5)) {
        updateCalls();
        if(!strcmp(cmd,"CALL STATE")) { reply("CALLSTATE "); appendNum(call_primary); appendChar(' '); appendNum(call_secondary); endLine(); }
        else if(!strcmp(cmd,"CALL ANSWER") || !strcmp(cmd,"CALL REJECT")) {
            if(!incomingCall(call_primary) && !incomingCall(call_secondary)) reply("ERR NO_INCOMING_CALL\r\n");
            else userEvent(!strcmp(cmd,"CALL ANSWER")?EventUsrAnswer:EventUsrReject);
        } else if(!strcmp(cmd,"CALL END")) {
            if((call_primary==0xffff||call_primary==hfp_call_state_idle) && (call_secondary==0xffff||call_secondary==hfp_call_state_idle)) reply("ERR NO_CALL\r\n");
            else userEvent(EventUsrCancelEnd);
        } else reply("ERR UNKNOWN_COMMAND\r\n");
        return TRUE;
    }
    if(!strcmp(cmd,"SNAPSHOT")) {
        for(i=0;i<MAX_AVRCP_CONNECTIONS;i++) {
            peer[i].events|=EVT_LINK|EVT_STATUS|EVT_TIME;
            if(peer[i].track_seen) peer[i].events|=EVT_TRACK;
            if(peer[i].result && !peer[i].busy && !peer[i].stale) {
                peer[i].emit_field=peer[i].emit_offset=0; peer[i].events|=EVT_META;
            }
        }
        active_emit=state_emit=call_emit=TRUE; updateCalls(); reply("OK SNAPSHOT\r\n"); return TRUE;
    }
    if(!strncmp(cmd,"PDL ",4)||!strncmp(cmd,"NAME ",5)||!strncmp(cmd,"CONNECT ",8)||!strncmp(cmd,"DISCONNECT ",11)||!strncmp(cmd,"REMOVE ",7)) {
        const char *arg=strchr(cmd,' ')+1;
        if(!parseNum(arg,&n)||n>31) { reply("ERR RANGE\r\n"); return TRUE; }
        if(!deviceManagerGetIndexedAttributes(n,&attr,&addr)) {
            if(!strncmp(cmd,"PDL ",4)) { reply("PDL END "); appendNum(n); endLine(); }
            else reply("ERR NO_DEVICE\r\n"); return TRUE;
        }
        if(!strncmp(cmd,"PDL ",4)) {
            reply("PDL "); appendNum(n); appendChar(' '); appendMac(&addr.addr);
            appendChar(' '); appendNum(attr.profiles); appendChar(' '); appendNum(connectedTo(&addr.addr)?1:0); endLine();
        } else if(!strncmp(cmd,"NAME ",5)) {
            if(name_wait||name_emit) reply("ERR NAME_BUSY\r\n");
            else { name_wait=TRUE; name_address=addr.addr; ConnectionReadRemoteName(&uart_task,&name_address); reply("OK REQUESTED\r\n"); }
        } else if(!strncmp(cmd,"CONNECT ",8)) {
            sink_link_type types=(sink_link_type)(attr.profiles&(sink_hfp|sink_a2dp));
            if(!types) reply("ERR NO_AUDIO_PROFILE\r\n");
            else { slcConnectDevice(&addr.addr,types); reply("OK DISPATCHED\r\n"); }
        } else if(!strncmp(cmd,"DISCONNECT ",11)) {
            deviceManagerDisconnectAG(&addr.addr); reply("OK DISPATCHED\r\n");
        } else {
            if(connectedTo(&addr.addr)) reply("ERR DISCONNECT_FIRST\r\n");
            else { ConnectionSmDeleteAuthDeviceReq(addr.type,&addr.addr); reply("OK DISPATCHED\r\n"); }
        }
        return TRUE;
    }
    if(!strncmp(cmd,"LINK ",5)) {
        bdaddr a;
        if(!parseNum(cmd+5,&n)||n>=MAX_AVRCP_CONNECTIONS) reply("ERR RANGE\r\n");
        else if(!avrcpAvrcpIsEnabled()||!sinkAvrcpIsInitialised()||!sinkAvrcpUartGetAddress(n,&a)) reply("ERR NO_LINK\r\n");
        else { reply("LINK "); appendNum(n); appendChar(' '); appendMac(&a); endLine(); }
        return TRUE;
    }
    if(!strncmp(cmd,"SELECT ",7)) {
        if(!parseNum(cmd+7,&n)||n>=MAX_AVRCP_CONNECTIONS) reply("ERR RANGE\r\n");
        else if(!avrcpAvrcpIsEnabled()||!sinkAvrcpIsInitialised()||!sinkAvrcpIsConnected(n)) reply("ERR NO_LINK\r\n");
        else if(!stopSeek()) reply("ERR AVRCP_BUSY\r\n");
        else { sinkAvrcpSetActiveConnection((uint8)n); reply("OK DISPATCHED\r\n"); }
        return TRUE;
    }
    if(strncmp(cmd,"SEEK ",5)&&strncmp(cmd,"SHUFFLE ",8)&&strncmp(cmd,"REPEAT ",7)&&strcmp(cmd,"CODEC")&&strncmp(cmd,"BROWSE ",7)&&strncmp(cmd,"BPLAYER ",8)&&strncmp(cmd,"BADDRESS ",9)&&strncmp(cmd,"BPATH ",6)&&strncmp(cmd,"BPLAY ",6)) return FALSE;
    if(!avrcpAvrcpIsEnabled()||!sinkAvrcpIsInitialised()) { reply("ERR AVRCP_NOT_READY\r\n"); return TRUE; }
    index=sinkAvrcpGetActiveConnection();
    if(index>=MAX_AVRCP_CONNECTIONS||!sinkAvrcpIsConnected(index)) { reply("ERR NO_ACTIVE_LINK\r\n"); return TRUE; }
    if(!strcmp(cmd,"SEEK STOP")) { reply(stopSeek()?"OK DISPATCHED\r\n":"ERR AVRCP_BUSY\r\n"); return TRUE; }
    if(!strcmp(cmd,"SEEK FF")||!strcmp(cmd,"SEEK REW")) {
        if(!stopSeek()) { reply("ERR AVRCP_BUSY\r\n"); return TRUE; }
        if(getAvrcpQueueSpace(index)<2) reply("ERR AVRCP_BUSY\r\n");
        else {
            seek_mode=!strcmp(cmd,"SEEK FF")?1:2; seek_index=index; seek_tagged=current_tagged; seek_tag=current_tag;
            if(seek_mode==1) sinkAvrcpFastForwardPress(); else sinkAvrcpRewindPress();
            MessageSendLater(&uart_task,UART_SEEK_TIMEOUT,NULL,800); reply("OK DISPATCHED\r\n");
        }
        return TRUE;
    }
    if(!strncmp(cmd,"SHUFFLE ",8)||!strncmp(cmd,"REPEAT ",7)) {
        bool sh=!strncmp(cmd,"SHUFFLE ",8);
        if(!parseNum(cmd+(sh?8:7),&n)||n<1||n>(sh?3:4)) reply("ERR RANGE\r\n");
        else if(!sinkAvrcpUartSupportsSettings(index)) reply("ERR UNSUPPORTED\r\n");
        else if(getAvrcpQueueSpace(index)<1) reply("ERR AVRCP_BUSY\r\n");
        else {
            if(sh) sinkAvrcpShuffle((avrcp_shuffle_t)n); else sinkAvrcpRepeat((avrcp_repeat_t)n);
            reply("OK DISPATCHED\r\n");
        }
        return TRUE;
    }
    if(!strcmp(cmd,"CODEC")) {
        bdaddr a; uint16 aidx; a2dp_codec_settings *c=NULL;
        if(sinkAvrcpUartGetAddress(index,&a)&&getA2dpIndexFromBdaddr(&a,&aidx))
            c=A2dpCodecGetSettings((uint8)getA2dpLinkDataDeviceId(aidx),(uint8)getA2dpLinkDataStreamId(aidx));
        if(!c) reply("ERR NO_MEDIA_STREAM\r\n");
        else { reply("CODEC "); appendNum(c->seid&BASE_SEID_MASK); appendChar(' '); appendNum(c->rate); appendChar(' '); appendNum(c->channel_mode); endLine(); free(c); }
        return TRUE;
    }
#ifdef ENABLE_AVRCP_BROWSING
    if(!strncmp(cmd,"BROWSE ",7)) {
        const char *arg=NULL; uint16 scope=0xffff;
        if(!strncmp(cmd,"BROWSE NP ",10)) { arg=cmd+10; scope=3; }
        else if(!strncmp(cmd,"BROWSE PLAYERS ",15)) { arg=cmd+15; scope=0; }
        else if(!strncmp(cmd,"BROWSE FILES ",13)) { arg=cmd+13; scope=1; }
        if(!arg||!parseNum(arg,&n)||n>65530) reply("ERR RANGE\r\n");
        else if(browse_busy||browse_emit) reply("ERR BROWSE_BUSY\r\n");
        else {
            if(scope==0) ok=sinkAvrcpBrowsingRetrieveMediaPlayersRequest(n,n+4);
            else if(scope==1) ok=sinkAvrcpBrowsingRetrieveFileSystemRequest(n,n+4);
            else ok=sinkAvrcpBrowsingRetrieveNowPlayingListRequest(n,n+4);
            if(ok) { browse_busy=TRUE; browse_index=index; MessageSendLater(&uart_task,UART_BROWSE_TIMEOUT,NULL,8000); }
            reply(ok?"OK REQUESTED\r\n":"ERR UNSUPPORTED_OR_BUSY\r\n");
        }
        return TRUE;
    }
    if(!strncmp(cmd,"BPLAYER ",8)||!strncmp(cmd,"BADDRESS ",9)) {
        bool addressed=cmd[1]=='A';
        if(!parseNum(cmd+(addressed?9:8),&n)) reply("ERR RANGE\r\n");
        else {
            ok=addressed?sinkAvrcpBrowsingSetAddressedMediaPlayerRequest(n):sinkAvrcpBrowsingSetBrowsedMediaPlayerRequest(n);
            reply(ok?"OK REQUESTED\r\n":"ERR UNSUPPORTED_OR_BUSY\r\n");
        }
        return TRUE;
    }
    if(!strncmp(cmd,"BPATH ",6)||!strncmp(cmd,"BPLAY ",6)) {
        avrcp_browse_uid uid;
        uid.msb=uid.lsb=0;
        if(!strcmp(cmd,"BPATH UP")) ok=sinkAvrcpBrowsingChangePathRequest(avrcp_direction_up,uid);
        else if(!strncmp(cmd,"BPATH DOWN ",11)&&parseUid(cmd+11,&uid)) ok=sinkAvrcpBrowsingChangePathRequest(avrcp_direction_down,uid);
        else if(!strncmp(cmd,"BPLAY NP ",9)&&parseUid(cmd+9,&uid)) ok=sinkAvrcpBrowsingPlayNowPlayingItemRequest(uid);
        else if(!strncmp(cmd,"BPLAY FILES ",12)&&parseUid(cmd+12,&uid)) ok=sinkAvrcpBrowsingPlayBrowsedItemRequest(uid);
        else { reply("ERR RANGE\r\n"); return TRUE; }
        reply(ok?"OK REQUESTED\r\n":"ERR UNSUPPORTED_OR_BUSY\r\n"); return TRUE;
    }
#endif
    reply("ERR UNSUPPORTED\r\n"); return TRUE;
}
static void tagResponse(uint16 tag)
{
    char prefix[11],digits[5]; uint16 n=0,i=0;
    do { digits[n++]='0'+tag%10; tag/=10; } while(tag);
    prefix[i++]='R'; prefix[i++]='S'; prefix[i++]='P'; prefix[i++]=' ';
    while(n) prefix[i++]=digits[--n]; prefix[i++]=' ';
    if(tx_len+i>sizeof(tx)) { reply("ERR RESPONSE_TOO_LONG\r\n"); }
    memmove(tx+i,tx,tx_len); memcpy(tx,prefix,i); tx_len+=i;
}

static void execute(const char *cmd)
{
    uint16 index,count;
    if(executeExtra(cmd)) return;
    if(!strcmp(cmd,"PING")) { reply("PONG\r\n"); return; }
    if(!avrcpAvrcpIsEnabled() || !sinkAvrcpIsInitialised()) { reply("ERR AVRCP_NOT_READY\r\n"); return; }
    index=sinkAvrcpGetActiveConnection(); count=sinkAvrcpGetNumberConnections();
    if(!strcmp(cmd,"DEVICE")) {
        reply("DEVICE - LINKS 0\r\n");
        if(index<MAX_AVRCP_CONNECTIONS && sinkAvrcpIsConnected(index)) tx[7]='0'+index;
        if(count<=MAX_AVRCP_CONNECTIONS) tx[15]='0'+count;
        return;
    }
    if(index>=MAX_AVRCP_CONNECTIONS || !sinkAvrcpIsConnected(index)) { reply("ERR NO_ACTIVE_LINK\r\n"); return; }
    if(!strcmp(cmd,"STATUS")) { reply("STATUS PEER_LAST "); appendText(statusName(peer[index].status)); endLine(); return; }
    if(!strcmp(cmd,"TIME")) {
        reply("TIME PEER_LAST "); appendNum(peer[index].position); appendChar(' '); appendNum(peer[index].duration); endLine(); return;
    }
    if(!strcmp(cmd,"GETSTATUS")) {
        reply(sinkAvrcpUartQueryPlayStatus(index)?"OK REQUESTED\r\n":"ERR UNSUPPORTED\r\n"); return;
    }
    if(!strcmp(cmd,"META")) {
        if(peer[index].busy) reply("ERR META_BUSY\r\n");
        else reply(startMeta(index)?"OK REQUESTED\r\n":"ERR UNSUPPORTED\r\n");
        return;
    }
    if(!strcmp(cmd,"SWITCH")) {
        if(count<2) reply("ERR NO_SECOND_LINK\r\n");
        else if(!stopSeek()) reply("ERR AVRCP_BUSY\r\n");
        else { sinkAvrcpToggleActiveConnection(); reply("OK DISPATCHED\r\n"); } return;
    }
    if(strcmp(cmd,"PLAY")&&strcmp(cmd,"PAUSE")&&strcmp(cmd,"NEXT")&&strcmp(cmd,"PREV")&&strcmp(cmd,"STOP")&&strcmp(cmd,"TOGGLE")) {
        reply("ERR UNKNOWN_COMMAND\r\n"); return;
    }
    if(getAvrcpQueueSpace(index)<2) { reply("ERR AVRCP_BUSY\r\n"); return; }
    if(!strcmp(cmd,"PLAY")) sinkAvrcpPlay();
    else if(!strcmp(cmd,"PAUSE")) sinkAvrcpPause();
    else if(!strcmp(cmd,"NEXT")) sinkAvrcpSkipForward();
    else if(!strcmp(cmd,"PREV")) sinkAvrcpSkipBackward();
    else if(!strcmp(cmd,"STOP")) sinkAvrcpStop();
    else sinkAvrcpPlayPause();
    reply("OK DISPATCHED\r\n");
}
static void receiveByte(uint8 c)
{
    if(c=='\r'||c=='\n') {
        if(invalid_line) reply("ERR INVALID_LINE\r\n");
        else if(used) {
            line[used]=0;
            if(line[0]=='@') {
                char *sp=strchr(line,' '); uint16 tag;
                if(!sp) reply("ERR INVALID_TAG\r\n");
                else { *sp=0; if(!parseNum(line+1,&tag)) reply("ERR INVALID_TAG\r\n");
                       else { current_tagged=TRUE; current_tag=tag; execute(sp+1); current_tagged=FALSE; tagResponse(tag); } }
            } else execute(line);
        }
        used=0; invalid_line=FALSE;
    } else if(!invalid_line) {
        if(c<32 || c>126 || used==UART_LINE_MAX) invalid_line=TRUE;
        else line[used++]=c;
    }
}
static void handler(Task task,MessageId id,Message message)
{
    uint16 budget=128;
    (void)task;
    if(id==CL_DM_REMOTE_NAME_COMPLETE) {
        const CL_DM_REMOTE_NAME_COMPLETE_T *m=(const CL_DM_REMOTE_NAME_COMPLETE_T *)message;
        if(name_wait) {
            name_wait=FALSE; name_emit=TRUE; name_status=m->status;
            name_address=m->bd_addr; name_len=m->size_remote_name;
            if(name_len>sizeof(name_data)) name_len=sizeof(name_data);
            if(m->status!=rnr_success) name_len=0;
            memcpy(name_data,m->remote_name,name_len); retry();
        }
        return;
    }
    if(id==UART_SEEK_TIMEOUT) { stopSeek(); return; }
    if(id==UART_BROWSE_TIMEOUT) { if(browse_busy) { browse_busy=FALSE; browse_emit=TRUE; browse_count=browse_row=0; browse_status=0xffff; retry(); } return; }
    if(id==UART_POLL) {
        uint16 s=stateManagerGetState(),a=0xffff;
        if(avrcpAvrcpIsEnabled() && sinkAvrcpIsInitialised()) {
            uint16 idx=sinkAvrcpGetActiveConnection();
            if(idx<MAX_AVRCP_CONNECTIONS && sinkAvrcpIsConnected(idx)) a=idx;
        }
        if(a!=last_active) { last_active=a; active_emit=TRUE; }
        if(s!=last_state) { last_state=s; state_emit=TRUE; }
        updateCalls();
        if(active_emit||state_emit||call_emit) retry();
        MessageSendLater(&uart_task,UART_POLL,NULL,500);
        return;
    }
    if(id!=MESSAGE_MORE_DATA && id!=MESSAGE_MORE_SPACE && id!=UART_RETRY) return;
    serviceRequests();
    while(budget--) {
        const uint8 *src;
        uint8 c;
        if(!flushReply()) { retry(); return; }
        if(!SourceSize(uart_source)) {
            if(nextExtraEvent() || nextEvent()) continue;
            return;
        }
        src=SourceMap(uart_source);
        if(!src) { retry(); return; }
        c=src[0]; SourceDrop(uart_source,1); receiveByte(c);
    }
    retry();
}
void sinkUartControlInit(void)
{
    uint16 i;
    for(i=0;i<MAX_AVRCP_CONNECTIONS;i++) sinkUartPeerReset(i);
    uart_sink=StreamUartSink(); if(!uart_sink) return;
    uart_source=StreamUartSource(); if(!uart_source) return;
    StreamUartConfigure(VM_UART_RATE_38K4,VM_UART_STOP_ONE,VM_UART_PARITY_NONE);
    uart_task.handler=handler; MessageSinkTask(uart_sink,&uart_task);
    reply("READY CDCEMU UART/3\r\n"); MessageSendLater(&uart_task,UART_POLL,NULL,500); retry();
}
