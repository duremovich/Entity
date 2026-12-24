#include "entity/calibration/CalibrationSolver.hpp"
#include "entity/calibration/ProjectorProjection.hpp"
#include "entity/components/Projector.hpp"
#include "entity/render/ProjectorMesh.hpp"
#include "entity/render/Stage3DRenderer.hpp"

#include <gtest/gtest.h>
#include <array>
#include <map>
#include <tuple>

// #40: one projection for the solver, the output and the calibration window.

using namespace entity;
using namespace entity::calibration;

namespace {

const glm::vec3  kPos{0.5f, 3.0f, 5.0f};
const glm::vec3  kEuler{-25.0f, 10.0f, 12.0f};  // rolled, and looking down
const glm::uvec2 kOutput{1920, 1080};
const float      kAspect = 1920.0f / 1080.0f;
const float      kFov    = 50.0f;

const std::vector<glm::vec3> kWorld = {
    {0, 0, 0},     {1, 0, 0},       {0, 0, 1},       {-1, 0.5f, 0},    {0.5f, 1, -1},
    {-1, 0.2f, 1}, {1.2f, 0.7f, 1}, {-0.4f, 1.2f, 0}, {0.8f, 0.3f, -1}, {-1.3f, 0.9f, -0.7f}};

glm::mat4 viewProjection(const glm::vec3& euler = kEuler) {
    return projectorViewProjection(kPos, euler, kFov, kAspect, 0.1f, 50.0f);
}

void expectNear(const glm::vec2& a, const glm::vec2& b, float tolerance) {
    EXPECT_NEAR(a.x, b.x, tolerance);
    EXPECT_NEAR(a.y, b.y, tolerance);
}

/** How the output and the solver built the view before v32. */
glm::mat4 oldViewProjection(const glm::vec3& euler) {
    const glm::vec3 r = glm::radians(euler);
    const glm::vec3 fwd(-std::sin(r.y) * std::cos(r.x), std::sin(r.x),
                        -std::cos(r.y) * std::cos(r.x));
    glm::vec3 up(0, 1, 0);
    up = glm::normalize(std::cos(r.z) * up +
                        std::sin(r.z) * glm::normalize(glm::cross(fwd, up)));
    return glm::perspective(glm::radians(kFov), kAspect, 0.1f, 50.0f) *
           glm::lookAt(kPos, kPos + fwd, up);
}

}  // namespace

// The preview used to roll the other way than the output.
TEST(ProjectorProjection, ThePreviewShowsWhatTheOutputDraws) {
    const Lens<float> lens(kFov, kAspect, -0.15f, 0.05f);
    std::vector<CalibrationPoint> points(3);
    for (size_t i = 0; i < points.size(); ++i) {
        points[i].worldPos    = {kWorld[i].x, kWorld[i].y, kWorld[i].z};
        points[i].projectorUV = {0.3f + 0.2f * float(i), 0.6f};
    }
    const ResidualWarp warp(viewProjection(), lens, points);

    Stage3DRenderer preview;
    preview.setCamera(Stage3DRenderer::buildProjectorCamera(kPos, kEuler, kFov, kAspect, 0.1f, 50.0f));
    preview.lens = lens;
    preview.warp = warp;
    for (const glm::vec3& w : kWorld) {
        const auto uv = projectToUv(viewProjection(), w, lens);
        ASSERT_TRUE(uv);
        const ImVec2 px = preview.projectPoint(w, ImVec2(0, 0), ImVec2(1920, 1080));
        expectNear({px.x / 1920.0f, px.y / 1080.0f}, warp.apply(*uv), 1e-4f);
    }
}

TEST(ProjectorProjection, TheSolverFindsTheSameRollAndLens) {
    const Lens<float> lens(kFov, kAspect, -0.08f, 0.0f);
    std::vector<CorrespondencePair> pairs;
    for (const glm::vec3& w : kWorld) pairs.push_back({w, *projectToUv(viewProjection(), w, lens)});
    const CalibrationResult r = CalibrationSolver::solveRefine(
        pairs, kOutput, kPos + glm::vec3(0.2f), kEuler + glm::vec3(3, -3, -5), kFov);
    ASSERT_TRUE(r.success) << r.errorMessage;
    EXPECT_LT(r.rmsErrorPixels, 0.5f);

    // What the output draws with the result.
    const glm::mat4 vp = projectorViewProjection(r.position, r.rotationEuler, r.fovDegrees, kAspect,
                                                 0.1f, 50.0f);
    const Lens<float> solved(r.fovDegrees, kAspect, r.distortionK1, r.distortionK2);
    for (const CorrespondencePair& p : pairs) {
        expectNear(*projectToUv(vp, p.worldPos, solved), p.projectorUV, 1.0f / 1080.0f);
    }
}

