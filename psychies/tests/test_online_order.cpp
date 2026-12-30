// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#include "net/online/net-events.hpp"
#include "net/online/session-lifecycle.hpp"
#include "coop/world-order.hpp"
#include "coop/frame-util.hpp"
#include <cstdio>
#include <random>
#include <vector>
using namespace coop::world;
static int passed=0,failed=0;
#define CHECK(x) do { if(x) ++passed; else { ++failed; std::printf("failed at %d\n",__LINE__); } } while(0)
struct Packet { int due,to; size_t len; uint8_t buf[512]; };
struct Peer {
    NetEventChannel channel;
    ClipOrder clip{};
    int hits=0;
    void receive(const Packet& p) {
        channel.ReadBlock(p.buf,p.len,[&](uint8_t type,uint8_t,uint8_t,const uint8_t* data,uint8_t size){
            if (type==NEVT_COOP_WORLDOBJ && size==CoopWorldObjWireSize(1)) {
                CoopWorldObjList l{};
                std::memcpy(&l,data,size);
                if (!SameWorld(l.encEpoch,5,true)) return;
                const auto& a=l.items[0];
                clip.Accept(a.seq,a.revision,(a.flags & kCoopWorldObjFinal)!=0);
            } else if (type==NEVT_COOP_HURT && size==sizeof(CoopHurtEvent)) {
                CoopHurtEvent h{};
                std::memcpy(&h,data,sizeof h);
                if (SameWorld(h.encEpoch,5,true)) ++hits;
            }
        });
    }
};
static bool simulate(unsigned seed) {
    Peer peers[2]{};
    for (auto& p:peers) p.channel.Reset();
    std::vector<Packet> flight;
    std::mt19937 rng(seed);
    for(int tick=0;tick<380;++tick) {
        const float now=1.f+.025f*tick;
        for(uint8_t i=0;i<2;++i) {
            auto& ch=peers[i].channel;
            if(tick<24) {
                const uint32_t epoch=tick<4?4u:5u;
                CoopWorldObjList l{};
                l.encEpoch=epoch; l.count=1;
                auto& a=l.items[0];
                a.seq=uint16_t(tick<4?100:tick<14?23:24);
                a.revision=uint16_t(tick+1);
                if(tick==13 || tick==23) a.flags=kCoopWorldObjFinal;
                ch.Queue(NEVT_COOP_WORLDOBJ,i,1-i,&l,uint8_t(CoopWorldObjWireSize(1)),now);
                CoopHurtEvent hit{epoch,1.f,22,0,0};
                ch.Queue(NEVT_COOP_HURT,i,1-i,&hit,sizeof hit,now);
            }
            Packet pkt{};
            pkt.to=1-i; pkt.due=tick+int(rng()%13);
            pkt.len=ch.WriteBlock(pkt.buf,sizeof pkt.buf,now);
            if(pkt.len<=2 || rng()%100<25) continue;
            flight.push_back(pkt);
            if(rng()%5==0) { pkt.due+=3; flight.push_back(pkt); }
        }
        for(auto it=flight.begin();it!=flight.end();) {
            if(it->due>tick) { ++it; continue; }
            peers[it->to].receive(*it);
            it=flight.erase(it);
        }
    }
    for(const auto& p:peers) if (p.hits!=20 || !p.clip.final || p.clip.seq!=24 ||
        p.clip.revision!=24 || p.channel.PendingCount()) return false;
    return true;
}
static void checkReliableWindow() {
    NetEventChannel rx, tx;
    unsigned deliveries=0;
    auto deliver=[&](uint32_t id) {
        uint8_t bytes[10]{0,1};
        std::memcpy(bytes+2,&id,sizeof id);
        bytes[6]=NEVT_COOP_HURT;
        rx.ReadBlock(bytes,sizeof bytes,[&](auto...){++deliveries;});
    };
    // Reuse the address. An old State arriving before the first new event
    // must not advance this connection's duplicate window or generate an ACK.
    auto receiveState = [&](uint64_t join, uint32_t id) {
        NetPacketHeader pkt{};
        pkt.type = static_cast<uint8_t>(NetPacketType::State);
        pkt.sessionNonce = join;
        uint8_t wire[sizeof(pkt)]{};
        std::memcpy(wire, &pkt, HeaderBytes(NetPacketType::State));
        uint64_t received{};
        std::memcpy(&received, wire+kHandshakePrefix, sizeof received);
        if (CurrentJoin(42, received)) deliver(id);
    };
    receiveState(41, 300000);
    CHECK(deliveries == 0);
    CHECK(NetEventExpireSeconds(NEVT_COOP_WORLDOBJ) == kEventExpireStateSeconds);
    receiveState(42, 1);
    receiveState(42, 1);
    CHECK(deliveries == 1);
    for (uint32_t id=3; id<=228600; ++id) deliver(id);
    deliver(1); // lost ACK, retry after the old 4096-event window
    CHECK(deliveries==228599);
    deliver(2); // late first arrival must still be delivered once
    deliver(2);
    CHECK(deliveries==228600);
    rx.Reset();
    deliveries=0;
    for (uint32_t id : {0xfffffffeu,1u,0u,0xffffffffu,1u,0xfffffffeu}) deliver(id);
    CHECK(deliveries==4);
    deliver(262145);
    deliver(1);
    CHECK(deliveries==5);
    rx.Reset();
    for (uint32_t id=1; id<=255; ++id) {
        tx.Queue(NEVT_COOP_HURT,1,0,nullptr,0,1.f);
        deliver(id);
    }
    uint8_t data[kMaxEventPayload]{};
    rx.Queue(NEVT_COOP_ENEMY,0,1,data,sizeof data,1.f);
    uint8_t out[1024];
    unsigned received=0;
    auto flush=[&](size_t capacity) {
        auto n=rx.WriteBlock(out,capacity,1.f);
        CHECK(n<=capacity && n>=2);
        tx.ReadBlock(out,n,[&](auto...){++received;});
    };
    flush(sizeof out);
    CHECK(received==1 && tx.PendingCount()==52);
    flush(128);
    CHECK(tx.PendingCount()==21);
    flush(128);
    CHECK(received==1 && tx.PendingCount()==0);
}

