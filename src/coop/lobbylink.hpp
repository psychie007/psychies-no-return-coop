// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once

#include <cstdint>

// Psychies No Return Co-op: the link between the two lobby members, made on the MULTIPLAYER page.
//
// As soon as the Steam lobby has two members, both PCs talk on a Steam channel of their own
// (net::steam::kChannelLink): a hello with the mod version and name, a ping every second, and
// the host's START with the run settings. This is the "connected" the MULTIPLAYER page shows,
// before anyone loads in; the game session (net-session) starts later, with the run.
//
// Messages (all start with 'P', then the type):
//   'P' 1  HELLO  version string, NUL, name string, NUL, phase  (every second until both heard)
//   'P' 2  PING   u32 seq, u64 sender's time in ms, phase, u32 seed of the sender's last lost run (0 = none)
//   'P' 3  PONG   the PING echoed back (same length as the PING)
//   'P' 4  START  u32 start id, u32 seed, u8 difficulty, u32 board rules          (host -> guest, reliable; 0xFF = unset)
//   'P' 5  ACK    u32 start id                                   (guest -> host, reliable)
//   'P' 6  BYE                                                   (leaving, reliable)
//   'P' 7  PHASE  u8 phase, u32 order                            (whenever ours changes, reliable)
//   'P' 8  BOARD  u64 board key                                  (when our Hideout board hash changes, reliable)
//   'P' 9  VOTE   u8 active, i32 card, i32 depth, u64 node, u64 sub
//                                                                (vote, switch, or clear, reliable)
//   'P' 10 READY  u32 epoch, u8 status, u32 order, u32 start (encounter arrival, every 100 ms)
//   'P' 11 HUB u8 flags, u64 hubNode, u64 hubSubnode (host Shared Hideout toggle & hub, reliable;
//                 flags bit0 Shared Hideout, bit1 Shared Loot, bits 2-3 co-op difficulty 0..2,
//                 bits 4-7 the host's locked character + 1, 0 = none)
// An older peer that omits the extra byte is still accepted. Types 1-7 are unchanged.
// PHASE uses the reliable send (flags 8 | 32). While ReadyToLoad, PING still
// carries the phase and goes out about every 100 ms, plus once immediately.
namespace coop::link {

    enum class State { Down, Hello, Up, Lost };

    // Where this PC is in the shared run. Sent on HELLO, PING and PHASE.
    enum class Phase : uint8_t { InLobby = 0, InSetup = 1, ReadyToLoad = 2, InRun = 3 };

    // Every frame, from coop::Tick. `nowMs` is a steady millisecond clock.
    void Tick(uint64_t nowMs);

    State GetState();
    bool Heard();                                          // up, and the partner was heard in the last 3 s
    int   PingMs();                  // round trip, -1 until measured
    const char* PartnerName();       // from the partner's HELLO ("" before it)

    // Host: tell the guest to start (link must be Up). `difficulty` is the standard-run
    // button index (0 Very Light .. 5 Grounded), or 0xFF when the game has none yet.
    // Returns false when it can't.
    bool Start(uint32_t seed, uint8_t difficulty = 0xFF, uint32_t boardRules = 0);
    // Both sides, once per START: true with the start's settings (the host gets its own START
    // back here too). A START that arrives while this PC is still on the way back from a run
    // stays latched until SetMenuPage says we are on the lobby, the main menu, or a run-setup
    // page (an empty page, the tests' default, is ready). A new difficulty while character
    // select is already up is taken at once. menu/other and the run summary stay held.
    bool TakeStart(uint32_t* startId, uint32_t* seed, uint8_t* difficulty = nullptr, uint32_t* boardRules = nullptr);
    // Host: the guest acknowledged the last START.
    bool StartAcked();

    void SetPhase(Phase phase);
    Phase GetPhase();
    Phase PartnerPhase();
    // Our run with this seed failed or was abandoned. It rides on every PING, so the partner hears it whatever was cut or closed
    // in between, and a run with that seed ends on both PCs (coop.cpp TickRunLost).
    void SetRunOver(uint32_t seed);
    uint32_t PeerRunOver();
    bool RunIsOver(uint32_t seed);   // either of us said so
    // The menu page on screen, or "" when this PC has not reported one (START is taken at once).
    void SetMenuPage(const char* page);

    // We are leaving the lobby: say goodbye so the partner's page updates at once.
    void SayBye();

    const char* StatusLine();        // "" when there is no partner

    // Hideout encounter board. BOARD is the hash of the cards on this PC.
    // VOTE is the local pick (active = encvote's kVote* bits, 0 clears it). Both are reliable. A partner
    // change drops what we heard from them. An active local vote is sent again
    // once the link is Up, because that change also drops the peer's copy.
    void SendBoardKey(uint64_t key);
    void SendEncVote(uint8_t active, int32_t card, int32_t depth, uint64_t node, uint64_t sub);
    uint64_t PeerBoardKey();
    // True once a VOTE has arrived from the current partner (including a clear).
    bool PeerEncVote(uint8_t* active, int32_t* card, int32_t* depth, uint64_t* node, uint64_t* sub);

    // Encounter load barrier. READY is unreliable and repeated, unless reliable
    // is set for the one packet that releases the wait. 0 leaves the encounter,
    // 1 requests a reply and 2 acknowledges arrival without asking for a reply.
    void SendEncReady(uint32_t epoch, uint8_t isPresent, bool reliable = false);
    bool PeerEncReady(uint32_t* epoch, uint8_t* isPresent);
    // Advances once per READY packet. Compare it to notice a new arrival.
    uint32_t PeerEncGeneration();

    // Shared Hideout toggle and host's chosen Hideout hubNode/hubSubnode (reliable).
    // Sent by the host on lobby open, toggle change, and character lock (with non-zero hubNode/sub and the character).
    void SendSharedHub(uint8_t enabled, uint64_t hubNode, uint64_t hubSubnode, int32_t character = -1);
    bool PeerSharedHub(uint8_t* enabled, uint64_t* hubNode, uint64_t* hubSubnode);
    // The character the host locked in (0..11), -1 = not known. Any thread: the deal's script asks for it.
    int32_t PeerCharacter();
    // SHARED LOOT: the host's toggle rides the HUB message (bit1). SharedLoot() is the host's own
    // setting on the lobby host and the host's last HUB on the guest (off until one arrives).
    void SetSharedLoot(bool on);
    bool SharedLoot();
    // CO-OP DIFFICULTY: host's level (0 NORMAL, 1 HARDER = +1 + raised caps, 2 HARDEST = +3 + broken caps)
    // rides the HUB message (bits 2-3). CoopDifficulty(): local in solo / host, host's on guest (0 until first HUB).
    void SetCoopDifficulty(uint8_t level);
    uint8_t CoopDifficulty();
    // DOWNED (host): bleed-out seconds 0 (OFF) / 20 / 30 / 45 / 60
    void SetBleedSeconds(uint8_t seconds);
    uint8_t BleedSeconds();
}
