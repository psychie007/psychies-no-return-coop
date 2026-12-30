// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
// Offline tests for src/coop/lobby.cpp against a fake Steam (no game, no Steam client).
// Build and run: psychies\tests\run-tests.bat
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// ---------------------------------------------------------------- stubs the lobby code links to
namespace to1log { void Printf(const char*, ...) {} void HideName(const char*, const char*) {} void Hook(const char*, bool) {} }
namespace coop {
    std::string g_lastNote;
    std::vector<std::string> g_notes;
    bool g_inMenuToo = false;
    void Notify(const char* msg, bool menuToo) { g_lastNote = msg; g_notes.push_back(msg); g_inMenuToo = menuToo; }
}

namespace coop::link { bool g_heard = false; bool Heard() { return g_heard; } }   // the direct line to the partner

#include "net-steam.hpp"

// ---------------------------------------------------------------- fake Steam
namespace fake {
    struct Lobby { uint64_t owner = 0; std::vector<uint64_t> members; std::map<std::string, std::string> data; bool joinable = false; };
    std::map<uint64_t, Lobby> lobbies;
    struct Call { int cb; std::vector<uint8_t> result; bool done = false, failed = false; };
    std::map<uint64_t, Call> calls;
    uint64_t me = 1001, nextCall = 1, nextLobby = 900000;
    bool available = true, overlay = true;
    uint64_t joinRequest = 0, launchLobby = 0, lastJoinTarget = 0;
    int invitesOpened = 0, creates = 0, dataRequests = 0, memberAsks = 0;
    std::vector<uint64_t> left, closed;
    std::map<uint64_t, std::string> names{ { 1001, "Psych" }, { 2002, "Friend" } };

    void Reset()
    {
        lobbies.clear(); calls.clear(); left.clear(); closed.clear();
        me = 1001; nextCall = 1; nextLobby = 900000;
        available = overlay = true; joinRequest = launchLobby = lastJoinTarget = 0;
        invitesOpened = creates = dataRequests = 0;
        coop::g_notes.clear(); coop::g_lastNote.clear();
    }
    template <typename T> void Finish(uint64_t call, const T& r, bool failed = false)
    {
        Call& c = calls[call];
        c.result.assign(reinterpret_cast<const uint8_t*>(&r), reinterpret_cast<const uint8_t*>(&r) + sizeof(T));
        c.done = true; c.failed = failed;
    }
    uint64_t LastCall() { return nextCall - 1; }
    // The host's lobby as a friend sees it.
    uint64_t MakeHostLobby(uint64_t host, const char* mod, const char* ver)
    {
        const uint64_t id = nextLobby++;
        Lobby& l = lobbies[id];
        l.owner = host; l.members = { host };
        if (mod) l.data["psy_mod"] = mod;
        if (ver) l.data["psy_ver"] = ver;
        return id;
    }
    void EnterOk(uint64_t call, uint64_t lobby)
    {
        lobbies[lobby].members.push_back(me);
        net::steam::LobbyEnterResult r{}; r.lobby = lobby; r.response = net::steam::kEnterSuccess;
        Finish(call, r);
    }
}

