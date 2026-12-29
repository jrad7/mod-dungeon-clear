/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include <cmath>

#include "DcHealRoute.h"
#include "DungeonClearMath.h"

using DungeonClearMath::HealCandidate;
using DungeonClearMath::HealTargetNone;
using DungeonClearMath::SelectHealTarget;
using DungeonClearMath::HealStandoffCandidates;

namespace
{
    constexpr float kFloor = 90.0f;
    constexpr float kBias = 15.0f;
}

// Nobody below the floor -> no target.
TEST(DungeonClearHealRepositionTest, AllHealthyNoTarget)
{
    std::vector<HealCandidate> m = {
        { 100.0f, false }, { 95.0f, true }, { 92.0f, false }
    };
    EXPECT_EQ(SelectHealTarget(m, kFloor, kBias), HealTargetNone);
}

// A single hurt member is picked.
TEST(DungeonClearHealRepositionTest, SingleHurtPicked)
{
    std::vector<HealCandidate> m = {
        { 100.0f, false }, { 40.0f, false }, { 95.0f, true }
    };
    EXPECT_EQ(SelectHealTarget(m, kFloor, kBias), 1u);
}

// Tank bias breaks the pick toward the tank when both need healing and are
// close in health (tank 85 vs dps 80: 85-15=70 < 80).
TEST(DungeonClearHealRepositionTest, TankBiasFavoursTank)
{
    std::vector<HealCandidate> m = {
        { 80.0f, false },  // dps, idx 0
        { 85.0f, true }    // tank, idx 1
    };
    EXPECT_EQ(SelectHealTarget(m, kFloor, kBias), 1u);
}

// A HEALTHY tank above the floor never steals the pick from a hurt dps — the
// "needs healing" gate is on raw health, applied before the bias.
TEST(DungeonClearHealRepositionTest, HealthyTankNeverStealsPick)
{
    std::vector<HealCandidate> m = {
        { 80.0f, false },  // dps, idx 0 (hurt)
        { 95.0f, true }    // tank, idx 1 (above floor -> excluded)
    };
    EXPECT_EQ(SelectHealTarget(m, kFloor, kBias), 0u);
}

// A clearly more-hurt dps still beats the tank even with the bias.
TEST(DungeonClearHealRepositionTest, MuchLowerDpsBeatsTank)
{
    std::vector<HealCandidate> m = {
        { 20.0f, false },  // dps, idx 0
        { 88.0f, true }    // tank, idx 1 (88-15=73 > 20)
    };
    EXPECT_EQ(SelectHealTarget(m, kFloor, kBias), 0u);
}

// Empty input is handled.
TEST(DungeonClearHealRepositionTest, EmptyNoTarget)
{
    std::vector<HealCandidate> m;
    EXPECT_EQ(SelectHealTarget(m, kFloor, kBias), HealTargetNone);
}

// Candidate count is ringPoints + 1.
TEST(DungeonClearHealRepositionTest, StandoffCount)
{
    Position target(100.0f, 100.0f, 50.0f, 0.0f);
    Position bot(80.0f, 100.0f, 50.0f, 0.0f);
    auto pts = HealStandoffCandidates(target, bot, 10.0f, 7);
    EXPECT_EQ(pts.size(), 8u);
}

// Every candidate lies on the standoff circle around the target.
TEST(DungeonClearHealRepositionTest, StandoffOnCircle)
{
    Position target(100.0f, 100.0f, 50.0f, 0.0f);
    Position bot(60.0f, 130.0f, 50.0f, 0.0f);
    float const r = 12.0f;
    auto pts = HealStandoffCandidates(target, bot, r, 7);
    for (Position const& p : pts)
    {
        float const dx = p.GetPositionX() - target.GetPositionX();
        float const dy = p.GetPositionY() - target.GetPositionY();
        EXPECT_NEAR(std::sqrt(dx * dx + dy * dy), r, 1e-2f);
    }
}

