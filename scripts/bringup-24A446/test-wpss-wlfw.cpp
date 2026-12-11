// SPDX-License-Identifier: BSD-2-Clause
// Mode 10 on the host: the WLFW request sequence against scripted firmware replies.
#include "../../package/touch/WpssWlfw.h"
#include <cassert>
#include <cstring>
#include <vector>

using Bytes=std::vector<uint8_t>;
struct Msg {uint8_t type; uint16_t txn,id; Bytes tlvs;};
static Msg parse(const uint8_t *p,uint32_t n) {
    assert(n>=7 && uint32_t(p[5]|p[6]<<8)==n-7);
    return {p[0],uint16_t(p[1]|p[2]<<8),uint16_t(p[3]|p[4]<<8),Bytes(p+7,p+n)};
}
static Bytes tlv(const Bytes &t,uint8_t type) {
    for(size_t at=0;at+3<=t.size();) {
        const size_t k=t[at+1]|t[at+2]<<8;
        if(t[at]==type)return Bytes(t.begin()+at+3,t.begin()+at+3+k);
        at+=3+k;
    }
    return {};
}
static void add(Bytes &m,uint8_t type,Bytes v) {m.push_back(type);m.push_back(uint8_t(v.size()));m.push_back(uint8_t(v.size()>>8));m.insert(m.end(),v.begin(),v.end());}
static Bytes le(uint64_t v,int n) {Bytes b;for(int i=0;i<n;++i)b.push_back(uint8_t(v>>(8*i)));return b;}
static Bytes reply(uint8_t type,uint16_t txn,uint16_t id,Bytes tlvs) {
    Bytes m={type,uint8_t(txn),uint8_t(txn>>8),uint8_t(id),uint8_t(id>>8),uint8_t(tlvs.size()),uint8_t(tlvs.size()>>8)};
    m.insert(m.end(),tlvs.begin(),tlvs.end());return m;
}
static Bytes ok(uint16_t r=0,uint16_t e=0) {Bytes t;add(t,2,{uint8_t(r),uint8_t(r>>8),uint8_t(e),uint8_t(e>>8)});return t;}