namespace net::steam {
    uint64_t MyId() { return fake::me; }
    const char* FriendName(uint64_t id) { auto it = fake::names.find(id); return it != fake::names.end() ? it->second.c_str() : "?"; }
    bool LobbiesAvailable() { return fake::available; }
    uint64_t CreateLobby(int) { ++fake::creates; const uint64_t c = fake::nextCall++; fake::calls[c] = { kCbLobbyCreated }; return c; }
    uint64_t JoinLobby(uint64_t lobby) { fake::lastJoinTarget = lobby; const uint64_t c = fake::nextCall++; fake::calls[c] = { kCbLobbyEnter }; return c; }
    int PollCall(uint64_t call, void* out, int size, int cb)
    {
        auto it = fake::calls.find(call);
        if (it == fake::calls.end() || it->second.cb != cb) return -1;
        if (!it->second.done) return 0;
        if (it->second.failed || static_cast<int>(it->second.result.size()) != size) return -1;
        std::memcpy(out, it->second.result.data(), size);
        return 1;
    }
    void LeaveLobby(uint64_t lobby)
    {
        fake::left.push_back(lobby);
        auto it = fake::lobbies.find(lobby);
        if (it == fake::lobbies.end()) return;
        auto& m = it->second.members;
        for (size_t i = 0; i < m.size(); ++i) if (m[i] == fake::me) { m.erase(m.begin() + i); break; }
    }
    uint64_t LobbyOwner(uint64_t lobby) { auto it = fake::lobbies.find(lobby); return it != fake::lobbies.end() ? it->second.owner : 0; }
    int LobbyMemberCount(uint64_t lobby) { ++fake::memberAsks; auto it = fake::lobbies.find(lobby); return it != fake::lobbies.end() ? static_cast<int>(it->second.members.size()) : 0; }
    uint64_t LobbyMember(uint64_t lobby, int i) { auto it = fake::lobbies.find(lobby); return (it != fake::lobbies.end() && i < static_cast<int>(it->second.members.size())) ? it->second.members[i] : 0; }
    bool SetLobbyData(uint64_t lobby, const char* k, const char* v) { auto it = fake::lobbies.find(lobby); if (it == fake::lobbies.end()) return false; it->second.data[k] = v; return true; }
    const char* LobbyData(uint64_t lobby, const char* k)
    {
        auto it = fake::lobbies.find(lobby);
        if (it == fake::lobbies.end()) return "";
        auto d = it->second.data.find(k);
        return d != it->second.data.end() ? d->second.c_str() : "";
    }
    bool SetLobbyJoinable(uint64_t lobby, bool j) { auto it = fake::lobbies.find(lobby); if (it == fake::lobbies.end()) return false; it->second.joinable = j; return true; }
    bool OverlayEnabled() { return fake::overlay; }
    bool OpenInviteDialog(uint64_t) { ++fake::invitesOpened; return true; }
    uint64_t TakeJoinRequest() { const uint64_t r = fake::joinRequest; fake::joinRequest = 0; return r; }
    uint64_t LaunchLobby() { const uint64_t r = fake::launchLobby; fake::launchLobby = 0; return r; }
    void Close(uint64_t peer) { if (peer) fake::closed.push_back(peer); }
    bool RequestLobbyData(uint64_t) { ++fake::dataRequests; return true; }
}

// the code under test, in this translation unit (its anonymous-namespace state is reset per test
// by leaving the lobby)
#include "coop/lobby.cpp"
#include "coop/lobbyui.hpp"      // pure key gate + lobby box text

// ---------------------------------------------------------------- tiny test runner
static int g_pass = 0, g_fail = 0;
#define CHECK(cond) do { if (cond) ++g_pass; else { ++g_fail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
static bool Noted(const char* part) { for (auto& n : coop::g_notes) if (n.find(part) != std::string::npos) return true; return false; }

static float t = 0.0f;
static coop::lobby::Accept g_accept = coop::lobby::Accept::Join;
static coop::lobby::Accept Answer() { return g_accept; }
static void Tick(bool running = false, bool host = false) { t += 0.26f; coop::lobby::Tick(t, running, host, Answer); }   // past the 0.25 s member poll
static void Fresh()
{
    coop::lobby::Leave();          // drop any state from the previous test
    fake::Reset();
    Tick();                        // first tick also checks the launch command line (none here)
}

// Our own lobby, created and finished. Returns its id.
static uint64_t OpenOwnLobby()
{
    coop::lobby::Host();
    const uint64_t call = fake::LastCall();
    const uint64_t id = fake::nextLobby++;
    fake::lobbies[id].owner = fake::me; fake::lobbies[id].members = { fake::me };
    net::steam::LobbyCreatedResult r{}; r.result = net::steam::kResultOk; r.lobby = id;
    fake::Finish(call, r);
    Tick();
    return id;
}