// First candidate is on the bot's side of the target (shortest reposition):
// it is the closest of all candidates to the bot.
TEST(DungeonClearHealRepositionTest, StandoffFirstIsBotSide)
{
    Position target(100.0f, 100.0f, 50.0f, 0.0f);
    Position bot(70.0f, 100.0f, 50.0f, 0.0f);  // due -X of target
    auto pts = HealStandoffCandidates(target, bot, 10.0f, 7);
    ASSERT_FALSE(pts.empty());
    // First candidate should sit between target and bot (x ~ 90).
    EXPECT_NEAR(pts[0].GetPositionX(), 90.0f, 1e-2f);
    EXPECT_NEAR(pts[0].GetPositionY(), 100.0f, 1e-2f);

    float const fdx = pts[0].GetPositionX() - bot.GetPositionX();
    float const fdy = pts[0].GetPositionY() - bot.GetPositionY();
    float const firstDist = std::sqrt(fdx * fdx + fdy * fdy);
    for (std::size_t i = 1; i < pts.size(); ++i)
    {
        float const dx = pts[i].GetPositionX() - bot.GetPositionX();
        float const dy = pts[i].GetPositionY() - bot.GetPositionY();
        EXPECT_LE(firstDist, std::sqrt(dx * dx + dy * dy) + 1e-3f);
    }
}

// Degenerate bot-on-target input falls back to +X without NaNs.
TEST(DungeonClearHealRepositionTest, StandoffDegenerate)
{
    Position target(100.0f, 100.0f, 50.0f, 0.0f);
    Position bot(100.0f, 100.0f, 50.0f, 0.0f);
    auto pts = HealStandoffCandidates(target, bot, 10.0f, 7);
    ASSERT_EQ(pts.size(), 8u);
    EXPECT_NEAR(pts[0].GetPositionX(), 110.0f, 1e-2f);
    EXPECT_NEAR(pts[0].GetPositionY(), 100.0f, 1e-2f);
}

// --- the close-on-target fallback walks the ROUTE, not the chord -------------
//
// The fallback used to be a point on the straight bot->target line. On Karazhan's
// Maiden hairpin the two legs of the corridor sit a few yards apart through a wall
// with no navmesh in it, so that point was inside the wall and healers/DPS walked
// through it (tr-20260927-184653-9, -190943-12). The point is now taken along the
// route (DcEngageGeometry::PathedCloseOn -> PointShortOfPathEnd).

// The hairpin: up one leg, through the doorway, back down the other. The target
// at the end is 10yd from the start through the wall and 70yd along the route.
// Stopping 5yd short lands on the far leg, never between the legs.
TEST(DungeonClearHealRepositionTest, FallbackWalksBackAlongTheRouteNotTheChord)
{
    std::vector<G3D::Vector3> const hairpin = {
        { 0.0f, 0.0f, 92.0f },   // bot, on the west leg
        { 0.0f, 30.0f, 92.0f },  // up the west leg to the doorway
        { 10.0f, 30.0f, 92.0f }, // through it
        { 10.0f, 0.0f, 92.0f },  // down the east leg to the target
    };
    G3D::Vector3 const p = DungeonClearMath::PointShortOfPathEnd(hairpin, 5.0f);
    EXPECT_NEAR(p.x, 10.0f, 1e-3f);  // on the east leg, not x 0..10 through the wall
    EXPECT_NEAR(p.y, 5.0f, 1e-3f);
    EXPECT_NEAR(p.z, 92.0f, 1e-3f);
}

// The walk-back crosses vertices: 12yd short of the end is 2yd before the
// doorway corner on the leg before it.
TEST(DungeonClearHealRepositionTest, FallbackCrossesRouteVertices)
{
    std::vector<G3D::Vector3> const path = {
        { 0.0f, 0.0f, 0.0f }, { 0.0f, 20.0f, 0.0f }, { 10.0f, 20.0f, 0.0f } };
    G3D::Vector3 const p = DungeonClearMath::PointShortOfPathEnd(path, 12.0f);
    EXPECT_NEAR(p.x, 0.0f, 1e-3f);
    EXPECT_NEAR(p.y, 18.0f, 1e-3f);
}

// Along a ramp the point stays on the ramp: z follows the route, so it is never
// the target's floor over our own x/y (the Blackwing Lair ceiling clip,
// tp-20260828-171530-1).
TEST(DungeonClearHealRepositionTest, FallbackFollowsTheRampHeight)
{
    std::vector<G3D::Vector3> const ramp = {
        { 0.0f, 0.0f, 424.5f }, { 0.0f, 20.0f, 424.5f }, { 0.0f, 40.0f, 449.3f } };
    G3D::Vector3 const p = DungeonClearMath::PointShortOfPathEnd(ramp, 5.0f);
    EXPECT_GT(p.z, 424.5f);
    EXPECT_LT(p.z, 449.3f);
    EXPECT_GT(p.y, 20.0f);
}

