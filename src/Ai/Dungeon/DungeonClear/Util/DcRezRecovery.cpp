/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcRezRecovery.h"

#include "Ai/Dungeon/DungeonClear/Action/DcActionShared.h"
#include "Ai/Dungeon/DungeonClear/Data/DcNeverTargetRegistry.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonEventTables.h"
#include "Ai/Dungeon/DungeonClear/DcPullContext.h"
#include "Ai/Dungeon/DungeonClear/DcValueKeys.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include "Ai/Dungeon/DungeonClear/Util/DcCombatFlag.h"
#include "Ai/Dungeon/DungeonClear/Util/DcCombatPurge.h"
#include "Ai/Dungeon/DungeonClear/Util/DcSocialQuarantine.h"
#include "Ai/Dungeon/DungeonClear/Util/DcCorpseRunDecision.h"
#include "Ai/Dungeon/DungeonClear/Util/DcMovement.h"
#include "Ai/Dungeon/DungeonClear/Util/DcMapScope.h"
#include "Ai/Dungeon/DungeonClear/Util/DcLeaderSignal.h"
#include "Ai/Dungeon/DungeonClear/Util/DcPlayerbotCompat.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRun.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRunWing.h"
#include "Ai/Dungeon/DungeonClear/Util/DcStatusPublisher.h"
#include "Ai/Dungeon/DungeonClear/Util/DcTargeting.h"
#include "Ai/Dungeon/DungeonClear/DcApproachState.h"
#include "Ai/Dungeon/DungeonClear/Util/ChunkedPathfinder.h"
#include "Ai/Dungeon/DungeonClear/Util/LongRangePathfinder.h"
#include "Ai/Dungeon/DungeonClear/Data/DeadminesGhostApproach.h"
#include "Ai/Dungeon/DungeonClear/Util/DcEngageGeometry.h"
#include "Ai/Dungeon/DungeonClear/Util/NavmeshSnap.h"
#include "TestRun/DcTestDungeonRegistry.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonClearTuning.h"
#include "Util/DcSpellCooldownCompat.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "CellImpl.h"
#include "Creature.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "GroupMgr.h"
#include "InstanceScript.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "MoveSplineInit.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace
{
    using namespace DcCorpseRunDecision;
    std::atomic<unsigned> episodeCount{0};

    struct SurvivorLeg
    {
        bool launched = false;
        std::optional<Position> completeLegEnd;
        std::optional<MeetTrailStep> trailStep;
    };
}

struct DcCorpseRunEpisode
{
    DcCorpseRunEpisode() { ++episodeCount; }
    ~DcCorpseRunEpisode() { --episodeCount; }

    std::mutex mutex; // shared by the instance and the outdoor map update threads
    ObjectGuid owner;
    ObjectGuid runner;
    ObjectGuid group;
    ObjectGuid escortCorpse;
    bool escortReady = false;
    uint32 map = 0;
    uint32 instance = 0;
    Phase phase = Phase::Release;
    Reason abortReason = Reason::Waiting;
    LegClock clock{};
    uint32 portal = 0;
    std::optional<std::size_t> portalWaypoint;
    MeetFallback meetFallback;
    std::vector<MeetCandidate<ObjectGuid>> meetCandidates;
    std::vector<ObjectGuid> meetRejected;
    std::optional<ObjectGuid> meetPinned;
    bool meetGroupCaughtUp = true;
    struct SurvivorProgress
    {
        float bestDistance;
        MeetMember member;
        MeetTrailProgress trail;
        std::optional<Position> completeLegEnd;
        std::optional<MeetTrailStep> trailStep;
    };
    std::unordered_map<ObjectGuid, SurvivorProgress> meetProgress;
    bool released = false;
    bool portalEntered = false;
    bool invalidPortal = false;
    bool wrongInstance = false;
    bool engaged = false;
    bool paused = false;
    bool stopRequested = false;
    std::optional<bool> requestedPause;
    std::optional<bool> requestedRecovery;
    std::vector<Position> trail;
    std::unordered_map<ObjectGuid, uint32> nextMove;
};

namespace
{
    std::mutex episodeIndexMutex;
    // Own the episode until the world tick has completed any abort cleanup,
    // even if a manual stop/disband has already reset the owner's run state.
    using EpisodeKey = std::pair<ObjectGuid, std::uint64_t>;
    std::map<EpisodeKey, std::shared_ptr<DcCorpseRunEpisode>> episodeIndex;
    std::unordered_map<ObjectGuid, std::weak_ptr<DcCorpseRunEpisode>> runnerIndex;

    std::shared_ptr<DcCorpseRunEpisode> FindEpisode(Player* bot)
    {
        if (!bot || !episodeCount.load(std::memory_order_relaxed))
            return {};
        std::lock_guard lock(episodeIndexMutex);
        if (auto it = runnerIndex.find(bot->GetGUID()); it != runnerIndex.end())
            return it->second.lock();
        Group const* group = bot->GetGroup();
        Map const* map = bot->FindMap();
        if (!group || !DcMapScope::Contains(map, bot))
            return {};
        auto const it = episodeIndex.find({group->GetGUID(),
            DcMapScope::InstanceKey(map->GetId(), map->GetInstanceId())});
        return it == episodeIndex.end() ? nullptr : it->second;
    }

    bool PublishEpisode(std::shared_ptr<DcCorpseRunEpisode> const& episode)
    {
        std::lock_guard lock(episodeIndexMutex);
        if (runnerIndex.find(episode->runner) != runnerIndex.end() ||
            !episodeIndex.emplace(EpisodeKey{episode->group,
                DcMapScope::InstanceKey(episode->map, episode->instance)}, episode).second)
            return false;
        runnerIndex[episode->runner] = episode;
        return true;
    }

    void UnpublishEpisode(DcCorpseRunEpisode const& e)
    {
        std::lock_guard lock(episodeIndexMutex);
        runnerIndex.erase(e.runner);
        episodeIndex.erase({e.group, DcMapScope::InstanceKey(e.map, e.instance)});
    }

    bool InEpisodeMap(Player const* player, DcCorpseRunEpisode const& episode)
    {
        Map const* map = player ? player->FindMap() : nullptr;
        return map && map->GetId() == episode.map && map->GetInstanceId() == episode.instance &&
               DcMapScope::Contains(map, player);
    }

    char const* PhaseName(Phase phase)
    {
        switch (phase)
        {
            case Phase::Release:   return "release";
            case Phase::GhostWalk: return "ghost_walk";
            case Phase::Revive:    return "revive";
            case Phase::Meet:      return "meet";
            case Phase::Escort:    return "escort";
            case Phase::Handoff:   return "post_combat_resurrection";
            case Phase::Abort:     return "abort";
        }
        return "";
    }

    char const* ReasonName(Reason reason)
    {
        switch (reason)
        {
            case Reason::Eligible:         return "no_rezzer";
            case Reason::Wipe:             return "wipe";
            case Reason::NoBotSurvivor:    return "no_bot_survivor";
            case Reason::NoRunner:         return "no_dead_bot_with_resurrect";
            case Reason::WrongInstance:    return "wrong_instance";
            case Reason::RunnerMissing:    return "runner_missing";
            case Reason::RunnerDied:       return "runner_died";
            case Reason::NoPortal:         return "no_portal";
            case Reason::RunEnded:         return "run_ended";
            case Reason::Engaged:          return "party_engaged";
            case Reason::Waiting:          return "waiting";
            case Reason::Advanced:         return "leg_complete";
            case Reason::ReleaseTimeout:   return "release_timeout";
            case Reason::GhostWalkTimeout: return "ghost_walk_timeout";
            case Reason::ReviveTimeout:    return "revive_timeout";
            case Reason::MeetTimeout:      return "meet_timeout";
            case Reason::EscortTimeout:    return "escort_timeout";
        }
        return "";
    }

    // A resurrection-capable bot must have an actual repeatable party spell,
    // not Reincarnation/Soulstone (different effects) or a cooldown battle rez.
    SpellInfo const* FindKnownResurrectSpell(Player const* p, bool ordinaryOnly);
    bool AnyMemberEngaged(std::vector<Player*> const& players);
    bool CorpseAmongIdleHostiles(Player* corpse);
    bool RezBlockedByInstance(Player* p);

    bool SupportsCorpseRun(Map const* map)
    {
        // Oculus has its own party regroup mechanic, which cannot recover
        // an elected ghost still on the outdoor map.
        return map && map->IsNonRaidDungeon() && map->GetId() != DcOculus::MAP_ID;
    }

    bool TryStartCorpseRun(Player* bot, Player* owner, DcRunState& run,
                           std::vector<Player*> const& players, uint32 now)
    {
        Group* group = bot->GetGroup();
        Map const* map = bot->FindMap();
        if (!group || !DcMapScope::Contains(map, owner))
            return false;
        std::vector<DcCorpseRunDecision::Member> choices;
        choices.reserve(players.size());
        for (Player* p : players)
        {
            // BuildSnapshot admits only players present in this Map object.
            bool const dead = p->isDead();
            if (!dead && (p->IsInCombat() || DcCombatFlag::IsEngaged(p)))
                return false;
            bool const isBot = GET_PLAYERBOT_AI(p) != nullptr;
            uint8 const cls = p->getClass();
            bool const preferred = cls == CLASS_PRIEST || cls == CLASS_PALADIN || cls == CLASS_SHAMAN;
            // Unreleased bodies still belong to the Player on this map.
            bool const bodyHere = !dead || !p->HasPlayerFlag(PLAYER_FLAGS_GHOST);
            choices.push_back({dead, isBot, PlayerbotAI::IsHeal(p), preferred,
                               p != owner && dead && isBot && bodyHere && FindKnownResurrectSpell(p, true), bodyHere, p == owner});
        }
        auto const admission = Admit(choices);
        if (admission.runner < 0)
            return false;

        Player* runner = players[admission.runner];
        auto episode = std::make_shared<DcCorpseRunEpisode>();
        episode->owner = owner->GetGUID();
        episode->group = group->GetGUID();
        episode->runner = runner->GetGUID();
        episode->map = bot->GetMapId();
        episode->instance = bot->GetInstanceId();
        episode->clock = {now};
        auto* ownerAI = GET_PLAYERBOT_AI(owner);
        if (run.corpseRunTrail.empty())
            episode->trail = ownerAI->GetAiObjectContext()->GetValue<DcPullContext&>(DcKey::PullContext)->Get().breadcrumbs;
        else
            episode->trail = std::exchange(run.corpseRunTrail, {});

        if (!PublishEpisode(episode))
            return false;
        LOG_INFO("playerbots.dungeonclear", "[DC:{}] Corpse run: {} elected to release",
                 owner->GetName(), runner->GetName());
        run.corpseRun = episode;
        run.BumpEventProgress();
        if (PlayerbotAI* ai = GET_PLAYERBOT_AI(bot))
            DcStatusPublisher::SendAddonMessage(ai, "CHAT\t" + runner->GetName() +
                " is walking back through the dungeon entrance to resurrect the party.");
        return true;
    }