TEST(ProjectorProjection, OldFilesKeepThePictureOnTheWall) {
    for (const glm::vec3 euler : {glm::vec3(-25, 10, 12), glm::vec3(0, 40, -30),
                                  glm::vec3(35, -120, 5), glm::vec3(-60, 0, 100),
                                  glm::vec3(-20, 30, 0), glm::vec3(180, 0, 10),
                                  glm::vec3(-130, 25, -40)}) {
        const glm::vec3 converted(euler.x, euler.y, rollFromBeforeV32(euler.x, euler.z));
        for (const glm::vec3& w : kWorld) {
            const glm::vec4 a = oldViewProjection(euler) * glm::vec4(w, 1);
            const glm::vec4 b = viewProjection(converted) * glm::vec4(w, 1);
            for (int i = 0; i < 4; ++i) EXPECT_NEAR(a[i], b[i], 2e-4f);
        }
    }
}

TEST(ProjectorProjection, LooksStraightDown) {
    const glm::vec3 below = kPos - glm::vec3(0, 3, 0);
    const auto      uv    = projectToUv(viewProjection({-90, 0, 0}), below, Lens<float>());
    ASSERT_TRUE(uv);
    expectNear(*uv, {0.5f, 0.5f}, 1e-4f);
    EXPECT_FALSE(projectToUv(viewProjection({90, 0, 0}), below, Lens<float>())) << "behind";
}

// Points at the same distance from the axis move by the same amount, in a
// framebuffer that isn't square.
TEST(ProjectorProjection, TheLensIsRound) {
    const Lens<double> lens(90.0, 2.0, 0.1, 0.0);
    const glm::dvec2   right = lens.distort({0.5, 0.0});  // image (1, 0)
    const glm::dvec2   up    = lens.distort({0.0, 1.0});  // image (0, 1)
    EXPECT_NEAR(right.x / 0.5, 1.1, 1e-9);
    EXPECT_NEAR(up.y / 1.0, 1.1, 1e-9);
}

TEST(ProjectorProjection, TheWarpPutsPointsWhereTheyWereMeasured) {
    CalibrationPoint p;
    p.worldPos    = {0.2f, 0.1f, 0.0f};
    p.projectorUV = {0.42f, 0.61f};
    const Lens<float> lens(kFov, kAspect, 0.1f, 0.0f);
    const ResidualWarp warp(viewProjection(), lens, std::vector{p});
    expectNear(warp.apply(*projectToUv(viewProjection(), {0.2f, 0.1f, 0.0f}, lens)),
               {0.42f, 0.61f}, 1e-5f);
    EXPECT_TRUE(ResidualWarp().empty());
    expectNear(ResidualWarp().apply({0.3f, 0.4f}), {0.3f, 0.4f}, 0.0f);
}

// A click on the stage takes what is in front, not what was made last.
TEST(StageHitTest, TellsHowFarAway) {
    Stage3DRenderer stage;
    Camera camera;
    camera.position = {0.0f, 0.0f, 10.0f};
    camera.target   = {0.0f, 0.0f, 0.0f};
    stage.setCamera(camera);
    const ImVec2 at(800, 450), size(1600, 900);
    const auto hit = [&](ImVec2 mouse, float z) {
        return stage.hitTest(mouse, ImVec2(0, 0), size, {0, 0, z}, {0, 0, 0}, {1, 1, 1}, nullptr);
    };
    ASSERT_TRUE(hit(at, 0.0f) && hit(at, 4.0f));
    EXPECT_NEAR(*hit(at, 0.0f), 10.0f, 0.01f);
    EXPECT_NEAR(*hit(at, 4.0f), 6.0f, 0.01f);
    EXPECT_FALSE(hit(ImVec2(5, 5), 0.0f));
    EXPECT_FALSE(hit(at, 20.0f)) << "behind the camera";
    // Turned: the left edge is farther away than the middle.
    const auto turned = [&](float x) {
        return stage.hitTest(ImVec2(x, 450), ImVec2(0, 0), size, {0, 0, 0}, {0, 45, 0}, {1, 1, 1},
                             nullptr);
    };
    ASSERT_TRUE(turned(780) && turned(820));
    EXPECT_GT(std::abs(*turned(780) - *turned(820)), 0.05f);
}

namespace {
std::vector<CalibrationPoint> measured(const Lens<float>& lens, float offBy) {
    std::vector<CalibrationPoint> points;
    for (std::size_t i = 0; i < kWorld.size(); ++i) {
        const glm::vec2  uv = *projectToUv(viewProjection(), kWorld[i], lens);
        CalibrationPoint p;
        p.worldPos    = {kWorld[i].x, kWorld[i].y, kWorld[i].z};
        p.projectorUV = {uv.x + (i % 2 ? offBy : -offBy), uv.y + (i % 3 ? offBy : 0.0f)};
        points.push_back(p);
    }
    return points;
}
}  // namespace

