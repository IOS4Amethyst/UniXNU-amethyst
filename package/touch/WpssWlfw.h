// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>

// Mode 10: the WLFW (service 0x45) QMI client sequence Linux ath11k runs for WCN6750 (fixed firmware memory, hybrid bus):
// IND_REGISTER, HOST_CAP, CAP, DEVICE_INFO, then the board file in BDF_DOWNLOAD segments, then wait for FW_READY /
// FW_INIT_DONE. Messages are encoded here from the published ath11k QMI tables; no Linux code is copied.
// ponytail: stops before WLAN_CFG/WLAN_MODE, which need the host copy-engine rings.
struct WpssWlfw {
    enum Step : uint8_t {Idle,IndRegister,HostCap,Cap,DeviceInfo,Bdf,Waiting,Failed};
    static constexpr uint16_t kIndRegister=0x20,kHostCap=0x34,kCap=0x24,kDeviceInfo=0x4c,kBdf=0x25,
        kFwReady=0x21,kInitDone=0x38,kCalDone=0x3e,kRequestMem=0x35;
    static constexpr uint32_t kMaxData=6144,kBoardMax=256*1024;

    Step step=Idle,failedAt=Idle;
    uint16_t txn=0,result=0,error=0,lastMessage=0;
    uint32_t chipId=0,chipFamily=0,boardId=0,socId=0,fwVersion=0,segments=0,sent=0,indications=0;
    uint64_t barAddr=0;uint32_t barSize=0;
    bool fwReady=false,initDone=false,calDone=false,memRequested=false,haveCap=false;
    char fwTimestamp[33]={},buildId[48]={};
    // Board file, filled by the owner after CAP (board id known); null means stop after DEVICE_INFO. regdb, when given,
    // goes first as bdf_type 4, like ath11k's supports_regdb path (its failure does not stop the board file).
    const uint8_t *board=nullptr;uint32_t boardBytes=0,chunk=kMaxData;
    const uint8_t *regdb=nullptr;uint32_t regdbBytes=0;
    bool sendingRegdb=false;uint16_t regdbResult=0xffff,regdbError=0;
    // The pending request, resent by flush() until the transport takes it. The owner supplies kOutBytes of storage
    // (heap in the kernel: static buffers grow __DATA into the prelinked layout).
    static constexpr uint32_t kOutBytes=kMaxData+64;
    uint8_t *out=nullptr;uint32_t outBytes=0;bool outPending=false;

    void start() {if(!out){step=Failed;return;}step=IndRegister;buildIndRegister();}
    template<class Send> void flush(Send send) {if(outPending && !send(out,outBytes)){outPending=false;++sent;}}

