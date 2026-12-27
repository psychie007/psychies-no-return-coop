// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#include "coop/vox-queue.hpp"
#include "coop/effect-sync-logic.hpp"
#include <array>
#include <cstdio>
#include <thread>
#include <vector>

using namespace coop::audio;
int main() {
    unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
    // host wave at 01:27:03.749, .795, .809, .842. Only the
    // first speaker was known. Keep order and consume each miss once.
    SpawnVoiceBatch burst;
    CHECK(!burst.Defer({7, 1, 0, 19496}, 0.f, -1.f));
    CHECK(burst.Defer({7, 2, 0, 19506}, .046f, 0.f));
    CHECK(burst.Defer({7, 3, 0, 19607}, .060f, 0.f));
    CHECK(burst.Defer({7, 4, 0, 19617}, .093f, 0.f));
    CHECK(burst.Take(.099f, 0.f, 7) == 0 && burst.count == 3);
    CHECK(burst.Take(.101f, 0.f, 7) == 3 && burst.items[0].pid == 19506 && burst.items[2].pid == 19617);
    CHECK(burst.Take(.102f, 0.f, 7) == 0);
    CHECK(burst.Defer({7, 5, 0, 19506}, .105f, .101f) && !burst.Take(.21f, .101f, 8) && !burst.count);
    CHECK(burst.Defer({8, 5, 0, 19617}, .22f, .21f) && !burst.Take(.8f, .21f, 8) && !burst.count);
    for (int i = 0; i < burst.capacity; ++i) CHECK(burst.Defer({8, 5, 0, 19617}, .5f, .49f));
    CHECK(!burst.Defer({8, 5, 0, 19617}, .5f, .49f));
    CHECK(burst.Take(.61f, .49f, 8) == burst.capacity);
    SpawnVoiceBatch slow;   // r78d: host perf-spike frames of 50-114 ms can land in the wait
    CHECK(slow.Defer({9, 2, 0, 19506}, .046f, 0.f) && slow.Defer({9, 4, 0, 19617}, .093f, 0.f));
    CHECK(slow.Take(.099f, 0.f, 9) == 0 && slow.Take(.213f, 0.f, 9) == 2);
    // same line 402 ms apart right after spawn. One duplicate per real play.
    CopyVoxPlay history[] = {{8748, 42, 1000, 7, false}};
    CHECK(!AbsorbCopyVoxDouble(history, 1, 8749, 42, 1402, 7));
    CHECK(!AbsorbCopyVoxDouble(history, 1, 8748, 42, 1402, 8));
    CHECK(!AbsorbCopyVoxDouble(history, 1, 8748, 43, 1402, 7));
    CHECK(AbsorbCopyVoxDouble(history, 1, 8748, 42, 1402, 7));
    CHECK(!AbsorbCopyVoxDouble(history, 1, 8748, 42, 1403, 7));
    history[0].absorbed = false;
    CHECK(!AbsorbCopyVoxDouble(history, 1, 8748, 42, 2500, 7));
    // only a marked line, and only on a body that has a breathing line and may breathe now
    CHECK(LeaveBreathToBody(kVoxBreath, 0x9853B6B5BCE87F65ull, 0x04) && LeaveBreathToBody(kVoxBreath, 1, 0x06));
    CHECK(!LeaveBreathToBody(0, 0x9853B6B5BCE87F65ull, 0x04) && !LeaveBreathToBody(0x1433B93C508E60D2ull, 1, 0x04));
    CHECK(!LeaveBreathToBody(kVoxBreath, 0, 0x04) && !LeaveBreathToBody(kVoxBreath, 1, 0xFB));
    {   // the breath mark survives the queue; a reused slot does not keep it
        VoxQueue<2> bq; VoxRequest br{};
        CHECK(bq.Push({2, 11, 0, 13, true}) && bq.Pop(br) && br.breath);
        CHECK(bq.Push({2, 12, 0, 13}) && bq.Pop(br) && !br.breath && bq.Push({2, 13, 0, 13}) && bq.Pop(br) && !br.breath);
    }
    // enemies the other PC owns. Spoken lines only: breathing, efforts, pain and death never count
    CHECK(IsSpokenVoxCategory(11) && IsSpokenVoxCategory(1) && IsSpokenVoxCategory(18));
    for (const int c : { 0, 7, 8, 9, 0x13, 0x14, 0x15, 0x16, 0x1A, 0x1B, 0xFF }) CHECK(!IsSpokenVoxCategory(static_cast<uint8_t>(c)));
    {   // client 01:27:04.241 / .260 / 05.207: the owner's line, then the body's own 0.95 s later
        EnemyVoxSources v;
        v.Ask(21198, 42, 4241, 7);
        CHECK(!v.TakeAsked(21146, 42, 4260, 7) && !v.TakeAsked(21198, 43, 4260, 7));
        CHECK(v.TakeAsked(21198, 42, 4260, 7) && !v.TakeAsked(21198, 42, 4260, 7));
        CHECK(!v.IsDouble(true, 21198, 42, 4260, 7));
        v.Played(true, 21198, 42, 4260, 7);
        CHECK(!v.IsDouble(true, 21198, 42, 4900, 7));       // the owner really says it again: plays
        CHECK(!v.IsDouble(false, 21146, 42, 5207, 7));      // another enemy
        CHECK(!v.IsDouble(false, 21198, 42, 5207, 8));      // another session
        CHECK(v.IsDouble(false, 21198, 42, 5207, 7) && !v.IsDouble(false, 21198, 42, 5208, 7));
    }
    {   // client 19:05:51.030 / .496: the body's own first
        EnemyVoxSources v;
        CHECK(!v.TakeAsked(30629, 42, 1030, 7) && !v.IsDouble(false, 30629, 42, 1030, 7));
        v.Played(false, 30629, 42, 1030, 7);
        CHECK(!v.IsDouble(false, 30629, 42, 1200, 7));      // the body's own repeat is not the owner's line
        v.Ask(30629, 42, 1496, 7);
        CHECK(v.TakeAsked(30629, 42, 1504, 7) && v.IsDouble(true, 30629, 42, 1504, 7));
        v.Played(false, 30629, 42, 2000, 7);
        CHECK(!v.IsDouble(true, 30629, 42, 3500, 7));       // 1.5 s later: a new line
    }
    // boss burst: the previous aggregate effects counter reached 530
    // lost beyond the old queue depth. Preserve both independent paths.
    VoxQueue<kSfxRing, unsigned> attached;
    VoxQueue<kPosSfxRing, unsigned> positional;
    bool intact = true;
    for (unsigned i = 0; i < 658; ++i) intact &= attached.Push(i) && positional.Push(i);
    for (unsigned i = 0; i < 658; ++i) {
        unsigned a = 0, p = 0;
        intact &= attached.Pop(a) && positional.Pop(p) && a == i && p == i;
    }
    CHECK(intact && !attached.Pending() && !positional.Pending());

    OtherSoundOwners others;
    CHECK(!others.Capture(0, 0));
    CHECK(others.Capture(10, 20));
    others.Reject(10, 20);
    CHECK(!others.Capture(10, 20));
    CHECK(others.Capture(10, 21) && others.Capture(11, 20));
    CHECK(others.Capture(10, 148)); // bucket collision
    others.Clear();
    CHECK(others.Capture(10, 20));

    MusicScope music;
    CHECK(music.Change(0, true) && !music.Change(0, true));
    CHECK(music.Change(0, false) && music.Change(1, false));
    CHECK(!music.Change(1, false) && music.Change(2, false));
    CHECK(music.Change(2, true));

    // NR's own stingers are never forced on the guest; the Hideout / encounter playlists still are
    CHECK(IsNrMusicStinger(0xC9200A0C39F08F63ull) && IsNrMusicStinger(0x086BFFAE6B1354F8ull) && IsNrMusicStinger(0xCDC425BEDD544275ull));
    CHECK(!IsNrMusicStinger(0x105930E8BC6475A9ull) && !IsNrMusicStinger(0x8A5EC31CA815EF97ull) && !IsNrMusicStinger(0));

    SpotCooldown<8> spots;
    CHECK(spots.Allow(1, 0.f) && spots.Allow(0, 0.f));
    CHECK(!spots.Allow(1, 0.33f) && !spots.Allow(1, 2.999f));
    CHECK(spots.Allow(1, 3.f) && !spots.Allow(8, 3.f));
    CHECK(spots.Allow(1, 0.1f));
    spots = {};
    CHECK(spots.Allow(1, 0.1f));

    // b492live: a cloth rustle with a maximum of 20 m, refused at 21.6 m; 3E343A9C at 12.5 m of 20 is the odd one; 0 = no such sound
    CHECK(WhyNoSound(20.f, 21.6f) == NoSound::TooFar && WhyNoSound(20.f, 20.f) == NoSound::TooFar);
    CHECK(WhyNoSound(20.f, 12.5f) == NoSound::Refused && WhyNoSound(20.f, 0.f) == NoSound::Refused);
    CHECK(WhyNoSound(0.f, 5.f) == NoSound::Unknown && WhyNoSound(0.f, 0.f) == NoSound::Unknown);
    SoundTally tally;
    CHECK(tally.Text() == "0");
    for (uint64_t id : { 0xA1, 0xA0, 0xA2, 0xA0, 0xA3, 0xA0, 0xA1, 0xA3, 0xA2 }) tally.Add(id);
    CHECK(tally.Text() == "9 (00000000000000A0 x3, 00000000000000A1 x2, 00000000000000A2 x2)");
    for (uint64_t i = 0; i < 1000; ++i) tally.Add(0x1000 + i);
    CHECK(tally.ids.size() == 256 && tally.total == 1009);

    using coop::world::LevelBreakable;
    CHECK(!LevelBreakable(0x1234, 1) && !LevelBreakable(0, 0));
    CHECK(LevelBreakable(0x2C23DC8, 1) && LevelBreakable(0x2B341A8, 1));
    CHECK(LevelBreakable(0x2C1DEF0, 1) && LevelBreakable(0x2D9CC08, 1));
    CHECK(LevelBreakable(0x2B33670, 1) && LevelBreakable(0x2C1D200, 1));
    CHECK(LevelBreakable(0x1234, 44) && !LevelBreakable(0x1234, 4097));

    VoxQueue<2> q;
    VoxRequest r{};
    uint64_t t = 0;
    CHECK(!q.Ready());
    CHECK(!q.Pop(r));
    CHECK(q.Reserve(t));
    CHECK(q.Push({2, 8, 9, 10}));
    CHECK(!q.Ready());
    CHECK(q.Pending() && !q.Pop(r)); // later publication cannot bypass a suspended worker
    CHECK(!q.Push({2, 9, 10, 11}));
    q.Publish(t, {1, 7, 8, 9});
    CHECK(q.Ready());
    CHECK(q.Pop(r) && r.session != 2 && r.pid == 9); // old-session publication is recognizable
    CHECK(q.Push({2, 10, 11, 12}));
    CHECK(q.Pop(r) && r.session == 2 && r.line == 8 && r.voice == 9 && r.pid == 10);
    CHECK(q.Ready());
    CHECK(q.Pop(r) && r.line == 10);
    CHECK(!q.Ready());
    CHECK(!q.Pending() && !q.Pop(r));

    struct Effect { uint64_t session; std::array<uint8_t,144> surface; };
    VoxQueue<2,Effect> fx;
    Effect old{1,{}},fresh{2,{}},copy{};
    old.surface.fill(0xaa); fresh.surface.fill(0x55);
    CHECK(fx.Reserve(t));  // worker held across level change
    CHECK(fx.Push(fresh));
    fx.Discard();
    CHECK(fx.Pending() && !fx.Pop(copy));
    fx.Publish(t,old);
    CHECK(fx.Pop(copy) && copy.session!=fresh.session && copy.surface==old.surface);
    CHECK(fx.Pop(copy) && copy.session==fresh.session && copy.surface==fresh.surface);
    CHECK(fx.Push(fresh) && fx.Push(fresh) && !fx.Push(old));
    fx.Discard();
    CHECK(!fx.Ready());
    CHECK(!fx.Pending() && fx.Push(old) && fx.Pop(copy) && copy.surface==old.surface);
    VoxQueue<64> stress;
    constexpr uint32_t writers = 4, count = 20000;
    std::array<std::thread,writers> workers;
    std::atomic<unsigned> done{0};
    std::vector<uint8_t> seen(writers * count);
    for (uint32_t i = 0; i < writers; ++i) workers[i] = std::thread([&,i] {
        for (uint32_t n = 0; n < count; ++n) {
            const uint64_t id = i * count + n;
            while (!stress.Push({99, id, ~id, i})) std::this_thread::yield();
        }
        ++done;
    });
    bool valid = true;
    unsigned total = 0;
    while (done.load() != writers || stress.Pending()) {
        if (!stress.Pop(r)) { std::this_thread::yield(); continue; }
        if (r.line >= seen.size() || seen[r.line]++ || r.session != 99 || r.voice != ~r.line || r.pid != r.line / count) valid = false;
        ++total;
    }
    for (auto& worker : workers) worker.join();
    CHECK(valid && total == writers * count);
    std::printf("test_voxqueue: %u passed, 0 failed\n",checks);
}
