/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCCORPSERUNDECISION_H
#define _PLAYERBOT_DCCORPSERUNDECISION_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "G3D/Vector3.h"

#include "DcRezDecision.h"

namespace DcCorpseRunDecision
{
    enum class Phase { Release, GhostWalk, Revive, Meet, Escort, Handoff, Abort };
    enum class Reason
    {
        Eligible, Wipe, NoBotSurvivor, NoRunner,
        WrongInstance, RunnerMissing, RunnerDied, NoPortal, RunEnded, Engaged, Waiting,
        Advanced, ReleaseTimeout, GhostWalkTimeout, ReviveTimeout, MeetTimeout,
        EscortTimeout
    };

    inline constexpr bool BlocksAction(std::string_view name, bool attackOrMove, bool defending)
    {
        if (name == "dungeon clear rez party")
            return false;
        if (name.starts_with("dungeon clear") || name == "attack anything" ||
            name == "pull start" || name == "pull action" || name == "reach pull")
            return true;
        return !defending && (attackOrMove || name == "dps assist" || name == "tank assist");
    }

    enum class AutoRelease { Stock, Hold, Managed };

    inline constexpr AutoRelease DecideAutoRelease(bool managedDeath, bool electedCanRelease,
                                                   bool preventStockRelease, bool awaitingAdmission)
    {
        if (managedDeath || awaitingAdmission)
            return electedCanRelease ? AutoRelease::Managed : AutoRelease::Hold;
        return preventStockRelease ? AutoRelease::Hold : AutoRelease::Stock;
    }

    struct Member
    {
        bool dead;
        bool bot;
        bool healer;
        bool preferredClass;
        bool knowsResurrect;
        bool inInstance;
        bool runOwner = false;
    };

    struct Admission
    {
        Reason reason;
        int runner = -1;
    };

    inline constexpr bool CanStart(bool enabled, DcRezDecision::Inputs const& input,
                                  DcRezDecision::Result const& ordinary)
    {
        // The legacy verdict can disable at its global hold cap even before
        // the quiet grace. That does not by itself admit a corpse run.
        bool const quiet = !input.partyEngaged && !input.anySurvivorCombatFlagged &&
            (input.noRezzerQuietGraceMs == 0 ||
             (input.noRezzerQuietSinceMs != 0 &&
              input.nowMs - input.noRezzerQuietSinceMs >= input.noRezzerQuietGraceMs));
        return enabled && quiet && ordinary.outcome == DcRezDecision::Outcome::Disable &&
               ordinary.reason == DcRezDecision::Reason::NoRezzer;
    }

    inline Admission Admit(std::span<Member const> members)
    {
        bool survivor = false, botSurvivor = false, wrongInstance = false;
        int best = -1, bestRank = -1;
        for (std::size_t i = 0; i < members.size(); ++i)
        {
            Member const& m = members[i];
            if (!m.dead && m.inInstance)
            {
                survivor = true;
                botSurvivor |= m.bot;
            }
            if (m.runOwner || !m.dead || !m.bot || !m.knowsResurrect)
                continue;
            if (!m.inInstance)
            {
                wrongInstance = true;
                continue;
            }
            int const rank = m.healer ? 2 : m.preferredClass ? 1 : 0;
            if (rank > bestRank)
            {
                bestRank = rank;
                best = static_cast<int>(i);
            }
        }
        if (!survivor)
            return {Reason::Wipe};
        if (!botSurvivor)
            return {Reason::NoBotSurvivor};
        if (best < 0)
            return {wrongInstance ? Reason::WrongInstance : Reason::NoRunner};
        return {Reason::Eligible, best};
    }

    struct Signals
    {
        bool survivor = true;
        bool runnerPresent = true;
        bool runnerDied = false;
        bool invalidPortal = false;
        bool wrongInstance = false;
        bool engaged = false;
        bool released = false;
        bool portalEntered = false;
        bool aliveInInstance = false;
        bool met = false;
        bool escorted = false;
    };

    struct Step
    {
        Phase phase;
        Reason reason;
    };

    struct Limit { std::uint32_t ms; Reason reason; };

    struct LegClock
    {
        std::uint32_t last;
        std::uint32_t elapsed = 0;

        void Sample(std::uint32_t now, bool wasPaused)
        {
            if (!wasPaused)
                elapsed += now - last;
            last = now;
        }
    };

    template<class Body, class Safe>
    constexpr bool BetterEscortBody(Body const& body, int rank, int bestRank, bool owner, Safe isSafe)
    {
        return rank > bestRank && (owner || isSafe(body));
    }

