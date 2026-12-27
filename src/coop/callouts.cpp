// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#include "coop/callouts.hpp"
#include "coop/callout-logic.hpp"
#include "coop/coop.hpp"
#include "coop/audiosync.hpp"
#include "coop/enemysync.hpp"
#include "engine/script.hpp"
#include "coop/downed.hpp"
#include "net-player.hpp"
#include "net-engine.hpp"
#include "net-session.hpp"
#include "net-protocol.hpp"
#include "log.hpp"
#include "safe-mem.hpp"
#include <Windows.h>
#include <algorithm>
#include <bit>
#include <cstring>

namespace coop::callouts {
namespace {
struct Context : PeerContext {
    uint32_t lastRequest{};
    uint64_t scanAt{}, askAt{}, speakAt{}, lastEnemy{}, repeatAt{}, candidate{};
    float previousRange{};
    Warning asked{}, incoming{};
    uint64_t askedAt{}, incomingAt{}, ray{}, candidateAt{};
    Cue candidateCue{};
};
Context g;
Speech speech; // retain only a short duplicate-suppression record across resets
void CancelPending() {
    g.incoming={}; g.asked={}; g.candidate=0; g.ray=0;
    speech.retired=true;
}
uint32_t serial;
constexpr auto player = SID("player");
bool Alive(uint64_t n) {
    return n && n != ~0ull && ENTITY::DOES_EXIST(n) && DC::Call<"character-is-dead?">(n)==0;
}
bool Ready(const NetPlayer& p) {
    const float age=p.SecondsSinceLastPacket(net::session::Now());
    return p.active && !p.isLocal && p.hasState && p.spawned &&
        p.State().health>0 && age>=0 && age<=.25f &&
        downed::SelfState()==downed::State::Up && downed::PartnerState()==downed::State::Up && !downed::Reviving() &&
        Alive(player) && Alive(p.npcSid);
}
bool Facing(float dx, float dz, Cue& cue) {
    const auto loc=CAMERA::GET_CAMERA_LOCATOR();
    if (!loc || loc==~0ull) return false;
    const auto rot=DC::Call<"get-locator-rotation">(loc);
    if (!San(rot)) return false;
    Quaternion q{};
    if (!SafeRW(rot,&q,sizeof q,false)) return false;
    if (!ValidCamera(q.x,q.y,q.z,q.w)) return false;
    const float fx=2*(q.x*q.z+q.w*q.y), fz=1-2*(q.x*q.x+q.y*q.y);
    cue=Direction(fx,fz,dx,dz);
    return fx*dx+fz*dz > .55f*std::hypot(dx,dz);
}
// The listener's machine owns the attack. Only ask about enemies actually targeting us.
Cue Threat(uint64_t npc, float& range) {
    if (!Alive(npc) || enemies::IsClientOwned(npc)==net::session::IsHost() ||
        DC::Call<"npc-get-target">(npc)!=player) return Cue::None;
    const auto me=LOCATOR::GET_TRANSFORM(player).Position;
    const auto en=LOCATOR::GET_TRANSFORM(npc).Position;
    const float dx=en.x-me.x, dz=en.z-me.z;
    range=std::hypot(dx,dz);
    if (!(range<=7.f && std::abs(en.y-me.y)<2.25f)) return Cue::None;
    Cue cue=Cue::None;
    Facing(dx,dz,cue);
    return cue;
}
bool VisibleCandidate(const NetPlayer& p, const Warning& w) {
    const auto enemiesHere=FEDRA::GET_ALL_ENEMIES();
    if (std::find(enemiesHere.begin(),enemiesHere.end(),w.enemy)==enemiesHere.end() ||
        !Alive(w.enemy) || w.enemy==p.npcSid || w.enemy==player) return false;
    const auto me=LOCATOR::GET_TRANSFORM(player).Position;
    const auto en=LOCATOR::GET_TRANSFORM(w.enemy).Position;
    const auto& s=p.State();
    if (!ValidCamera(s.camRotX,s.camRotY,s.camRotZ,s.camRotW)) return false;
    Cue ignored{};
    if (!(std::hypot(en.x-me.x,en.z-me.z)<18.f && std::abs(en.y-me.y)<4.f &&
          std::hypot(en.x-s.posX,en.z-s.posZ)<9.f && std::abs(en.y-s.posY)<3.f &&
          Facing(en.x-me.x,en.z-me.z,ignored))) return false;
    return Direction(2*(s.camRotX*s.camRotZ+s.camRotW*s.camRotY),
        1-2*(s.camRotX*s.camRotX+s.camRotY*s.camRotY),en.x-s.posX,en.z-s.posZ)==w.cue;
}
uint64_t Eye(uint64_t npc, float height) {
    const auto base=DC::Call<"get-object-locator">(npc);
    const auto up=MEMORY::ALLOC_VECTOR({0.f,height,0.f});
    return San(base) && San(up) ? DC::Call<"offset-locator">(base,up) : 0;
}
bool Clear(uint64_t ray, uint64_t enemy) {
    const auto raw=DC::Call<"wait-raycast-t">(ray);
    if (raw==~0ull) return false;
    const float t=std::bit_cast<float>(static_cast<uint32_t>(raw));
    if (!std::isfinite(t)) return false;
    if (t<0 || DC::Call<"wait-raycast-get-object">(ray)==enemy) return true;
    // Some hit jobs return the body or a joint instead of the character SID.
    const auto loc=DC::Call<"wait-raycast">(ray);
    if (!San(loc) || !ENTITY::DOES_EXIST(enemy)) return false;
    const auto hit=LOCATOR::GET_LOCATOR_POSITION(loc);
    const auto en=LOCATOR::GET_TRANSFORM(enemy).Position;
    return std::hypot(hit.x-en.x,hit.z-en.z)<.45f && std::abs(hit.y-en.y-1.1f)<.65f;
}
void Speak(const NetPlayer& p, uint64_t now) {
    if (!g.incoming.id || now<g.speakAt) return;
    const auto w=g.incoming;
    if (now-g.incomingAt>250 || !VisibleCandidate(p,w) || DC::Call<"is-speaking?">(player)!=0 ||
        MELEE::GET_CURRENT_MELEE_ACTION(player)!=0) { g.incoming={}; g.ray=0; return; }
    const bool prone=DC::Call<"player-is-prone?">()==1;
    const bool crouch=DC::Call<"player-is-crouched?">()==1;
    if (!g.ray) {
        const auto from=Eye(player,prone?.35f:crouch?1.f:1.45f), to=Eye(w.enemy,1.1f);
        if (San(from) && San(to)) g.ray=DC::Call<"kick-raycast">(from,to,player,6919ull);
        if (!g.ray || g.ray==~0ull) { g.ray=0; g.incoming={}; }
        return;
    }
    // A second tick in the same simulation frame can still see the current job
    // ring. Keep the request until readable, bounded by the 250 ms expiry above.
    const auto ray=g.ray;
    const int state=net::engine::RayJobState(ray);
    if (state==net::engine::kRayPending) return;
    g.ray=0; g.incoming={};
    if (state!=net::engine::kRayReadable || !Clear(ray,w.enemy)) return;
    const auto voice=audio::LocalVoice();
    const bool quiet=prone || crouch;
    const auto line=Line(voice,w.cue,quiet);
    if (!line) return;
    speech={w,now,false};
    speech.warning.voice=voice; speech.warning.line=line; speech.warning.quiet=quiet;
    g.speakAt=now+8000;
    DC::Call<"say">(player,line,2ull,0ull);
}
}
void Reset() { speech.retired=true; g={}; }
void Tick() {
    const auto epoch=enemies::EncounterEpoch();
    if (!epoch || !net::session::IsConnected()) { if (g.epoch) Reset(); return; }
    const auto route=net::session::ConnectionGeneration();
    const auto now=GetTickCount64();
    for (NetPlayer& p : NetPlayers::Remotes()) {
        if (!g.Matches(route,epoch,p.netSlot,p.npcSid)) {
            Reset(); g.route=route; g.epoch=epoch; g.slot=p.netSlot; g.partner=p.npcSid;
        }
        // A queued voice may still come back during the cooldown. Cancel it on
        // pause or departure before TickVox can relay the callback to the peer.
        const bool pendingVoice=speech.warning.id && !speech.retired && now-speech.at<=400;
        if (!g.incoming.id && !pendingVoice && (now<g.scanAt || now<g.askAt || now<g.speakAt)) return;
        if (!coop::InNoReturn() || coop::InNoReturnHub() || TIME::IS_GAME_PAUSED() || !Ready(p)) {
            CancelPending(); return;
        }
        Speak(p,now);
        if (now<g.scanAt || now<g.askAt || now<g.speakAt) return;
        g.scanAt=now+125;
        float best=8.f;
        uint64_t closest=0;
        Cue cue=Cue::None;
        for (auto npc:FEDRA::GET_ALL_ENEMIES()) {
            if (npc==p.npcSid || (npc==g.lastEnemy && now<g.repeatAt)) continue;
            float range{};
            const auto c=Threat(npc,range);
            if (c!=Cue::None && range<best) { best=range; closest=npc; cue=c; }
        }
        if (StableApproach(g.candidate,closest,now-g.candidateAt,g.candidateCue,cue,g.previousRange,best)) {
            if (!++serial) ++serial;
            g.asked={closest,0,0,g.epoch,serial,cue,0}; g.askedAt=now;
            net::session::SendEvent(NEVT_COOP_WARNING,g.asked,static_cast<uint8_t>(g.slot));
            g.askAt=now+1400; g.candidate=0;
        } else { g.candidate=closest; g.candidateCue=cue; g.candidateAt=now; g.previousRange=best; }
        return;
    }
    Reset();
}
void OnWarning(uint8_t slot,const uint8_t* data,uint8_t size) {
    if (!data || size!=sizeof(Warning) || slot>=kMaxNetPlayers || slot!=g.slot ||
        g.route!=net::session::ConnectionGeneration() ||
        !net::session::IsConnected()) return;
    if (TIME::IS_GAME_PAUSED() || !coop::InNoReturn() || coop::InNoReturnHub()) { CancelPending(); return; }
    Warning w{}; std::memcpy(&w,data,sizeof w);
    if (!w.id || !w.epoch || w.epoch!=g.epoch || w.epoch!=enemies::EncounterEpoch() ||
        !w.enemy || w.cue<Cue::Left || w.cue>Cue::Behind || w.quiet>1) return;
    const auto now=GetTickCount64();
    if (!w.line && !w.voice) {
        if (w.quiet || !Newer(w.id,g.lastRequest)) return;
        g.lastRequest=w.id;
        if (now>=g.speakAt) { g.incoming=w; g.incomingAt=now; g.ray=0; }
        return;
    }
    float range{};
    if (!w.line || w.enemy!=g.asked.enemy || w.cue!=g.asked.cue || w.line!=Line(w.voice,w.cue,w.quiet!=0) ||
        NetPlayers::BySlot(slot).npcSid!=g.partner || !Ready(NetPlayers::BySlot(slot)) || !Current(w.epoch,w.id,g.epoch,g.asked.id,now-g.askedAt,w.cue,Threat(w.enemy,range))) return;
    g.asked={}; g.speakAt=now+6000; g.lastEnemy=w.enemy; g.repeatAt=now+18000; g.askAt=now+8000;
    audio::PlayPartnerWarning(slot,w.line,w.voice);
}
bool ForwardIfWarning(uint64_t line,uint64_t voice) {
    const auto result=speech.Match(line,voice,GetTickCount64(),g.slot>=0 && g.epoch &&
        g.route==net::session::ConnectionGeneration() && g.epoch==enemies::EncounterEpoch() && speech.warning.epoch==g.epoch);
    if (result==Relay::Directed)
        net::session::SendEvent(NEVT_COOP_WARNING,speech.warning,static_cast<uint8_t>(g.slot));
    return result!=Relay::Ordinary;
}
void ReviveLift() {
    if (!net::session::IsConnected() || !g.epoch || !Alive(player) || DC::Call<"is-speaking?">(player)!=0) return;
    if (const auto line=Line(audio::LocalVoice(),Cue::Lift,false)) {
        DC::Call<"say">(player,line,2ull,0ull); // ordinary voice sync owns this one
        g.speakAt=GetTickCount64()+6000;
    }
}
}