// #38: the old blend went flat around each point, so it showed them as dents.
TEST(ProjectorProjection, TheSplineHitsThePointsAndIsEvenInBetween) {
    const Lens<float> lens(kFov, kAspect, 0.0f, 0.0f);
    const auto        points = measured(lens, 0.02f);
    const ResidualWarp uneven(viewProjection(), lens, points);
    ASSERT_TRUE(uneven.isSpline());
    for (std::size_t i = 0; i < points.size(); ++i) {
        const glm::vec2 at = *projectToUv(viewProjection(), kWorld[i], lens);
        expectNear(uneven.apply(at), {points[i].projectorUV[0], points[i].projectorUV[1]}, 1e-4f);
    }

    // Points that are all off by an even stretch: so is everything else.
    const auto stretched = [](glm::vec2 uv) { return uv * glm::vec2(1.04f, 0.97f) + 0.01f; };
    auto       even      = points;
    for (std::size_t i = 0; i < even.size(); ++i) {
        const glm::vec2 to  = stretched(*projectToUv(viewProjection(), kWorld[i], lens));
        even[i].projectorUV = {to.x, to.y};
    }
    const ResidualWarp warp(viewProjection(), lens, even);
    for (const glm::vec2 uv : {glm::vec2(0.1f), glm::vec2(0.5f), glm::vec2(0.42f, 0.61f), glm::vec2(0.9f)}) {
        expectNear(warp.apply(uv), stretched(uv), 1e-3f);
    }
}

TEST(ProjectorProjection, TwoPointsInOnePlaceDontBreakTheWarp) {
    const Lens<float> lens(kFov, kAspect, 0.0f, 0.0f);
    auto              points = measured(lens, 0.02f);
    points[1].worldPos       = points[0].worldPos;
    const ResidualWarp warp(viewProjection(), lens, points);
    EXPECT_FALSE(warp.isSpline());
    const glm::vec2 uv = warp.apply({0.5f, 0.5f});
    EXPECT_LT(glm::length(uv - glm::vec2(0.5f)), 0.05f);
}

namespace {
/** A flat 4 x 2.25 m screen in the middle of kWorld. */
std::vector<ProjectedVertex> flatScreen(const Lens<float>& lens, const ResidualWarp& warp) {
    const ProjectorMesh mesh(lens, warp, glm::vec2(kOutput));
    const auto at = [&](float u, float v) {
        return mesh.corner(viewProjection() * glm::vec4((u - 0.5f) * 4.0f, (0.5f - v) * 2.25f, 0, 1),
                           {u, v});
    };
    std::vector<ProjectedVertex> out;
    mesh.add(out, at(0, 0), at(0, 1), at(1, 1));
    mesh.add(out, at(0, 0), at(1, 1), at(1, 0));
    return out;
}
}  // namespace

// #37: every vertex where the lens puts it, and none far from the next.
TEST(ProjectorMesh, FollowsTheLens) {
    const Lens<float> lens(kFov, kAspect, 0.2f, 0.0f);
    const auto        vertices = flatScreen(lens, {});
    ASSERT_GT(vertices.size(), 100u);
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const ProjectedVertex& v = vertices[i];
        const auto uv = projectToUv(viewProjection(),
                                    {(v.uv.x - 0.5f) * 4.0f, (0.5f - v.uv.y) * 2.25f, 0}, lens);
        ASSERT_TRUE(uv);
        expectNear(ndcToUv(v.ndc), *uv, 1e-4f);
        const ProjectedVertex& next = vertices[i - i % 3 + (i + 1) % 3];
        EXPECT_LE(glm::length((v.ndc - next.ndc) * 0.5f * glm::vec2(kOutput)), 51.0f);
    }
}

// Every edge inside the screen belongs to exactly two triangles: no gaps.
TEST(ProjectorMesh, HasNoGaps) {
    std::map<std::array<float, 4>, int> edges;
    const auto vertices = flatScreen(Lens<float>(kFov, kAspect, 0.2f, 0.05f), {});
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        glm::vec2 a = vertices[i].uv, b = vertices[i - i % 3 + (i + 1) % 3].uv;
        if ((a.x == b.x && (a.x == 0 || a.x == 1)) || (a.y == b.y && (a.y == 0 || a.y == 1))) continue;
        if (std::tie(b.x, b.y) < std::tie(a.x, a.y)) std::swap(a, b);
        ++edges[{a.x, a.y, b.x, b.y}];
    }
    ASSERT_FALSE(edges.empty());
    for (const auto& [edge, count] : edges) {
        EXPECT_EQ(count, 2) << edge[0] << "," << edge[1] << " - " << edge[2] << "," << edge[3];
    }
}

