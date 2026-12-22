/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include <array>
#include <vector>

#include "gtest/gtest.h"

#include "DcCorpseRunDecision.h"
#include "DcMapScope.h"

namespace
{
    using namespace DcCorpseRunDecision;

    constexpr Member survivor{false, true, false, false, false, true};
    constexpr Member healer{true, true, true, false, true, true};
    constexpr Member preferred{true, true, false, true, true, true};
    constexpr Member other{true, true, false, false, true, true};
    constexpr Member untrained{true, true, true, true, false, true};

    TEST(DcCorpseRunRecovery, SplitCopiesCannotReadOneAnothersOwnerOrRecoveryCandidates)
    {
        struct Instance { unsigned mapId; unsigned instanceId; };
        struct PartyMember
        {
            Instance const* map;
            bool transferring = false;
            mutable bool touched = false;

            Instance const* FindMap() const { return map; }
            bool IsInWorld() const { touched = true; return true; }
            bool IsBeingTeleported() const { return transferring; }
        };

        Instance const deadminesA{36, 101};
        Instance const deadminesB{36, 102};
        PartyMember const owner{&deadminesA};
        PartyMember const corpse{&deadminesB};
        PartyMember const transferring{&deadminesA, true};

        EXPECT_FALSE(DcMapScope::Contains(&deadminesA, &corpse));
        EXPECT_FALSE(DcMapScope::Contains(&deadminesB, &owner));
        EXPECT_FALSE(corpse.touched);
        EXPECT_FALSE(owner.touched);

        EXPECT_TRUE(DcMapScope::Contains(&deadminesA, &owner));
        EXPECT_TRUE(DcMapScope::Contains(&deadminesB, &corpse));
        EXPECT_FALSE(DcMapScope::Contains(&deadminesA, &transferring));
        EXPECT_NE(DcMapScope::InstanceKey(deadminesA.mapId, deadminesA.instanceId),
                  DcMapScope::InstanceKey(deadminesB.mapId, deadminesB.instanceId));
    }

    TEST(DcCorpseRunRecovery, ChoosesHealerThenPreferredClassThenGroupOrder)
    {
        EXPECT_EQ(Admit(std::array{survivor, untrained, other, preferred, healer, healer}).runner, 4);
        EXPECT_EQ(Admit(std::array{survivor, untrained, other, preferred, preferred}).runner, 3);
        EXPECT_EQ(Admit(std::array{survivor, other, other}).runner, 1);
    }

    TEST(DcCorpseRunRecovery, OptInReplacesOnlyTheNoRezzerDisableAfterQuietGrace)
    {
        DcRezDecision::Member livingWarrior;
        DcRezDecision::Member priest;
        priest.isDead = true;
        priest.canRezClass = true;
        DcRezDecision::Inputs input;
        input.enabled = true;
        input.nowMs = 12'100;
        input.noRezzerQuietSinceMs = 100;
        input.noRezzerQuietGraceMs = 12'000;
        auto const noRezzer = DcRezDecision::Decide(input, {livingWarrior, priest});
        ASSERT_EQ(noRezzer.outcome, DcRezDecision::Outcome::Disable);
        ASSERT_EQ(noRezzer.reason, DcRezDecision::Reason::NoRezzer);
        EXPECT_FALSE(CanStart(false, input, noRezzer));
        ASSERT_TRUE(CanStart(true, input, noRezzer));
        EXPECT_EQ(Admit(std::array{survivor, healer}).runner, 1);

        --input.nowMs;
        EXPECT_FALSE(CanStart(true, input, DcRezDecision::Decide(input, {livingWarrior, priest})));
        EXPECT_FALSE(CanStart(true, input, DcRezDecision::Decide(input, {priest})));

        input.noRezzerSinceMs = 100;
        input.noRezzerHoldMaxMs = 60'000;
        input.nowMs = 65'000;
        input.noRezzerQuietSinceMs = 64'000; // only one second since a long fight
        auto const capped = DcRezDecision::Decide(input, {livingWarrior, priest});
        ASSERT_EQ(capped.outcome, DcRezDecision::Outcome::Disable);
        EXPECT_FALSE(CanStart(true, input, capped));

        input.nowMs = 76'000;
        EXPECT_TRUE(CanStart(true, input, DcRezDecision::Decide(input, {livingWarrior, priest})));
        livingWarrior.canRezClass = true;
        EXPECT_FALSE(CanStart(true, input, DcRezDecision::Decide(input, {livingWarrior, priest})));
    }

