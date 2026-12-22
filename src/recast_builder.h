#pragma once
// recast_builder.h — Build a tiled Detour navmesh from zone geometry using Recast.

#include "zone_geometry.h"

#include <cstdint>
#include <filesystem>
#include <stdexcept>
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
    float edge_max_len    = 12.0f;  // Max edge length (world units; 0 = no limit)
    float edge_max_error  = 1.3f;   // Edge simplification error (cells)
    int region_min_size   = 8;      // Min region side (cells); area = this squared
    int region_merge_size = 20;     // Merge regions smaller than this side (cells), squared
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

    // The geometry is a finished navmesh's surface, not the world: all of it is
    // walkable and nothing around it blocks (see hkt_navmesh.h).
    bool surface_only = false;
};

// Parameters to reproduce a shipped DarkflameServer .bin: its cell size (from
// the tiles' quantization factor), tile size, grid origin and extent, the
// agent height/radius/climb most of its tiles were baked with, and its tile
// set as the tile mask (which carries its cropping, so crop is turned off).
BuildConfig config_like(const std::filesystem::path& shipped_bin, const BuildConfig& base = {});

// Thrown when tiles and polygons need more bits than 32-bit polygon refs have; larger
// tiles need fewer.
struct TooManyTiles : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Build a tiled Detour navmesh from zone geometry.
// Objects with `geometry` are rasterized; objects with `carve` have the area
// under and inside them (each connected piece's convex hull, from its bottom
// minus the max climb to its top) removed before the walkable area is eroded
// by the agent radius, so agents keep that distance from them.
// Returns a fully built navmesh. Caller owns it (free with dtFreeNavMesh).
dtNavMesh* build_navmesh(const ZoneGeometry& geo, const BuildConfig& cfg);

// Build the zone as a Detour TileCache: per tile, the walkable area (the same
// rasterizing, carving and erosion as build_navmesh) split into height layers,
// each a compressed dtTileCacheLayer, so a server can add and remove
// obstacles at run time. The tile grid and tile mask follow cfg as in
// build_navmesh; cropping and pruning are not applied (with a tile mask, as
// --like gives, there is none to apply). Writes the file (see tilecache_io.h).
struct TileCacheInfo {
    int tiles = 0;              // tile columns with at least one layer
    int layers = 0;             // layers written
    int max_layers_per_tile = 0;
    int max_polys_per_layer = 0; // once built into the navmesh
    size_t bytes = 0;           // compressed layer bytes
    int max_obstacles = 0;
};
TileCacheInfo build_tilecache(const ZoneGeometry& geo, const BuildConfig& cfg, int max_obstacles,
                              const std::filesystem::path& out_path);

// Get navmesh statistics
struct NavmeshStats {
    int total_tiles = 0;
    int total_polys = 0;
    int total_verts = 0;
    float coverage_area = 0; // approximate walkable area in m²
};

NavmeshStats get_navmesh_stats(const dtNavMesh* mesh);

} // namespace navmesh