// A route no longer than the gap is already close enough: its first point (the
// bot), so the caller issues nothing. Empty and zero-length inputs stay finite.
TEST(DungeonClearHealRepositionTest, FallbackShortOrDegenerateRoute)
{
    std::vector<G3D::Vector3> const shortPath = { { 1.0f, 2.0f, 3.0f }, { 1.0f, 5.0f, 3.0f } };
    G3D::Vector3 const a = DungeonClearMath::PointShortOfPathEnd(shortPath, 5.0f);
    EXPECT_NEAR(a.y, 2.0f, 1e-3f);

    std::vector<G3D::Vector3> const stacked = { { 4.0f, 4.0f, 4.0f }, { 4.0f, 4.0f, 4.0f } };
    G3D::Vector3 const b = DungeonClearMath::PointShortOfPathEnd(stacked, 0.0f);
    EXPECT_FALSE(std::isnan(b.x));
    EXPECT_NEAR(b.z, 4.0f, 1e-3f);

    G3D::Vector3 const c = DungeonClearMath::PointShortOfPathEnd({}, 5.0f);
    EXPECT_FALSE(std::isnan(c.x));
}

// ---------------------------------------------------------------------------
// HealLeashRegistry — the per-map camp leash (tr-20260926-192642-1).
// ---------------------------------------------------------------------------

#include "Ai/Dungeon/DungeonClear/Data/HealLeashRegistry.h"

TEST(DungeonClearHealRepositionTest, LeashOnlyOnKarazhan)
{
    EXPECT_GT(HealLeashRegistry::Radius(532), 0.0f);
    // Corridor dungeons and raids keep the unleashed reposition.
    EXPECT_EQ(HealLeashRegistry::Radius(585), 0.0f);  // Magisters' Terrace
    EXPECT_EQ(HealLeashRegistry::Radius(469), 0.0f);  // Blackwing Lair
    EXPECT_EQ(HealLeashRegistry::Radius(0), 0.0f);
}

TEST(DungeonClearHealRepositionTest, LeashKeepsHealerOffTheBanquetFloor)
{
    // Camp and healer positions from the run: the camp on the landing, and the
    // floor spots the two healers aggroed from.
    float const campX = -11012.0f, campY = -1964.2f;
    float const r = HealLeashRegistry::Radius(532);
    EXPECT_TRUE(HealLeashRegistry::WithinLeash(campX, campY, r, -11006.0f, -1960.0f));
    EXPECT_FALSE(HealLeashRegistry::WithinLeash(campX, campY, r, -10975.0f, -1970.0f));  // Zuntun
    EXPECT_FALSE(HealLeashRegistry::WithinLeash(campX, campY, r, -10983.0f, -1995.0f));  // Laihmora
    // The nearest idle floor pack must sit well outside the leash.
    EXPECT_FALSE(HealLeashRegistry::WithinLeash(campX, campY, r + 10.0f, -10972.7f, -1969.2f));
}

TEST(DungeonClearHealRepositionTest, ZeroRadiusIsUnleashed)
{
    EXPECT_TRUE(HealLeashRegistry::WithinLeash(0.0f, 0.0f, 0.0f, 500.0f, 500.0f));
}

namespace
{
    using G3D::Vector3;
    constexpr auto clearSight = [](Vector3 const&) { return true; };
}

TEST(DungeonClearHealRepositionTest, SkipExposedSideOfRing)
{
    // Both stops can heal. The first path goes through an idle mob; the
    // second gets into range on the other side of it.
    Position const target(50, 0, 0, 0), healer(0, 0, 0, 0);
    auto const ring = DungeonClearMath::StandoffCandidates(target, healer, 23.1f, 7);
    auto const safe = std::find_if(ring.begin(), ring.end(), [](Position const& p)
    {
        return !DcHealRoute::EntersAggro({{0, 0, 0}, {p.GetPositionX(), p.GetPositionY(), 0}},
                                          {25, 0, 0}, 8, 4, 50, clearSight);
    });
    ASSERT_NE(safe, ring.end());
    EXPECT_EQ(safe, ring.begin() + 1);
}

TEST(DungeonClearHealRepositionTest, CloseOnTargetOnlyChecksTheWalkedRoute)
{
    std::vector<Vector3> path{{0, 0, 0}, {0, 15, 0}, {20, 15, 0}};
    path.back() = DungeonClearMath::PointShortOfPathEnd(path, 5);
    EXPECT_TRUE(DcHealRoute::EntersAggro(path, {8, 15, 0}, 5, 4, 50, clearSight));
    EXPECT_FALSE(DcHealRoute::EntersAggro(path, {20, 15, 0}, 5, 4, 50, clearSight));
    EXPECT_FALSE(DcHealRoute::EntersAggro(path, {7, 7, 0}, 5, 4, 50, clearSight));
}

