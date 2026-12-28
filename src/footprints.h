#pragma once
// footprints.h — Obstacle footprints of physics assets, for a server that
// cuts objects into a navmesh at run time (Detour TileCache obstacles)
// without reading HKX.
//
// Each physics asset's collision is fitted, in the HKX file's own space
// (before the object's placement), with up to three boxes turned about the
// vertical axis, or one upright cylinder when the outline is round. The shapes
// are in the terms dtTileCache takes:
//   box:      center (cx, cy, cz), half extents (hx, hy, hz), yaw — as
//             dtTileCache::addBoxObstacle(center, halfExtents, yRadians): the
//             box's own x axis points along (cos yaw, 0, -sin yaw), its z axis
//             along (sin yaw, 0, cos yaw) (a right-handed turn about +Y).
//   cylinder: bottom center (cx, cy, cz), radius, height — as
//             dtTileCache::addObstacle(pos, radius, height).
//
// The table, as SQLite:
//   meta(key TEXT PRIMARY KEY, value TEXT)
//   assets(asset TEXT PRIMARY KEY, triangles INTEGER, ymin REAL, ymax REAL,
//          outline_area REAL, shapes_area REAL)
//   shapes(asset TEXT, idx INTEGER, kind TEXT ('box' | 'cylinder'),
//          cx REAL, cy REAL, cz REAL, hx REAL, hy REAL, hz REAL, yaw REAL,
//          radius REAL, height REAL, PRIMARY KEY (asset, idx))
//   lots(lot INTEGER PRIMARY KEY, asset TEXT, component_type INTEGER,
//        collision_group INTEGER, pc_shape_type INTEGER, static INTEGER)
// `asset` is the physics asset name as the CDClient or a level's hkx_name
// gives it, lowercased, backslashes made '/', repeated '/' made one and leading '/'
// dropped (normalize_asset_name). LOTs whose HKX is not in the client (the
// client then makes a 2x2x2 box) or that use a primitive shape have no row.

#include "cdclient_db.h"
#include "zone_geometry.h"

#include <filesystem>
#include <string>
#include <vector>

namespace navmesh {

struct ObstacleShape {
    bool cylinder = false;
    float c[3] = {0, 0, 0};    // box: center; cylinder: bottom center
    float half[3] = {0, 0, 0}; // box half extents
    float yaw = 0;             // box turn about +Y, radians
    float radius = 0, height = 0; // cylinder
};

struct ObstacleFootprint {
    std::vector<ObstacleShape> shapes;
    float ymin = 0, ymax = 0;
    float outline_area = 0; // area of the collision's convex outline seen from above
    float shapes_area = 0;  // area the shapes cover (sum)
    // Every outline point of a part of the collision lies in that part's box by Detour's own box test
    // (dtMarkBoxArea) or in the cylinder.
    bool covered = true;
};

// Fit an asset's collision (in its own space) with up to `max_boxes` boxes or
// one cylinder. The result follows from the surface alone, not from how it is
// divided into triangles.
ObstacleFootprint fit_footprint(const ObjectGeo& geo, int max_boxes = 3);

// "Env\\Foo.HKX" -> "env/foo.hkx", "str//a.hkx" -> "str/a.hkx".
std::string normalize_asset_name(const std::string& name);

struct FootprintStats {
    int lots = 0, assets = 0, missing = 0, empty = 0, boxes = 0, cylinders = 0, uncovered = 0;
};

// Fit every physics asset of the CDClient's physics LOTs and write the table.
FootprintStats write_footprints(const CdClientDb& db, const std::filesystem::path& out_sqlite);

} // namespace navmesh