static void checkReliableBurst() {
    NetEventChannel tx, rx;
    uint8_t data[kMaxEventPayload]{}, block[1024]{};
    for (int i=0; i<28; ++i)
        tx.Queue(NEVT_COOP_ENEMY,0,1,data,sizeof data,1.f);
    tx.Queue(NEVT_COOP_WARNING,0,1,data,sizeof data,1.f);
    int delivered=0;
    auto receive=[&](size_t n) {
        rx.ReadBlock(block,n,[&](auto...){ ++delivered; });
    };
    // Delay reverse traffic through the retry deadline. The last event
    // must still get its first transmission before the warning expires.
    for (int i=0; i<8; ++i) {
        const auto n=tx.WriteBlock(block,sizeof block,1.f + i/60.f);
        receive(n);
        receive(n);
    }
    CHECK(delivered==29);
    const auto n=rx.WriteBlock(block,sizeof block,1.2f);
    CHECK(block[0]==29 && n==2+4*29);
    tx.ReadBlock(block,n,[](auto...){});
    CHECK(tx.PendingCount()==0);

    // A duplicate after ACK flush must generate a fresh ACK if the first was lost.
    tx.Reset();
    rx.Reset();
    tx.Queue(NEVT_COOP_ENEMY,0,1,nullptr,0,0.f);
    receive(tx.WriteBlock(block,sizeof block,0.f));
    CHECK(tx.WriteBlock(block,sizeof block,0.01f)==2);
    CHECK(rx.WriteBlock(block,sizeof block,0.02f)==6);
    receive(tx.WriteBlock(block,sizeof block,0.11f));
    CHECK(delivered==30 && rx.WriteBlock(block,sizeof block,0.12f)==6);

    // A queued ID 0 and an ID colliding with it must both be acknowledged.
    rx.Reset();
    for (uint32_t id : {0u, 1024u, 0xffffffffu}) {
        uint8_t event[10]={0,1};
        std::memcpy(event+2,&id,4);
        rx.ReadBlock(event,sizeof event,[](auto...){});
    }
    for (uint32_t expected : {0u, 1024u, 0xffffffffu}) {
        CHECK(rx.WriteBlock(block,6,1.f)==6 && block[0]==1);
        uint32_t id;
        std::memcpy(&id,block+1,4);
        CHECK(id==expected);
    }

    // Expiration of the resume ID must advance to the next unsent event.
    tx.Reset();
    tx.Queue(NEVT_COOP_ENEMY,0,1,nullptr,0,1.f);
    tx.Queue(NEVT_COOP_WARNING,0,1,nullptr,0,1.f);
    tx.Queue(NEVT_COOP_ENEMY,0,1,nullptr,0,1.f);
    CHECK(tx.WriteBlock(block,10,1.f)==10);
    CHECK(tx.WriteBlock(block,10,1.3f)==10 && tx.ExpiredCount()==1);
    uint32_t resumed;
    std::memcpy(&resumed,block+2,4);
    CHECK(resumed==3);

    // after a 1 s stall old sounds and shots are dropped, a kill and a voice line still go out
    tx.Reset();
    for (uint8_t type : {NEVT_COOP_SFX,NEVT_COOP_FOOTSTEP,NEVT_COOP_ANIMSFX,NEVT_COOP_OBJSFX,NEVT_COOP_ENEMY_FIRE,NEVT_FIRE_SHOT,NEVT_COOP_ENEMY,NEVT_COOP_VOX})
        tx.Queue(type,0,1,nullptr,0,1.f);
    tx.WriteBlock(block,sizeof block,1.4f);
    CHECK(tx.PendingCount()==8);
    tx.WriteBlock(block,sizeof block,2.f);
    CHECK(tx.PendingCount()==2 && tx.ExpiredCount()==6);
}