TEST(DungeonClearHealRepositionTest, HealFromTheFirstClearBendBeforeThePack)
{
    std::vector<Vector3> const path{{0, 0, 0}, {3, 0, 0}, {6, 0, 0}, {6, 4, 0}, {6, 15, 0}};
    Vector3 const target(6, 20, 0), mob(6, 14, 0);
    ASSERT_TRUE(DcHealRoute::EntersAggro(path, mob, 5, 4, 50, clearSight));
    auto const reachable = [&](Vector3 const& p)
    {
        return !DcHealRoute::EntersAggro({path[0], path[2], p}, mob, 5, 4, 50, clearSight);
    };
    auto const stop = DcHealRoute::EarlierStop(path, target, 20, [](Vector3 const& p) { return p.y > 0; }, reachable);
    ASSERT_TRUE(stop);
    EXPECT_FLOAT_EQ(stop->x, 6.0f);
    EXPECT_FLOAT_EQ(stop->y, 4.0f);
    EXPECT_FLOAT_EQ(stop->z, 0.0f);
    EXPECT_FALSE(DcHealRoute::EntersAggro({path[0], path[2], *stop}, mob, 5, 4, 50, clearSight));
    EXPECT_TRUE(DcHealRoute::EntersAggro({path[0], path[4], *stop}, mob, 5, 4, 50, clearSight));
    EXPECT_FALSE(DcHealRoute::EarlierStop(path, target, 15, clearSight, reachable));
}

TEST(DungeonClearHealRepositionTest, UnsafeShortcutDoesNotHideALaterSafeStop)
{
    std::vector<Vector3> const path{{0, 0, 0}, {3, 1, 0}, {4, 1, 0}, {5, 1, 0}};
    Vector3 const mob(1, 3, 0);
    auto const stop = DcHealRoute::EarlierStop(path, {6, 0, 0}, 10, clearSight, [&](Vector3 const& p)
    {
        Vector3 const bend = p.x == 3 ? mob : Vector3(1, 0, 0);
        return !DcHealRoute::EntersAggro({path.front(), bend, p}, mob, 1, 4, 50, clearSight);
    });
    ASSERT_TRUE(stop);
    EXPECT_FLOAT_EQ(stop->x, 4.0f);
    EXPECT_FLOAT_EQ(stop->y, 1.0f);
    EXPECT_FLOAT_EQ(stop->z, 0.0f);
}

TEST(DungeonClearHealRepositionTest, DoorwayAtEitherEdgeOfNoticeRange)
{
    for (float span : {5.0f, 6.0f})
    {
        std::vector<Vector3> const path{{-span, 0, 0}, {span, 0, 0}};
        for (float side : {-1.0f, 1.0f})
        {
            EXPECT_TRUE(DcHealRoute::EntersAggro(path, {0, 0, 0}, 5, 4, 50,
                                                 [side](Vector3 const& p) { return side * p.x > 4.6f; }));
            EXPECT_FALSE(DcHealRoute::EntersAggro(path, {0, 0, 0}, 5, 4, 50,
                                                  [side](Vector3 const& p) { return side * p.x >= 5.0f; }));
        }
    }
}

TEST(DungeonClearHealRepositionTest, RegroupRetriesWhenStockReroutesThroughAPack)
{
    using DcHealRoute::MoveResult;
    Vector3 const ring[] = {{8, 0, 0}, {0, 8, 0}};
    Vector3 const mob(4, 3, 0);
    Vector3 destination;
    auto probe = [&](Vector3 const& point)
    {
        destination = point;
        return !DcHealRoute::EntersAggro({{0, 0, 0}, point}, mob, 2, 4, 50, clearSight);
    };
    auto launch = [&](bool)
    {
        Vector3 const bend = destination.x > 0 ? mob : Vector3(0, 3, 0);
        bool const exposed = DcHealRoute::EntersAggro({{0, 0, 0}, bend, destination}, mob, 2, 4, 50, clearSight);
        return exposed ? MoveResult::Unsafe : MoveResult::Moving;
    };
    ASSERT_TRUE(DcHealRoute::TryRegroup(ring, probe, launch, [] { return false; }));
    EXPECT_TRUE(destination == ring[1]);

    // A throttle is not an unsafe launch. Don't bypass it with another move.
    EXPECT_FALSE(DcHealRoute::TryRegroup(ring, probe, [](bool) { return MoveResult::Yield; }, [] { return false; }));
    EXPECT_TRUE(destination == ring[0]);
}