int main() {
    static WpssWlfw w;
    static uint8_t outs[6][WpssWlfw::kOutBytes];unsigned nextOut=0;
    w.out=outs[nextOut++];
    std::vector<Msg> sent;
    unsigned refuse=1;
    auto send=[&](const uint8_t *p,uint32_t n){if(refuse){--refuse;return 1;}sent.push_back(parse(p,n));return 0;};
    auto feed=[&](const Bytes &m){return w.receive(m.data(),uint32_t(m.size()));};

    w.start();
    w.flush(send);assert(sent.empty() && w.outPending); // transport busy: kept
    w.flush(send);assert(sent.size()==1 && !w.outPending);
    w.flush(send);assert(sent.size()==1);
    auto &ind=sent[0];
    assert(ind.type==0 && ind.id==0x20 && ind.txn==1);
    assert(tlv(ind.tlvs,0x10)==Bytes{1} && tlv(ind.tlvs,0x15)==le(0x4b4e454c,4) && tlv(ind.tlvs,0x18)==Bytes{1} && tlv(ind.tlvs,0x1b)==Bytes{1});
    assert(tlv(ind.tlvs,0x16).empty() && tlv(ind.tlvs,0x17).empty()); // fixed firmware memory: no REQUEST_MEM

    assert(feed(reply(2,9,0x20,ok())) && w.step==WpssWlfw::IndRegister); // wrong transaction ignored
    assert(feed(reply(2,1,0x20,ok())) && w.step==WpssWlfw::HostCap);
    w.flush(send);
    auto &cap=sent[1];
    assert(cap.id==0x34 && cap.txn==2 && tlv(cap.tlvs,0x10)==le(1,4) && tlv(cap.tlvs,0x14)==Bytes{1});
    assert(tlv(cap.tlvs,0x1a)==Bytes{0} && tlv(cap.tlvs,0x1c)==Bytes{0} && tlv(cap.tlvs,0x13).empty());

    assert(feed(reply(4,0,0x21,{})) && w.fwReady && w.indications==1); // indications count at any time
    assert(feed(reply(2,2,0x34,ok())) && w.step==WpssWlfw::Cap);
    w.flush(send);assert(sent[2].id==0x24 && sent[2].tlvs.empty());

    Bytes c=ok();
    add(c,0x10,[]{Bytes b=le(0x400c0000,4),f=le(4,4);b.insert(b.end(),f.begin(),f.end());return b;}());
    add(c,0x11,le(0x105,4));
    add(c,0x12,le(0x40170200,4));
    add(c,0x13,[]{Bytes b=le(0x1000,4);const char ts[]="2026-01-02 03:04";b.push_back(sizeof ts-1);b.insert(b.end(),ts,ts+sizeof ts-1);return b;}());
    {const char id[]="WLAN.MSL.2.0.c2-00258";add(c,0x14,Bytes(id,id+sizeof id-1));}
    assert(feed(reply(2,3,0x24,c)) && w.haveCap && w.step==WpssWlfw::DeviceInfo);
    assert(w.chipId==0x400c0000 && w.chipFamily==4 && w.boardId==0x105 && w.socId==0x40170200 && w.fwVersion==0x1000);
    assert(!strcmp(w.fwTimestamp,"2026-01-02 03:04") && !strcmp(w.buildId,"WLAN.MSL.2.0.c2-00258"));

    // The owner supplies a 5000-byte ELF board file in 2048-byte chunks.
    static uint8_t board[5000];
    for(unsigned i=0;i<sizeof board;++i)board[i]=uint8_t(i*7);
    memcpy(board,"\x7f" "ELF",4);
    w.board=board;w.boardBytes=sizeof board;w.chunk=2048;
    w.flush(send);assert(sent[3].id==0x4c);
    Bytes d=ok();add(d,0x10,le(0x17000000,8));add(d,0x11,le(0x200000,4));
    assert(feed(reply(2,4,0x4c,d)) && w.barAddr==0x17000000 && w.barSize==0x200000 && w.step==WpssWlfw::Bdf);
    Bytes got;
    for(unsigned seg=0;seg<3;++seg) {
        w.flush(send);
        auto &b=sent.back();
        assert(b.id==0x25 && tlv(b.tlvs,0x01)==Bytes{1} && tlv(b.tlvs,0x10)==le(0x105,4) && tlv(b.tlvs,0x12)==le(seg,4));
        assert(tlv(b.tlvs,0x11)==le(5000-2048*seg,4) && tlv(b.tlvs,0x15)==Bytes{1});
        auto data=tlv(b.tlvs,0x13);
        const unsigned n=data[0]|data[1]<<8;assert(n==data.size()-2 && n==(seg<2?2048u:904u));
        got.insert(got.end(),data.begin()+2,data.end());
        assert(tlv(b.tlvs,0x14)==Bytes{uint8_t(seg==2)});
        assert(feed(reply(2,b.txn,0x25,ok())));
    }
    assert(got==Bytes(board,board+sizeof board) && w.step==WpssWlfw::Waiting && w.segments==3);
    assert(feed(reply(4,0,0x38,{})) && w.initDone);

    // Without storage the client fails at once.
    {static WpssWlfw z;z.start();assert(z.step==WpssWlfw::Failed);}
    // A refused request records where it failed and the QMI error.
    static WpssWlfw f;f.out=outs[nextOut++];f.start();
    std::vector<Msg> fs;f.flush([&](const uint8_t *p,uint32_t n){fs.push_back(parse(p,n));return 0;});
    assert(!f.receive(reply(2,1,0x20,ok(1,0x2a)).data(),14) && f.step==WpssWlfw::Failed && f.failedAt==WpssWlfw::IndRegister);
    assert(f.result==1 && f.error==0x2a);
    // Truncated or oversize messages fail closed.
    static WpssWlfw g;g.out=outs[nextOut++];g.start();
    Bytes bad=reply(2,1,0x20,ok());bad[5]=0xff;
    assert(!g.receive(bad.data(),uint32_t(bad.size())) && g.step==WpssWlfw::Failed);
    // regdb goes first as type 4, then the board file; a refused regdb does not stop the board file.
    for(int refused=0;refused<2;++refused) {
        static WpssWlfw r;r=WpssWlfw{};r.out=outs[4+refused];r.start();
        std::vector<Msg> rs;auto snd=[&](const uint8_t *p,uint32_t n){rs.push_back(parse(p,n));return 0;};
        auto rx=[&](uint16_t id,Bytes t){return r.receive(reply(2,r.txn,id,t).data(),uint32_t(7+t.size()));};
        r.flush(snd);rx(0x20,ok());r.flush(snd);rx(0x34,ok());r.flush(snd);rx(0x24,ok());r.flush(snd);
        static uint8_t reg[3000],brd[100];for(auto &x:reg)x=0x5a;for(auto &x:brd)x=0xa5;
        r.regdb=reg;r.regdbBytes=sizeof reg;r.board=brd;r.boardBytes=sizeof brd;r.chunk=2048;
        assert(rx(0x4c,ok()));
        r.flush(snd);assert(tlv(rs.back().tlvs,0x15)==Bytes{4} && tlv(rs.back().tlvs,0x12)==le(0,4) && tlv(rs.back().tlvs,0x14)==Bytes{0});
        if(refused) {
            assert(rx(0x25,ok(1,0x13)) && r.regdbResult==1 && r.regdbError==0x13);
        } else {
            assert(rx(0x25,ok()));r.flush(snd);
            assert(tlv(rs.back().tlvs,0x15)==Bytes{4} && tlv(rs.back().tlvs,0x12)==le(1,4) && tlv(rs.back().tlvs,0x14)==Bytes{1});
            assert(rx(0x25,ok()) && r.regdbResult==0);
        }
        r.flush(snd);
        auto &bf=rs.back();
        assert(tlv(bf.tlvs,0x15)==Bytes{0} && tlv(bf.tlvs,0x12)==le(0,4) && tlv(bf.tlvs,0x14)==Bytes{1}); // BIN, single segment
        assert(tlv(bf.tlvs,0x13).size()==102 && tlv(bf.tlvs,0x13)[2]==0xa5);
        assert(rx(0x25,ok()) && r.step==WpssWlfw::Waiting);
    }
    // No board file: the sequence waits after DEVICE_INFO.
    static WpssWlfw h;h.out=outs[nextOut++];h.start();
    auto any=[&](const uint8_t *,uint32_t){return 0;};
    h.flush(any);h.receive(reply(2,1,0x20,ok()).data(),14);h.flush(any);
    h.receive(reply(2,2,0x34,ok()).data(),14);h.flush(any);
    h.receive(reply(2,3,0x24,ok()).data(),14);h.flush(any);
    assert(h.receive(reply(2,4,0x4c,ok()).data(),14) && h.step==WpssWlfw::Waiting && !h.segments);
}
