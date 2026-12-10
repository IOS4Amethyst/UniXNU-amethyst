// SPDX-License-Identifier: BSD-2-Clause
// Mode 9 on the host: WpssIpcrtrPump plus Sheng QcomQrtr against a scripted WPSS. The HELLO is the packet gpu10 mode 8 received.
// clang -c package/touch/QcomQrtr.c && clang++ -std=c++17 -Ipackage/touch test-wpss-pump.cpp QcomQrtr.o
#include "../../package/touch/WpssIpcrtrPump.h"
#include "../../package/touch/QcomQrtr.h"
#include <cassert>
#include <vector>

constexpr unsigned Words=64; // 256-byte FIFOs so frames wrap
struct Wpss {
    uint32_t d[4]{},tx[Words]{},rx[Words]{};
    WpssVersion v{d,tx,rx,sizeof tx,sizeof rx};
    unsigned kicks=0;
    // Peer writes into our RX FIFO (head d[3]).
    void word(uint32_t w) {rx[d[3]/4]=w;d[3]=(d[3]+4)%sizeof rx;}
    void frame(std::vector<uint32_t> words,const std::vector<uint8_t> &bytes={}) {
        for(size_t i=0;i<bytes.size();i+=4) {
            uint32_t w=0;
            for(size_t b=0;b<4 && i+b<bytes.size();++b)w|=uint32_t(bytes[i+b])<<(8*b);
            words.push_back(w);
        }
        if(words.size()&1)words.push_back(0);
        for(auto w:words)word(w);
        assert(d[2]!=d[3]);
    }
    // Peer reads our TX FIFO (tail d[0]).
    uint32_t take() {const uint32_t w=tx[d[0]/4];d[0]=(d[0]+4)%sizeof tx;return w;}
    bool empty() const {return d[0]==d[1];}
};

std::vector<uint8_t> qrtr(uint32_t type,uint32_t src,uint32_t srcPort,uint32_t dst,uint32_t dstPort,std::vector<uint32_t> ctrl) {
    std::vector<uint32_t> w={1,type,src,srcPort,0,uint32_t(4*ctrl.size()),dst,dstPort};
    w.insert(w.end(),ctrl.begin(),ctrl.end());
    std::vector<uint8_t> b;
    for(auto x:w)for(int i=0;i<4;++i)b.push_back(uint8_t(x>>(8*i)));
    return b;
}

