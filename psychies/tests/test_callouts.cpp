// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#include "coop/callout-logic.hpp"
#include "net/online/net-events.hpp"
#include <cstdio>
#include <limits>
using namespace coop::callouts;
static int passes=0, failures=0;
#define CHECK(x) do { if(x) ++passes; else { ++failures; std::printf("FAILED %d %s\n",__LINE__,#x); } } while(0)
int main() {
    const PeerContext prior{9,1,1,43};
    CHECK(prior.Matches(9,1,1,43));
    CHECK(!prior.Matches(11,1,1,43)); // two route switches in the same frame
    CHECK(!prior.Matches(9,2,1,43));
    CHECK(!prior.Matches(9,1,0,43));
    CHECK(!prior.Matches(9,1,1,44));
    CHECK(!PeerContext{}.Matches(0,0,-1,0));
    CHECK(Hash("abby")==0xFC149E83EE04ED53ull);
    CHECK(Hash("mel")==0x081D4519177948F1ull);
    CHECK(Hash("marlene")==0xAA8140708ED8383Dull);
    CHECK(Direction(0,1,3,0)==Cue::Left);
    CHECK(Direction(0,1,-3,0)==Cue::Right);
    CHECK(Direction(1,0,0,3)==Cue::Right);
    CHECK(Direction(1,0,-3,0)==Cue::Behind);
    CHECK(Direction(0,-1,0,-3)==Cue::None);
    CHECK(Direction(0,0,0,3)==Cue::None);
    CHECK(Direction(0,1,0,0)==Cue::None);
    CHECK(Direction(0,1,std::numeric_limits<float>::quiet_NaN(),0)==Cue::None);
    CHECK(Current(4,2,4,2,650,Cue::Left,Cue::Left));
    CHECK(!Current(4,2,4,2,651,Cue::Left,Cue::Left));
    CHECK(!Current(4,2,4,2,20,Cue::Left,Cue::Right));
    CHECK(!Current(4,2,5,2,20,Cue::Left,Cue::Left));
    CHECK(!Current(4,2,4,3,20,Cue::Left,Cue::Left));
    CHECK(ValidCamera(0,0,0,1));
    CHECK(!ValidCamera(0,0,0,0));
    CHECK(!ValidCamera(0,0,0,std::numeric_limits<float>::quiet_NaN()));
    CHECK(!ValidCamera(0,1,0,1));
    CHECK(StableApproach(3,3,125,Cue::Left,Cue::Left,5.f,4.5f));
    CHECK(!StableApproach(3,3,125,Cue::Left,Cue::Right,5.f,4.5f));
    CHECK(!StableApproach(3,3,301,Cue::Left,Cue::Left,5.f,2.f));
    CHECK(!StableApproach(3,4,125,Cue::Left,Cue::Left,5.f,2.f));
    CHECK(!StableApproach(3,3,125,Cue::Left,Cue::Left,5.f,5.f));
    Speech s{{1,2,3,4,5,Cue::Left,0},100,false};
    CHECK(s.Match(9,2,110,true)==Relay::Ordinary);
    CHECK(s.Match(3,2,120,true)==Relay::Directed);
    CHECK(s.Match(3,2,125,true)==Relay::Suppress); // worker duplicate
    CHECK(s.Match(3,2,2100,true)==Relay::Ordinary);
    s.retired=false;
    CHECK(s.Match(3,2,200,false)==Relay::Suppress); // partner or epoch changed
    CHECK(s.Match(3,2,250,true)==Relay::Suppress); // late callback after reconnect
    s.retired=false;
    CHECK(s.Match(3,2,501,true)==Relay::Suppress); // outside response window
    s.retired=true; // paused while waiting for the engine voice job
    CHECK(s.Match(3,2,175,true)==Relay::Suppress);
    CHECK(Newer(1,0xffffffffu));
    CHECK(!Newer(7,7) && !Newer(6,7) && !Newer(0,7));
    CHECK(Line(0,Cue::Danger,false)==0);
    CHECK(Line(Hash("unknown"),Cue::Left,false)==0);
    const char* names[]={"ellie","abby","bill","marlene","dina","jesse","joel","lev","manny","mel","tommy","yara"};
    for (int i=0;i<12;++i) {
        const auto v=Hash(names[i]);
        const auto general=(i==7 || i==9)?0x87D130BE4129B977ull:0x42B6DF67C1EAD4EAull;
        const bool side=i>=4 && i!=8;
        CHECK(Line(v,Cue::Danger,false)==general);
        CHECK(Line(v,Cue::Left,false)==(side?0x74CC0BBED5E4AF15ull:general));
        CHECK(Line(v,Cue::Right,false)==(side?0xA3016A431F32EB4Eull:general));
        CHECK(Line(v,Cue::Behind,false)==(i>=4?0x5B1AE7CA72B7C182ull:general));
        CHECK(Line(v,Cue::Left,true)==(i>=4?0x74B4F7BED5D1AE38ull:0));
        CHECK(Line(v,Cue::Right,true)==(i>=4?0xA3185A431F45AEFFull:0));
        CHECK(Line(v,Cue::Behind,true)==0);
        CHECK(Line(v,Cue::Lift,false)==(i>=4 && i!=10?0xC729EBDB43E80A55ull:0));
    }
    CoopDoorList doors{};
    doors.world=2; doors.epoch=7; doors.count=12;
    CHECK(DoorListMatches(doors,198,2,7));
    CHECK(!DoorListMatches(doors,198,2,8));
    CHECK(!DoorListMatches(doors,198,1,0));
    CHECK(!DoorListMatches(doors,197,2,7));
    doors.epoch=0;
    CHECK(!DoorListMatches(doors,198,2,0));
    doors.world=1;
    CHECK(DoorListMatches(doors,198,1,0));
    NetEventChannel from{},to{};
    from.Reset(); to.Reset();
    Warning w{42,0,0,9,123,Cue::Left,0};
    from.Queue(NEVT_COOP_WARNING,1,0,&w,sizeof w,1.f);
    uint8_t buf[512]{};
    int received=0;
    auto deliver=[&](float t) {
        const auto len=from.WriteBlock(buf,sizeof buf,t);
        to.ReadBlock(buf,len,[&](uint8_t type,uint8_t sender,uint8_t target,const uint8_t* bytes,uint8_t size){
            ++received;
            CHECK(type==NEVT_COOP_WARNING && sender==1 && target==0);
            CHECK(size==sizeof w && std::memcmp(bytes,&w,sizeof w)==0);
        });
    };
    from.WriteBlock(buf,sizeof buf,1.f); // lose first request
    deliver(1.11f); deliver(1.23f); // second delivery must be deduplicated
    CHECK(received==1);
    deliver(1.26f);
    CHECK(from.PendingCount()==0 && from.ExpiredCount()==1);
    ++w.id;
    from.Queue(NEVT_COOP_WARNING,1,0,&w,sizeof w,2.f);
    deliver(2.4f);
    CHECK(received==1 && from.ExpiredCount()==2);
    std::printf("callout tests: %d passed, %d failed\n",passes,failures);
    return failures!=0;
}