    TEST(DcCorpseRunRecovery, DoesNotStartWhenWipedOrSurvivorIsOutside)
    {
        Member outside = survivor;
        outside.inInstance = false;
        EXPECT_EQ(Admit(std::array{healer, preferred}).reason, Reason::Wipe);
        EXPECT_EQ(Admit(std::array{outside, healer}).reason, Reason::Wipe);
    }

    TEST(DcCorpseRunRecovery, RejectsUntrainedOutsideAndHumanRunners)
    {
        Member humanHealer = healer;
        humanHealer.bot = false;
        EXPECT_EQ(Admit(std::array{survivor, untrained, humanHealer}).reason, Reason::NoRunner);
        Member outsideHealer = healer;
        outsideHealer.inInstance = false;
        EXPECT_EQ(Admit(std::array{survivor, outsideHealer}).reason, Reason::WrongInstance);
        EXPECT_EQ(Admit(std::array{survivor, outsideHealer, preferred}).runner, 2);
    }

    TEST(DcCorpseRunRecovery, HumanSurvivorAloneCannotDriveTheEpisode)
    {
        Member humanSurvivor = survivor;
        humanSurvivor.bot = false;
        EXPECT_EQ(Admit(std::array{humanSurvivor, healer}).reason, Reason::NoBotSurvivor);
        EXPECT_EQ(Admit(std::array{humanSurvivor, healer, survivor}).runner, 1);
    }

    TEST(DcCorpseRunRecovery, QuietHoldYieldsToRestButAmbushedSurvivorsCanDefend)
    {
        EXPECT_TRUE(BlocksAction("attack", true, false));
        EXPECT_TRUE(BlocksAction("reach melee", true, false));
        EXPECT_FALSE(BlocksAction("attack", true, true));
        EXPECT_FALSE(BlocksAction("reach melee", true, true));
        EXPECT_FALSE(BlocksAction("dps assist", false, true));
        EXPECT_TRUE(BlocksAction("attack anything", true, true));
        EXPECT_TRUE(BlocksAction("pull start", false, true));
        EXPECT_TRUE(BlocksAction("reach pull", true, true));
        EXPECT_TRUE(BlocksAction("dungeon clear advance", false, true));
        EXPECT_FALSE(BlocksAction("food", false, false));
        EXPECT_FALSE(BlocksAction("drink", false, false));
    }

    TEST(DcCorpseRunRecovery, StockReleaseEnabledDoesNotReleaseThePartyBeforeElection)
    {
        EXPECT_EQ(DecideAutoRelease(false, false, false, false), AutoRelease::Stock);
        EXPECT_EQ(DecideAutoRelease(false, false, false, true), AutoRelease::Hold);
        EXPECT_EQ(DecideAutoRelease(false, true, false, true), AutoRelease::Managed);
        EXPECT_EQ(DecideAutoRelease(true, false, false, false), AutoRelease::Hold);
        EXPECT_EQ(DecideAutoRelease(true, true, true, false), AutoRelease::Managed);
    }

    TEST(DcCorpseRunRecovery, TankDiesFirstAndHisTrailSurvivesUntilThePriestCanRun)
    {
        DcRezDecision::Member tank;
        tank.isDead = true;
        tank.isLeader = true;
        DcRezDecision::Member priest;
        priest.canRezClass = true;
        priest.isBot = true;
        DcRezDecision::Member warrior;
        DcRezDecision::Inputs input;
        input.enabled = true;
        input.nowMs = 12'100;
        input.noRezzerQuietSinceMs = 100;
        input.noRezzerQuietGraceMs = 12'000;

        auto const livingPriest = DcRezDecision::Decide(input, {tank, priest, warrior});
        ASSERT_EQ(livingPriest.rezzerIdx, 1);
        ASSERT_FALSE(CanStart(true, input, livingPriest));
        std::vector<int> breadcrumbs{5, 11, 19};
        std::vector<int> retained;
        PreservePullTrail(true, retained, &breadcrumbs);
        breadcrumbs.clear(); // the live pull is reset upon the tank death

        priest.isDead = true;
        PreservePullTrail<std::vector<int>>(true, retained, nullptr);
        ASSERT_TRUE(CanStart(true, input, DcRezDecision::Decide(input, {tank, priest, warrior})));
        EXPECT_EQ(retained, (std::vector<int>{5, 11, 19}));
        PreservePullTrail(false, retained, &breadcrumbs);
        EXPECT_TRUE(retained.empty());
    }