    constexpr float MeetRadius = 18.0f;
    constexpr float EscortRadius = 24.0f;
    constexpr float BodyRadius = 24.0f;

    void SetPhase(Player* bot, DcRunState* run, DcCorpseRunEpisode& e, Step step, uint32 now)
    {
        if (bot)
            LOG_INFO("playerbots.dungeonclear", "[DC:{}] Corpse run: {} -> {} ({}, {} ms)",
                     bot->GetName(), PhaseName(e.phase), PhaseName(step.phase), ReasonName(step.reason),
                     e.clock.elapsed);
        e.phase = step.phase;
        if (e.phase == Phase::Abort)
            e.abortReason = step.reason;
        e.clock = {now};
        e.meetFallback = {};
        e.meetCandidates.clear();
        e.meetRejected.clear();
        e.meetPinned.reset();
        e.meetProgress.clear();
        if (e.phase != Phase::Abort && run)
            run->BumpEventProgress();
    }

    bool Near(Player const* a, Player const* b, float radius)
    {
        return a->GetExactDist(b) <= radius && a->IsWithinLOSInMap(b);
    }

    // Called only by the world tick, after both map update threads have
    // finished. Keep only GUIDs and scalars from the party snapshot, so
    // every trigger/action reads the same decision without retaining Players.
    void UpdateCorpseRun(Group* group, Player* owner, DcRunState& run, DcCorpseRunEpisode& e, uint32 now)
    {
        Player* runner = ObjectAccessor::FindConnectedPlayer(e.runner);
        Player* corpse = nullptr;
        int rank = -1;
        e.meetCandidates.clear();
        e.meetGroupCaughtUp = true;
        bool survivorProgress = false;
        bool const runnerInside = InEpisodeMap(runner, e);
        bool const runnerAlive = runnerInside && runner->IsAlive();
        Signals signals;
        signals.survivor = runnerAlive;
        signals.runnerPresent = runner && group && runner->GetGroup() == group;
        signals.runnerDied = runnerInside && runner->isDead() && e.phase >= Phase::Meet;
        signals.released = e.released;
        signals.portalEntered = e.portalEntered;
        signals.aliveInInstance = runnerAlive;
        signals.invalidPortal = e.invalidPortal && !runnerAlive;
        signals.wrongInstance = e.wrongInstance ||
            (!runnerInside && runner && runner->IsInWorld() && !runner->IsBeingTeleported() &&
             (runner->IsAlive() || e.portalEntered || e.phase >= Phase::Meet));
        signals.met = true;
        e.escortReady = true;
        for (GroupReference* ref = group ? group->GetFirstMember() : nullptr; ref; ref = ref->next())
        {
            Player* p = ref->GetSource();
            if (!InEpisodeMap(p, e))
                continue;
            signals.engaged |= DcCombatFlag::IsEngaged(p);
            if (p->IsAlive())
            {
                if (p != runner && GET_PLAYERBOT_AI(p))
                {
                    signals.survivor = true;
                    if (runnerAlive)
                    {
                        float const distance = runner->GetExactDist(p);
                        bool const visible = distance <= EscortRadius && runner->IsWithinLOSInMap(p);
                        bool const met = visible && distance <= MeetRadius;
                        signals.met &= met;
                        e.escortReady &= visible;
                        if (e.phase == Phase::Meet)
                        {
                            auto& progress = e.meetProgress.try_emplace(p->GetGUID(),
                                DcCorpseRunEpisode::SurvivorProgress{distance, {}, {}, {}, {}}).first->second;
                            if (met && !progress.member.rallied)
                                e.meetRejected.clear(); // new approach position can reach previously refused allies
                            progress.member.Observe(met);
                            if (!progress.member.rallied)
                                e.meetCandidates.push_back({p->GetGUID(), distance});
                            else
                                e.meetGroupCaughtUp &= met;

                            if (!e.meetFallback.rezzerApproaches)
                            {
                                if (progress.bestDistance - distance >= MeetProgressYards)
                                {
                                    progress.bestDistance = distance;
                                    survivorProgress = true;
                                }
                                // Count actual arrival, not merely issuing a
                                // spline. Breadcrumbs count only a new best
                                // trail position in the requested direction.
                                if (progress.completeLegEnd &&
                                    p->GetExactDist(&*progress.completeLegEnd) <= MeetProgressYards)
                                {
                                    survivorProgress |= !progress.trailStep || progress.trail.Arrived(*progress.trailStep);
                                    progress.completeLegEnd.reset();
                                    progress.trailStep.reset();
                                }
                            }
                        }
                    }
                }
            }
            else if (e.phase == Phase::Escort && runnerAlive && !p->HasPlayerFlag(PLAYER_FLAGS_GHOST))
            {
                int const candidate = PlayerbotAI::IsHeal(p) ? 2 : PlayerbotAI::IsTank(p) ? 1 : 0;
                if (BetterEscortBody(p, candidate, rank, p == owner,
                    [](Player* body) { return !CorpseAmongIdleHostiles(body); }))
                {
                    rank = candidate;
                    corpse = p;
                }
            }
        }

        e.engaged = signals.engaged;
        e.clock.Sample(now, e.paused);
        e.paused = run.paused;
        if (e.phase == Phase::Meet)
        {
            bool const eligible = runnerAlive && !signals.met && !e.engaged && !e.paused;
            e.meetFallback.Observe(eligible, survivorProgress, now);
            if (!eligible)
            {
                e.meetRejected.clear();
                e.meetPinned.reset();
                e.meetProgress.clear();
            }
            else if (e.meetPinned &&
                     std::none_of(e.meetCandidates.begin(), e.meetCandidates.end(), [&](auto const& candidate)
                     { return candidate.id == *e.meetPinned; }))
                e.meetPinned.reset(); // no longer alive, present, or unmet
        }
        e.escortCorpse = corpse ? corpse->GetGUID() : ObjectGuid::Empty;
        // No safe body is a handoff to normal rez/stand-down, not a claim
        // that everyone was restored. A runner in transfer cannot hand off.
        signals.escorted = runnerAlive && e.escortReady && (!corpse || Near(runner, corpse, BodyRadius));

        if (e.engaged || e.paused)
            for (auto const& [guid, attemptedAt] : e.nextMove)
                if (Player* p = ObjectAccessor::FindPlayer(guid); InEpisodeMap(p, e) &&
                    p->GetMotionMaster()->GetCurrentMovementGeneratorType() == ESCORT_MOTION_TYPE)
                    DcMovement::StopBot(p, DcMovement::Stop::Hold);

        Step const step = Advance(e.phase, e.clock.elapsed, signals, e.paused);
        if (step.phase != e.phase)
            SetPhase(owner, &run, e, step, now);
    }

    uint32 FindPortal(Player* bot)
    {
        auto const& body = bot->GetCorpseLocation();
        uint32 const corpseMap = body.GetMapId();
        uint32 const ghostMap = bot->GetMapId();
        G3D::Vector3 const corpse(body.GetPositionX(), body.GetPositionY(), body.GetPositionZ());
        G3D::Vector3 const ghost(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        PortalChoice best;
        for (auto const& [id, entrance] : sObjectMgr->GetAllAreaTriggerTeleports())
        {
            if (entrance.target_mapId != corpseMap)
                continue;
            if (AreaTrigger const* source = sObjectMgr->GetAreaTrigger(id))
                // Several wings share a map ID. Prefer the destination closest
                // to the body, not whichever entrance the ghost can reach first.
                best.Consider(id, source->map, entrance.target_mapId,
                    {source->x, source->y, source->z}, {entrance.target_X, entrance.target_Y, entrance.target_Z},
                    ghostMap, ghost, corpseMap, corpse);
        }
        return best.id;
    }

    Movement::PointsArray DirectLeg(Player* bot, Position const& target, bool* complete = nullptr)
    {
        PathGenerator path(bot);
        if (!path.CalculatePath(target.GetPositionX(), target.GetPositionY(), target.GetPositionZ()) ||
            (path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_SHORTCUT | PATHFIND_SHORT | PATHFIND_NOT_USING_PATH)) ||
            path.GetPath().size() < 2)
            return {};
        if (complete)
            *complete = (path.GetPathType() & PATHFIND_NORMAL) &&
                        !(path.GetPathType() & (PATHFIND_INCOMPLETE | PATHFIND_FARFROMPOLY));
        return path.GetPath();
    }

    Movement::PointsArray StridedLeg(Player* bot, Position const& target)
    {
        auto route = ChunkedPathfinder::Build(bot, bot->GetMapId(), 0,
            target.GetPositionX(), target.GetPositionY(), target.GetPositionZ(), 1);
        if (route.segments.empty() || route.segments.front().polyline.empty())
            return {};
        auto points = std::move(route.segments.front().polyline);
        points.insert(points.begin(), G3D::Vector3(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()));
        return points;
    }

    // Limit the live spline, not the navmesh search, and retain its corners.
    bool LimitLeg(Movement::PointsArray& points, float maxDistance)
    {
        if (points.size() < 2)
            return false;
        float length = 0.0f;
        for (std::size_t i = 1; i < points.size(); ++i)
        {
            float const segment = (points[i] - points[i - 1]).length();
            if (length + segment > maxDistance)
            {
                points[i] = points[i - 1] + (points[i] - points[i - 1]) * ((maxDistance - length) / segment);
                points.resize(i + 1);
                break;
            }
            length += segment;
        }
        return (points.back() - points.front()).squaredLength() >= 0.09f;
    }

    bool RecoveryEndpoint(Player const* bot, G3D::Vector3 const& point)
    {
        auto const snap = NavmeshSnap::Snap(bot->GetMap(), point.x, point.y, point.z, 2.0f, 3.0f);
        return RecoveryEndpointOnMesh(snap.ok, snap.distance);
    }

    // Screen the whole capped spline (including bends), not just its endpoint.
    struct MeetIdleHostiles
    {
        Player* bot;
        Movement::PointsArray const& path;
        G3D::Vector3 origin;
        bool exposed = false;

        void Visit(CreatureMapType& creatures)
        {
            if (exposed)
                return;
            constexpr float splinePadding = 2.0f;
            for (auto const& ref : creatures)
            {
                Creature const* c = ref.GetSource();
                if (!c->IsAlive() || !c->InSamePhase(bot) || c->IsEngaged() || c->IsInCombat() ||
                    c->IsCombatDisallowed() || c->IsImmuneToPC() || c->IsCivilian() || c->IsNeutralToAll() ||
                    DcEngageGeometry::IsDisplayedDead(c) || !c->IsHostileTo(bot))
                    continue;
                float const range = c->GetAggroRange(bot) + c->m_CombatDistance;
                if (range <= 0.0f)
                    continue;
                float const floor = c->CanFly() ? std::numeric_limits<float>::infinity() :
                    CREATURE_Z_ATTACK_RANGE + c->m_CombatDistance + c->GetObjectSize() + bot->GetObjectSize();
                G3D::Vector3 const center(c->GetPositionX(), c->GetPositionY(), c->GetPositionZ());
                if (PathCrossesAggro(center, range + splinePadding, floor + splinePadding, origin, path))
                {
                    exposed = true;
                    return;
                }
            }
        }