    inline constexpr Limit Deadline(Phase phase)
    {
        switch (phase)
        {
            case Phase::Release:   return {15000, Reason::ReleaseTimeout};
            case Phase::GhostWalk: return {240000, Reason::GhostWalkTimeout};
            case Phase::Revive:    return {30000, Reason::ReviveTimeout};
            case Phase::Meet:      return {240000, Reason::MeetTimeout};
            case Phase::Escort:    return {300000, Reason::EscortTimeout};
            default:               return {0, Reason::Waiting};
        }
    }

    inline constexpr bool Active(Phase phase) { return phase <= Phase::Escort; }

    enum class EndAction { Wait, Disable, Handoff, ResumeAndHandoff };

    inline constexpr EndAction DecideEnd(Phase phase, bool stop, bool cancelled, bool deadOwnerPaused)
    {
        if (stop)
            return EndAction::Disable;
        if (cancelled)
            return deadOwnerPaused ? EndAction::ResumeAndHandoff : EndAction::Handoff;
        if (Active(phase))
            return EndAction::Wait;
        return phase == Phase::Handoff ? EndAction::Handoff : EndAction::Disable;
    }

    template <class Trail>
    void PreservePullTrail(bool enabled, Trail& retained, Trail* pullTrail)
    {
        if (!enabled)
            retained.clear();
        else if (pullTrail && !pullTrail->empty())
            retained = std::move(*pullTrail);
    }

    struct PortalChoice
    {
        std::uint32_t id = 0;
        float toCorpse = 0;
        float toGhost = 0;

        void Consider(std::uint32_t trigger, std::uint32_t sourceMap, std::uint32_t targetMap,
                      G3D::Vector3 const& source, G3D::Vector3 const& target,
                      std::uint32_t ghostMap, G3D::Vector3 const& ghost,
                      std::uint32_t corpseMap, G3D::Vector3 const& corpse)
        {
            if (sourceMap != ghostMap || targetMap != corpseMap)
                return;
            float const bodyDistance = (target - corpse).squaredLength();
            if (id && bodyDistance > toCorpse)
                return;
            float const ghostDistance = (source - ghost).squaredLength();
            if (!id || std::tie(bodyDistance, ghostDistance, trigger) < std::tie(toCorpse, toGhost, id))
                *this = {trigger, bodyDistance, ghostDistance};
        }
    };

    inline constexpr bool GhostPortalSphereContains(float dx, float dy, float dz, float radius)
    {
        return dx * dx + dy * dy + dz * dz <= radius * radius;
    }

    // Nonzero motion alone lets two projected endpoints send us back and forth.
    inline constexpr bool GhostPartialLegAdvances(float startDistance, float endDistance)
    {
        return startDistance - endDistance >= 1.0f;
    }

    // Join the furthest waypoint that actually starts movement. Visit each
    // candidate at most once, and don't re-probe the leg we just rejected.
    template<class TryWaypoint>
    std::optional<std::size_t> JoinGhostApproach(std::size_t count, std::optional<std::size_t> rejected,
                                                TryWaypoint tryWaypoint)
    {
        while (count != 0)
        {
            --count;
            if (rejected != count && tryWaypoint(count))
                return count;
        }
        return std::nullopt;
    }

    inline constexpr float MeetProgressYards = 1.5f;
    inline constexpr float RecoveryEndpointTolerance = 1.5f;

    // Tolerate ordinary navmesh-to-ground Z normalization, not projection
    // onto a distant polygon or another floor. Check the point actually issued.
    inline constexpr bool RecoveryEndpointOnMesh(bool found, float distance)
    {
        return found && distance <= RecoveryEndpointTolerance;
    }

    struct MeetFallback
    {
        static constexpr std::uint32_t StallMs = 10000;
        std::optional<std::uint32_t> sinceProgress;
        std::optional<std::uint32_t> sinceCatchUp;
        bool rezzerApproaches = false;

        void ReturnToSurvivors(std::uint32_t now)
        {
            sinceProgress = now;
            sinceCatchUp.reset();
            rezzerApproaches = false;
        }

        bool CatchUpExpired(bool caughtUp, std::uint32_t now)
        {
            if (caughtUp)
                sinceCatchUp.reset();
            else if (!sinceCatchUp)
                sinceCatchUp = now;
            return sinceCatchUp && now - *sinceCatchUp >= StallMs;
        }

        void Observe(bool eligible, bool survivorProgress, std::uint32_t now)
        {
            if (!eligible)
                *this = {};
            else if (!rezzerApproaches)
            {
                if (!sinceProgress || survivorProgress)
                    sinceProgress = now;
                else if (now - *sinceProgress >= StallMs)
                    rezzerApproaches = true;
            }
        }
    };

    struct MeetMember
    {
        bool rallied = false;

        void Observe(bool nearRezzer) { rallied |= nearRezzer; }
        bool Holds(bool rezzerApproaches) const { return rezzerApproaches && !rallied; }
    };