    TEST(DcCorpseRunRecovery, EmptyPullTrailCannotReplaceTheRetainedRoute)
    {
        std::vector<int> retained;
        std::vector<int> originalTrail{5, 11, 19};
        PreservePullTrail(true, retained, &originalTrail);

        std::vector<int> emptyTrail;
        PreservePullTrail(true, retained, &emptyTrail);
        EXPECT_EQ(retained, (std::vector<int>{5, 11, 19}));
    }

    TEST(DcCorpseRunRecovery, ExplicitStopBeatsToggleAndDeadOwnerCancellationResumesDeathHandling)
    {
        EXPECT_EQ(DecideEnd(Phase::GhostWalk, false, false, false), EndAction::Wait);
        EXPECT_EQ(DecideEnd(Phase::Abort, true, true, true), EndAction::Disable);
        EXPECT_EQ(DecideEnd(Phase::Abort, false, true, true), EndAction::ResumeAndHandoff);
        EXPECT_EQ(DecideEnd(Phase::Abort, false, true, false), EndAction::Handoff);
        EXPECT_EQ(DecideEnd(Phase::Abort, false, false, false), EndAction::Disable);
        EXPECT_EQ(DecideEnd(Phase::Handoff, false, false, false), EndAction::Handoff);
    }

    TEST(DcCorpseRunRecovery, DeadRunOwnerIsNeverTheOutdoorRunner)
    {
        Member owner = healer;
        owner.runOwner = true;
        EXPECT_EQ(Admit(std::array{owner, survivor}).reason, Reason::NoRunner);
        EXPECT_EQ(Admit(std::array{owner, survivor, preferred}).runner, 2);
    }

    TEST(DcCorpseRunRecovery, EscortChoosesSafeBodyBeforeUnsafeHealer)
    {
        struct Body { int rank; bool owner; bool safe; };
        Body const unsafeHealer{2, false, false};
        Body const safeDps{0, false, true};
        Body const unsafeOwner{1, true, false};
        auto safe = [](Body const& body) { return body.safe; };
        EXPECT_TRUE(BetterEscortBody(safeDps, safeDps.rank, -1, safeDps.owner, safe));
        EXPECT_FALSE(BetterEscortBody(unsafeHealer, unsafeHealer.rank, safeDps.rank, unsafeHealer.owner, safe));
        EXPECT_TRUE(BetterEscortBody(unsafeOwner, unsafeOwner.rank, safeDps.rank, unsafeOwner.owner, safe));
    }

    struct Leg
    {
        Phase phase;
        Phase next;
        bool Signals::* milestone;
        Reason timeout;
    };
    constexpr Leg legs[] = {
        {Phase::Release, Phase::GhostWalk, &Signals::released, Reason::ReleaseTimeout},
        {Phase::GhostWalk, Phase::Revive, &Signals::portalEntered, Reason::GhostWalkTimeout},
        {Phase::Revive, Phase::Meet, &Signals::aliveInInstance, Reason::ReviveTimeout},
        {Phase::Meet, Phase::Escort, &Signals::met, Reason::MeetTimeout},
        {Phase::Escort, Phase::Handoff, &Signals::escorted, Reason::EscortTimeout},
    };