        template<class T>
        void Visit(GridRefMgr<T>&) {}
    };

    bool SoloMeetExposed(Player* bot, Movement::PointsArray const& points, float cap)
    {
        auto* map = bot->GetMap();
        float const radius = cap + std::max({60.0f, map->GetVisibilityRange(),
            MAX_AGGRO_RADIUS * sWorld->getRate(RATE_CREATURE_AGGRO)}) + 2.0f;
        auto const origin = !bot->movespline->Finalized() && !bot->movespline->onTransport
            ? G3D::Vector3(bot->movespline->ComputePosition()) : points.front();
        MeetIdleHostiles blockers{bot, points, origin};
        Cell::VisitObjects(origin.x, origin.y, map, blockers, radius);
        return blockers.exposed;
    }

    SurvivorLeg LaunchSurvivorLeg(Player* bot, Movement::PointsArray& points, float cap,
                                  bool complete, bool solo = false)
    {
        if (!LimitLeg(points, cap) || !RecoveryEndpoint(bot, points.back()))
            return {};
        if (points.size() == 2)
        {
            // Preserve the validated segment instead of having the core
            // re-path a two-point escort to a different endpoint.
            auto const midpoint = (points.front() + points.back()) * 0.5f;
            points.insert(points.begin() + 1, midpoint);
        }
        if (solo && SoloMeetExposed(bot, points, cap))
            return {};
        SurvivorLeg leg;
        leg.launched = DcMovement::SplinePath(GET_PLAYERBOT_AI(bot), points, MovementPriority::MOVEMENT_COMBAT);
        if (leg.launched && complete)
        {
            auto const& end = points.back();
            if (bot->GetExactDist(end.x, end.y, end.z) >= 2 * MeetProgressYards)
                leg.completeLegEnd.emplace(end.x, end.y, end.z);
        }
        return leg;
    }

    SurvivorLeg WalkLongSurvivorLeg(Player* bot, Position const& target, float cap, bool requireComplete)
    {
        auto route = LongRangePathfinder::Build(bot, target.GetPositionX(), target.GetPositionY(),
                                                target.GetPositionZ());
        if (!route.reachable || route.segments.empty() || (requireComplete && !route.complete))
            return {};
        auto points = std::move(route.segments.front().polyline);
        points.insert(points.begin(), G3D::Vector3(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()));
        return LaunchSurvivorLeg(bot, points, cap, route.complete, requireComplete);
    }

    SurvivorLeg WalkSurvivorLeg(Player* bot, Position const& target, float cap)
    {
        bool complete = false;
        auto points = DirectLeg(bot, target, &complete);
        if (complete)
        {
            auto leg = LaunchSurvivorLeg(bot, points, cap, true);
            if (leg.launched)
                return leg;
        }
        return WalkLongSurvivorLeg(bot, target, cap, false);
    }

    bool LaunchGhostLeg(Player* bot, Movement::PointsArray& points, Position const& target, bool reachesGoal)
    {
        if (!LimitLeg(points, 120.0f))
            return false;
        auto const& end = points.back();
        if (!reachesGoal && !GhostPartialLegAdvances(bot->GetExactDist(&target), target.GetExactDist(end.x, end.y, end.z)))
            return false;
        bot->GetMotionMaster()->Clear();
        Movement::MoveSplineInit move(bot);
        move.MovebyPath(points);
        move.SetWalk(false);
        return move.Launch() > 0;
    }

    bool PortalContains(AreaTrigger const& portal, G3D::Vector3 const& endpoint)
    {
        // Require the navmesh to put the player center inside the trigger.
        // This is conservative for spherical triggers (the core also allows
        // for unit size). WalkGhost still checks the live core predicate.
        if (portal.radius > 0.0f)
            return GhostPortalSphereContains(endpoint.x - portal.x, endpoint.y - portal.y,
                                             endpoint.z - portal.z, portal.radius);
        return Position(endpoint.x, endpoint.y, endpoint.z)
            .IsWithinBox(Position(portal.x, portal.y, portal.z, portal.orientation),
                         portal.length / 2, portal.width / 2, portal.height / 2);
    }

    void WalkPortalLeg(Player* bot, AreaTrigger const& portal, bool useDeadminesApproach,
                       std::optional<std::size_t>& waypoint)
    {
        Position const center(portal.x, portal.y, portal.z);
        auto reachesPortal = [&](Movement::PointsArray const& points)
        {
            return !points.empty() && PortalContains(portal, points.back());
        };
        constexpr float waypointRadius = 1.5f;
        auto reachesWaypoint = [](Movement::PointsArray const& points, Position const& target)
        {
            return !points.empty() && target.GetExactDistSq(points.back().x, points.back().y, points.back().z) <=
                waypointRadius * waypointRadius;
        };

        auto const& route = DcDeadminesGhostApproach::Waypoints;
        auto selected = std::exchange(waypoint, std::nullopt);
        auto tryStride = [&](Position const& target, auto reachesGoal)
        {
            auto points = StridedLeg(bot, target);
            return LaunchGhostLeg(bot, points, target, reachesGoal(points));
        };
        auto tryWaypoint = [&](std::size_t index, bool allowPartial)
        {
            Position const& target = route[index];
            auto points = DirectLeg(bot, target);
            auto const reaches = [&](Movement::PointsArray const& path) { return reachesWaypoint(path, target); };
            bool const complete = reaches(points);
            return ((complete || allowPartial) && LaunchGhostLeg(bot, points, target, complete)) ||
                   (allowPartial && tryStride(target, reaches));
        };

        std::optional<std::size_t> rejected;
        if (selected)
        {
            while (*selected + 1 < route.size() && bot->GetExactDist(&route[*selected]) <= waypointRadius)
                ++*selected;
            if (bot->GetExactDist(&route[*selected]) > waypointRadius)
            {
                if (tryWaypoint(*selected, true))
                {
                    waypoint = selected;
                    return;
                }
                rejected = selected;
            }
        }

        auto portalPath = DirectLeg(bot, center);
        bool const directReaches = reachesPortal(portalPath);
        if (directReaches && LaunchGhostLeg(bot, portalPath, center, true))
            return;

        if (useDeadminesApproach)
        {
            waypoint = JoinGhostApproach(route.size(), rejected, [&](std::size_t i)
            {
                float const distance = bot->GetExactDist(&route[i]);
                // At the start, a partial route can head toward the first
                // waypoint. Rejoin only at a reachable alternative thereafter.
                return distance > waypointRadius && distance <= 450.0f && tryWaypoint(i, i == 0 && !rejected);
            });
            if (waypoint)
                return;
        }

        if (directReaches || !LaunchGhostLeg(bot, portalPath, center, false))
            tryStride(center, reachesPortal);
    }

    // Prefer the contiguous section of the party's trail within reach. Use a
    // short navmesh hop to it; if we walk off either end (or it isn't usable
    // from this floor), continue via the ordinary pathfinder.
    SurvivorLeg WalkTrailLeg(Player* bot, Position const& target, std::vector<Position> const& trail)
    {
        if (trail.size() > 1)
        {
            auto nearest = [&](Position const& pos)
            {
                return std::min_element(trail.begin(), trail.end(), [&](Position const& a, Position const& b)
                {
                    return a.GetExactDistSq(&pos) < b.GetExactDistSq(&pos);
                });
            };
            auto const here = nearest(bot->GetPosition());
            auto const goal = nearest(target);
            if (here != goal && bot->GetExactDist(&*here) <= 12.0f)
            {
                auto const step = here + (goal > here ? 1 : -1);
                auto leg = WalkSurvivorLeg(bot, *step, 24.0f);
                if (leg.launched)
                {
                    if (leg.completeLegEnd && step->GetExactDist(&*leg.completeLegEnd) <= MeetProgressYards)
                        leg.trailStep = MeetTrailStep{static_cast<std::size_t>(here - trail.begin()),
                            static_cast<std::size_t>(step - trail.begin()),
                            static_cast<std::size_t>(goal - trail.begin())};
                    else
                        leg.completeLegEnd.reset(); // not yet at the next breadcrumb
                    return leg;
                }
            }
        }
        return WalkSurvivorLeg(bot, target, 28.0f);
    }
}

namespace
{
    using DcRezDecision::Member;

    // Does a dead same-map group member hold a resurrect offer from `p`? A
    // completed resurrect raises no one: it leaves an offer, which the rez rung
    // accepts on the corpse's behalf on its next tick (DungeonClearRezPartyAction).
    // By then a cooldown-gated resurrect is on cooldown, so KnownResurrectSpell no
    // longer returns it. Without this the caster would drop out of the election
    // before it accepts, and the body would wait on an offer nobody takes up.
    bool HoldsResurrectOffer(Player const* p)
    {
        Group const* group = p->GetGroup();
        if (!group)
            return false;
        Map const* map = p->FindMap();
        for (GroupReference const* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player const* member = ref->GetSource();
            if (member != p && DcMapScope::Contains(map, member) &&
                member->isDead() && member->isResurrectRequestedBy(p->GetGUID()))
                return true;
        }
        return false;
    }

    bool IsRezClass(Player const* p)
    {
        switch (p->getClass())
        {
            case CLASS_PRIEST:
            case CLASS_PALADIN:
            case CLASS_SHAMAN:
            case CLASS_DRUID:
                return true;
            // The other six stock classes cannot know a spell with effect 18 or
            // 113 (checked against Spell.dbc). Listing them keeps stock literally
            // unchanged and keeps them off the scan and its lock.
            case CLASS_WARRIOR:
            case CLASS_ROGUE:
            case CLASS_HUNTER:
            case CLASS_MAGE:
            case CLASS_WARLOCK:
            case CLASS_DEATH_KNIGHT:
                return false;
            default:
                // Any other class counts when it knows a resurrect of its own —
                // custom classes on forks (Conquest of Azeroth's classes 12-32:
                // Revivify, Phoenix Rebirth, Reclaim Soul, ...). Without this a
                // party made of them never has a rezzer, and every non-wipe
                // death ends the run as NoRezzer. `default:` rather than a
                // `>= MAX_CLASSES` test, since a fork that adds classes has
                // usually raised MAX_CLASSES.
                return DcRezRecovery::KnownResurrectSpell(p) != nullptr ||
                       HoldsResurrectOffer(p);
        }
    }

    bool IsResurrectSpell(SpellInfo const* info)
    {
        for (SpellEffectInfo const& effect : info->Effects)
            if (effect.Effect == SPELL_EFFECT_RESURRECT ||
                effect.Effect == SPELL_EFFECT_RESURRECT_NEW)
                return true;
        return false;
    }

    // The member whose DcRunState owns this run — DEAD OR ALIVE. This used to be a
    // copy of the walk; it now shares one body with the terminal rungs, which need
    // exactly the same dead-tolerance for exactly the same reason. See
    // DcLeaderSignal::FindRunOwner and the header comment.
    Player* ResolveRunOwner(Player* bot) { return DcLeaderSignal::FindRunOwner(bot); }