std::vector<std::vector<uint8_t>> delivered;
int main() {
    Wpss p;
    p.d[2]=p.d[3]=232; // RX frames wrap at 256
    p.d[0]=p.d[1]=200; // so do ours
    uint8_t buffers[WpssIpcrtrPump::localCount][WpssIpcrtrPump::localBytes];
    WpssIpcrtrPump pump(p.v,2,buffers);
    auto kick=[&]{++p.kicks;};
    QcomQrtr q;
    struct Ctx {WpssIpcrtrPump *pump; unsigned *kicks;} ctx{&pump,&p.kicks};
    qcom_qrtr_init(&q,1,[](void *c,const uint8_t *packet,uint32_t n) {
        auto *x=static_cast<Ctx *>(c);
        return x->pump->send(packet,n,[&]{++*x->kicks;})?-1:0;
    },&ctx);
    auto deliver=[&](const uint8_t *data,uint32_t n){delivered.emplace_back(data,data+n);qcom_qrtr_receive(&q,data,n);};

    // Three intents advertised, one kept back for grants.
    assert(pump.poll(kick,deliver)==0 && pump.advertisedCount()==3);
    assert(p.take()==0x10005 && p.take()==3);
    for(uint32_t id=1;id<=3;++id)assert(p.take()==512 && p.take()==id);
    assert(p.empty());
    // HELLO before any remote intent: asks for one, once.
    qcom_qrtr_start(&q);
    assert(!q.hello_sent && q.tx_refused==1);
    assert(p.take()==0x10007 && p.take()==52 && p.empty());
    qcom_qrtr_start(&q);
    assert(p.empty() && pump.intentAsked);

    // WPSS: a 1024-byte intent, the gpu10 HELLO on intent 1, an intent request and READ_NOTIF.
    const auto hello=qrtr(2,13,0xfffffffe,0xffffffff,0xfffffffe,{2,0,0,0,0});
    assert(hello.size()==52);
    p.frame({0x20005,1,1024,7});
    p.frame({0x20009,1,52,0},hello);
    p.frame({0x20007,52});
    p.frame({13,0});
    const unsigned before=p.kicks;
    assert(pump.poll(kick,deliver)==4 && p.d[2]==p.d[3]);
    assert(delivered.size()==1 && delivered[0]==hello);
    assert(q.hello_received && q.hello_sent && q.remote_node==13 && q.tx_packets==1);
    assert(pump.sent==1 && pump.dataIn==1 && pump.grants==1 && pump.notifies==1 && p.kicks>before);
    // On the wire: RX_DONE, then our HELLO reply (sent from the receive callback), the grant and the re-advertised intent.
    assert(p.take()==0x10006 && p.take()==1);
    assert(p.take()==0x10009 && p.take()==7 && p.take()==52 && p.take()==0);
    std::vector<uint8_t> ours;
    for(int i=0;i<13;++i){uint32_t w=p.take();for(int b=0;b<4;++b)ours.push_back(uint8_t(w>>(8*b)));}
    assert(ours==qrtr(2,1,0xfffffffe,13,0xfffffffe,{2,0,0,0,0}));
    assert(p.take()==0); // padding to eight bytes
    assert(p.take()==0x10005 && p.take()==1 && p.take()==512 && p.take()==1); // grant: the buffer just released
    assert(p.take()==0x10008 && p.take()==1);
    assert(p.empty() && pump.advertisedCount()==3);
    // The next request takes the spare; with every buffer out the third is refused.
    p.frame({0x20007,52});
    p.frame({0x20007,600});
    p.frame({0x20007,52});
    assert(pump.poll(kick,deliver)==3 && pump.grants==2 && pump.refusals==2);
    assert(p.take()==0x10005 && p.take()==1 && p.take()==512 && p.take()==4);
    assert(p.take()==0x10008 && p.take()==1);
    assert(p.take()==0x10008 && p.take()==0); // larger than our buffers
    assert(p.take()==0x10008 && p.take()==0 && p.empty() && pump.advertisedCount()==4);

    // WPSS releases its intent, then announces two servers, the second fragmented.
    p.frame({0x20006,7});
    const auto wlfw=qrtr(4,13,0xfffffffe,1,0xfffffffe,{4,0x45,0x301,13,0x1234});
    const auto other=qrtr(4,13,0xfffffffe,1,0xfffffffe,{4,0x42,0x1,13,0x55});
    p.frame({0x20009,2,52,0},wlfw);
    assert(pump.poll(kick,deliver)==2 && pump.doneIn==1 && pump.remoteCount()==0);
    p.frame({0x20009,3,20,32},std::vector<uint8_t>(other.begin(),other.begin()+20));
    assert(pump.poll(kick,deliver)==1 && delivered.size()==2);
    p.frame({0x2000c,3,32,0},std::vector<uint8_t>(other.begin()+20,other.end()));
    assert(pump.poll(kick,deliver)==1 && delivered.size()==3 && delivered[2]==other);
    const int w=qcom_qrtr_find_remote(&q,0x45);
    assert(q.remote_count==2 && w>=0 && q.remote[w].instance==0x301 && q.remote[w].node==13 && q.remote[w].port==0x1234);
    assert(qcom_qrtr_find_remote(&q,0x42)>=0 && pump.dataIn==3 && !pump.dropped);
    while(!p.empty())p.take();

    // Data on an intent we never advertised is dropped; a CLOSE stops the pump; garbage stays queued.
    p.frame({0x20009,9,4,0},{1,2,3,4});
    assert(pump.poll(kick,deliver)==1 && pump.dropped==1);
    p.frame({0x20063,0});
    assert(pump.poll(kick,deliver)==-2 && p.d[2]!=p.d[3]);
    p.d[2]=p.d[3];
    p.frame({0x20003,0});
    assert(pump.poll(kick,deliver)==-4 && pump.closed);

    // A full TX FIFO: the send waits and asks for READ_NOTIF once.
    Wpss f;
    WpssIpcrtrPump tight(f.v,2,buffers);
    f.frame({0x20005,1,1024,7});
    assert(tight.poll(kick,deliver)==1 && tight.remoteCount()==1);
    f.d[0]=(f.d[1]+64)%sizeof f.tx; // 64 bytes free
    assert(tight.send(hello.data(),52,kick)==1);
    assert(f.tx[f.d[1]/4-2]==13);
    f.d[0]=f.d[1];
    assert(tight.send(hello.data(),52,kick)==0 && tight.sent==1);
    assert(tight.send(hello.data(),52,kick)==1); // the only intent is busy
}
