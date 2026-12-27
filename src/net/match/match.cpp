// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
#include "anim.hpp"
#include "net-common.hpp"
#include "net-session.hpp"
#include "net-replication.hpp"
#include "coop/coop.hpp"

bool multiplayer = false;

// Co-op driver: coop::Tick handles host/join, and once a partner is connected the
// puppet replication runs.
void NetTick()
{
    NetAnimTickEarly();
    LARGE_INTEGER q0, q1;                                   // [perf-mod] parts
    QueryPerformanceCounter(&q0);
    coop::Tick();
    QueryPerformanceCounter(&q1);
    coop::NotePerfTicks(0, q1.QuadPart - q0.QuadPart);

    if (!multiplayer || !net::session::IsRunning())
        return;

    QueryPerformanceCounter(&q0);
    net::session::Update();
    NetTickPosePlayout();
    QueryPerformanceCounter(&q1);
    coop::NotePerfTicks(1, q1.QuadPart - q0.QuadPart);

    if (!net::session::IsConnected())
        return;

    if (!ENTITY::DOES_EXIST(SID("player")))
        return;

    QueryPerformanceCounter(&q0);
    net::replication::CoopTick(TIME::GET_DELTA_TIME());
    QueryPerformanceCounter(&q1);
    coop::NotePerfTicks(2, q1.QuadPart - q0.QuadPart);
}