    // Is a live hostile nobody is fighting standing beside this body? Then a rezzer
    // walking to it walks into an unpulled pack — see DcRezDecision's
    // UnsafeStandDown branch. Idle only: a mob still fighting the party is the
    // engagement gate's business, and counting it would stand the recovery down
    // (and spend the episode's one announcement) in the middle of a fight that is
    // about to leave the body safe.
    bool CorpseAmongIdleHostiles(Player* corpse)
    {
        if (!corpse || !corpse->IsInWorld())
            return false;
        std::list<Unit*> nearby;
        Acore::AnyUnfriendlyUnitInObjectRangeCheck check(corpse, corpse,
                                                         DC_REZ_CORPSE_HOSTILE_RADIUS);
        Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(
            corpse, nearby, check);
        Cell::VisitObjects(corpse, searcher, DC_REZ_CORPSE_HOSTILE_RADIUS);
        for (Unit* u : nearby)
        {
            Creature* c = u ? u->ToCreature() : nullptr;
            if (!c || !c->IsAlive() || c->IsInCombat() || c->IsTotem() || c->IsCivilian() ||
                c->IsCritter() || c->IsTrigger() || c->HasReactState(REACT_PASSIVE) ||
                c->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE))
                continue;
            if (!c->IsHostileTo(corpse))
                continue;
            if (DcNeverTargetRegistry::IsNeverTarget(corpse->GetMapId(), c->GetEntry(), c->GetPositionX(),
                                                    c->GetPositionY()))
                continue;
            return true;
        }
        return false;
    }

    // Same-instance group snapshot, KEEPING dead members (unlike the Smart Rest
    // snapshot — the corpses are the whole point here). `players` receives the
    // matching Player* per row so verdict indices resolve to live identities.
    void BuildSnapshot(Player* bot, Player* owner, std::vector<Member>& out,
                       std::vector<Player*>& players)
    {
        Map const* map = bot->FindMap();
        auto add = [&](Player* member)
        {
            if (!DcMapScope::Contains(map, member))
                return;
            Member m;
            m.isDead = member->isDead();
            m.canRezClass = IsRezClass(member);
            m.isHealerRole = PlayerbotAI::IsHeal(member);
            m.isTankRole = PlayerbotAI::IsTank(member);
            m.isBot = GET_PLAYERBOT_AI(member) != nullptr;
            m.corpseUnsafe = m.isDead && CorpseAmongIdleHostiles(member);
            m.isLeader = owner && member == owner;
            out.push_back(m);
            players.push_back(member);
        };

        Group* group = bot->GetGroup();
        if (!group)
        {
            add(owner ? owner : bot);
            return;
        }
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
            add(ref->GetSource());
    }

    // Instantaneous "is the party fighting" read for the clock freeze. The
    // latched variant (IsPartyEngagedLatched) is file-local to DcLeaderSignal;
    // a bare read is safe HERE because a false flicker merely clears and
    // re-stamps the clock — which RESETS the timeout budget, the forgiving
    // direction — it can never expire recovery early.
    //
    // ENGAGEMENT, not the combat flag: a resurrection cast is refused while
    // flagged ("rez party: cast 'resurrection' -> not possible yet"), so under a
    // phantom flag — a 45yd hostile area aura with nothing aggroed — the recovery
    // can never complete AND the flag froze this very clock, so the timeout that
    // is supposed to bound it never arrived. The run then held over the corpse
    // forever, inside the aura (Arcatraz heroic, tr-20260801-194932-20: hand-
    // rezzed by the player to unstick it). A real fight still freezes the clock.
    bool AnyMemberEngaged(std::vector<Player*> const& players)
    {
        for (Player* p : players)
            if (DcCombatFlag::IsEngaged(p))
                return true;
        return false;
    }

    // "Would the resurrect spell even be allowed here?" — a mirror of the exploit
    // guard in Spell::CheckCast (Spell.cpp, "Xinef: exploit protection"), which
    // refuses SPELL_EFFECT_RESURRECT outright — SPELL_FAILED_TARGET_CANNOT_BE_
    // RESURRECTED, in or out of combat — for any player casting inside a dungeon
    // whose InstanceScript reports an encounter in progress.
    //
    // Read from the CASTER's side because that is what the core reads: the guard
    // keys off m_caster's map and instance script, not the corpse's.
    bool RezBlockedByInstance(Player* p)
    {
        if (!p)
            return false;
        Map* map = p->GetMap();
        if (!map || !map->IsDungeon())
            return false;
        InstanceScript* const instance = DcTargeting::GetInstanceScript(p);
        return instance && instance->IsEncounterInProgress();
    }

    // Same read, from a bare group walk instead of a built snapshot — for
    // IsElectedRezzer, which answers a stand-down question and has no reason to
    // pay for the snapshot EvaluateImpl builds.
    bool AnySameMapMemberEngaged(Player* bot)
    {
        Group* group = bot->GetGroup();
        if (!group)
            return DcCombatFlag::IsEngaged(bot);
        Map const* map = bot->FindMap();
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (DcMapScope::Contains(map, member) && DcCombatFlag::IsEngaged(member))
                return true;
        }
        return false;
    }

    // "Is there a corpse at all?" — EvaluateImpl's very first question, answered
    // from the group list instead of from the two vectors BuildSnapshot allocates
    // to ask it. IsElectedRezzer runs on every rez-class follower on every tick
    // (it gates the follower movers' stand-down), and outside a recovery the whole
    // snapshot was built only to conclude "nobody is dead".
    //
    // Ungrouped bots return true so they still fall through to EvaluateImpl, whose
    // no-group snapshot is over the resolved run OWNER, not over `bot`.
    bool AnySameMapMemberDead(Player* bot)
    {
        Group* group = bot->GetGroup();
        if (!group)
            return true;
        Map const* map = bot->FindMap();
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (DcMapScope::Contains(map, member) && member->isDead())
                return true;
        }
        return false;
    }

    void FinishPartyRestore(DcRunState& run, PlayerbotAI* announcer)
    {
        if (run.rezAnnounceMs && announcer)
            DcStatusPublisher::SendAddonMessage(announcer, "CHAT\tParty restored \xe2\x80\x94 resuming.");
        run.rezPendingSinceMs = 0;
        run.rezAnnounceMs = 0;
        // An external resurrection can restore the party without ever
        // producing another verdict that clears the NoRezzer floor.
        run.noRezzerSinceMs = 0;
        run.noRezzerQuietSinceMs = 0;
        run.corpseRunTrail.clear();
    }

    DcRezRecovery::Plan EvaluateImpl(Player* bot, bool mutate)
    {
        DcRezRecovery::Plan plan;
        if (!bot)
            return plan;

        // Only managed movement uses the world-tick snapshot. Ordinary
        // resurrection takes over once the runner is back with the party.
        if (auto episode = FindEpisode(bot); episode &&
            (bot->GetGUID() == episode->runner || InEpisodeMap(bot, *episode)))
        {
            std::lock_guard lock(episode->mutex);
            Phase const phase = episode->phase;
            if (Active(phase) || phase == Phase::Abort)
            {
                if (episode->paused)
                    return plan;
                plan.verdict.outcome = DcRezDecision::Outcome::Hold;
                plan.verdict.reason = DcRezDecision::Reason::NoRezzerInFight;
                if (phase == Phase::Abort || !InEpisodeMap(bot, *episode))
                    return plan; // neither the abort nor outdoor movement belongs to this engine
                plan.corpseRunMovement = !episode->engaged;
                return plan;
            }
        }

        Player* owner = ResolveRunOwner(bot);
        PlayerbotAI* ownerAI = owner ? GET_PLAYERBOT_AI(owner) : nullptr;
        if (!ownerAI)
            return plan;
        DcRunState& run = DcRun::Of(ownerAI);
        if (!run.enabled)
            return plan;
        uint32 const now = getMSTime();
        if (run.paused)
            return plan;

        std::vector<Member> members;
        std::vector<Player*> players;
        BuildSnapshot(bot, owner, members, players);

        bool anyDead = false;
        for (Member const& m : members)
            anyDead = anyDead || m.isDead;

        if (!anyDead)
        {
            if (mutate)
                FinishPartyRestore(run, run.rezAnnounceMs ? GET_PLAYERBOT_AI(bot) : nullptr);
            return plan;  // None / NoDeaths
        }

        bool const corpseRunEnabled = SupportsCorpseRun(bot->FindMap()) &&
                                      DcSettings::GetBool(owner->GetGUID(), "CorpseRunRecovery");

        // First corpse by group order, for the disable messages.
        for (std::size_t i = 0; i < members.size(); ++i)
            if (members[i].isDead)
            {
                plan.deadName = players[i]->GetName();
                break;
            }

        if (!DcSettings::GetBool(owner->GetGUID(), "PostCombatRez"))
        {
            if (mutate)
                run.corpseRunTrail.clear();
            // Feature off: hand the party-died trigger its classic verdict.
            plan.verdict.outcome = DcRezDecision::Outcome::Disable;
            plan.verdict.reason = DcRezDecision::Reason::Disabled;
            return plan;
        }

        // THE PULLER DIED — retire the pull it was running.
        //
        // Nothing else can. The whole pull FSM is leader-driven and the leader is
        // the corpse: DungeonClearPullTrigger and the maneuver both stand down on a
        // dead bot, and MaintainScoutCamp (which owns the orphan release) is only
        // reached through the leader election, which excludes the dead. So the
        // phase, the camp and any latched scripted stage simply persist — in the
        // MgT heroic audit the teardown snapshots show phase 3/4 held for 606-708k
        // ms, and tr-20260805-191834-3 ended at phase=4 with camp=True and all five
        // members corpses.
        //
        // That residue is not inert. A latched stage pins the pull target, forces
        // the pull mode on and stands the advance rung down; the camp keeps the
        // followers' hold-at-camp reading a camp nobody is dragging to. Both come
        // back with the tank when it is rezzed, pointed at a fight that is over.
        //
        // Clearing it here rather than in the pull code because this is the one rung
        // that runs on EVERY bot, dead leader included, and already resolves the
        // owner. Idempotent and self-limiting: the guard goes false after the first
        // pass and cannot re-fire until a live pull is re-formed.
        DcPullContext* deadPull = nullptr;
        if (mutate && owner->isDead())
        {
            DcPullContext& pull =
                ownerAI->GetAiObjectContext()->GetValue<DcPullContext&>(DcKey::PullContext)->Get();
            if (pull.phase != DcPullPhase::Idle || pull.HasCamp() || pull.scriptedStage >= 0)
            {
                LOG_INFO("playerbots.dungeonclear",
                         "[DC:{}] the puller died mid-pull (phase {}, stage {}, camp {}) "
                         "-> pull FSM reset; the party stops holding a camp nobody is "
                         "dragging to", owner->GetName(), static_cast<uint32>(pull.phase),
                         pull.scriptedStage, pull.HasCamp() ? "set" : "none");
                deadPull = &pull;
            }
        }

        // Is the instance refusing the spell right now, and since when? The clock
        // clears the instant the block lifts, so the wait the kernel measures is
        // always the CURRENT block — a boss that resets and re-engages does not
        // inherit the seconds its last attempt burned.
        bool const rezBlocked = RezBlockedByInstance(bot);
        if (mutate)
        {
            if (!rezBlocked)
                run.rezBlockedSinceMs = 0;
            else if (run.rezBlockedSinceMs == 0)
                run.rezBlockedSinceMs = now ? now : 1;
        }

        // The recovery clock: runs only while nobody is FIGHTING (a fight clears
        // it, so a mid-recovery add pull resets the budget instead of burning it).
        // A block clears it for the same reason and then some: time spent unable to
        // cast must not be charged to a recovery that has not been allowed to start,
        // or the timeout fires the moment the block lifts.
        // A live chess game holds every body at the board (the rezzer included),
        // so it stops the clock too: the tank that died at the board is raised
        // once the game is over, not timed out in the middle of it.
        // Every corpse among idle hostiles stands the recovery down (see the
        // kernel), and like a block it must not spend the budget meanwhile — or the
        // corpse that comes back into play once the party clears beside it would
        // time the run out on the spot.
        bool allCorpsesUnsafe = true;
        for (Member const& m : members)
            if (m.isDead && !DcRezDecision::SkipAsUnsafe(m))
                allCorpsesUnsafe = false;
        bool const partyEngaged = AnyMemberEngaged(players);
        if (mutate)
        {
            if (partyEngaged || rezBlocked || allCorpsesUnsafe || DcKarazhan::ChessIsOn(bot))
                run.rezPendingSinceMs = 0;
            else if (run.rezPendingSinceMs == 0)
                run.rezPendingSinceMs = now ? now : 1;
        }

        // The NoRezzer floor's other input: is any LIVING survivor still carrying
        // the core combat flag? Deliberately the raw flag rather than engagement —
        // the shape it exists to catch is a boss that has stopped fighting and not
        // yet released the party (Kael'thas' 11s defeat sequence), where every
        // survivor is flagged and nothing is swinging.
        bool anySurvivorCombatFlagged = false;
        for (Player* p : players)
            if (p && p->IsAlive() && p->IsInCombat())
            {
                anySurvivorCombatFlagged = true;
                break;
            }

        DcRezDecision::Inputs in;
        in.enabled = true;
        in.nowMs = now;
        in.pendingSinceMs = run.rezPendingSinceMs;
        in.timeoutMs = DcSettings::GetUInt(bot, "PostCombatRezTimeoutSecs") * 1000;
        // Raid wipe semantics: fraction verdict + entrance regroup (the run
        // continues; DungeonClearDisableOnDeathAction routes Regroup to
        // RegroupAtEntrance instead of the disable funnel).
        if (bot->GetMap() && bot->GetMap()->IsRaid())
        {
            in.wipeFractionPct = DcSettings::GetUInt(bot, "RaidWipeFractionPct");
            in.regroupOnWipe = true;
        }
        // Five-man maps that regroup on a FULL wipe like a raid does. The Oculus: an
        // Eregos wipe is the most likely failure in the dungeon, it happens in the
        // air where no body can be reached, and dead bosses stay dead — ending the
        // run on the first one would make a battery measure nothing but that.
        else if (bot->GetMapId() == DcOculus::MAP_ID)
            in.regroupOnWipe = true;
        // Raid corpse piles get more clock: even in parallel, waves of raises
        // (each adding rezzers back) and the drinking between them take real
        // time. Scale by the corpses beyond the first, capped at twice the
        // configured budget (which itself resolves through the .Raid layer).
        if (bot->GetMap() && bot->GetMap()->IsRaid())
        {
            uint32 deadCount = 0;
            for (Member const& m : members)
                if (m.isDead)
                    ++deadCount;
            uint32 const scaled =
                in.timeoutMs + (deadCount > 1 ? (deadCount - 1) * DC_REZ_RAID_PER_CORPSE_MS
                                              : 0);
            in.timeoutMs = std::min(scaled, in.timeoutMs * 2);
        }
        in.partyEngaged = partyEngaged;
        in.anySurvivorCombatFlagged = anySurvivorCombatFlagged;
        in.noRezzerSinceMs = run.noRezzerSinceMs;
        in.noRezzerQuietSinceMs = run.noRezzerQuietSinceMs;
        in.noRezzerQuietGraceMs = DC_NO_REZZER_QUIET_GRACE_MS;
        in.noRezzerHoldMaxMs = DC_NO_REZZER_HOLD_MAX_MS;
        in.rezBlocked = rezBlocked;
        in.blockedSinceMs = run.rezBlockedSinceMs;
        in.blockedHoldMaxMs = DC_REZ_BLOCKED_HOLD_MAX_MS;

        plan.verdict = DcRezDecision::Decide(in, members);
        bool const noRezzer = plan.verdict.reason == DcRezDecision::Reason::NoRezzer ||
                              plan.verdict.reason == DcRezDecision::Reason::NoRezzerInFight;
        if (mutate)
            PreservePullTrail(corpseRunEnabled, run.corpseRunTrail, deadPull ? &deadPull->breadcrumbs : nullptr);
        // Retire live pull state immediately. A subsequent healer death may
        // still need the tank's trail, but not its old camp or pull target.
        if (deadPull)
            deadPull->Reset();
        if (mutate && !rezBlocked && CanStart(corpseRunEnabled, in, plan.verdict) &&
            TryStartCorpseRun(bot, owner, run, players, now))
        {
            plan.verdict.outcome = DcRezDecision::Outcome::Hold;
            plan.verdict.reason = DcRezDecision::Reason::NoRezzerInFight;
            plan.corpseRunMovement = true;
            return plan;
        }

        // Advance the floor's clocks from the verdict we just got. They can only be
        // stamped after the fact — whether a rezzer is left is precisely what the
        // kernel decides — so both run a tick behind, which is immaterial against
        // graces measured in seconds. A verdict that is not the no-rezzer branch
        // clears them, so a rezzer coming back up (or a fresh episode) starts clean.
        if (mutate)
        {
            if (!noRezzer)
            {
                run.noRezzerSinceMs = 0;
                run.noRezzerQuietSinceMs = 0;
            }
            else
            {
                if (run.noRezzerSinceMs == 0)
                    run.noRezzerSinceMs = now ? now : 1;
                if (partyEngaged || anySurvivorCombatFlagged)
                    run.noRezzerQuietSinceMs = 0;
                else if (run.noRezzerQuietSinceMs == 0)
                    run.noRezzerQuietSinceMs = now ? now : 1;
            }
        }

        if (plan.verdict.rezzerIdx >= 0 &&
            plan.verdict.rezzerIdx < static_cast<int>(players.size()))
        {
            plan.rezzer = players[plan.verdict.rezzerIdx]->GetGUID();
            plan.rezzerName = players[plan.verdict.rezzerIdx]->GetName();
        }
        if (plan.verdict.targetIdx >= 0 &&
            plan.verdict.targetIdx < static_cast<int>(players.size()))
        {
            plan.target = players[plan.verdict.targetIdx]->GetGUID();
            plan.targetName = players[plan.verdict.targetIdx]->GetName();
        }
        for (auto const& [ri, ti] : plan.verdict.pairs)
            if (ri >= 0 && ti >= 0 && ri < static_cast<int>(players.size()) &&
                ti < static_cast<int>(players.size()))
                plan.pairs.emplace_back(players[ri]->GetGUID(), players[ti]->GetGUID());

        // One announcement per recovery episode, from whichever member
        // evaluates first (the stamp on the shared run state dedupes the rest).
        //
        // BlockedWaiting is deliberately NOT announced: it is a 20s probe of whether
        // the instance is going to let go, and announcing it would spend the episode's
        // one line on a state the party is about to leave — either into a real
        // recovery (which then has nothing left to say) or into the stand-down, which
        // is the line actually worth reading. The stand-down is not a Hold, so it is
        // named explicitly here.
        bool const blockedStandDown =
            plan.verdict.reason == DcRezDecision::Reason::BlockedStandDown;
        bool const unsafeStandDown =
            plan.verdict.reason == DcRezDecision::Reason::UnsafeStandDown;
        bool const announceable =
            blockedStandDown || unsafeStandDown ||
            (plan.verdict.outcome == DcRezDecision::Outcome::Hold &&
                                 plan.verdict.reason != DcRezDecision::Reason::BlockedWaiting);
        if (mutate && announceable && run.rezAnnounceMs == 0)
        {
            run.rezAnnounceMs = now ? now : 1;
            std::string line;
            if (blockedStandDown)
                // The one case where the run neither holds nor ends: nothing can raise
                // them here, so the survivors keep clearing and the corpse comes back
                // up when the encounter releases (or at the end of the run).
                line = plan.targetName + " died and the encounter won't allow a "
                       "resurrection \xe2\x80\x94 carrying on without them.";
            else if (unsafeStandDown)
                line = plan.targetName + " died among enemies we haven't pulled \xe2\x80\x94 "
                       "carrying on without them rather than walk into the pack.";
            else if (plan.verdict.reason == DcRezDecision::Reason::WaitingOnHuman)
                line = plan.targetName + " died \xe2\x80\x94 waiting for you to resurrect them (" +
                       std::to_string(in.timeoutMs / 1000) + "s).";
            else if (plan.verdict.reason == DcRezDecision::Reason::NoRezzerInFight)
                // No rezzer elected — there is none left. The hold is only until the
                // fight ends, at which point the verdict becomes the classic disable.
                line = plan.targetName + " died and no one left can resurrect \xe2\x80\x94 "
                       "finishing this fight first.";
            else
                line = plan.targetName + " died \xe2\x80\x94 " + plan.rezzerName +
                       " is coming to resurrect them.";
            if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
                DcStatusPublisher::SendAddonMessage(botAI, "CHAT\t" + line);
            LOG_INFO("playerbots.dungeonclear",
                     "[DC:{}] post-combat rez: {} \xe2\x80\x94 {}", owner->GetName(),
                     blockedStandDown ? "the instance refuses every resurrect, clearing "
                                        "short-handed"
                     : unsafeStandDown ? "every corpse lies among idle hostiles, clearing "
                                         "short-handed"
                                       : "holding the run", line);
        }

        return plan;
    }
}

