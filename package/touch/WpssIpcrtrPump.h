// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "WpssIpcrtrOpen.h"

// Mode 9: the IPCRTR data path after WpssIpcrtrOpen has both OPENs acknowledged, following Sheng QcomGlink
// (local intents, remote intent table, TX_DATA, RX_DONE, intent requests, READ_NOTIF). Version 1 was agreed without
// features, so there is no INTENT_REUSE: a used local intent is re-advertised, a used remote one is dropped on RX_DONE.
// ponytail: one channel, unfragmented sends, a CLOSE only stops the pump; replace with a live endpoint for WLFW QMI.
struct WpssIpcrtrPump {
    static constexpr unsigned localCount=4,remoteMax=16;
    static constexpr uint32_t localBytes=512;
    WpssVersion &link;
    const uint16_t rcid;
    uint8_t (*storage)[localBytes]; // localCount buffers owned by the caller (kernel stacks are small)
    WpssIpcrtrPump(WpssVersion &version,uint16_t remote,uint8_t (*buffers)[localBytes]):link(version),rcid(remote),storage(buffers) {}

    struct Local {bool advertised; uint32_t fill;} local[localCount]={};
    struct Remote {uint32_t id,size; bool valid,busy;} remote[remoteMax]={};
    bool intentAsked=false,closed=false;
    uint16_t last=0xffff;
    uint32_t frames=0,dataIn=0,dropped=0,intentsIn=0,grants=0,refusals=0,doneIn=0,sent=0,again=0,notifies=0,ignoredOpens=0;

    // Handled frame count, or -1 bad ring, -2 unsupported command (left queued), -3 malformed frame, -4 peer CLOSE.
    template<class Kick,class Deliver> int poll(Kick kick,Deliver deliver) {
        if(!valid())return -1;
        notifySent=false;
        progress(kick);
        int handled=0;
        for(uint32_t budget=link.rn/8+1;budget;--budget) {
            const int rc=one(kick,deliver);
            if(rc<0)return rc;
            if(!rc)break;
            ++handled;
        }
        progress(kick);
        if(kickPending){kickPending=false;kick();}
        return handled;
    }

    // One unfragmented TX_DATA into the smallest free remote intent: 0 queued, 1 retry later, -1 too big or bad ring.
    template<class Kick> int send(const uint8_t *data,uint32_t length,Kick kick) {
        if(!valid() || align8(16+length)>link.tn/2)return -1;
        unsigned best=remoteMax;
        for(unsigned k=0;k<remoteMax;++k)
            if(remote[k].valid && !remote[k].busy && remote[k].size>=length && (best==remoteMax || remote[k].size<remote[best].size))best=k;
        ++again;
        if(best==remoteMax) {
            const uint32_t req[2]={7u|localCid<<16,length};
            if(!intentAsked && emit(req,2,nullptr,0,kick))intentAsked=true;
            return 1;
        }
        const uint32_t head[4]={9u|localCid<<16,remote[best].id,length,0};
        if(!emit(head,4,data,length,kick)) {
            // Ask the peer to ring us once it has read; a notify needs only the full/empty gap.
            const uint32_t notify[2]={13,0};
            if(!notifySent && txFree()>=16)notifySent=emit(notify,2,nullptr,0,kick,8);
            return 1;
        }
        --again;
        remote[best].busy=true;++sent;
        return 0;
    }

    unsigned advertisedCount() const {unsigned n=0;for(auto &l:local)n+=l.advertised;return n;}
    unsigned remoteCount() const {unsigned n=0;for(auto &r:remote)n+=r.valid;return n;}

private:
    static constexpr uint32_t localCid=1;
    bool notifySent=false,kickPending=false;
    static uint32_t align8(uint32_t n) {return (n+7)&~7u;}
    static uint32_t advance(uint32_t at,uint32_t size,uint32_t length) {return size<length-at?at+size:size-(length-at);}
    bool valid() const {
        const uint32_t tt=link.d[0],th=link.d[1],rt=link.d[2],rh=link.d[3],tn=link.tn,rn=link.rn;
        return tn>=64 && rn>=24 && !((tn|rn|tt|th|rt|rh)&7) && tt<tn && th<tn && rt<rn && rh<rn;
    }
    uint32_t txFree() const {const uint32_t tt=link.d[0],th=link.d[1];return tt>th?tt-th:link.tn-th+tt;}
    uint32_t rxWord(uint32_t rt,uint32_t offset) const {return link.rx[advance(rt,offset,link.rn)/4];}
    uint8_t rxByte(uint32_t rt,uint32_t offset) const {const uint32_t at=advance(rt,offset,link.rn);return uint8_t(link.rx[at/4]>>((at&3)*8));}

    // Header words then data, zero padded to eight bytes, published at once. Keeps the full/empty gap and READ_NOTIF reserve.
    template<class Kick> bool emit(const uint32_t *head,uint32_t words,const uint8_t *data,uint32_t length,Kick kick,uint32_t reserve=16) {
        const uint32_t size=align8(4*words+length);
        WpssVersion::fence();
        if(txFree()<size+reserve)return false;
        const uint32_t th=link.d[1],tn=link.tn;
        for(uint32_t i=0;i<words;++i)link.tx[advance(th,4*i,tn)/4]=head[i];
        for(uint32_t at=0;at<size-4*words;at+=4) {
            uint32_t w=0;
            for(uint32_t b=0;b<4;++b)if(at+b<length)w|=uint32_t(data[at+b])<<(8*b);
            link.tx[advance(th,4*words+at,tn)/4]=w;
        }
        WpssVersion::fence();
        link.d[1]=advance(th,size,tn);
        WpssVersion::fence();
        kick();
        return true;
    }