    TEST(DcCorpseRunRecovery, ACloserOutdoorEntranceDoesNotSendAFindCorpseRequestToAnotherWing)
    {
        // Two entrances into the Scarlet Monastery map. The ghost is outside
        // the Library, but the corpse is in the Graveyard wing.
        G3D::Vector3 const ghost{2870.9f, -820.164f, 160.333f};
        G3D::Vector3 const corpse{1756.0f, 1103.0f, 7.0f};
        PortalChoice route;
        route.Consider(614, 0, 189, ghost, {255.346f, -209.09f, 18.6773f}, 0, ghost, 189, corpse);
        route.Consider(45, 0, 189, {2913.92f, -802.404f, 160.333f}, {1688.99f, 1053.48f, 18.6775f},
                       0, ghost, 189, corpse);
        route.Consider(1, 1, 189, ghost, corpse, 0, ghost, 189, corpse);
        route.Consider(2, 0, 36, ghost, corpse, 0, ghost, 189, corpse);
        EXPECT_EQ(route.id, 45u);

        // Equally good indoor destinations: prefer the shorter outdoor approach,
        // then the lower trigger ID regardless of the iteration order.
        route.Consider(100, 0, 189, ghost, {1688.99f, 1053.48f, 18.6775f}, 0, ghost, 189, corpse);
        EXPECT_EQ(route.id, 100u);
        route.Consider(99, 0, 189, ghost, {1688.99f, 1053.48f, 18.6775f}, 0, ghost, 189, corpse);
        EXPECT_EQ(route.id, 99u);
    }

    TEST(DcCorpseRunRecovery, GhostPortalRejectsTheSurfaceAboveDeadmines)
    {
        // Trigger 78, relative to its source center. A recorded endpoint
        // is within the radius in XY but lies on the hillside above it.
        EXPECT_FALSE(GhostPortalSphereContains(4.50f, 2.66f, 19.58f, 7.0f));
        EXPECT_FALSE(GhostPortalSphereContains(3.40f, 9.33f, 15.84f, 7.0f));
        EXPECT_TRUE(GhostPortalSphereContains(-0.03f, -4.01f, -1.86f, 7.0f));
    }

    TEST(DcCorpseRunRecovery, GhostWalkCannotReverseBetweenIncompleteEndpoints)
    {
        EXPECT_TRUE(GhostPartialLegAdvances(20.3f, 18.7f));
        EXPECT_FALSE(GhostPartialLegAdvances(18.7f, 20.3f));
        EXPECT_FALSE(GhostPartialLegAdvances(18.7f, 18.6f));
    }

    TEST(DcCorpseRunRecovery, FailedGhostWaypointCanRejoinButCannotLatchAFailedFallback)
    {
        std::vector<std::size_t> tried;
        auto const joined = JoinGhostApproach(4, 2, [&](std::size_t waypoint)
        {
            tried.push_back(waypoint);
            return waypoint == 1;
        });
        EXPECT_EQ(joined, 1u);
        EXPECT_EQ(tried, (std::vector<std::size_t>{3, 1}));

        tried.clear();
        EXPECT_FALSE(JoinGhostApproach(4, 2, [&](std::size_t waypoint)
        {
            tried.push_back(waypoint);
            return false;
        }));
        EXPECT_EQ(tried, (std::vector<std::size_t>{3, 1, 0}));
    }

    TEST(DcCorpseRunRecovery, SurvivorEndpointMustProjectToTheSameWalkableFloor)
    {
        // The last good map-36 endpoint is ~0.45 yd below the navmesh floor;
        // the erroneous spline endpoint either cannot project at all or
        // projects to the safe route more than twenty yards away.
        EXPECT_TRUE(RecoveryEndpointOnMesh(true, 0.45f));
        EXPECT_FALSE(RecoveryEndpointOnMesh(false, 0.0f));
        EXPECT_FALSE(RecoveryEndpointOnMesh(true, 24.0f));
        EXPECT_FALSE(RecoveryEndpointOnMesh(true, 3.0f));
    }

    TEST(DcCorpseRunRecovery, MeetSwitchesOnlyAfterTheEntirePartyStopsMakingProgress)
    {
        MeetFallback meet;
        meet.Observe(true, false, 0);
        meet.Observe(true, true, 9900); // a survivor actually makes progress
        meet.Observe(true, false, 19899);
        EXPECT_FALSE(meet.rezzerApproaches);
        meet.Observe(true, false, 19900);
        EXPECT_TRUE(meet.rezzerApproaches);
        meet.Observe(true, true, 20000); // rezzer motion must not reverse ownership
        EXPECT_TRUE(meet.rezzerApproaches);
    }