namespace
{
    SpellInfo const* FindKnownResurrectSpell(Player const* p, bool ordinaryOnly)
    {
        if (!p)
            return nullptr;

        // Only the SCAN is cached, never its cooldown answer. The scan walks the
        // whole spell map and runs for every member on every evaluation, so it is
        // kept for 60s: guid counter -> {candidate ids, getMSTime() of the scan}.
        // The cooldown is asked on every call. Cached along with the id, a class
        // whose only resurrect has a cooldown would stay "a rezzer" for up to 60s
        // after casting it (re-elected into a refusal), and "not a rezzer" for up
        // to 60s after the cooldown ended.
        // Shared across map-update threads, hence the lock; one small entry per
        // player that was ever evaluated.
        struct Scan
        {
            std::vector<uint32> spellIds;  // preference order, see below
            uint32 scannedMs = 0;
        };
        static std::mutex lock;
        static std::unordered_map<ObjectGuid::LowType, Scan> cache;
        constexpr uint32 CACHE_MS = 60000;

        auto const firstOffCooldown = [p, ordinaryOnly](std::vector<uint32> const& spellIds)
            -> SpellInfo const*
        {
            for (uint32 spellId : spellIds)
                if (!DcCooldown::Has(p, spellId))
                {
                    SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
                    if (!ordinaryOnly || (p->HasSpell(spellId) && info &&
                                         !info->RecoveryTime && !info->CategoryRecoveryTime))
                        return info;
                }
            return nullptr;
        };

        uint32 const now = getMSTime();
        ObjectGuid::LowType const key = p->GetGUID().GetCounter();
        {
            std::lock_guard<std::mutex> guard(lock);
            auto const it = cache.find(key);
            if (it != cache.end() && getMSTimeDiff(it->second.scannedMs, now) < CACHE_MS)
                return firstOffCooldown(it->second.spellIds);
        }

        // Every known, active, non-passive resurrect. The ones without a recovery
        // time go first, so a plain out-of-combat resurrect wins over a
        // cooldown-gated battle rez whenever both are ready.
        Scan scan;
        scan.scannedMs = now;
        std::vector<uint32> gated;
        for (auto const& [spellId, spell] : p->GetSpellMap())
        {
            if (!spell || spell->State == PLAYERSPELL_REMOVED || !spell->Active)
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (!info || info->IsPassive() || !IsResurrectSpell(info))
                continue;
            if (info->RecoveryTime || info->CategoryRecoveryTime)
                gated.push_back(spellId);
            else
                scan.spellIds.push_back(spellId);
        }
        scan.spellIds.insert(scan.spellIds.end(), gated.begin(), gated.end());

        SpellInfo const* const ready = firstOffCooldown(scan.spellIds);
        std::lock_guard<std::mutex> guard(lock);
        cache[key] = std::move(scan);
        return ready;
    }
}