TEST(DungeonClearHealRepositionTest, RegroupTriesTheShortenedApproachAfterTheLastRejection)
{
    using DcHealRoute::MoveResult;
    Vector3 const ring[] = {{0, 8, 0}};
    auto launch = [](bool sampled) { return sampled ? MoveResult::Unsafe : MoveResult::Moving; };
    EXPECT_TRUE(DcHealRoute::TryRegroup(ring, clearSight, launch, [] { return true; }));
    EXPECT_FALSE(DcHealRoute::TryRegroup(ring, clearSight, launch, [] { return false; }));
}

TEST(DungeonClearHealRepositionTest, RecheckRegroupAfterPatrolOrDestinationChange)
{
    Vector3 const points[] = {{-10, 0, 0}, {0, 0, 0}, {10, 0, 0}, {10, 8, 0}};
    Vector3 patrol(8, 6, 0);
    bool hot = false, sight = true;
    auto usable = [&](Vector3 const& end) { return !hot && sight && end.y == 8; };
    auto safe = [&](std::span<Vector3 const> path, Vector3 const* origin)
    {
        return !DcHealRoute::EntersAggro(path, patrol, 1, 4, 50, clearSight, origin);
    };
    auto remaining = [&]() { return DcHealRoute::CheckRemaining(points, 1, 3, 0.5f, false, usable, safe); };
    ASSERT_TRUE(DcHealRoute::CheckRemaining(points, 0, 3, 0, false, usable, safe));
    patrol = {8, 0, 0};  // crossed the current leg, ahead of the healer
    EXPECT_FALSE(remaining());
    patrol = {10, 4, 0}; // or a later leg
    EXPECT_FALSE(remaining());
    patrol = {2, 0, 0};  // already behind the healer, not a reason to stop
    EXPECT_TRUE(remaining());
    hot = true;
    EXPECT_FALSE(remaining());
    hot = false;
    sight = false;
    EXPECT_FALSE(remaining());
}

TEST(DungeonClearHealRepositionTest, RecheckOnlyTheUnwalkedCurve)
{
    Vector3 const controls[] = {{-12, 8, 0}, {-4, 0, 0}, {4, 0, 0}, {12, 8, 0}};
    auto safe = [](std::span<Vector3 const> path, Vector3 const* origin)
    {
        return !DcHealRoute::EntersAggro(path, {0, -1, 0}, 0.5f, 4, 50, clearSight, origin);
    };
    EXPECT_FALSE(DcHealRoute::CheckRemaining(controls, 1, 2, 0.25f, true, clearSight, safe));
    EXPECT_TRUE(DcHealRoute::CheckRemaining(controls, 1, 2, 0.75f, true, clearSight, safe));
}

TEST(DungeonClearHealRepositionTest, RegroupSplineCanBowIntoAnIdlePack)
{
    // The walked chord clears the mob by half a yard. The two tangents
    // bend the midpoint one yard toward it. Neither virtual point is walked.
    Vector3 const controls[] = {{-12, 8, 0}, {-4, 0, 0}, {4, 0, 0}, {12, 8, 0}};
    auto const chord = std::span(controls).subspan(1, 2);
    Vector3 const mob(0, -5.5f, 0);
    auto const curve = DcHealRoute::SampleCurve(controls);
    EXPECT_FALSE(DcHealRoute::EntersAggro(chord, mob, 5, 4, 50, clearSight));
    EXPECT_TRUE(DcHealRoute::EntersAggro(curve, mob, 5, 4, 50, clearSight));
    EXPECT_FALSE(DcHealRoute::EntersAggro(curve, {0, -6.5f, 0}, 5, 4, 50, clearSight));
}

TEST(DungeonClearHealRepositionTest, RegroupOutsideActualRadiusCannotClaimEscape)
{
    Vector3 const controls[] = {{-1, 0, 0}, {0, 0, 0}, {1, 0, 0}, {2, 4, 0}, {2, 4, 0}};
    auto const curve = DcHealRoute::SampleCurve(controls);
    EXPECT_TRUE(DcHealRoute::EntersAggro(curve, {0, -5.1f, 0}, 5, 4, 50, clearSight));
    EXPECT_FALSE(DcHealRoute::EntersAggro(curve, {-4, 0, 0}, 5, 4, 50, clearSight));

    Vector3 const wide[] = {{-1, 20.1f, 0}, {0, 20.1f, 0}, {4, 20.1f, 0}, {4, 24.1f, 0}, {4, 24.1f, 0}};
    EXPECT_TRUE(DcHealRoute::EntersAggro(DcHealRoute::SampleCurve(wide), {0, 0, 0}, 20, 4, 50, clearSight));
}