static void FrameChecks() {
    using namespace coop::frame;
    for (float step : {1.f/30, 1.f/60}) {
        CHECK(NextSend(1.f, 1.5f, step) == 1.5f + step);
        CHECK(NextSend(1.f, 1.f + step, step) > 1.f + step);
        CHECK(NextSend(1.f, 1.001f, step) == 1.f + step);
    }
    CHECK(PoseRootOk(1,2,3,1));
    CHECK(!PoseRootOk(1,2,3,0) && !PoseRootOk(1,2,3,1.21f));
    CHECK(!PoseRootOk(NAN,0,1,1) && !PoseRootOk(1,2,3,NAN));
    CHECK(!Stall(.999f) && Stall(1.f) && Stall(3.74f));
    CHECK(!BackpackHello(false,false,false,5,2));
    CHECK(BackpackHello(true,false,false,5,2));
    CHECK(!BackpackHello(true,true,false,5,2));
    CHECK(!BackpackHello(true,false,true,5,2));
    std::atomic<uintptr_t> fn{0};
    int calls = 0;
    auto get = [&]() -> uintptr_t { return ++calls == 1 ? 0 : 42; };
    CHECK(!Native(fn,get) && Native(fn,get)==42 && Native(fn,get)==42 && calls==2);
    Regions cache;
    CHECK(!cache.Has(100,120,false,1000));
    for (int i=1;i<=8;++i) cache.Add(i*100,i*100+50,i==2);
    CHECK(cache.Has(100,150,false,1001) && !cache.Has(100,150,true,1001));
    CHECK(cache.Has(200,250,true,1001) && !cache.Has(200,251,false,1001));
    CHECK(!cache.Has(200,10,false,1001));
    cache.Add(900,950,true);
    CHECK(!cache.Has(100,110,false,1002) && cache.Has(900,910,true,1002));
    CHECK(!cache.Has(900,910,true,1250));

    // migrated ticks reuse validated ranges, never extending expiry.
    TickReadCache shared;
    Regions workerA, workerB;
    {
        TickReadCache::Lease first(shared);
        auto& table = first.Reads(workerA);
        CHECK(!table.Has(100,110,false,2000));
        table.Add(100,150,false);
        TickReadCache::Lease overlapping(shared);
        CHECK(&overlapping.Reads(workerB) == &workerB);
        CHECK(!overlapping.Reads(workerB).Has(100,110,false,2001));
    }
    {
        TickReadCache::Lease migrated(shared);
        auto& table = migrated.Reads(workerB);
        CHECK(table.Has(100,110,false,2249));
        CHECK(!table.Has(100,110,true,2249) && !table.Has(100,151,false,2249));
        CHECK(!table.Has(100,110,false,2250));
    }
}