namespace DcCorpseRun
{
    void Tick()
    {
        if (!episodeCount.load(std::memory_order_relaxed))
            return;
        static uint32 lastTick = 0;
        uint32 const now = getMSTime();
        if (now - lastTick < 250)
            return;
        lastTick = now;

        // World::Update drains the instance and outdoor map updates before
        // this hook, so it owns phase changes and final instance cleanup.
        static std::vector<std::shared_ptr<DcCorpseRunEpisode>> pending;
        {
            std::lock_guard lock(episodeIndexMutex);
            pending.reserve(episodeIndex.size());
            for (auto const& entry : episodeIndex)
                pending.push_back(entry.second);
        }
        for (auto const& episode : pending)
        {
            auto& e = *episode;

            Player* owner = ObjectAccessor::FindConnectedPlayer(e.owner);
            PlayerbotAI* ai = owner ? GET_PLAYERBOT_AI(owner) : nullptr;
            DcRunState* run = ai ? &DcRun::Of(ai) : nullptr;
            bool const owns = run && run->enabled && run->corpseRun == episode;
            Group* group = sGroupMgr->GetGroupByGUID(e.group.GetCounter());
            bool stop;
            std::optional<bool> selection, pause;
            {
                std::lock_guard lock(e.mutex);
                stop = e.stopRequested;
                selection = std::exchange(e.requestedRecovery, std::nullopt);
                pause = std::exchange(e.requestedPause, std::nullopt);
            }
            if (owns && !stop)
            {
                if (selection)
                {
                    DcSettings::SetOverride(e.owner, "CorpseRunRecovery", *selection);
                    DcStatusPublisher::SendAddonMessage(ai, *selection ?
                        "CHAT\tCorpse-run recovery selected for this run (requires post-combat resurrection)." :
                        "CHAT\tCorpse-run recovery turned off for this run.");
                }
                if (pause)
                {
                    run->paused = *pause;
                    run->pauseReason = *pause ? "paused at your request" : "";
                    run->pausedDoor = ObjectGuid::Empty;
                    DcStatusPublisher::SendAddonMessage(ai, *pause ?
                        "CHAT\tDungeon clear paused." : "CHAT\tDungeon clear resumed.");
                }
            }
            bool const cancelled = owns && !stop &&
                (!DcSettings::GetBool(e.owner, "CorpseRunRecovery") || !DcSettings::GetBool(e.owner, "PostCombatRez"));
            bool const ownerInside = InEpisodeMap(owner, e);
            if (owns && !stop && !cancelled && group && owner->GetGroup() == group && ownerInside)
                UpdateCorpseRun(group, owner, *run, e, now);
            else
                SetPhase(owner, nullptr, e, {Phase::Abort, Reason::RunEnded}, now);
            EndAction const end = DecideEnd(e.phase, stop, cancelled,
                cancelled && run->paused && owner->isDead());
            if (end == EndAction::Wait)
                continue;

            Player* runner = ObjectAccessor::FindPlayer(e.runner);
            if (runner && runner->isDead() && runner->HasPlayerFlag(PLAYER_FLAGS_GHOST) &&
                !runner->IsBeingTeleported())
                runner->StopMoving();
            for (auto const& [guid, attemptedAt] : e.nextMove)
                if (Player* p = ObjectAccessor::FindPlayer(guid); InEpisodeMap(p, e) &&
                    DcMovement::OwnsRunningEscort(p))
                    DcMovement::StopBot(p, DcMovement::Stop::Hold);

            if (end == EndAction::Handoff || end == EndAction::ResumeAndHandoff)
            {
                if (end == EndAction::ResumeAndHandoff)
                {
                    // A dead owner cannot receive ordinary pause controls once
                    // the episode is gone. Let ordinary death handling run.
                    run->paused = false;
                    run->pauseReason.clear();
                    run->pausedDoor = ObjectGuid::Empty;
                    DcStatusPublisher::SendAddonMessage(ai, "CHAT\tResuming ordinary death recovery.");
                }
                run->corpseRun.reset();
                UnpublishEpisode(e);
                // Clear the old no-rezzer episode without announcing that the
                // party is restored. Normal rez now evaluates visible bodies.
                FinishPartyRestore(*run, nullptr);
                continue;
            }

            // After disband or transfer no original group reference may
            // remain. Clean the instance the episode actually owned.
            DcCombatPurge::ClearInstanceBars(e.instance);
            DcSocialQuarantine::ReleaseInstance(sMapMgr->FindMap(e.map, e.instance));
            if (owns && stop)
            {
                ai->GetAiObjectContext()->GetValue<ObjectGuid>(DcKey::FallbackTarget)->Set(ObjectGuid::Empty);
                if (ownerInside)
                    DcMovement::StopBot(owner, DcMovement::Stop::HardPin);
                DcActionShared::DisableDungeonClear(ai, "Dungeon clear disabled.");
            }
            else if (owns)
            {
                DcActionShared::DisableDungeonClear(ai, std::string("Corpse-run recovery stopped (") +
                    ReasonName(e.abortReason) + ") \xe2\x80\x94 dungeon clear disabled. Type 'dc on' when ready to resume.");
            }
            UnpublishEpisode(e);
        }
        pending.clear();
    }

    Status Inspect(Player* bot)
    {
        auto episode = FindEpisode(bot);
        if (!episode || (!InEpisodeMap(bot, *episode) && bot->GetGUID() != episode->runner &&
                         bot->GetGUID() != episode->owner))
            return {};
        std::lock_guard lock(episode->mutex);
        bool const active = Active(episode->phase);
        return {active, active || episode->phase == Phase::Abort, episode->engaged, episode->map, episode->instance,
                active ? PhaseName(episode->phase) : nullptr};
    }

    ObjectGuid ControlOwner(Player* issuer)
    {
        auto episode = FindEpisode(issuer);
        if (!episode || !issuer->GetGroup() || issuer->GetGroup()->GetGUID() != episode->group)
            return ObjectGuid::Empty;

        // Settings queries and writes arrive through world-thread chat handlers.
        // A run might have ended before Tick removes its old episode index row.
        Player* owner = ObjectAccessor::FindConnectedPlayer(episode->owner);
        PlayerbotAI* ai = owner ? GET_PLAYERBOT_AI(owner) : nullptr;
        if (owner && owner->GetGroup() == issuer->GetGroup() && ai)
        {
            DcRunState const& run = DcRun::Of(ai);
            if (run.enabled && run.corpseRun == episode)
                return episode->owner;
        }
        return ObjectGuid::Empty;
    }

    bool QueueControl(Player* issuer, std::string_view action, std::string_view param)
    {
        bool const stop = action == "dc off";
        bool const pause = action == "dc pause";
        bool const toggle = action == "dc corpserun" && (param == "on" || param == "off");
        if ((!stop && !pause && !toggle) || !DcPlayerbotCompat::IsHumanControlled(issuer))
            return false;
        auto episode = FindEpisode(issuer);
        if (!episode || !issuer->GetGroup() || issuer->GetGroup()->GetGUID() != episode->group ||
            !issuer->GetGroup()->IsMember(issuer->GetGUID()))
            return false;

        std::lock_guard lock(episode->mutex);
        if (stop)
            episode->stopRequested = true;
        else if (pause)
            episode->requestedPause = param == "pause" ||
                (param != "resume" && !episode->requestedPause.value_or(episode->paused));
        else
            episode->requestedRecovery = param == "on";
        return true;
    }

    bool OwnsDeath(Player* bot)
    {
        return bot && bot->isDead() && Inspect(bot).involved;
    }

    bool WaitForAdmission(Player* bot)
    {
        if (!bot || !bot->isDead())
            return false;
        Player* owner = DcLeaderSignal::FindRunOwner(bot);
        if (!owner || !SupportsCorpseRun(bot->FindMap()) ||
            !DcSettings::GetBool(owner->GetGUID(), "CorpseRunRecovery") ||
            !DcSettings::GetBool(owner->GetGUID(), "PostCombatRez"))
            return false;
        auto const verdict = DcRezRecovery::Evaluate(bot).verdict;
        return verdict.outcome == DcRezDecision::Outcome::Hold &&
               (verdict.reason == DcRezDecision::Reason::NoRezzerInFight ||
                verdict.reason == DcRezDecision::Reason::NoRezzer);
    }

    bool CanRelease(Player* bot)
    {
        auto episode = FindEpisode(bot);
        if (!episode || !bot->isDead() || bot->GetGUID() != episode->runner ||
            bot->HasPlayerFlag(PLAYER_FLAGS_GHOST) || !InEpisodeMap(bot, *episode))
            return false;
        std::lock_guard lock(episode->mutex);
        return episode->phase == Phase::Release && !episode->released && !episode->paused && !episode->engaged &&
               !episode->stopRequested && episode->requestedRecovery.value_or(true);
    }