    template<class Id>
    struct MeetCandidate { Id id; float distance; };

    // Distance ranks new targets only. A winding route can temporarily take
    // the rezzer nearer to someone else; keep the unreached, reachable target.
    template<class Id>
    std::optional<MeetCandidate<Id>> SelectMeetCandidate(std::span<MeetCandidate<Id> const> candidates,
        std::span<Id const> rejected, std::optional<Id> pinned)
    {
        std::optional<MeetCandidate<Id>> nearest;
        for (auto const& candidate : candidates)
        {
            bool const isPinned = pinned == candidate.id;
            if (!isPinned && nearest && nearest->distance <= candidate.distance)
                continue;
            bool refused = false;
            for (Id const& id : rejected)
                refused |= candidate.id == id;
            if (refused)
                continue;
            if (isPinned)
                return candidate;
            nearest = candidate;
        }
        return nearest;
    }

    struct MeetTrailStep { std::size_t from, to, goal; };

    struct MeetTrailProgress
    {
        std::optional<std::size_t> goal;
        std::size_t bestRemaining = 0;

        bool Arrived(MeetTrailStep step)
        {
            auto remaining = [&](std::size_t i) { return i < step.goal ? step.goal - i : i - step.goal; };
            if (goal != step.goal)
            {
                goal = step.goal;
                bestRemaining = remaining(step.from);
            }
            auto const next = remaining(step.to);
            if (next >= bestRemaining)
                return false;
            bestRemaining = next;
            return true;
        }
    };

    inline constexpr Reason ReleaseAdmission(bool livingBotInInstance, bool partyEngaged)
    {
        if (!livingBotInInstance)
            return Reason::NoBotSurvivor;
        return partyEngaged ? Reason::Engaged : Reason::Eligible;
    }

    inline bool PathCrossesAggro(G3D::Vector3 const& center, float radius, float zBand,
                                G3D::Vector3 const& origin, std::span<G3D::Vector3 const> path)
    {
        for (std::size_t i = 1; i < path.size(); ++i)
        {
            auto const start = i == 1 ? origin : path[i - 1];
            auto const delta = path[i] - start;
            auto const offset = start - center;
            // Clip to the creature's vertical attack band before testing the closest point.
            float lo = 0.0f, hi = 1.0f;
            if (delta.z != 0.0f)
            {
                float const a = (-zBand - offset.z) / delta.z;
                float const b = ( zBand - offset.z) / delta.z;
                lo = std::max(lo, std::min(a, b));
                hi = std::min(hi, std::max(a, b));
                if (lo > hi)
                    continue;
            }
            else if (std::fabs(offset.z) > zBand)
                continue;
            float const lengthSq = delta.squaredLength();
            float const t = lengthSq > 0.0f ? std::clamp(-offset.dot(delta) / lengthSq, lo, hi) : lo;
            if ((offset + delta * t).squaredLength() < radius * radius)
                return true;
        }
        return false;
    }

    // Only an explicit pause stops the clock; a fight still spends the current leg's budget.
    inline constexpr Step Advance(Phase phase, std::uint32_t elapsed, Signals const& s, bool paused = false)
    {
        if (!Active(phase))
            return {phase, Reason::Waiting};
        if (!s.survivor)
            return {Phase::Abort, Reason::Wipe};
        if (!s.runnerPresent)
            return {Phase::Abort, Reason::RunnerMissing};
        if (s.runnerDied)
            return {Phase::Abort, Reason::RunnerDied};
        if (s.wrongInstance)
            return {Phase::Abort, Reason::WrongInstance};
        if (s.invalidPortal)
            return {Phase::Abort, Reason::NoPortal};
        if (paused)
            return {phase, Reason::Waiting};
        Limit const limit = Deadline(phase);
        if (elapsed >= limit.ms)
            return {Phase::Abort, limit.reason};
        // An external resurrection can occur before either managed opcode.
        if (phase < Phase::Meet && s.aliveInInstance)
            return {Phase::Meet, Reason::Advanced};
        if (s.engaged)
            return {phase, Reason::Engaged};
        switch (phase)
        {
            case Phase::Release:   if (s.released) return {Phase::GhostWalk, Reason::Advanced}; break;
            case Phase::GhostWalk: if (s.portalEntered) return {Phase::Revive, Reason::Advanced}; break;
            case Phase::Meet:      if (s.aliveInInstance && s.met) return {Phase::Escort, Reason::Advanced}; break;
            case Phase::Escort:    if (s.aliveInInstance && s.escorted) return {Phase::Handoff, Reason::Advanced}; break;
            default: break;
        }
        return {phase, Reason::Waiting};
    }

}

#endif // _PLAYERBOT_DCCORPSERUNDECISION_H