TEST(DungeonClearHealRepositionTest, RegroupCurveRoundsCoverWhileChordStaysHidden)
{
    Vector3 const controls[] = {{4.25f, 15, 0}, {0.25f, 15, 0}, {0.25f, 19, 0}, {4.25f, 19, 0}};
    auto const chord = std::span(controls).subspan(1, 2);
    auto const curve = DcHealRoute::SampleCurve(controls);
    auto const aroundWall = [](Vector3 const& p) { return p.x < 0; };
    EXPECT_FALSE(DcHealRoute::EntersAggro(chord, {0, 0, 0}, 20, 4, 50, aroundWall));
    EXPECT_TRUE(DcHealRoute::EntersAggro(curve, {0, 0, 0}, 20, 4, 50, aroundWall));
    EXPECT_FALSE(DcHealRoute::EntersAggro(curve, {0, 0, 0}, 20, 4, 50,
                                          [](Vector3 const& p) { return p.x < -0.3f; }));
}

TEST(DungeonClearHealRepositionTest, GrazingContactBetweenWaypoints)
{
    EXPECT_TRUE(DcHealRoute::EntersAggro({{-5.5f, 4.99f, 0}, {5.5f, 4.99f, 0}},
                                         {0, 0, 0}, 5, 4, 50, clearSight));
    EXPECT_FALSE(DcHealRoute::EntersAggro({{-5.5f, 5, 0}, {5.5f, 5, 0}},
                                          {0, 0, 0}, 5, 4, 50, clearSight));
}

TEST(DungeonClearHealRepositionTest, WallAndDifferentFloorDoNotBlockHealing)
{
    std::vector<Vector3> const path{{-12, 0, 0}, {12, 0, 0}};
    EXPECT_FALSE(DcHealRoute::EntersAggro(path, {0, 0, 6}, 10, 4, 50, clearSight));
    EXPECT_FALSE(DcHealRoute::EntersAggro(path, {0, 0, 0}, 10, 4, 50,
                                          [](Vector3 const&) { return false; }));
    EXPECT_TRUE(DcHealRoute::EntersAggro(path, {0, 0, 0}, 10, 4, 50,
                                         [](Vector3 const& p) { return p.x > 7; }));
}

TEST(DungeonClearHealRepositionTest, DetectOnlyWhereSightAndHeightOverlap)
{
    std::vector<Vector3> const ramp{{0, 0, 10}, {10, 0, 0}};
    EXPECT_FALSE(DcHealRoute::EntersAggro(ramp, {0, 0, 0}, 20, 4, 5, clearSight));
    EXPECT_TRUE(DcHealRoute::EntersAggro(ramp, {0, 0, 0}, 20, 4, 6.1f, clearSight));
    EXPECT_TRUE(DcHealRoute::EntersAggro({{3, 0, 6}, {3, 0, 4}}, {0, 0, 0}, 10, 4, 50, clearSight));
    EXPECT_FALSE(DcHealRoute::EntersAggro({{3, 0, 6}, {3, 0, 4}}, {0, 0, 0}, 10, 4, 3, clearSight));
}

TEST(DungeonClearHealRepositionTest, EscapeIsNotPermissionToReenter)
{
    Vector3 const mob(0, 0, 0);
    EXPECT_FALSE(DcHealRoute::EntersAggro({{3, 0, 0}, {4, 0, 0}, {7, 0, 0}}, mob, 5, 4, 50, clearSight));
    EXPECT_TRUE(DcHealRoute::EntersAggro({{3, 0, 0}, {7, 0, 0}, {3, 0, 0}}, mob, 5, 4, 50, clearSight));
    EXPECT_TRUE(DcHealRoute::EntersAggro({{3, 0, 0}, {1, 0, 0}}, mob, 5, 4, 50, clearSight));
    EXPECT_TRUE(DcHealRoute::EntersAggro({{3, 0, 0}, {7, 0, 0}}, mob, 5, 4, 50,
                                         [](Vector3 const& p) { return p.x > 3.5f; }));
    EXPECT_TRUE(DcHealRoute::EntersAggro({{3, 0, 0}, {8, 0, 0}}, mob, 10, 4, 50,
                                         [](Vector3 const& p) { return p.x < 4 || p.x > 6; }));
}