    bool Release(Player* bot)
    {
        auto episode = FindEpisode(bot);
        if (!episode || !CanRelease(bot))
            return false;
        std::unique_lock lock(episode->mutex);
        if (bot->HasPreventResurectionAura() || RezBlockedByInstance(bot))
            return true;
        // The world snapshot can precede a final death or new aggro on this
        // map. Recheck live members on the runner's map thread before releasing.
        bool survivor = false;
        bool engaged = false;
        if (Group* group = bot->GetGroup(); group && group->GetGUID() == episode->group)
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* p = ref->GetSource(); InEpisodeMap(p, *episode) && p->IsAlive())
                {
                    survivor |= GET_PLAYERBOT_AI(p) != nullptr;
                    engaged |= p->IsInCombat() || DcCombatFlag::IsEngaged(p);
                }
        if (ReleaseAdmission(survivor, engaged) != Reason::Eligible)
            return true;
        // Use core's release operation without PB's master gate or repair.
        bot->GetMotionMaster()->Clear();
        bot->StopMoving();
        WorldPacket packet(CMSG_REPOP_REQUEST);
        packet << uint8(0);
        lock.unlock(); // the opcode can synchronously call module hooks
        bot->GetSession()->HandleRepopRequestOpcode(packet);
        lock.lock();
        episode->released = bot->HasPlayerFlag(PLAYER_FLAGS_GHOST) && bot->HasCorpse() &&
                            bot->GetCorpseLocation().GetMapId() == episode->map;
        if (bot->IsAlive())
            episode->wrongInstance = true; // e.g. core's inaccessible graveyard handling
        return true;
    }

    bool WalkGhost(Player* bot)
    {
        auto episode = FindEpisode(bot);
        if (!episode)
            return false;
        if (InEpisodeMap(bot, *episode))
        {
            if (CanRelease(bot))
                return Release(bot);
            return true;
        }
        if (bot->GetGUID() != episode->runner)
            return false;

        std::unique_lock lock(episode->mutex);
        uint32 const now = getMSTime();
        if (bot->IsBeingTeleported() || !bot->IsInWorld())
            return true;
        if (episode->phase != Phase::GhostWalk || episode->paused || episode->engaged ||
            episode->stopRequested || !episode->requestedRecovery.value_or(true))
        {
            if (bot->isMoving())
                bot->StopMoving();
            return true;
        }
        if (bot->GetMap()->IsDungeon() || !bot->HasPlayerFlag(PLAYER_FLAGS_GHOST) ||
            !bot->HasCorpse() || bot->GetCorpseLocation().GetMapId() != episode->map)
        {
            episode->wrongInstance = true;
            return true;
        }

        if (!episode->portal)
            episode->portal = FindPortal(bot);
        AreaTrigger const* portal = sObjectMgr->GetAreaTrigger(episode->portal);
        if (!portal)
        {
            episode->invalidPortal = true;
            return true;
        }

        if (bot->IsInAreaTriggerRadius(portal))
        {
            bot->GetMotionMaster()->Clear();
            bot->StopMoving();
            WorldPacket packet(CMSG_AREATRIGGER);
            packet << episode->portal;
            lock.unlock(); // the opcode can synchronously call module hooks
            bot->GetSession()->HandleAreaTriggerOpcode(packet);
            lock.lock();
            episode->portalEntered = bot->IsBeingTeleported() || InEpisodeMap(bot, *episode);
            // Core can revive outside an entrance that it refuses to admit.
            // Do not approach a second portal or use a stock resurrection fallback.
            if (!episode->portalEntered && bot->IsAlive())
                episode->wrongInstance = true;
            return true;
        }

        auto const [it, fresh] = episode->nextMove.try_emplace(bot->GetGUID(), now);
        if ((fresh || getMSTimeDiff(it->second, now) >= 1000) && bot->movespline->Finalized())
        {
            it->second = now;
            auto waypoint = episode->portalWaypoint;
            bool const useDeadminesApproach = DcDeadminesGhostApproach::Applies(episode->portal, portal->map, episode->map);
            lock.unlock();
            WalkPortalLeg(bot, *portal, useDeadminesApproach, waypoint);
            lock.lock();
            episode->portalWaypoint = waypoint;
        }
        return true;
    }

    bool MoveSurvivor(Player* bot)
    {
        auto episode = FindEpisode(bot);
        if (!episode || !InEpisodeMap(bot, *episode) || !bot->IsAlive())
            return false;

        std::unique_lock lock(episode->mutex);
        uint32 const now = getMSTime();
        bool const meeting = episode->phase == Phase::Meet;
        bool const rezzer = bot->GetGUID() == episode->runner;
        bool const rezzerWalking = meeting && rezzer && episode->meetFallback.rezzerApproaches;
        bool const fallback = episode->meetFallback.rezzerApproaches;
        if (!Active(episode->phase) || episode->paused || episode->engaged || bot->IsInCombat() ||
            episode->stopRequested || !episode->requestedRecovery.value_or(true))
            return false; // combat behavior retains ownership

        auto hold = [&]()
        {
            if (!bot->isMoving() && bot->GetMotionMaster()->GetCurrentMovementGeneratorType() != FOLLOW_MOTION_TYPE)
                return false; // yield to ordinary food, drink and buffs
            DcMovement::StopBot(bot, DcMovement::Stop::Hold);
            return true;
        };
        if (episode->phase < Phase::Meet)
            return hold();
        Player* runner = ObjectAccessor::FindPlayer(episode->runner);
        if (!InEpisodeMap(runner, *episode) || !runner->IsAlive())
            return hold();

        Player* target = runner;
        ObjectGuid meetCandidate;
        if (meeting)
        {
            if (!rezzer)
            {
                auto const progress = episode->meetProgress.find(bot->GetGUID());
                if (fallback && (progress == episode->meetProgress.end() ||
                                      progress->second.member.Holds(fallback)))
                    return hold();
            }
            else
            {
                if (!fallback)
                    return hold();

                // Let this bounded window finish before waiting for rallied
                // survivors to catch up. Once met they follow instead of
                // becoming targets again if the rezzer walks away from them.
                if (DcMovement::OwnsRunningEscort(bot))
                    return true;
                auto returnToSurvivors = [&]()
                {
                    hold();
                    episode->meetFallback.ReturnToSurvivors(now);
                    episode->meetRejected.clear();
                    episode->meetPinned.reset();
                    episode->meetProgress.clear();
                    return true;
                };
                if (episode->meetFallback.CatchUpExpired(episode->meetGroupCaughtUp, now))
                    return returnToSurvivors();
                if (!episode->meetGroupCaughtUp)
                    return hold();
                if (episode->meetCandidates.empty())
                    return hold();

                auto const chosen = SelectMeetCandidate<ObjectGuid>(episode->meetCandidates, episode->meetRejected,
                                                                    episode->meetPinned);
                if (!chosen || episode->meetRejected.size() >= MAXRAIDSIZE)
                    return returnToSurvivors();

                meetCandidate = chosen->id;
                episode->meetPinned = meetCandidate;
                target = ObjectAccessor::FindPlayer(meetCandidate);
                if (!InEpisodeMap(target, *episode) || !target->IsAlive())
                {
                    episode->meetPinned.reset();
                    episode->meetRejected.push_back(meetCandidate);
                    return hold();
                }
                if (Near(bot, target, MeetRadius))
                    return hold();
            }
        }
        if (episode->phase == Phase::Escort && bot == runner)
        {
            if (!episode->escortReady)
                return hold();
            target = ObjectAccessor::FindPlayer(episode->escortCorpse);
            if (!InEpisodeMap(target, *episode) || !target->isDead() || target->HasPlayerFlag(PLAYER_FLAGS_GHOST))
                return hold();
            if (Near(bot, target, BodyRadius))
                return hold();
        }
        else if (!rezzer && Near(bot, runner, meeting && !fallback ? MeetRadius : MeetRadius / 2))
            return hold();

        if (!bot->movespline->Finalized() &&
            bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == ESCORT_MOTION_TYPE)
            return true;
        auto const [it, fresh] = episode->nextMove.try_emplace(bot->GetGUID(), now);
        if (!fresh && now - it->second < 1000)
            return rezzerWalking;
        it->second = now;
        if (episode->phase == Phase::Escort && rezzer && target->GetGUID() != episode->owner &&
            CorpseAmongIdleHostiles(target))
            return hold(); // the previous world snapshot can predate a respawn
        Position const destination = target->GetPosition();
        lock.unlock();
        auto leg = rezzerWalking ? WalkLongSurvivorLeg(bot, destination, 28.0f, true)
                                 : WalkTrailLeg(bot, destination, episode->trail);
        lock.lock();
        if (meeting && !rezzer && !fallback)
            if (auto it = episode->meetProgress.find(bot->GetGUID()); it != episode->meetProgress.end())
            {
                it->second.completeLegEnd = leg.completeLegEnd;
                it->second.trailStep = leg.trailStep;
            }
        if (rezzerWalking && !leg.launched)
        {
            episode->meetPinned.reset();
            episode->meetRejected.push_back(meetCandidate);
            DcMovement::StopBot(bot, DcMovement::Stop::Hold);
            return true; // try the next unmet survivor on the following evaluation
        }
        return leg.launched;
    }
}

namespace DcRezRecovery
{
    bool Enabled(Player* bot)
    {
        if (Player* owner = ResolveRunOwner(bot))
            return DcSettings::GetBool(owner->GetGUID(), "PostCombatRez");
        return DcSettings::GetBool(bot, "PostCombatRez");
    }

    SpellInfo const* KnownResurrectSpell(Player const* p)
    {
        return FindKnownResurrectSpell(p, false);
    }

    Plan Evaluate(Player* bot)
    {
        return EvaluateImpl(bot, /*mutate*/ true);
    }

