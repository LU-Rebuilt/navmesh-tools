#pragma once
// hkt_navmesh.h — A zone's Havok AI navmesh (.hkt), and its conversion to Detour.
//
// Early clients (up to 0.189.15) and internal builds have one beside each zone's
// .luz. It covers the zone with convex polygons of 3 to 48 sides. Detour takes at
// most 6 sides and needs the mesh cut into tiles, so the conversion rebuilds the
// same surface through Recast instead of copying polygons.

#include "recast_builder.h"

#include "havok/navmesh/hkai_navmesh.h"

#include <filesystem>
#include <set>
#include <string>
#include <vector>

struct dtNavMesh;

namespace navmesh {

// Throws std::runtime_error if the file cannot be read or holds no navmesh.
lu::assets::HkaiNavMeshFile load_hkt(const std::filesystem::path& path);

// Regions (connected areas) of a mesh, by regionId. Empty means all of them.
using HktRegions = std::set<int32_t>;

// The mesh as one walkable object, each face cut into triangles. Faces without a closed
// outline are left out.
ZoneGeometry hkt_geometry(const lu::assets::HkaiNavMesh& mesh, const HktRegions& regions = {});

// Build a tiled Detour navmesh covering the same surface. Cell and tile size, grid,
// agent height and climb come from `cfg`; every face is walkable whatever its slope.
// `radius` keeps the new mesh that far inside the old one's borders. When the mesh needs
// more tiles than a .bin can hold, the tile size is doubled until it fits, unless `cfg`
// follows a shipped grid.
// Caller owns the result (free with dtFreeNavMesh).
// With `regions`, only those. Throws std::runtime_error when they have no ground.
dtNavMesh* convert_hkt(const lu::assets::HkaiNavMesh& mesh, const BuildConfig& cfg, float radius = 0.0f,
                       const HktRegions& regions = {});

// Counts, walkable area and bounds, as text lines.
std::string describe_hkt(const lu::assets::HkaiNavMeshFile& file);

// A face's area on the ground plane, in m2.
double hkt_face_area(const lu::assets::HkaiNavMesh& mesh, size_t face);

// The regions, largest first: id, area in m2 and a face in it.
struct HktRegion {
    int32_t id = 0;
    double area = 0;
    int faces = 0;
    int first_face = 0;
    float bmin[3] = {0, 0, 0}, bmax[3] = {0, 0, 0};
};
std::vector<HktRegion> hkt_regions(const lu::assets::HkaiNavMesh& mesh);

// Everything the file holds, as JSON: one array entry per vertex, face, edge and path
// graph node, with the member names Havok uses.
void write_hkt_json(const lu::assets::HkaiNavMeshFile& file, const std::filesystem::path& path);

} // namespace navmesh
