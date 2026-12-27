// Psychies No Return Co-op. Copyright (C) 2026 Psych. GPL-3.0, see LICENSE; attribution terms: NOTICE-PSYCHIES and NOTICE.
#pragma once
// what a partner-forwarded enemy hit (NEVT_COOP_HURT) does here. Pure, tested offline
// (psychies/tests/test_hurtguard.cpp).
//
// In No Return each PC runs its own wave and the copies are paired by name, so the host's attacker
// can be missing on the client (never spawned here) or already dead here. Applying that hit gave
// the client damage from an enemy it cannot see. Host and campaign keep the old rule exactly.
#include <cstdint>
#include <cmath>
#include <bit>
#include <limits>

namespace coop::hurtguard {

    // The generic UI fallback for a failed native is 0, which would turn a
    // missing damage sample into a kill. Keep it distinct from real zero HP.
    inline float EnemyHealthSample(uint64_t raw)
    {
        const float hp = std::bit_cast<float>(static_cast<uint32_t>(raw));
        return std::isfinite(hp) ? hp : std::numeric_limits<float>::quiet_NaN();
    }

    // Independent monotone counters never mix local damage with a partner replay.
    // Capture a local hit BEFORE overwriting the baseline with received HP.
    struct EnemyDamageTotals {
        float sent = 0.f;
        float received = 0.f;

        bool Capture(float baseline, float hp)
        {
            if (!std::isfinite(baseline) || !std::isfinite(hp) || hp < 0.f || !(hp < baseline - 0.01f)) return false;
            const float next = sent + (baseline - hp);
            if (!std::isfinite(next) || next <= sent) return false;
            sent = next;
            return true;
        }

        bool Merge(float peerTotal, float peerHp, float localHp, float& target)
        {
            if (!std::isfinite(peerTotal) || peerTotal <= received ||
                !std::isfinite(localHp) || localHp <= 0.f || !std::isfinite(peerHp) || peerHp < 0.f) return false;
            const float delta = peerTotal - received;
            received = peerTotal;
            // Absolute HP also covers the first hit received before local observation.
            target = delta >= localHp ? 0.f : localHp - delta;
            if (peerHp < target) target = peerHp;
            return true;
        }
    };

    // A remote health sample must never acknowledge an unsent local kill or
    // advance the local damage baseline when it is older than the health on screen.
    inline bool ValidEnemySample(uint64_t npc, float hp, uint8_t dead)
    {
        return npc && npc != ~uint64_t{0} && dead <= 1 && std::isfinite(hp) && (dead || hp >= 0.f);
    }
    inline bool ApplyPartnerHit(bool localDead, float local, float partner)
    {
        return !localDead && std::isfinite(local) && partner >= 0.f && partner < local - 0.01f;
    }
    // sustained flame hits can arrive long before the burn status, or on
    // enemies that never ignite. Keep the first impact and every HP update, but
    // don't restart a melee animation for every tiny tick in the same burst.
    struct SmallHitBurst {
        float last = -1.f;
        bool HealthOnly(float now, float damage, bool burning, bool recentFlame)
        {
            if (!recentFlame) return burning && damage < 5.f; // original burn rule
            if (damage > 5.f) return false;
            const bool repeating = last >= 0.f && now >= last && now - last < 0.15f;
            last = now;
            return burning || repeating;
        }
    };

    inline bool ConfirmEnemyDeath(uint64_t raw)
    {
        return raw != ~uint64_t{0} && raw != 0;
    }

    enum class HurtVerdict { Apply, CheckLos, IgnoreMissing, IgnoreDead };

    inline HurtVerdict DecideHurt(bool inNoReturn, bool isHost, uint64_t attacker, bool attackerExists, bool attackerDead)
    {
        if (inNoReturn && !isHost) {
            if (!attacker) return HurtVerdict::Apply;                    // explosion / unknown source
            if (!attackerExists) return HurtVerdict::IgnoreMissing;
            if (attackerDead) return HurtVerdict::IgnoreDead;
            return HurtVerdict::CheckLos;
        }
        return (attacker && attackerExists) ? HurtVerdict::CheckLos : HurtVerdict::Apply;
    }

    // the client dodged (L1) just before a forwarded melee hit landed on its copy in the host's game.
    // The host's copy dodges a round trip later, so the hit is dropped when our own dodge is at most graceWindowSec
    // old and the attacker is within maxMeleeDistM here. Known gunshots (attackKind == 0) are never dodge-graced.
    // splitAuthority (No Return since an earlier build): the client runs enemies too and forwards their hits on the
    // HOST's copy, so the host's dodge is graced the same way (it never was: client-owned melee was undodgeable).
    inline bool ShouldDodgeGraceHurt(bool isHost, bool hasAttacker, float attackerDistM, float timeSinceEvadeSec,
                                     float maxMeleeDistM = 4.5f, float graceWindowSec = 0.45f,
                                     uint8_t attackKind = 0xFF, bool splitAuthority = false)
    {
        if (attackKind == 0 || (attackKind >= 2 && attackKind != 0xFF)) return false;   // no dodge out of a blast, gas or fire
        return (!isHost || splitAuthority) && hasAttacker && attackerDistM >= 0.0f && attackerDistM <= maxMeleeDistM
            && timeSinceEvadeSec >= 0.0f && timeSinceEvadeSec <= graceWindowSec;
    }

    // melee hits (attackKind == 1) apply immediately without a 2-frame bullet-cover raycast.
    // so do blast / gas / fire (2, 3, 4, 6): they name the thrower, not a shot line (the bomb lands behind cover).
    inline bool ShouldSkipLosRayForHurt(uint8_t attackKind)
    {
        return attackKind != 0 && attackKind != 0xFF;   // was == 1
    }

    // melee attacks stagger more responsively (600 ms); bullet bursts keep the M3.76 anti-stunlock cooldown (1800 ms).
    inline uint64_t HurtReactCooldownMs(uint8_t attackKind)
    {
        return attackKind == 1 ? 600ull : 1800ull;
    }

    inline const char* VerdictName(HurtVerdict v)
    {
        switch (v) {
        case HurtVerdict::Apply: return "apply";
        case HurtVerdict::CheckLos: return "check line";
        case HurtVerdict::IgnoreMissing: return "missing";
        case HurtVerdict::IgnoreDead: return "dead";
        }
        return "?";
    }
}