int main() {
    FrameChecks();
    {
        NetEventChannel tx, rx;
        tx.Queue(NEVT_COOP_AUDIOSTATE,0,1,nullptr,0,1.f);
        rx.Queue(NEVT_COOP_WARNING,1,0,nullptr,0,1.f);
        PlayerNetState st{};
        const auto discard = [](auto...) {};
        const auto bytes = tx.WriteBlock(st.eventBuf, sizeof st.eventBuf, 1.f);
        rx.ReadBlock(st.eventBuf, bytes, discard);
        CHECK(rx.HasAcks() && tx.PendingCount() == 1);
        CHECK(!rx.WriteBlock(st.eventBuf, 5, 1.f, true) && rx.HasAcks());
        st.eventBytes = uint16_t(rx.WriteBlock(st.eventBuf, sizeof st.eventBuf, 1.f, true));
        CHECK(st.eventBytes == 6 && !rx.HasAcks() && rx.PendingCount() == 1);
        CHECK(NetEventChannel::AckOnlyState(st, 0));
        CHECK(!NetEventChannel::AckOnlyState(st, 1));
        st.rotW = 1;
        CHECK(!NetEventChannel::AckOnlyState(st, 0));
        tx.ReadBlock(st.eventBuf, st.eventBytes, discard);
        CHECK(!tx.PendingCount());
        CHECK(!rx.WriteBlock(st.eventBuf, sizeof st.eventBuf, 1.f, true));
    }
    {   // early kill and weapon must survive while unrelated events drain.
        NetEventChannel tx, rx;
        uint8_t block[1024]{}, kill[4+sizeof(CoopEnemyEntry)]{};
        uint32_t epoch = 1;
        std::memcpy(kill, &epoch, 4);
        CoopEnemyWeaponEvent weapon{1, 43, 44};
        tx.Queue(NEVT_COOP_ENEMY,0,1,kill,sizeof kill,0.f);
        tx.Queue(NEVT_COOP_WARNING,0,1,nullptr,0,0.f);
        tx.Queue(NEVT_COOP_ENEMY_WEAPON,0,1,&weapon,sizeof weapon,0.f);
        int deliveries=0, alerts=0;
        auto take=[&](uint8_t type,auto...){if(type==NEVT_COOP_WARNING) ++alerts; else ++deliveries;};
        size_t len=tx.WriteBlock(block,sizeof block,0.f);
        rx.ReadBlock(block,len,take,1);
        CHECK(!deliveries && alerts==1 && rx.HasAcks());
        len=rx.WriteBlock(block,sizeof block,.01f,true);
        tx.ReadBlock(block,len,take);
        CHECK(tx.PendingCount()==2);
        len=tx.WriteBlock(block,sizeof block,1.f);
        rx.ReadBlock(block,len,take,1);
        CHECK(!deliveries && !rx.HasAcks());
        len=tx.WriteBlock(block,sizeof block,1.4f);
        rx.ReadBlock(block,len,take,0);
        rx.ReadBlock(block,len,take,0);
        CHECK(deliveries==2 && alerts==1);
        len=rx.WriteBlock(block,sizeof block,1.5f,true);
        tx.ReadBlock(block,len,take);
        CHECK(!tx.PendingCount());
        CHECK(!WaitForEnemyEpoch(NEVT_COOP_ENEMY,kill,sizeof kill,2));
        CHECK(!WaitForEnemyEpoch(NEVT_COOP_ENEMY,kill,3,1));
        CHECK(!WaitForEnemyEpoch(NEVT_COOP_ENEMY_FIRE,kill,sizeof kill,1));
        // w36h: a partner that joined again counts from 1 for a moment: what is sent only once waits for the host's round 3 as well, an old round never waits
        CoopEnemyStatusEvent status{}; status.encEpoch=3; const CoopCaptureEvent safe{3,1}; const CoopEncEndEvent over{3,1}; CoopGoreEvent gore{}; gore.encEpoch=3;
        const auto waits=[](uint8_t type,const auto& e,uint32_t next){ return WaitForEnemyEpoch(type,reinterpret_cast<const uint8_t*>(&e),sizeof e,next); };
        for (uint32_t next : { 1u, 3u }) CHECK(waits(NEVT_COOP_ENEMY_STATUS,status,next) && waits(NEVT_COOP_GORE,gore,next) && waits(NEVT_COOP_CAPTURE,safe,next) && waits(NEVT_COOP_ENC_END,over,next));
        for (uint32_t next : { 0u, 4u }) CHECK(!waits(NEVT_COOP_ENEMY_STATUS,status,next) && !waits(NEVT_COOP_GORE,gore,next) && !waits(NEVT_COOP_CAPTURE,safe,next) && !waits(NEVT_COOP_ENC_END,over,next));
        // state given up after 30 s is counted (it is said again), a footstep is not
        NetEventChannel lost; lost.Queue(NEVT_COOP_ENC_END,0,kBroadcastSlot,&over,sizeof over,0.f); lost.Queue(NEVT_COOP_FOOTSTEP,0,kBroadcastSlot,&over,sizeof over,0.f);
        lost.WriteBlock(block,sizeof block,29.f); CHECK(lost.ExpiredCount()==1 && lost.StatesGivenUp()==0);
        lost.WriteBlock(block,sizeof block,31.f); CHECK(lost.ExpiredCount()==2 && lost.StatesGivenUp()==1); lost.Reset(); CHECK(lost.StatesGivenUp()==0);
    }
    checkReliableBurst();
    checkReliableWindow();
    CHECK(HeaderBytes(NetPacketType::Hello) == 12 && HeaderBytes(NetPacketType::Reject) == 12);
    CHECK(HeaderBytes(NetPacketType::State) == 20 && HeaderBytes(NetPacketType::AnimCmd) == 20);
    CHECK(CurrentJoin(0x100000001ull, 0x100000001ull));
    CHECK(!CurrentJoin(0, 0) && !CurrentJoin(0x100000001ull, 1));
    {
        net::session::lifecycle::ControlOrder control;
        CHECK(control.Accept(0) && control.Accept(0)); // legacy protocol 90
        const auto first=control.Next();
        const auto second=control.Next();
        CHECK(control.Accept(second));
        CHECK(!control.Accept(first) && !control.Accept(second) && !control.Accept(0));
        control={};
        CHECK(control.Accept(first)); // new join
        control.tx=control.rx=0xffffffffu;
        CHECK(control.Next()==1 && control.Accept(1) && !control.Accept(0xffffffffu));
    }
    CHECK(ClassifyHello(0, 0, false) == HelloAction::Ignore);
    CHECK(ClassifyHello(10, 0, false) == HelloAction::Join);
    CHECK(ClassifyHello(10, 10, true) == HelloAction::Refresh);
    CHECK(ClassifyHello(10, 10, false) == HelloAction::Ignore);
    CHECK(ClassifyHello(11, 10, true) == HelloAction::Join);
    CHECK(ClassifyHello(10, 11, true) == HelloAction::Ignore);
    {
        NetEventChannel tx, rx;
        for (auto type : {NEVT_COOP_BOSS_IGC, NEVT_COOP_SUPPLYDROP, NEVT_COOP_GLASS})
            tx.Queue(type, 1, 0, nullptr, 0, 1.f);
        Packet block{};
        block.len = tx.WriteBlock(block.buf, sizeof block.buf, 31.f);
        CHECK(tx.PendingCount() == 3 && tx.ExpiredCount() == 0);
        int delivered = 0;
        auto receive = [&] {
            rx.ReadBlock(block.buf, block.len, [&](auto...){ ++delivered; });
        };
        receive();
        receive();
        CHECK(delivered == 3);
        rx.Reset();
        receive();
        CHECK(delivered == 6);
        tx.WriteBlock(block.buf, sizeof block.buf, 31.1f);
        CHECK(tx.PendingCount() == 0 && tx.ExpiredCount() == 3);
    }
    ClipOrder c{};
    CHECK(!c.Accept(1,0,false));
    CHECK(c.Accept(65535,1,false));
    CHECK(c.Accept(65535,5,true));
    CHECK(!c.Accept(65535,6,false));
    CHECK(c.Accept(0,1,false));
    CHECK(!c.Accept(65535,7,true));
    CHECK(!c.Accept(0,1,false));
    CHECK(c.Accept(0,4,false));
    CHECK(!c.Accept(0,3,false));
    CHECK(!SameWorld(0,0,true) && SameWorld(0,0,false));
    CHECK(!SameWorld(4,5,true) && SameWorld(5,5,true));
    for(unsigned seed=1;seed<=256;++seed) CHECK(simulate(seed));
    {   // lobby-gone drop (net-session.cpp Update)
        using namespace net::session::lifecycle;
        bool was=false;
        CHECK(!LobbyPartnerLeft(0,0,was,100.f) && !was);          // UDP / relay peer: never
        CHECK(!LobbyPartnerLeft(7,0,was,100.f) && !was);          // never the lobby partner (no lobby): never
        CHECK(!LobbyPartnerLeft(7,9,was,100.f) && !was);          // another member is the partner: never latched
        CHECK(!LobbyPartnerLeft(7,7,was,0.f) && was);             // seen as the partner: latched
        CHECK(!LobbyPartnerLeft(7,0,was,0.5f));                   // left the lobby but still sending (lobby list lag): kept
        CHECK(!LobbyPartnerLeft(7,0,was,1.9f));
        CHECK(LobbyPartnerLeft(7,0,was,2.0f));                    // left and quiet 2 s: gone
        CHECK(!LobbyPartnerLeft(7,7,was,30.f));                   // still the partner (loading, quiet): only the 45 s timeout
    }
    {   // a newer state replaces the one not acknowledged yet: only the last weapon of an enemy and our last gun parts are left
        NetEventChannel tx, rx;
        const auto weapon = [&](uint32_t npc, uint32_t w) { CoopEnemyWeaponEvent e{}; e.encEpoch = 1; e.npc = npc; e.weapon = w; tx.Queue(NEVT_COOP_ENEMY_WEAPON, 0, 1, &e, sizeof e, 0.0f); };
        weapon(7, 1); weapon(8, 5); weapon(7, 2);
        const uint8_t a = 1, b = 2, door = 3;
        tx.Queue(NEVT_COOP_WEAPON_MODS, 0, 1, &a, 1, 0.0f); tx.Queue(NEVT_COOP_WEAPON_MODS, 0, 1, &b, 1, 0.0f);
        tx.Queue(NEVT_OPEN_DOOR, 0, 1, &door, 1, 0.0f); tx.Queue(NEVT_OPEN_DOOR, 0, 1, &door, 1, 0.0f);   // all others stay
        uint8_t buf[1200];
        int got = 0, w7 = 0, w8 = 0, parts = 0;
        rx.ReadBlock(buf, tx.WriteBlock(buf, sizeof buf, 0.0f), [&](uint8_t type, uint8_t, uint8_t, const uint8_t* data, uint8_t) {
            ++got;
            if (type == NEVT_COOP_WEAPON_MODS) parts = parts * 10 + data[0];
            if (type != NEVT_COOP_ENEMY_WEAPON) return;
            CoopEnemyWeaponEvent x; memcpy(&x, data, sizeof x);
            (x.npc == 7 ? w7 : w8) = static_cast<int>(x.weapon);
        });
        CHECK(got == 5 && w7 == 2 && w8 == 5 && parts == 2);
    }
    {   // rejoin after a timeout (coop.cpp SteamLobbyTick)
        using net::session::lifecycle::Rejoin;
        Rejoin r;
        CHECK(!r.Take(true,true,true));                           // no timeout (goodbye, reject, F6): never
        r.OnTimeout();
        CHECK(!r.Take(false,true,true));                          // the old session is still being torn down
        CHECK(!r.Take(true,false,true));                          // the host is not heard yet
        CHECK(r.Take(true,true,true) && !r.Take(true,true,true)); // heard: once
        r.OnTimeout();
        CHECK(!r.Take(true,true,false) && !r.Take(true,true,true)); // he left the run meanwhile: his next run is not ours
        r.OnTimeout();
        CHECK(r.Take(true,true,true));
        r.OnTimeout();
        CHECK(!r.Take(true,true,true));                           // three in a row without a connection: give up
        r = {};                                                   // connected
        r.OnTimeout();
        CHECK(r.Take(true,true,true));
    }
    std::printf("online order tests: %d passed, %d failed\n",passed,failed);
    return failed!=0;
}