    bool IsPending(Player* leaderTank)
    {
        if (!leaderTank)
            return false;
        if (DcCorpseRun::Inspect(leaderTank).involved)
            return true;
        if (!Enabled(leaderTank))
            return false;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(leaderTank);
        if (!ai)
            return false;
        DcRunState const& run = DcRun::Of(ai);
        if (!run.enabled || run.paused)
            return false;

        // A dead leader is always a recovery in progress: no stand-down applies to the
        // corpse the run is driven from (DcRezDecision::LeaderCorpse), so neither may
        // the block's clock below release the hold over it.
        if (leaderTank->isDead())
            return true;

        // THE ONE CLOCK READ THIS PREDICATE MAKES, and it is here to stop a hold that
        // can never end. When the instance refuses every resurrect (see
        // RezBlockedByInstance) a corpse is not a recovery in progress, it is just a
        // corpse — and holding the run on it parks the party over a body while the
        // encounter that forbade the spell carries on around them. Match the kernel:
        // hold while the block might still lift, then stop gating on it entirely.
        //
        // An unstamped clock reads as "the block just started", so the ordering
        // caveat above still cuts the safe way: at worst this holds one tick longer
        // than the verdict does, never one tick less.
        if (RezBlockedByInstance(leaderTank) && run.rezBlockedSinceMs != 0 &&
            getMSTime() - run.rezBlockedSinceMs >= DC_REZ_BLOCKED_HOLD_MAX_MS)
            return false;

        Group* group = leaderTank->GetGroup();
        if (!group)
            return false;
        // A corpse among idle hostiles is not a recovery in progress either — the
        // kernel stands down on it (UnsafeStandDown), so holding the run over it
        // would park the party with nobody walking. Same scan as the snapshot.
        Map const* map = leaderTank->FindMap();
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (DcMapScope::Contains(map, member) && member->isDead() && !CorpseAmongIdleHostiles(member))
                return true;
        }
        return false;
    }

    bool CanRecover(Player* bot)
    {
        if (!bot || !Enabled(bot))
            return false;
        // Nothing can rez here, so "is a rez class alive" is not the question — the
        // run is allowed to resume and will clear short-handed. Refusing `dc on`
        // over an unraisable corpse would leave the party standing in a Violet Hold
        // that is still counting down.
        if (RezBlockedByInstance(bot))
            return true;
        Group* group = bot->GetGroup();
        if (!group)
            return bot->IsAlive() && IsRezClass(bot);
        Map const* map = bot->FindMap();
        for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
        {
            Player* member = ref->GetSource();
            if (DcMapScope::Contains(map, member) && member->IsAlive() && IsRezClass(member))
                return true;
        }
        return false;
    }

    bool IsElectedRezzer(Player* bot)
    {
        // Cheapest read first — this runs on every follower rung, every tick,
        // and only a living rez class is ever elected. Non-rez classes (and
        // every bot mid-fight) never reach the group walk in EvaluateImpl.
        if (!bot || bot->isDead() || bot->IsInCombat() || !IsRezClass(bot))
            return false;
        Map* map = bot->GetMap();
        if (!map || !map->IsDungeon())
            return false;

        // DELIBERATELY NARROWER THAN THE TRIGGER: the trigger only asks whether THIS
        // bot is flagged, but this predicate hands the bot's movement to the rez rung
        // by taking it away from every other mover. Doing that while the party is
        // still swinging would let an unflagged healer walk out of a live fight to
        // start a corpse run. Recovery loses nothing by waiting — the glue clears the
        // pending clock for exactly as long as anyone is engaged, so the budget this
        // defers is not being spent.
        if (AnySameMapMemberEngaged(bot))
            return false;

        // NO CORPSE -> no recovery to be elected for. EvaluateImpl reaches the same
        // answer (its no-deaths plan is Outcome::None, which fails the Hold test
        // below) after allocating and filling the snapshot; ask it the cheap way.
        if (!AnySameMapMemberDead(bot))
            return false;

        // mutate=false: see the header. The trigger owns the clock; this is the
        // same verdict read without the side effects.
        Plan const plan = EvaluateImpl(bot, /*mutate*/ false);
        if (plan.verdict.outcome != DcRezDecision::Outcome::Hold ||
            plan.verdict.reason != DcRezDecision::Reason::Recovering ||
            PairedTargetFor(plan, bot).IsEmpty())
            return false;

        // ...AND NOTHING ALIVE IS STILL ON THE PARTY. The engagement test above is
        // `victim || attackers`, a snapshot of who is mid-swing this instant: it
        // goes false in the gap between a pack's swings, and this predicate then
        // hands the rezzer's movement to the corpse walk — out of the camp, across
        // the room, alone, into mobs that are still very much alive.
        //
        // Six of the 45 rez approaches in tp-20260808-162331-1 killed the rezzer
        // within 40s and four of those ended the run. tr-20260808-162337-8 is the
        // clean read: the tank died at 10:41 mid-pack, the healer was released the
        // same second, and was dead at 10:45 to a Sunblade Blood Knight — with the
        // healer the only rez class in the group, that was the run.
        //
        // Placed LAST on purpose. The scan costs a pathfind per combat reference,
        // and everything above already narrows this to the elected rezzer of a
        // pending recovery, which is rare. Radius-bounded so a hostile area aura
        // (45yd, nothing actually on us) cannot stall recovery forever.
        return !DcCombatFlag::AnyPartyHeldByLiveEnemy(bot, DC_FIGHT_HOLDER_RADIUS);
    }

    ObjectGuid PairedTargetFor(Plan const& plan, Player* bot)
    {
        if (!bot)
            return ObjectGuid::Empty;
        if (plan.verdict.outcome != DcRezDecision::Outcome::Hold ||
            plan.verdict.reason != DcRezDecision::Reason::Recovering)
            return ObjectGuid::Empty;
        if (plan.rezzer == bot->GetGUID())
            return plan.target;
        // Raid runs recover in PARALLEL: every paired rezzer works its own
        // corpse. Dungeons keep the single election — the second rez class
        // stays with the party (5 people, 1-2 corpses; a second walker is more
        // exposure for no time saved).
        if (bot->GetMap() && bot->GetMap()->IsRaid())
            for (auto const& pr : plan.pairs)
                if (pr.first == bot->GetGUID())
                    return pr.second;
        return ObjectGuid::Empty;
    }

    bool RegroupAtEntrance(Player* bot)
    {
        if (!bot)
            return false;
        Player* owner = ResolveRunOwner(bot);
        PlayerbotAI* ownerAI = owner ? GET_PLAYERBOT_AI(owner) : nullptr;
        if (!ownerAI)
            return false;
        Map* map = owner->FindMap();
        if (!map)
            return false;

        // The entrance teleport target comes from the dungeon catalogue (its
        // rows carry the world-DB areatrigger targets). No row -> the caller
        // falls back to the classic disable.
        //
        // On a split map the row is the RUN's wing's (row token == wing token):
        // a wiped UBRS party regroups at the UBRS entrance, a Scarlet Monastery
        // Library party at the Library's — not at whichever wing's row happens to
        // come first in the table. Any other map (or no wing resolved) takes the
        // first non-scenario row for the map, as before.
        std::string const wingToken = DcRunWing::ActiveWingToken(owner);
        DcTestDungeonRegistry::Row const* row = nullptr;
        for (DcTestDungeonRegistry::Row const& r : DcTestDungeonRegistry::All())
        {
            // A scenario's drop point is mid-instance, never the entrance.
            if (r.mapId != map->GetId() || DcTestDungeonRegistry::IsScenario(r))
                continue;
            if (!wingToken.empty() && wingToken == r.token)
            {
                row = &r;
                break;
            }
            if (!row)
                row = &r;
        }
        if (!row)
            return false;

        // THE OCULUS REGROUPS AT THE PORTAL LANDING, not the entrance. The entrance
        // floor is an island of its own: a party revived there would have to re-cross
        // the Nexus Portal, whose objective has already latched, and walk to Drakos's
        // ring for the givers anyway. The landing is where the portal's own spell puts
        // a player, beside the givers and the lift-off pad.
        float destX = row->x, destY = row->y, destZ = row->z, destO = row->o;
        if (map->GetId() == DcOculus::MAP_ID)
        {
            destX = DcOculus::PORTAL_LAND_X;
            destY = DcOculus::PORTAL_LAND_Y;
            destZ = DcOculus::PORTAL_LAND_Z;
        }

        LOG_INFO("playerbots.dungeonclear",
                 "[DC:{}] raid wipe -> reviving the raid at the {} entrance and "
                 "continuing the run", owner->GetName(), row->name);

        Group* group = owner->GetGroup();
        auto const regroupMember = [&](Player* member)
        {
            if (!DcMapScope::Contains(map, member))
                return;
            PlayerbotAI* memberAI = GET_PLAYERBOT_AI(member);
            if (!memberAI)
                return;  // never revive/relocate a human — they release normally

            // End the lost fight from both sides before moving anyone: threat
            // and combat refs first, then the TARGET — CombatStop leaves
            // `current target` set, and a bot relocated with a stale target
            // walks the party straight back to the boss (the relocation-must-
            // drop-the-target lesson).
            member->GetThreatMgr().ClearAllThreat();
            member->CombatStop(true);
            member->AttackStop();
            member->SetTarget();
            memberAI->GetAiObjectContext()
                ->GetValue<Unit*>(DcKey::Stock::CurrentTarget)->Set(nullptr);

            if (!member->IsAlive() || member->HasPlayerFlag(PLAYER_FLAGS_GHOST))
            {
                // Same shape as the harness teardown revive: Spirit of
                // Redemption must come off first, no resurrection sickness, and
                // the corpse turns to bones so nothing resurrectable is left
                // behind at the boss.
                member->RemoveAurasDueToSpell(27827);
                member->ResurrectPlayer(1.0f, /*applySickness*/ false);
                member->SpawnCorpseBones();
            }
            member->TeleportTo(row->mapId, destX, destY, destZ, destO);
        };

        if (group)
        {
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                regroupMember(ref->GetSource());
        }
        else
            regroupMember(owner);

        // Run-state hygiene on the owner: the fight is over and the raid is at
        // the entrance, so every cursor pointed at the boss room is stale. Same
        // cluster `dc on` clears, minus the run-level toggles — the run stays
        // ENABLED and re-enters the normal advance pipeline from the entrance.
        AiObjectContext* ctx = ownerAI->GetAiObjectContext();
        ctx->GetValue<DcPullContext&>(DcKey::PullContext)->Get().Reset();
        ctx->GetValue<DcApproachState&>(DcKey::ApproachState)->Get().Reset();
        ctx->GetValue<ChunkedPathfinder::Result&>(DcKey::LongPath)->Reset();
        ctx->GetValue<uint32>(DcKey::StickyBoss)->Set(0u);
        ctx->GetValue<std::string&>(DcKey::StallReason)->Get().clear();

        DcRunState& run = DcRun::Of(ownerAI);
        run.rezPendingSinceMs = 0;
        run.rezAnnounceMs = 0;
        run.noRezzerSinceMs = 0;
        run.noRezzerQuietSinceMs = 0;
        run.progress.stampMs = 0;  // stranded clock re-arms on the next evaluation

        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot))
            DcStatusPublisher::SendAddonMessage(
                botAI, "CHAT	The raid wiped — regrouping at the entrance "
                       "and continuing.");
        return true;
    }

    std::string DescribeWait(Player* bot)
    {
        Plan const plan = EvaluateImpl(bot, /*mutate*/ false);
        if (plan.verdict.outcome != DcRezDecision::Outcome::Hold)
            return "";
        if (plan.verdict.reason == DcRezDecision::Reason::WaitingOnHuman)
            return "Waiting for you to resurrect " + plan.targetName + ".";
        if (plan.verdict.reason == DcRezDecision::Reason::BlockedWaiting)
            return "Can't resurrect " + plan.targetName +
                   " while the encounter is in progress.";
        // No rezzer is elected on this hold, so rezzerName is empty (the panel
        // read " is coming to resurrect X.").
        if (plan.verdict.reason == DcRezDecision::Reason::NoRezzerInFight)
            return "No one left can resurrect " + plan.targetName +
                   " \xe2\x80\x94 finishing this fight first.";
        return plan.rezzerName + " is coming to resurrect " + plan.targetName + ".";
    }
}
