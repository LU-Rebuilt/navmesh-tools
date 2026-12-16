#pragma once
// navmesh_stats.h — Summaries and comparisons of built or shipped navmeshes.

#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <vector>

struct dtNavMesh;

namespace navmesh {

struct MeshSummary {
    int tiles = 0;
    int polys = 0;
    int verts = 0;
    int max_polys_per_tile = 0;
    float bmin[3] = {0, 0, 0};
    float bmax[3] = {0, 0, 0};
    double area = 0;                // walkable area in XZ, m²
    float orig[3] = {0, 0, 0};      // dtNavMeshParams
    float tile_width = 0;
    int max_tiles = 0, max_polys = 0;
    float cell_size = 0;            // 1 / bvQuantFactor of the tiles
    // (walkableHeight, walkableRadius, walkableClimb) → tile count
    std::map<std::tuple<float, float, float>, int> agents;
};

MeshSummary summarize(const dtNavMesh* mesh);

// The walkable footprint on an XZ grid (`cell` metres), counted once per cell
// however many floors cover it.
struct Footprint {
    float orig[2] = {0, 0};
    float cell = 0.5f;
    int w = 0, h = 0;
    std::vector<uint8_t> cells;
};

Footprint footprint(const dtNavMesh* mesh, const float* bmin, const float* bmax, float cell);

struct Overlap {
    int64_t both = 0, only_a = 0, only_b = 0;
    double iou() const { return both ? double(both) / double(both + only_a + only_b) : 0.0; }
};

// Compare two meshes' footprints over the union of their bounds.
Overlap compare_footprints(const dtNavMesh* a, const dtNavMesh* b, float cell);

std::string describe(const MeshSummary& s);

// Write a top-down picture of two meshes' footprints as a binary PPM: grey
// where both cover, red where only `a` does, blue where only `b` does.
void write_footprint_ppm(const dtNavMesh* a, const dtNavMesh* b, float cell, const std::string& path);

// Connected pieces of a mesh (polys joined by Detour links), largest first.
struct Island {
    int polys = 0;
    double area = 0;
    float bmin[3] = {0, 0, 0}, bmax[3] = {0, 0, 0};
};
std::vector<Island> islands(const dtNavMesh* mesh);

} // namespace navmesh
