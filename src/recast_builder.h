#pragma once
// recast_builder.h — Build a tiled Detour navmesh from zone geometry using Recast.

#include "collision_filter.h"
#include "zone_geometry.h"

#include <cstdint>
#include <filesystem>
#include <utility>
#include <vector>

struct dtNavMesh;
struct rcConfig;

namespace navmesh {

// Recast build configuration — LU defaults based on DarkflameServer agent profile.
struct BuildConfig {
    float cell_size       = 0.3f;   // Voxel grid XZ resolution
    float cell_height     = 0.2f;   // Voxel Y resolution
    float agent_height    = 2.0f;   // Minimum ceiling clearance
    float agent_radius    = 0.6f;   // Agent collision radius
    float agent_max_climb = 0.9f;   // Max step height
    float agent_max_slope = 45.0f;  // Max walkable slope (degrees)
    int tile_size         = 32;     // Tile width in cells
    float edge_max_len    = 12.0f;  // Max edge length (in cells)
    float edge_max_error  = 1.3f;   // Edge simplification error
    int region_min_size   = 8;      // Min region area (cells²)
    int region_merge_size = 20;     // Merge regions smaller than this
    float detail_sample_dist     = 6.0f;
    float detail_sample_max_error = 1.0f;
    int max_verts_per_poly = 6;

    // Tile grid origin (x, z). When unset the grid starts at the geometry's
    // minimum corner; set it to a shipped .bin's origin to get the same grid.
    bool has_origin = false;
    float origin[3] = {0, 0, 0};

    // Far corner (x, z) of the tile grid. When unset the grid runs to the
    // geometry's far corner; config_like sets it to the shipped mesh's extent,
    // whose builders cut some zones (properties) down to their playable part.
    bool has_limit = false;
    float limit[3] = {0, 0, 0};

    // Only build these tiles (x, z on the grid), when not empty: config_like
    // takes the shipped mesh's tiles, which carry its hand cropping.
    std::vector<std::pair<int, int>> tile_mask;

    // Worker threads for tile builds (0 = hardware concurrency).
    int threads = 0;

    // Keep only the pieces of the mesh reachable from the geometry's seeds
    // (each seed snaps to the nearest polygon within seed_extent). Drops the
    // tops of walls and other surfaces nothing can get to.
    bool prune = false;
    float seed_extent[3] = {2.0f, 4.0f, 2.0f};

    // Crop the zone at its boundary walls: drop each island of the mesh that
    // runs out to the edge of the terrain and has nothing placed on it (no
    // seed: spawn point or object), i.e. the land outside the walls. Islands
    // inside the play area stay, placed objects or not.
    bool crop = true;

    // Mark walker areas instead of removing every carve: a carve that stops
    // only some walker classes (an enemy blocker that pets and players pass,
    // a pet blocker) keeps its area, with the classes it stops in the
    // polygons' area and flags (see kNavFlag*); one that stops all of them is
    // removed as before. Each class then queries with its own filter
    // (walker_filter_exclude). Off, the mesh stays usable with Detour's
    // default filter: every carve that stops players or enemies is removed,
    // and pet-only ones are not used.
    bool walker_areas = false;
};

// Polygon flags of a mesh built with walker_areas: every polygon has
// kNavFlagWalk; a polygon inside a partial carve also has a flag per class
// it stops. Its area is kNavAreaWalkable less the same class bits
// (WalkerBits), so 62 = players stopped, 61 = enemies, 59 = pets, and so on.
constexpr uint16_t kNavFlagWalk = 0x01;
constexpr uint16_t kNavFlagNoPlayer = 0x02;
constexpr uint16_t kNavFlagNoEnemy = 0x04;
constexpr uint16_t kNavFlagNoPet = 0x08;
constexpr uint8_t kNavAreaWalkable = 63;  // RC_WALKABLE_AREA
// Flag bits 0x10 and up, and area ids 1-55, are left free: DarkflameServer
// plans its own bits for doors, gates and unbuilt quickbuild surfaces in the
// same layout.

// The dtQueryFilter exclude flags for a walker class (WalkerBits, one bit):
// set them with setExcludeFlags on the class's filter.
inline uint16_t walker_filter_exclude(uint8_t walker_bit) { return static_cast<uint16_t>(walker_bit) << 1; }

// Parameters to reproduce a shipped DarkflameServer .bin: its cell size (from
// the tiles' quantization factor), tile size, grid origin and extent, the
// agent height/radius/climb most of its tiles were baked with, and its tile
// set as the tile mask (which carries its cropping, so crop is turned off).
BuildConfig config_like(const std::filesystem::path& shipped_bin, const BuildConfig& base = {});

// Build a tiled Detour navmesh from zone geometry.
// Objects with `geometry` are rasterized; objects with `carve` have the area
// under and inside them (each connected piece's convex hull, from its bottom
// minus the max climb to its top) removed before the walkable area is eroded
// by the agent radius, so agents keep that distance from them.
// Returns a fully built navmesh. Caller owns it (free with dtFreeNavMesh).
dtNavMesh* build_navmesh(const ZoneGeometry& geo, const BuildConfig& cfg);

// Get navmesh statistics
struct NavmeshStats {
    int total_tiles = 0;
    int total_polys = 0;
    int total_verts = 0;
    float coverage_area = 0; // approximate walkable area in m²
};

NavmeshStats get_navmesh_stats(const dtNavMesh* mesh);

} // namespace navmesh