    TEST(DcCorpseRunRecovery, MeetVetoResetsConvergenceAndDoesNotSpendItsBudget)
    {
        MeetFallback meet;
        constexpr std::uint32_t start = UINT32_MAX - 5000;
        meet.Observe(true, false, start);
        meet.Observe(true, false, start + MeetFallback::StallMs);
        ASSERT_TRUE(meet.rezzerApproaches);
        meet.Observe(false, false, 6000); // combat, pause or no pending rendezvous
        EXPECT_FALSE(meet.rezzerApproaches);
        meet.Observe(true, false, 40000);
        meet.Observe(true, false, 49999);
        EXPECT_FALSE(meet.rezzerApproaches);
        meet.Observe(true, false, 50000);
        EXPECT_TRUE(meet.rezzerApproaches);
    }

    TEST(DcCorpseRunRecovery, RalliedSurvivorKeepsFollowingAfterTheRezzerMovesAway)
    {
        MeetMember first, distant;
        first.Observe(true);
        EXPECT_FALSE(first.Holds(true));
        first.Observe(false); // left behind temporarily en route to the other survivor
        EXPECT_FALSE(first.Holds(true));
        EXPECT_TRUE(distant.Holds(true));
        distant.Observe(true);
        EXPECT_FALSE(distant.Holds(true));

        MeetFallback fallback;
        EXPECT_FALSE(fallback.CatchUpExpired(false, 0));
        EXPECT_FALSE(fallback.CatchUpExpired(true, 9000));
        EXPECT_FALSE(fallback.CatchUpExpired(false, 12000));
        EXPECT_FALSE(fallback.CatchUpExpired(false, 21999));
        EXPECT_TRUE(fallback.CatchUpExpired(false, 22000));
    }

    TEST(DcCorpseRunRecovery, FailedSoloRoutesTryRemainingSurvivorsThenReturnOwnership)
    {
        constexpr MeetCandidate<int> candidates[]{{1, 80.0f}, {2, 20.0f}, {3, 45.0f}};
        EXPECT_EQ(SelectMeetCandidate<int>(candidates, {}, std::nullopt)->id, 2);
        int const nearestFailed[] = {2};
        EXPECT_EQ(SelectMeetCandidate<int>(candidates, nearestFailed, std::nullopt)->id, 3);
        int const nearestTwoFailed[] = {2, 3};
        EXPECT_EQ(SelectMeetCandidate<int>(candidates, nearestTwoFailed, std::nullopt)->id, 1);
        int const allFailed[] = {2, 3, 1};
        ASSERT_FALSE(SelectMeetCandidate<int>(candidates, allFailed, std::nullopt));

        MeetFallback fallback;
        fallback.Observe(true, false, 0);
        fallback.Observe(true, false, 10000);
        ASSERT_TRUE(fallback.rezzerApproaches);
        fallback.ReturnToSurvivors(14000);
        fallback.Observe(true, false, 23999);
        EXPECT_FALSE(fallback.rezzerApproaches);
        fallback.Observe(true, false, 24000);
        EXPECT_TRUE(fallback.rezzerApproaches);
    }

    TEST(DcCorpseRunRecovery, RezzerDoesNotRetargetWhenAWindingWindowReversesDistances)
    {
        constexpr MeetCandidate<int> initial[]{{1, 32.0f}, {2, 60.0f}};
        auto const target = SelectMeetCandidate<int>(initial, {}, std::nullopt);
        ASSERT_TRUE(target);
        ASSERT_EQ(target->id, 1);

        constexpr MeetCandidate<int> afterBend[]{{2, 35.0f}, {1, 65.0f}};
        auto const pinned = SelectMeetCandidate<int>(afterBend, {}, target->id);
        ASSERT_TRUE(pinned);
        EXPECT_EQ(pinned->id, 1);

        // Rallied or unavailable survivors disappear from the unmet snapshot;
        // a route refusal instead excludes the survivor from this sweep.
        constexpr MeetCandidate<int> afterRally[]{{2, 35.0f}};
        constexpr int rejected[] = {1};
        auto const rallied = SelectMeetCandidate<int>(afterRally, {}, target->id);
        auto const refused = SelectMeetCandidate<int>(afterBend, rejected, target->id);
        ASSERT_TRUE(rallied);
        ASSERT_TRUE(refused);
        EXPECT_EQ(rallied->id, 2);
        EXPECT_EQ(refused->id, 2);
    }

