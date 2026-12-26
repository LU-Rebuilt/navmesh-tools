// Where things are in the finished navmesh, in absolute numbers: the terrain's rows run along
// X and its columns along Z, an object's quaternion turns it the way the game does, and the
// mesh lies on the ground with a hole where the object stands. Mirrored or swapped axes would
// still give a navmesh that looks right alone, so nothing here compares the tool with itself.

#include "footprints.h"
#include "recast_builder.h"
#include "zone_geometry.h"

#include "common/primitives/primitives.h"
#include "havok/converters/nif_to_hkx.h"
#include "havok/writer/hkx_writer.h"
#include "netdevil/zone/terrain/terrain_writer.h"

#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

using namespace navmesh;

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #x); ++failures; } } while (0)

static bool near(float a, float b, float by = 1e-3f) { return std::fabs(a - b) <= by; }

// The ground of the test: X from -10 to 22, Z from 5 to 21, rising with X only
static float ground(float x) { return 10 + 0.1f * (x + 10); }

static void bounds(const ObjectGeo& o, float* low, float* high) {
    for (int k = 0; k < 3; ++k) { low[k] = 1e30f; high[k] = -1e30f; }
    for (const auto& v : o.vertices) {
        const float p[3] = {v.x, v.y, v.z};
        for (int k = 0; k < 3; ++k) { low[k] = std::min(low[k], p[k]); high[k] = std::max(high[k], p[k]); }
    }
}