    // One QMI message from WLFW. Returns false once the sequence has failed.
    bool receive(const uint8_t *m,uint32_t n) {
        if(n<7)return fail();
        const uint8_t type=m[0];const uint16_t id=u16(m+1),msg=u16(m+3),len=u16(m+5);
        if(len>n-7)return fail();
        const uint8_t *t=m+7;
        lastMessage=msg;
        if(type==4) { // indication
            ++indications;
            if(msg==kFwReady)fwReady=true;
            else if(msg==kInitDone)initDone=true;
            else if(msg==kCalDone)calDone=true;
            else if(msg==kRequestMem)memRequested=true;
            return step!=Failed;
        }
        if(type!=2 || id!=txn || msg!=expected())return step!=Failed; // stale or unrelated
        uint32_t rn=0;const uint8_t *r=tlv(t,len,0x02,rn);
        if(!r || rn<4)return fail();
        result=u16(r);error=u16(r+2);
        if(result && step==Bdf && sendingRegdb) { // ath11k ignores a refused regdb and sends the board file
            regdbResult=result;regdbError=error;sendingRegdb=false;segments=0;buildBdf();return true;
        }
        if(result)return fail();
        switch(step) {
        case IndRegister: step=HostCap;buildHostCap();break;
        case HostCap: step=Cap;buildEmpty(kCap);break;
        case Cap: {
            uint32_t k;const uint8_t *v;
            if((v=tlv(t,len,0x10,k)) && k>=8){chipId=u32(v);chipFamily=u32(v+4);}
            if((v=tlv(t,len,0x11,k)) && k>=4)boardId=u32(v);
            if((v=tlv(t,len,0x12,k)) && k>=4)socId=u32(v);
            if((v=tlv(t,len,0x13,k)) && k>=5) {
                fwVersion=u32(v);
                const uint32_t s=v[4]<k-5?v[4]:k-5;
                copy(fwTimestamp,sizeof fwTimestamp,v+5,s);
            }
            if((v=tlv(t,len,0x14,k)))copy(buildId,sizeof buildId,v,k);
            haveCap=true;step=DeviceInfo;buildEmpty(kDeviceInfo);break;
        }
        case DeviceInfo: {
            uint32_t k;const uint8_t *v;
            if((v=tlv(t,len,0x10,k)) && k>=8)barAddr=u64(v);
            if((v=tlv(t,len,0x11,k)) && k>=4)barSize=u32(v);
            if(!board || !boardBytes){step=Waiting;break;}
            step=Bdf;segments=0;sendingRegdb=regdb && regdbBytes;buildBdf();break;
        }
        case Bdf:
            if(segments*chunk>=bdfLength()) {
                if(sendingRegdb){regdbResult=result;regdbError=error;sendingRegdb=false;segments=0;buildBdf();break;}
                step=Waiting;break;
            }
            buildBdf();break;
        default: break;
        }
        return true;
    }
    const uint8_t *file() const {return sendingRegdb?regdb:board;}
    uint32_t bdfLength() const {const uint32_t n=sendingRegdb?regdbBytes:boardBytes;return n<kBoardMax?n:kBoardMax;}
    static bool isElf(const uint8_t *p,uint32_t n) {return n>=4 && p[0]==0x7f && p[1]=='E' && p[2]=='L' && p[3]=='F';}

private:
    bool fail() {if(step!=Failed){failedAt=step;step=Failed;}return false;}
    uint16_t expected() const {
        switch(step){case IndRegister:return kIndRegister;case HostCap:return kHostCap;case Cap:return kCap;
            case DeviceInfo:return kDeviceInfo;case Bdf:return kBdf;default:return 0xffff;}
    }
    static uint16_t u16(const uint8_t *p) {return uint16_t(p[0]|p[1]<<8);}
    static uint32_t u32(const uint8_t *p) {return u16(p)|uint32_t(u16(p+2))<<16;}
    static uint64_t u64(const uint8_t *p) {return u32(p)|uint64_t(u32(p+4))<<32;}
    static void copy(char *to,uint32_t cap,const uint8_t *from,uint32_t n) {
        uint32_t i=0;for(;i+1<cap && i<n && from[i];++i)to[i]=char(from[i]>=32&&from[i]<127?from[i]:'?');to[i]=0;
    }
    static const uint8_t *tlv(const uint8_t *t,uint32_t n,uint8_t type,uint32_t &size) {
        for(uint32_t at=0;at+3<=n;) {
            const uint32_t k=u16(t+at+1);
            if(k>n-at-3)return nullptr;
            if(t[at]==type){size=k;return t+at+3;}
            at+=3+k;
        }
        return nullptr;
    }
    // Header then TLVs; head() resets, put*() append, seal() writes the length.
    void head(uint16_t msg) {
        ++txn;outBytes=7;out[0]=0;out[1]=uint8_t(txn);out[2]=uint8_t(txn>>8);out[3]=uint8_t(msg);out[4]=uint8_t(msg>>8);
    }
    void put(uint8_t type,const uint8_t *v,uint32_t n) {
        out[outBytes]=type;out[outBytes+1]=uint8_t(n);out[outBytes+2]=uint8_t(n>>8);
        for(uint32_t i=0;i<n;++i)out[outBytes+3+i]=v[i];
        outBytes+=3+n;
    }
    void put8(uint8_t type,uint8_t v) {put(type,&v,1);}
    void put32(uint8_t type,uint32_t v) {const uint8_t b[4]={uint8_t(v),uint8_t(v>>8),uint8_t(v>>16),uint8_t(v>>24)};put(type,b,4);}
    void seal() {const uint32_t n=outBytes-7;out[5]=uint8_t(n);out[6]=uint8_t(n>>8);outPending=true;}
    void buildEmpty(uint16_t msg) {head(msg);seal();}
    void buildIndRegister() {
        head(kIndRegister);
        put8(0x10,1);            // fw_ready_enable
        put32(0x15,0x4b4e454c);  // client_id
        put8(0x18,1);            // fw_init_done_enable
        put8(0x1b,1);            // cal_done_enable (no request_mem: WCN6750 uses fixed firmware memory)
        seal();
    }
    void buildHostCap() {
        head(kHostCap);
        put32(0x10,1);           // num_clients
        // nm_modem stays absent: ath11k marks it valid only for internal_sleep_clock, false for WCN6750.
        put8(0x14,1);            // bdf_support
        put8(0x1a,0);            // cal_done
        put8(0x1c,0);            // mem_cfg_mode (fw_mem_mode 0)
        seal();
    }
    void buildBdf() {
        const uint32_t total=bdfLength(),at=segments*chunk,left=total-at,n=left<chunk?left:chunk;
        head(kBdf);
        put8(0x01,1);                         // valid
        put32(0x10,boardId);                  // file_id
        put32(0x11,left);                     // total_size: what remains, as ath11k sends
        put32(0x12,segments);                 // seg_id
        out[outBytes]=0x13;out[outBytes+1]=uint8_t(n+2);out[outBytes+2]=uint8_t((n+2)>>8);
        out[outBytes+3]=uint8_t(n);out[outBytes+4]=uint8_t(n>>8);
        const uint8_t *f=file();
        for(uint32_t i=0;i<n;++i)out[outBytes+5+i]=f[at+i];
        outBytes+=5+n;
        put8(0x14,left<=chunk);               // end
        put8(0x15,sendingRegdb?4:isElf(f,bdfLength())?1:0); // bdf_type REGDB, ELF or BIN
        seal();
        ++segments;
    }
};