    TEST(DcCorpseRunRecovery, BreadcrumbAdvancementCountsOnDetoursButNotOnBacktracking)
    {
        MeetTrailProgress trail;
        EXPECT_TRUE(trail.Arrived({8, 7, 2}));
        EXPECT_FALSE(trail.Arrived({7, 8, 2}));
        EXPECT_FALSE(trail.Arrived({8, 7, 2}));
        EXPECT_TRUE(trail.Arrived({7, 6, 2}));
        EXPECT_TRUE(trail.Arrived({6, 7, 10}));
    }

    TEST(DcCorpseRunRecovery, SoloWindowScreensBendsButNotAnUntraversedTailOrAnotherFloor)
    {
        G3D::Vector3 const path[]{{0.0f, 0.0f, 0.0f}, {0.0f, 12.0f, 0.0f}, {12.0f, 12.0f, 0.0f}};
        EXPECT_TRUE(PathCrossesAggro({5.0f, 12.0f, 0.0f}, 2.0f, 3.0f, path[0], path));
        EXPECT_FALSE(PathCrossesAggro({19.0f, 12.0f, 0.0f}, 2.0f, 3.0f, path[0], path));
        EXPECT_FALSE(PathCrossesAggro({5.0f, 12.0f, 6.0f}, 10.0f, 3.0f, path[0], path));
    }

    TEST(DcCorpseRunRecovery, AdvancesOnlyWhenTheCurrentLegCompletes)
    {
        Phase phase = Phase::Release;
        for (Leg const& leg : legs)
        {
            ASSERT_EQ(phase, leg.phase);
            EXPECT_EQ(Advance(phase, Deadline(phase).ms - 1, {}).phase, phase);
            Signals current;
            current.aliveInInstance = phase >= Phase::Meet;
            current.*(leg.milestone) = true;
            auto const step = Advance(phase, Deadline(phase).ms - 1, current);
            EXPECT_EQ(step.phase, leg.next);
            EXPECT_EQ(step.reason, Reason::Advanced);
            phase = step.phase;
        }
        EXPECT_EQ(Advance(phase, 0, {}).phase, Phase::Handoff);
    }

    TEST(DcCorpseRunRecovery, EveryDeadlineAbortsAtTheBoundary)
    {
        for (Leg const& leg : legs)
        {
            auto const limit = Deadline(leg.phase);
            SCOPED_TRACE(static_cast<int>(leg.phase));
            EXPECT_EQ(Advance(leg.phase, limit.ms - 1, {}).phase, leg.phase);
            auto const step = Advance(leg.phase, limit.ms, {});
            EXPECT_EQ(step.phase, Phase::Abort);
            EXPECT_EQ(step.reason, leg.timeout);
        }
    }

    TEST(DcCorpseRunRecovery, EngagementBlocksMovementMilestonesButNotTheDeadline)
    {
        for (Leg const& leg : legs)
        {
            if (leg.phase == Phase::Revive)
                continue; // physical return is acknowledged even mid-fight
            Signals fight;
            fight.engaged = true;
            fight.aliveInInstance = leg.phase >= Phase::Meet;
            fight.*(leg.milestone) = true;
            auto const budget = Deadline(leg.phase).ms;
            EXPECT_EQ(Advance(leg.phase, budget - 1, fight).phase, leg.phase);
            EXPECT_EQ(Advance(leg.phase, budget - 1, fight).reason, Reason::Engaged);
            EXPECT_EQ(Advance(leg.phase, budget, fight).reason, leg.timeout);
            fight.engaged = false;
            EXPECT_EQ(Advance(leg.phase, budget - 1, fight).phase, leg.next);
        }
    }

    TEST(DcCorpseRunRecovery, ReleaseRefusesAfterLosingTheLastBotSurvivorOrPickingUpAggro)
    {
        EXPECT_EQ(ReleaseAdmission(true, false), Reason::Eligible);
        EXPECT_EQ(ReleaseAdmission(false, false), Reason::NoBotSurvivor);
        EXPECT_EQ(ReleaseAdmission(true, true), Reason::Engaged);
        EXPECT_EQ(ReleaseAdmission(false, true), Reason::NoBotSurvivor);
    }