int main()
{
    // at 60 fps the member questions go to Steam 4x a second; the session flag still goes out on the next frame
    {
        Fresh();
        const uint64_t id = OpenOwnLobby();
        fake::memberAsks = 0;
        for (int i = 0; i < 60; ++i) coop::lobby::Tick(t += 1.0f / 60.0f, false, false, Answer);
        CHECK(fake::memberAsks >= 3 && fake::memberAsks <= 5);
        coop::lobby::Tick(t += 0.001f, true, true, Answer);
        CHECK(fake::lobbies[id].data["psy_session"] == "1");
        fake::lobbies[id].members.push_back(2002);         // a friend is seen within a quarter second
        for (int i = 0; i < 16; ++i) coop::lobby::Tick(t += 1.0f / 60.0f, true, true, Answer);
        CHECK(coop::lobby::PartnerId() == 2002);
    }

    // --- 1. hosting: open, status, lobby data
    Fresh();
    coop::lobby::Host();
    CHECK(fake::creates == 1);
    CHECK(std::strcmp(coop::lobby::StatusLine(), "lobby: opening...") == 0);
    Tick();
    CHECK(!coop::lobby::InLobby());                       // not finished yet
    {
        const uint64_t call = fake::LastCall();
        const uint64_t id = fake::nextLobby++;
        fake::lobbies[id].owner = fake::me; fake::lobbies[id].members = { fake::me };
        net::steam::LobbyCreatedResult r{}; r.result = net::steam::kResultOk; r.lobby = id;
        fake::Finish(call, r);
        Tick();
        CHECK(coop::lobby::InLobby() && coop::lobby::IsLobbyHost());
        CHECK(fake::lobbies[id].data["psy_mod"] == "psychies-nr-coop");
        CHECK(fake::lobbies[id].data["psy_ver"] == coop::version::kPsyBuild);
        CHECK(fake::lobbies[id].joinable);
        CHECK(fake::lobbies[id].data["psy_session"] == "0");
        CHECK(std::strcmp(coop::lobby::StatusLine(), "lobby: open, waiting for a friend") == 0);
        CHECK(Noted("INVITE on the MULTIPLAYER"));
        coop::lobby::Host();                              // second F7: nothing new
        CHECK(fake::creates == 1);

        // --- 2. the friend arrives, sessions go up and down
        fake::lobbies[id].members.push_back(2002);
        Tick();
        CHECK(Noted("Friend joined your lobby"));
        CHECK(!fake::lobbies[id].joinable);
        CHECK(coop::lobby::MemberCount() == 2);
        CHECK(std::strcmp(coop::lobby::StatusLine(), "lobby: Friend is here") == 0);
        Tick(true, true);
        CHECK(fake::lobbies[id].data["psy_session"] == "1");
        Tick(false, false);
        CHECK(fake::lobbies[id].data["psy_session"] == "0");
        fake::lobbies[id].members.pop_back();
        Tick();
        CHECK(Noted("Friend left your lobby"));
        CHECK(fake::lobbies[id].joinable);

        // --- 3. invite opens Steam's window; full lobby refuses
        coop::lobby::Invite();
        CHECK(fake::invitesOpened == 1);
        fake::lobbies[id].members.push_back(2002);
        Tick();
        coop::lobby::Invite();
        CHECK(fake::invitesOpened == 1);
        CHECK(Noted("full"));

        // --- 4. leave
        coop::lobby::Leave();
        CHECK(!coop::lobby::InLobby());
        CHECK(!fake::left.empty() && fake::left.back() == id);
    }

    // --- 5. invite with no lobby: opens one, then the invite window
    Fresh();
    coop::lobby::Invite();
    CHECK(fake::creates == 1);
    CHECK(fake::invitesOpened == 0);
    {
        const uint64_t call = fake::LastCall();
        const uint64_t id = fake::nextLobby++;
        fake::lobbies[id].owner = fake::me; fake::lobbies[id].members = { fake::me };
        net::steam::LobbyCreatedResult r{}; r.result = net::steam::kResultOk; r.lobby = id;
        fake::Finish(call, r);
        Tick();
        CHECK(fake::invitesOpened == 1);
        CHECK(Noted("invite window"));
    }

    // Steam's servers lost our lobby: INVITE opens a new one
    fake::lobbies.begin()->second.members.clear();
    coop::lobby::Invite();
    CHECK(fake::creates == 2);

    // we leave while Steam still opens the lobby: it is closed as soon as it is there
    Fresh();
    coop::lobby::Host();
    {
        const uint64_t call = fake::LastCall();
        coop::lobby::Leave();
        const uint64_t id = fake::nextLobby++;
        fake::lobbies[id].owner = fake::me; fake::lobbies[id].members = { fake::me };
        net::steam::LobbyCreatedResult r{}; r.result = net::steam::kResultOk; r.lobby = id;
        fake::Finish(call, r);
        Tick();
        CHECK(!fake::left.empty() && fake::left.back() == id);
        CHECK(!coop::lobby::InLobby());
    }

    // --- 6. overlay off: no lobby, a hint
    Fresh();
    fake::overlay = false;
    coop::lobby::Invite();
    CHECK(fake::creates == 0);
    CHECK(Noted("Steam overlay"));

    // --- 7. lobby creation fails
    Fresh();
    coop::lobby::Host();
    {
        net::steam::LobbyCreatedResult r{}; r.result = 2;   // k_EResultFail
        fake::Finish(fake::LastCall(), r);
        Tick();
        CHECK(!coop::lobby::InLobby());
        CHECK(Noted("Could not open"));
        CHECK(coop::lobby::StatusLine()[0] == 0);
    }

    // --- 7b. an invite accepted in the Story does nothing, one accepted while something loads waits
    Fresh();
    {
        using namespace coop::lobby;
        CHECK(AcceptInvite(true, false, false) == Accept::No && AcceptInvite(true, false, true) == Accept::No);   // Story, own No Return, also paused
        CHECK(AcceptInvite(true, true, false) == Accept::Join && AcceptInvite(false, false, true) == Accept::Join);   // our run, main menu
        CHECK(AcceptInvite(false, false, false) == Accept::Later && AcceptInvite(false, true, false) == Accept::Later);   // a load
        const uint64_t lobby = fake::MakeHostLobby(2002, "psychies-nr-coop", coop::version::kPsyBuild);
        fake::joinRequest = lobby; g_accept = Accept::Later;
        Tick(); Tick();
        CHECK(fake::lastJoinTarget == 0);
        g_accept = Accept::No; Tick();                     // it was the Story that loaded
        g_accept = Accept::Join; Tick(); Tick();           // back on the main menu: gone for good
        CHECK(fake::lastJoinTarget == 0 && StatusLine()[0] == 0);
        fake::joinRequest = lobby; g_accept = Accept::Later; Tick();
        g_accept = Accept::Join; Tick();                   // it was the main menu that loaded
        CHECK(fake::lastJoinTarget == lobby);
    }

    // --- 8. guest: invite accepted while running -> join -> connect cue rules
    Fresh();
    {
        const uint64_t lobby = fake::MakeHostLobby(2002, "psychies-nr-coop", coop::version::kPsyBuild);
        fake::joinRequest = lobby;
        Tick();
        CHECK(fake::lastJoinTarget == lobby);
        CHECK(std::strcmp(coop::lobby::StatusLine(), "lobby: joining...") == 0);
        fake::EnterOk(fake::LastCall(), lobby);
        Tick();
        CHECK(coop::lobby::InLobby() && !coop::lobby::IsLobbyHost());
        CHECK(Noted("Joined Friend's lobby"));
        CHECK(std::strcmp(coop::lobby::StatusLine(), "lobby: in Friend's lobby") == 0);
        CHECK(coop::lobby::TakeConnectCue(t) == 0);       // host's session not up yet
        fake::lobbies[lobby].data["psy_session"] = "1";
        CHECK(coop::lobby::TakeConnectCue(t) == 2002);
        CHECK(coop::lobby::TakeConnectCue(t + 1.0f) == 0); // not again within 5 s
        CHECK(coop::lobby::TakeConnectCue(t + 5.1f) == 2002);
        Tick(true, false);                                // our session runs: no cue
        CHECK(coop::lobby::TakeConnectCue(t + 20.0f) == 0);
        coop::lobby::SuppressReconnect();
        Tick(false, false);
        CHECK(!coop::lobby::TakeConnectCue(t + 20.0f, true));
        CHECK(!coop::lobby::TakeConnectCue(t + 20.0f, false));
        fake::lobbies[lobby].data["psy_session"] = "0";
        CHECK(!coop::lobby::TakeConnectCue(t + 20.0f, false));
        fake::lobbies[lobby].data["psy_session"] = "1";
        CHECK(!coop::lobby::TakeConnectCue(t + 20.0f, false));
        CHECK(coop::lobby::TakeConnectCue(t + 20.0f, true) == 2002);
        coop::lobby::SuppressReconnect();
        CHECK(!coop::lobby::TakeConnectCue(t + 30.0f, true));
        coop::lobby::FreshStart();
        CHECK(coop::lobby::TakeConnectCue(t + 30.0f, true) == 2002);
        coop::lobby::Host();                              // F7 while a guest: refused
        CHECK(Noted("leave the MULTIPLAYER page"));
        coop::lobby::Invite();
        CHECK(Noted("Only the host invites"));

        // --- 9. the host leaves: Steam hands us the lobby -> we leave too
        auto& m = fake::lobbies[lobby].members;
        m.erase(m.begin());
        fake::lobbies[lobby].owner = fake::me;
        Tick();
        CHECK(!coop::lobby::InLobby());
        CHECK(Noted("Friend closed the lobby"));
        CHECK(coop::lobby::TakeConnectCue(t + 100.0f) == 0);
    }

    // Steam's servers drop us for a moment in a session: nobody leaves while the partner still talks to us
    {
        Fresh();
        const uint64_t id = OpenOwnLobby();
        fake::lobbies[id].members.push_back(2002);
        Tick(true, true);
        coop::link::g_heard = true;
        fake::lobbies[id].members.clear();
        Tick(true, true);
        CHECK(coop::lobby::MemberCount() == 2 && !Noted("Friend left your lobby"));
        Tick(false, true);                                // no session: the old rule
        CHECK(coop::lobby::MemberCount() == 0 && Noted("Friend left your lobby"));
        fake::lobbies[id].members = { fake::me, 2002 };
        Tick(true, true);
        fake::lobbies[id].members.pop_back();
        coop::link::g_heard = false;                      // silent: gone
        Tick(true, true);
        CHECK(coop::lobby::MemberCount() == 1);
    }
    for (const int way : { 0, 1 })
    {
        Fresh();
        const uint64_t lobby = fake::MakeHostLobby(2002, "psychies-nr-coop", coop::version::kPsyBuild);
        fake::joinRequest = lobby;
        Tick();
        fake::joinRequest = 0;
        fake::EnterOk(fake::LastCall(), lobby);
        Tick();
        coop::link::g_heard = true;
        fake::lobbies[lobby].members.clear();
        fake::lobbies[lobby].owner = 0;
        Tick(true, false);
        CHECK(coop::lobby::InLobby());
        if (way) coop::link::g_heard = false;
        Tick(way != 0, false);                            // silent in a session, or heard without one
        CHECK(!coop::lobby::InLobby());
        coop::link::g_heard = false;
    }

    // closing the page while Steam still answers 'join': that lobby is left when the answer comes
    {
        Fresh();
        const uint64_t lobby = fake::MakeHostLobby(2002, "psychies-nr-coop", coop::version::kPsyBuild);
        fake::joinRequest = lobby;
        Tick();
        fake::joinRequest = 0;
        const uint64_t first = fake::LastCall();
        coop::lobby::Leave();
        Tick();
        CHECK(fake::left.empty());
        fake::EnterOk(first, lobby);
        Tick();
        CHECK(!fake::left.empty() && fake::left.back() == lobby && fake::lobbies[lobby].members.size() == 1);

        fake::left.clear();                               // the same invite again before the first answer: we stay
        fake::joinRequest = lobby;
        Tick();
        const uint64_t a = fake::LastCall();
        coop::lobby::Leave();
        fake::joinRequest = lobby;
        Tick();
        fake::joinRequest = 0;
        fake::EnterOk(a, lobby);
        Tick();
        fake::lobbies[lobby].members.pop_back();
        fake::EnterOk(fake::LastCall(), lobby);
        Tick();
        CHECK(coop::lobby::InLobby() && fake::left.empty());
    }

    // --- 10. version mismatch and a wrong mod key are left at once. "PNR 1.0" = the first DLL of that name
    for (const char* other : { "PNR 0.0 (old)", "PNR 1.0" })
    {
        Fresh();
        const uint64_t lobby = fake::MakeHostLobby(2002, "psychies-nr-coop", other);
        fake::joinRequest = lobby;
        Tick();
        fake::EnterOk(fake::LastCall(), lobby);
        Tick();
        CHECK(!coop::lobby::InLobby());
        CHECK(Noted("both need the same version"));
        CHECK(coop::g_inMenuToo);      // most people are in a menu when this happens
        CHECK(fake::dataRequests == 0);
        CHECK(!fake::left.empty() && fake::left.back() == lobby);
    }
    Fresh();
    {
        const uint64_t lobby = fake::MakeHostLobby(2002, "something-else", coop::version::kPsyBuild);
        fake::joinRequest = lobby;
        Tick();
        fake::EnterOk(fake::LastCall(), lobby);
        Tick();
        CHECK(!coop::lobby::InLobby());
        CHECK(Noted("not a Psychies No Return Co-op lobby"));
        CHECK(fake::dataRequests == 0);
    }
    Fresh();
    {
        // our mod key with no version is a mismatch, not "metadata still arriving"
        const uint64_t lobby = fake::MakeHostLobby(2002, "psychies-nr-coop", nullptr);
        fake::joinRequest = lobby;
        Tick();
        fake::EnterOk(fake::LastCall(), lobby);
        Tick();
        CHECK(!coop::lobby::InLobby());
        CHECK(Noted("both need the same version"));
        CHECK(fake::dataRequests == 0);
    }

    // --- 10b. empty metadata: one RequestLobbyData, then accept when it arrives
    Fresh();
    {
        const uint64_t lobby = fake::MakeHostLobby(2002, nullptr, nullptr);
        fake::joinRequest = lobby;
        Tick();
        fake::EnterOk(fake::LastCall(), lobby);
        Tick();
        CHECK(!coop::lobby::InLobby());
        CHECK(std::strcmp(coop::lobby::StatusLine(), "lobby: joining...") == 0);
        CHECK(fake::dataRequests == 1);
        fake::lobbies[lobby].data["psy_mod"] = "psychies-nr-coop";
        fake::lobbies[lobby].data["psy_ver"] = coop::version::kPsyBuild;
        Tick();
        CHECK(coop::lobby::InLobby() && !coop::lobby::IsLobbyHost());
        CHECK(Noted("Joined Friend's lobby"));
    }

    // --- 10c. empty metadata still empty after 3 s: reject, and do not ask again
    Fresh();
    {
        const uint64_t lobby = fake::MakeHostLobby(2002, nullptr, nullptr);
        fake::joinRequest = lobby;
        Tick();
        fake::EnterOk(fake::LastCall(), lobby);
        Tick();
        CHECK(fake::dataRequests == 1);
        CHECK(!coop::lobby::InLobby());
        for (int i = 0; i < 200; ++i) Tick();
        CHECK(!coop::lobby::InLobby());
        CHECK(Noted("not a Psychies No Return Co-op lobby"));
        CHECK(fake::dataRequests == 1);
    }

    // --- 11. join fails (full / closed)
    Fresh();
    {
        const uint64_t lobby = fake::MakeHostLobby(2002, "psychies-nr-coop", coop::version::kPsyBuild);
        fake::joinRequest = lobby;
        Tick();
        net::steam::LobbyEnterResult r{}; r.lobby = lobby; r.response = 4;   // full
        fake::Finish(fake::LastCall(), r);
        Tick();
        CHECK(!coop::lobby::InLobby());
        CHECK(Noted("full or closed"));
    }

    // --- 12. accepting an invite while our own session runs -> leave-session cue, once
    Fresh();
    {
        Tick(true, true);
        const uint64_t lobby = fake::MakeHostLobby(2002, "psychies-nr-coop", coop::version::kPsyBuild);
        fake::joinRequest = lobby;
        Tick(true, true);
        CHECK(coop::lobby::TakeLeaveSessionCue());
        CHECK(!coop::lobby::TakeLeaveSessionCue());
    }

    // --- 13. host who accepts a friend's invite leaves its own lobby first
    Fresh();
    {
        const uint64_t own = OpenOwnLobby();
        const uint64_t lobby = fake::MakeHostLobby(2002, "psychies-nr-coop", coop::version::kPsyBuild);
        fake::joinRequest = lobby;
        Tick();
        CHECK(!fake::left.empty() && fake::left.back() == own);
        CHECK(fake::lastJoinTarget == lobby);
        fake::EnterOk(fake::LastCall(), lobby);
        Tick();
        CHECK(coop::lobby::InLobby() && !coop::lobby::IsLobbyHost());
        fake::joinRequest = lobby;                         // same lobby again: ignored
        Tick();
        CHECK(Noted("already in that lobby"));
    }

    // --- 14. started from an invite (+connect_lobby): joins on the first tick
    coop::lobby::Leave();
    fake::Reset();
    {
        // a fresh process: the launch check runs on the first Tick only, so emulate it here
        coop::lobby::g_launchChecked = false;
        const uint64_t lobby = fake::MakeHostLobby(2002, "psychies-nr-coop", coop::version::kPsyBuild);
        fake::launchLobby = lobby;
        Tick();
        CHECK(fake::lastJoinTarget == lobby);
        fake::EnterOk(fake::LastCall(), lobby);
        Tick();
        CHECK(coop::lobby::InLobby());
    }

    // --- 15. no Steam lobbies: everything is a quiet no-op except a message on F7/F5
    coop::lobby::Leave();
    CHECK(Noted("Left the lobby") && !coop::g_inMenuToo);   // his own Back needs no banner
    fake::Reset();
    fake::available = false;
    coop::lobby::Host();
    coop::lobby::Invite();
    Tick();
    CHECK(fake::creates == 0);
    CHECK(Noted("not available"));
    CHECK(!coop::lobby::InLobby());

    // --- 17. lobby box text
    {
        using namespace coop::lobbyui;
        char a[80], b[80];
        FormatSeats(false, "Psych", nullptr, a, sizeof(a), b, sizeof(b));          // host alone
        CHECK(std::strcmp(a, "+ Psych  (HOST)") == 0 && std::strcmp(b, "+ OPEN SLOT") == 0);
        FormatSeats(false, "Psych", "Friend", a, sizeof(a), b, sizeof(b));         // host + guest
        CHECK(std::strcmp(a, "+ Psych  (HOST)") == 0 && std::strcmp(b, "+ Friend") == 0);
        FormatSeats(true, "Friend", "Psych", a, sizeof(a), b, sizeof(b));          // we joined Psych's lobby
        CHECK(std::strcmp(a, "+ Psych  (HOST)") == 0 && std::strcmp(b, "+ Friend") == 0);
        FormatSeats(true, "Friend", nullptr, a, sizeof(a), b, sizeof(b));          // host name not known yet
        CHECK(std::strcmp(a, "+ ...  (HOST)") == 0 && std::strcmp(b, "+ Friend") == 0);
        FormatSeats(false, "Psych", "", a, sizeof(a), b, sizeof(b));               // empty name = open slot
        CHECK(std::strcmp(b, "+ OPEN SLOT") == 0);
        // a 32-char Steam name is cut to 17 + "..." and the (HOST) tag survives
        FormatSeats(false, "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345", nullptr, a, sizeof(a), b, sizeof(b));
        CHECK(std::strcmp(a, "+ ABCDEFGHIJKLMNOPQ...  (HOST)") == 0);
        FormatSeats(false, "ABCDEFGHIJKLMNOPQRST", nullptr, a, sizeof(a), b, sizeof(b));   // exactly 20: kept
        CHECK(std::strcmp(a, "+ ABCDEFGHIJKLMNOPQRST  (HOST)") == 0);
        FormatSeats(false, "a\xD0\x91\xD0\x92\xD0\x93\xD0\x94\xD0\x95\xD0\x96\xD0\x97\xD0\x98\xD0\x99\xD0\x9A", nullptr, a, sizeof(a), b, sizeof(b));
        CHECK(std::strcmp(a, "+ a\xD0\x91\xD0\x92\xD0\x93\xD0\x94\xD0\x95\xD0\x96\xD0\x97\xD0\x98...  (HOST)") == 0);   // Cyrillic: whole letters only
        FormatSeats(false, "\xD0\x91\xD0\x92\xD0\x93\xD0\x94\xD0\x95\xD0\x96\xD0\x97\xD0\x98\xD0\x99\xD0\x9A\xD0\x9B", nullptr, a, sizeof(a), b, sizeof(b));
        CHECK(std::strcmp(a, "+ \xD0\x91\xD0\x92\xD0\x93\xD0\x94\xD0\x95\xD0\x96\xD0\x97\xD0\x98...  (HOST)") == 0);
        char tiny[8];                                                             // a short buffer never overflows
        FormatSeats(false, "Psych", "Friend", tiny, sizeof(tiny), b, sizeof(b));
        CHECK(std::strlen(tiny) == sizeof(tiny) - 1);

        CHECK(std::strcmp(LobbyStatus(false, 1, ""), "Press INVITE to add a friend") == 0);
        CHECK(std::strcmp(LobbyStatus(false, 0, nullptr), "Press INVITE to add a friend") == 0);
        CHECK(std::strcmp(LobbyStatus(false, 1, "connecting to Friend..."), "connecting to Friend...") == 0);
        CHECK(std::strcmp(LobbyStatus(false, 2, ""), "") == 0);                  // friend in, link not up yet
        CHECK(std::strcmp(LobbyStatus(false, 2, "connected - ping 40 ms"), "connected - ping 40 ms") == 0);
        CHECK(std::strcmp(LobbyStatus(true, 1, ""), "") == 0);                   // a guest never gets the INVITE hint
        CHECK(std::strcmp(LobbyStatus(true, 2, "connected"), "connected") == 0);
    }

    // --- 18. main menu page object lifetime (Steam invite accepted before any menu input)
    {
        using coop::lobbyui::MainPageObjTracker;
        int pg1, pg2, wd1, wd2;
        void* const p1 = &pg1; void* const p2 = &pg2; void* const w1 = &wd1; void* const w2 = &wd2;

        MainPageObjTracker mt;
        CHECK(mt.PageObj() == nullptr);
        mt.OnMainAction(p1, w1);                    // page-game-select's init action, before our first tick
        CHECK(mt.OnMainTick(w1));                   // first tick on that instance: new...
        CHECK(mt.PageObj() == p1);                  // ...but its page object survives (the invite-on-boot crash)
        CHECK(!mt.OnMainTick(w1));                  // same instance: not new
        CHECK(mt.PageObj() == p1);

        CHECK(mt.OnMainTick(w2));                   // a new instance with no action of its own
        CHECK(mt.PageObj() == nullptr);             // the stale object is dropped

        mt.OnMainAction(p2, w2);                    // its init action, then the tick it already had
        CHECK(mt.PageObj() == p2);
        MainPageObjTracker u;
        u.OnMainAction(p1, w1); u.OnMainTick(w1);
        u.OnMainAction(p2, w2);                    // new instance's init action before its first tick
        CHECK(u.OnMainTick(w2));
        CHECK(u.PageObj() == p2);

        u.OnMainAction(nullptr, w2);               // a null page never overwrites the one we have
        CHECK(u.PageObj() == p2);
        u.OnMainAction(nullptr, nullptr);
        CHECK(u.PageObj() == p2);

        CHECK(u.OnMainTick(nullptr));              // the menu widget went away
        CHECK(u.PageObj() == nullptr);

        u.OnMainAction(p1, w1); u.OnMainTick(w1);
        u.OnMainGone();
        CHECK(u.PageObj() == nullptr && u.pageWidget == nullptr && u.dressedWidget == nullptr);
        CHECK(u.OnMainTick(w1));                   // after gone, the same widget reads as a new instance
        CHECK(u.PageObj() == nullptr);

        MainPageObjTracker v;                      // an action caught with no live widget is dropped on the first real tick
        v.OnMainAction(p1, nullptr);
        CHECK(v.PageObj() == p1);
        CHECK(v.OnMainTick(w1));
        CHECK(v.PageObj() == nullptr);
    }

    {   // CO-OP OPTIONS pages (3 options per page, row 4 = MORE / BACK)
        using coop::lobbyui::OptPages;
        using coop::lobbyui::OptEntryAt;
        CHECK(OptPages(0) == 1 && OptPages(3) == 1 && OptPages(4) == 2 && OptPages(6) == 2 && OptPages(7) == 3);
        CHECK(OptEntryAt(0, 0, 3) == 0 && OptEntryAt(0, 2, 3) == 2);
        CHECK(OptEntryAt(0, 3, 3) == -1 && OptEntryAt(0, 3, 7) == -1);   // row 4 is the nav row, never an option
        CHECK(OptEntryAt(1, 0, 4) == 3 && OptEntryAt(1, 1, 4) == -1);  // the last page's spare rows are blank
        CHECK(OptEntryAt(1, 0, 3) == -1 && OptEntryAt(-1, 0, 3) == -1 && OptEntryAt(0, -1, 3) == -1);
        using coop::lobbyui::OptRowShown;   // blank option rows hidden, MULTIPLAYER rows always shown
        CHECK(OptRowShown(false, 1, 1, 4) && OptRowShown(false, 0, 2, 0));
        CHECK(OptRowShown(true, 0, 0, 4) && OptRowShown(true, 0, 2, 4) && OptRowShown(true, 1, 0, 4));
        CHECK(!OptRowShown(true, 1, 1, 4) && !OptRowShown(true, 1, 2, 4));
    }

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