TEST(ProjectorMesh, StaysSmallWithoutALens) {
    const auto vertices = flatScreen(Lens<float>(kFov, kAspect, 0.0f, 0.0f), {});
    EXPECT_EQ(vertices.size(), 6u);
    EXPECT_NE(vertices[0].w, vertices[2].w) << "seen at an angle";
}

TEST(CalibrationSolver, FourPointsAreEnough) {
    std::vector<CorrespondencePair> pairs;
    const Lens<float>               lens(kFov, kAspect, 0.0f, 0.0f);
    for (const glm::vec3 w : {glm::vec3(-1, 0, 0), glm::vec3(1, 0, 0), glm::vec3(1, 1, 0),
                              glm::vec3(-1, 1.2f, 0)}) {
        pairs.push_back({w, *projectToUv(viewProjection(), w, lens)});
    }
    const auto r = CalibrationSolver::solveRefine(pairs, kOutput, kPos + glm::vec3(0.2f),
                                                  kEuler + glm::vec3(2, -2, 2), kFov, true);
    ASSERT_TRUE(r.success) << r.errorMessage;
    EXPECT_LT(r.rmsErrorPixels, 1.0f);
}

// Too few points to say anything about the lens: it stays what it was.
TEST(CalibrationSolver, FourPointsKeepTheLens) {
    std::vector<CorrespondencePair> pairs;
    const Lens<float>               lens(kFov, kAspect, 0.12f, 0.03f);
    for (const glm::vec3 w : {glm::vec3(-1, 0, 0), glm::vec3(1, 0, 0), glm::vec3(1, 1, 0),
                              glm::vec3(-1, 1.2f, 0)}) {
        pairs.push_back({w, *projectToUv(viewProjection(), w, lens)});
    }
    const auto r = CalibrationSolver::solveRefine(pairs, kOutput, kPos + glm::vec3(0.2f), kEuler,
                                                  kFov, true, false, {0.12f, 0.03f});
    ASSERT_TRUE(r.success) << r.errorMessage;
    EXPECT_FLOAT_EQ(r.distortionK1, 0.12f);
    EXPECT_FLOAT_EQ(r.distortionK2, 0.03f);
    EXPECT_LT(r.rmsErrorPixels, 1.0f);
}

// All points on one small prop, a few pixels off: the far end of the picture must
// not be thrown about by them.
TEST(ResidualWarp, PointsCloseTogetherDontMoveTheRestFar) {
    const Lens<float>               lens(kFov, kAspect, 0.0f, 0.0f);
    std::vector<CalibrationPoint>   points;
    int                             i = 0;
    for (const glm::vec3 w : {glm::vec3(0, 0, 0), glm::vec3(0.1f, 0, 0), glm::vec3(0.1f, 0.1f, 0),
                              glm::vec3(0, 0.1f, 0), glm::vec3(0.05f, 0.05f, 0),
                              glm::vec3(0.07f, 0.02f, 0)}) {
        const glm::vec2 uv = *projectToUv(viewProjection(), w, lens);
        const float     off = (i++ % 2 ? 3.0f : -3.0f) / kOutput.x;
        CalibrationPoint point;
        point.worldPos    = {w.x, w.y, w.z};
        point.projectorUV = {uv.x + off, uv.y};
        points.push_back(point);
    }
    const ResidualWarp warp(viewProjection(), lens, points);
    ASSERT_TRUE(warp.isSpline());
    for (const glm::vec2 uv : {glm::vec2(0, 0), glm::vec2(1, 0), glm::vec2(0, 1), glm::vec2(1, 1)}) {
        EXPECT_LT(glm::length((warp.apply(uv) - uv) * glm::vec2(kOutput)), 5.0f);
    }
}

// One point placed wrong: the rest is solved, and the user is told which.
TEST(CalibrationSolver, SaysWhichPointItLeftOut) {
    std::vector<CorrespondencePair> pairs;
    const Lens<float>               lens(kFov, kAspect, 0.0f, 0.0f);
    for (const glm::vec3& w : kWorld) pairs.push_back({w, *projectToUv(viewProjection(), w, lens)});
    auto solve = [&] {
        return CalibrationSolver::solveRefine(pairs, kOutput, kPos + glm::vec3(0.1f), kEuler, kFov,
                                              false, true);
    };
    EXPECT_TRUE(solve().leftOut.empty());
    pairs[6].projectorUV += glm::vec2(0.08f, -0.05f);
    const auto r = solve();
    ASSERT_TRUE(r.success);
    EXPECT_EQ(r.leftOut, std::vector<std::size_t>{6});
    EXPECT_LT(r.rmsErrorPixels, 1.0f);
}