    TEST(DcCorpseRunRecovery, WallClockContinuesThroughCombatAndClockWrap)
    {
        Signals fight;
        fight.engaged = true;
        constexpr std::uint32_t started = UINT32_MAX - 100;
        auto const deadline = Deadline(Phase::GhostWalk).ms;
        LegClock clock{started};
        clock.Sample(started + deadline - 1, false);
        EXPECT_EQ(Advance(Phase::GhostWalk, clock.elapsed, fight).reason, Reason::Engaged);
        clock.Sample(started + deadline, false);
        EXPECT_EQ(Advance(Phase::GhostWalk, clock.elapsed, fight).reason, Reason::GhostWalkTimeout);
    }

    TEST(DcCorpseRunRecovery, PausedGhostLegDoesNotSpendItsBudget)
    {
        LegClock clock{5'000};
        clock.Sample(244'000, false);
        clock.Sample(645'000, true);
        EXPECT_EQ(Advance(Phase::GhostWalk, clock.elapsed, {}, true).phase, Phase::GhostWalk);
        clock.Sample(645'999, false);
        EXPECT_EQ(Advance(Phase::GhostWalk, clock.elapsed, {}).phase, Phase::GhostWalk);
        clock.Sample(646'000, false);
        EXPECT_EQ(Advance(Phase::GhostWalk, clock.elapsed, {}).reason, Reason::GhostWalkTimeout);
    }

    TEST(DcCorpseRunRecovery, PausedMilestoneWaitsForResumeAndCannotExtendTheDeadline)
    {
        Signals returned;
        returned.aliveInInstance = true;
        for (Phase phase : {Phase::Release, Phase::GhostWalk, Phase::Revive})
        {
            Limit const limit = Deadline(phase);
            EXPECT_EQ(Advance(phase, limit.ms - 1, returned, true).phase, phase);
            EXPECT_EQ(Advance(phase, limit.ms - 1, returned).phase, Phase::Meet);
            auto const late = Advance(phase, limit.ms, returned);
            EXPECT_EQ(late.phase, Phase::Abort);
            EXPECT_EQ(late.reason, limit.reason);
        }
    }

    TEST(DcCorpseRunRecovery, ExternalResurrectionUsesActualLocationNotOpcodeFlags)
    {
        Signals returned;
        returned.aliveInInstance = true;
        EXPECT_EQ(Advance(Phase::Release, 10'000, returned).phase, Phase::Meet);
        EXPECT_EQ(Advance(Phase::GhostWalk, 15'000, returned).phase, Phase::Meet);
        returned.aliveInInstance = false;
        returned.wrongInstance = true;
        EXPECT_EQ(Advance(Phase::GhostWalk, 15'000, returned).reason, Reason::WrongInstance);
    }

    TEST(DcCorpseRunRecovery, ADepartedBodyDoesNotCompleteHandoffDuringRunnerTransfer)
    {
        Signals escort;
        escort.escorted = true;
        EXPECT_EQ(Advance(Phase::Escort, 10, escort).phase, Phase::Escort);
        escort.aliveInInstance = true;
        EXPECT_EQ(Advance(Phase::Escort, 10, escort).phase, Phase::Handoff);
    }

    TEST(DcCorpseRunRecovery, InvalidEpisodeCannotKeepMoving)
    {
        Signals s;
        s.survivor = false;
        EXPECT_EQ(Advance(Phase::GhostWalk, 0, s).reason, Reason::Wipe);
        s = {};
        s.runnerPresent = false;
        EXPECT_EQ(Advance(Phase::GhostWalk, 0, s).reason, Reason::RunnerMissing);
        s = {};
        s.runnerDied = true;
        EXPECT_EQ(Advance(Phase::Escort, 0, s).reason, Reason::RunnerDied);
        s = {};
        s.wrongInstance = true;
        EXPECT_EQ(Advance(Phase::Revive, 0, s).reason, Reason::WrongInstance);
        s = {};
        s.invalidPortal = true;
        EXPECT_EQ(Advance(Phase::GhostWalk, 0, s).reason, Reason::NoPortal);
    }
}