    // Our intents, one batch, keeping one buffer back so an RX_INTENT_REQ can still be granted (mode 7 saw one).
    template<class Kick> void progress(Kick kick) {
        unsigned have=advertisedCount();
        if(have>=localCount-1)return;
        uint32_t batch[2+2*localCount];
        unsigned n=0,picked[localCount];
        for(unsigned k=0;k<localCount && have+n<localCount-1;++k)
            if(!local[k].advertised){batch[2+2*n]=localBytes;batch[3+2*n]=k+1;picked[n++]=k;}
        batch[0]=5u|localCid<<16;batch[1]=n;
        if(!emit(batch,2+2*n,nullptr,0,kick))return;
        for(unsigned i=0;i<n;++i)local[picked[i]]=Local{true,0};
    }

    template<class Kick,class Deliver> int one(Kick kick,Deliver deliver) {
        const uint32_t rt=link.d[2],rh=link.d[3],rn=link.rn;
        if(rt==rh)return 0;
        WpssVersion::fence();
        const uint32_t available=rh>rt?rh-rt:rn-rt+rh;
        if(available<8)return 0;
        const uint32_t hdr=link.rx[rt/4],arg=link.rx[rt/4+1];
        const uint16_t cmd=hdr&0xffff,cid=hdr>>16;
        last=cmd;
        uint32_t size=8;
        switch(cmd) {
        case 2: { // OPEN of another channel: consume it unacknowledged, like Sheng.
            const uint32_t length=arg&0xffff;
            if(!length || length>32 || cid==rcid)return -3;
            size=align8(8+length);
            if(available<size)return 0;
            ++ignoredOpens;
            break;
        }
        case 3: // CLOSE
            if(cid==rcid){closed=true;return -4;}
            break;
        case 5: { // INTENT: count pairs of {size, id}
            if(!arg || arg>(rn-16)/8)return -3;
            size=8+8*arg;
            if(available<size)return 0;
            for(uint32_t i=0;cid==rcid && i<arg;++i) {
                unsigned slot=remoteMax;
                for(unsigned k=0;k<remoteMax && slot==remoteMax;++k)if(!remote[k].valid)slot=k;
                if(slot==remoteMax){++dropped;continue;}
                remote[slot]=Remote{rxWord(rt,12+8*i),rxWord(rt,8+8*i),true,false};
                ++intentsIn;
            }
            if(cid==rcid)intentAsked=false;
            break;
        }
        case 6: case 14: // RX_DONE, RX_DONE_W_REUSE
            for(unsigned k=0;cid==rcid && k<remoteMax;++k)
                if(remote[k].valid && remote[k].id==arg){remote[k].busy=false;remote[k].valid=cmd==14;++doneIn;break;}
            break;
        case 7: { // RX_INTENT_REQ: grant a buffer that is not advertised (INTENT, then ACK), else refuse.
            if(cid!=rcid)return -2;
            unsigned k=0;
            while(k<localCount && local[k].advertised)++k;
            const bool grant=arg && arg<=localBytes && k<localCount;
            if(txFree()<(grant?24u:8u)+16)return 0;
            if(grant) {
                const uint32_t intent[4]={5u|localCid<<16,1,localBytes,k+1};
                emit(intent,4,nullptr,0,kick);
                local[k]=Local{true,0};++grants;
            } else ++refusals;
            const uint32_t ack[2]={8u|localCid<<16,grant};
            emit(ack,2,nullptr,0,kick);
            break;
        }
        case 8: // RX_INTENT_REQ_ACK: an INTENT follows a grant.
            if(cid==rcid && !arg)intentAsked=false;
            break;
        case 9: case 12: return data(cmd,cid,arg,rt,available,kick,deliver);
        case 11: case 15: break; // CLOSE_ACK, SIGNALS
        case 13: // READ_NOTIF
            if(cid || arg)return -3;
            kickPending=true;++notifies;
            break;
        default:
            return -2;
        }
        WpssVersion::fence();
        link.d[2]=advance(rt,size,rn);
        WpssVersion::fence();
        ++frames;
        return 1;
    }

    template<class Kick,class Deliver> int data(uint16_t cmd,uint16_t cid,uint32_t liid,uint32_t rt,uint32_t available,Kick kick,Deliver deliver) {
        if(available<16)return 0;
        const uint32_t chunk=rxWord(rt,8),left=rxWord(rt,12),rn=link.rn;
        if(chunk>=rn)return -3;
        const uint32_t size=align8(16+chunk);
        if(size>=rn)return -3;
        if(available<size)return 0;
        if(!left && txFree()<24)return 0; // room for RX_DONE before consuming
        const unsigned index=liid-1;
        auto consume=[&]{WpssVersion::fence();link.d[2]=advance(rt,size,rn);WpssVersion::fence();++frames;};
        if(cid!=rcid || !liid || index>=localCount || !local[index].advertised){++dropped;consume();return 1;}
        uint32_t fill=cmd==9?0:local[index].fill;
        if(uint64_t(fill)+chunk+left>localBytes){++dropped;local[index].fill=0;consume();return 1;}
        for(uint32_t i=0;i<chunk;++i)storage[index][fill+i]=rxByte(rt,16+i);
        fill+=chunk;
        consume();
        if(left){local[index].fill=fill;return 1;}
        local[index]=Local{false,0};
        const uint32_t done[2]={6u|localCid<<16,liid};
        emit(done,2,nullptr,0,kick);
        ++dataIn;
        deliver(storage[index],fill);
        return 1;
    }
};