int main() {
    const auto dir = std::filesystem::temp_directory_path() / "navmesh_tools_axes_tests";
    std::filesystem::create_directories(dir);

    lu::assets::TerrainFile t;
    t.version = 32;
    t.chunk_count = t.chunks_width = t.chunks_height = 1;
    lu::assets::TerrainChunk c;
    c.width = 17;   // along Z
    c.height = 33;  // along X
    c.offset_x = -10;
    c.offset_z = 5;
    c.scale = 1;
    for (int row = 0; row < 33; ++row) c.heightmap.insert(c.heightmap.end(), 17, ground(static_cast<float>(row) - 10));
    t.chunks.push_back(c);
    const auto bytes = lu::assets::terrain_write(t);
    std::ofstream(dir / "ground.raw", std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));

    ZoneGeometry zone;
    zone.objects.push_back(load_terrain(dir / "ground.raw"));
    float low[3], high[3];
    bounds(zone.objects[0], low, high);
    CHECK(near(low[0], -10) && near(high[0], 22) && near(low[2], 5) && near(high[2], 21));
    for (const auto& v : zone.objects[0].vertices) CHECK(near(v.y, ground(v.x)));

    // A wall from its place 6 along its own X, 5 high and 1 thick along its Z. A quarter turn
    // about Y takes +X to -Z, so in the world it runs from Z 14 down to 8.
    const auto box = lu::assets::generate_box(3, 2.5f, 0.5f, 3, 2.5f, 0.5f);
    CHECK(Hkx::HkxWriter().Write(dir / "wall.hkx", Hkx::convertMeshToHkx(box.vertices, box.indices)));
    const float half = std::sqrt(0.5f);
    zone.objects.push_back(load_hkx_collision(dir / "wall.hkx", {{4, ground(4), 14}, {0, half, 0, half}, 1}));
    bounds(zone.objects[1], low, high);
    CHECK(near(low[0], 4) && near(high[0], 5) && near(low[2], 8) && near(high[2], 14));
    CHECK(near(low[1], ground(4)) && near(high[1], ground(4) + 5));

    // Round shapes in a collision file are in the way too: a sphere, a capsule and a cylinder,
    // each 1 in radius, at X 14, 17 and 20 along Z 10.
    auto round = Hkx::convertMeshToHkx(box.vertices, box.indices);
    auto& bodies = round.physicsData[0].systems[0].rigidBodies;
    bodies.resize(1);
    bodies.resize(3, bodies[0]);
    const Hkx::ShapeType kinds[] = {Hkx::ShapeType::Sphere, Hkx::ShapeType::Capsule, Hkx::ShapeType::Cylinder};
    const char* const names[] = {"hkpSphereShape", "hkpCapsuleShape", "hkpCylinderShape"};
    for (int i = 0; i < 3; ++i) {
        Hkx::ShapeInfo shape;
        shape.type = kinds[i];
        shape.className = names[i];
        shape.radius = kinds[i] == Hkx::ShapeType::Cylinder ? 0.0f : 1.0f;
        shape.cylRadius = 1;
        shape.vertexB = {0, 3, 0, 0};
        const float x = 14.0f + 3 * static_cast<float>(i);
        bodies[i].shape = shape;
        bodies[i].motion.motionState.transform.translation = {x, ground(x), 10, 1};
    }
    CHECK(Hkx::HkxWriter().Write(dir / "round.hkx", round));
    zone.objects.push_back(load_hkx_collision(dir / "round.hkx"));
    bounds(zone.objects[2], low, high);
    CHECK(near(low[0], 13) && near(high[0], 21) && near(low[2], 9) && near(high[2], 11));
    CHECK(near(high[1], ground(17) + 4));

    BuildConfig cfg;
    cfg.crop = false;
    cfg.threads = 1;
    dtNavMesh* mesh = build_navmesh(zone, cfg);
    CHECK(mesh);
    if (mesh) {
        dtNavMeshQuery query;
        dtQueryFilter filter;
        CHECK(dtStatusSucceed(query.init(mesh, 512)));
        auto stands_on = [&](float x, float z) {
            const float at[3] = {x, ground(x), z}, reach[3] = {0.05f, 1.0f, 0.05f};
            float found[3] = {0, 0, 0};
            dtPolyRef poly = 0;
            query.findNearestPoly(at, reach, &filter, &poly, found);
            return poly && near(found[0], x, 0.06f) && near(found[2], z, 0.06f) && near(found[1], ground(x), 0.5f);
        };
        for (float z : {8.5f, 11.0f, 13.5f}) CHECK(!stands_on(4.5f, z));  // the wall
        // Free ground, among it where the wall would be if turned the other way, not turned or mirrored
        for (float z : {6.5f, 16.0f, 19.0f}) CHECK(stands_on(4.5f, z));
        for (float x : {-8.0f, 0.0f, 7.0f, 9.5f, 20.0f}) CHECK(stands_on(x, 13.5f));
        for (float x : {14.0f, 17.0f, 20.0f}) CHECK(!stands_on(x, 10.0f));  // the round shapes
        CHECK(!stands_on(4.5f, 3.0f) && !stands_on(-12.0f, 10.0f));  // no ground there
        dtFreeNavMesh(mesh);
    }

    // The obstacle shapes, in Detour's sense of the turn: the box's own X is (cos yaw, -sin yaw)
    Placement turned;
    turned.rot[1] = std::sin(0.25f);  // half of half a radian
    turned.rot[3] = std::cos(0.25f);
    const auto shapes = fit_footprint(load_hkx_collision(dir / "wall.hkx", turned), 1).shapes;
    CHECK(shapes.size() == 1 && !shapes[0].cylinder);
    if (shapes.size() == 1) {
        const auto& s = shapes[0];
        const bool along = s.half[0] > s.half[2];  // which of its sides is the long one
        const float x = along ? std::cos(s.yaw) : std::sin(s.yaw), z = along ? -std::sin(s.yaw) : std::cos(s.yaw);
        CHECK(near(std::fabs(x * std::cos(0.5f) - z * std::sin(0.5f)), 1));
        CHECK(near(std::max(s.half[0], s.half[2]), 3) && near(std::min(s.half[0], s.half[2]), 0.5f) && near(s.half[1], 2.5f));
        CHECK(near(s.c[0], 3 * std::cos(0.5f) + 0.5f * std::sin(0.5f)) && near(s.c[2], -3 * std::sin(0.5f) + 0.5f * std::cos(0.5f)));
    }
    std::filesystem::remove_all(dir);
    return failures != 0;
}
