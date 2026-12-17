#pragma once
// zone_geometry.h — Collect all geometry for a zone into a merged triangle mesh.
//
// Pipeline: LUZ → LVL scenes → per-object CDClient lookup → HKX (preferred) / NIF fallback.
// Also loads terrain heightmap from the .raw file referenced by the LUZ.
// Tracks per-object geometry for selection/deletion in the editor.

#include "cdclient_db.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace navmesh {

struct NavVertex {
    float x, y, z;
};

struct NavTriangle {
    int a, b, c;
};

// Per-object geometry chunk — tracks which triangles belong to which object.
struct ObjectGeo {
    uint32_t lot = 0;
    uint64_t object_id = 0;  // LVL object id (0 for terrain); the key edits use
    float pos_x = 0, pos_y = 0, pos_z = 0;
    float scale = 1.0f;
    std::string source;      // "terrain", "hkx", "nif", "primitive"
    std::string asset_path;  // filename of asset loaded (empty for terrain/primitive)
    std::string label;       // display label (e.g. "LOT 1234 — HKX")

    // Geometry owned by this object (self-contained, world space)
    std::vector<NavVertex> vertices;
    std::vector<NavTriangle> triangles;

    // How the build uses it: rasterized as walkable/blocking geometry, and/or
    // carved out of the navmesh (nothing the server walks may go there).
    bool geometry = true;
    bool carve = false;
    std::string carve_reason;   // "navmesh_carver" or "carver_only"

    // What the rules above decided, before any edit (see zone_edits.h).
    bool auto_geometry = true;
    bool auto_carve = false;

    // The ZoneGeometry::placed entry this object comes from (-1: terrain).
    int placed = -1;
};

// A scene of the zone: one LVL file listed in the LUZ.
struct SceneInfo {
    uint32_t id = 0;             // LUZ scene id
    uint32_t layer = 0;          // LUZ layer: 0 general, 1 audio
    std::string name;            // LUZ scene name
    std::string file;            // LVL file, relative to the LUZ
    int objects = 0;             // objects placed in it
    bool missing = false;        // the file is not there
};

// A LUZ spawner path: makes its LOT at each waypoint when active on load.
struct SpawnerPathInfo {
    std::string name;
    uint32_t lot = 0;
    bool active_on_load = false;
    int waypoints = 0;
};

// What the build did with a placed object.
enum class PlacedOutcome {
    Geometry,        // rasterized (walkable or blocking)
    Carve,           // cut out of the navmesh
    Both,            // both
    NoShape,         // no physics shape that reaches the navmesh (flags, component, NO_PHYSICS...)
    NoFile,          // the collision file is missing or empty
    Runtime,         // changes at run time: smashable or moving platform, applied by the server
    NotLoaded,       // the server never has it: player, zone control, client only, feature off
};
const char* outcome_name(PlacedOutcome o);

// Every object the zone places, used by the build or not, with where it comes
// from in the zone's files and why the build took it or left it out.
struct PlacedObject {
    uint32_t lot = 0;
    uint64_t object_id = 0;
    std::string name;            // CDClient Objects.name
    std::string type;            // CDClient Objects.type
    int scene = -1;              // index into ZoneGeometry::scenes, or -1
    int path = -1;               // index into ZoneGeometry::paths, or -1
    int waypoint = -1;           // waypoint index on that path
    uint32_t spawner_lot = 0;    // 176 when a spawner in the scene made it (lot is its spawntemplate)
    uint32_t node_type = 0;      // LVL node type (LvlNodeType)
    float pos[3] = {0, 0, 0};
    float rot[4] = {0, 0, 0, 1}; // quaternion x, y, z, w
    float scale = 1.0f;

    // Physics as the client sets it up.
    int physics_component = 0;   // 3 SimplePhysics, 40 PhantomPhysics, 20 RigidBodyPhantom, 1 Controllable, 0 none
    std::string physics_asset;   // hkx_name from the level, else PhysicsComponent.physics_asset
    std::string primitive;       // "box", "cylinder", "sphere" for a primitive shape, else empty
    bool add_to_navmesh = true, navmesh_carver = false, carver_only = false;
    bool create_physics = true, marked_as_phantom = false;
    bool destroyable = false, moving_platform = false;

    PlacedOutcome outcome = PlacedOutcome::NoShape;
    std::string reason;          // why, in words

    // The object's config (LDF) as key, value text.
    std::vector<std::pair<std::string, std::string>> config;
};

struct ZoneGeometry {
    // Per-object geometry (terrain is objects[0] if present)
    std::vector<ObjectGeo> objects;

    // How the zone's files are laid out: the LUZ, its terrain, its scenes and
    // spawner paths, and every object they place (see PlacedObject).
    uint32_t zone_id = 0;
    std::string zone_file;       // LUZ, relative to res/maps
    std::string terrain_file;    // RAW, relative to the LUZ
    std::vector<SceneInfo> scenes;
    std::vector<SpawnerPathInfo> paths;
    std::vector<PlacedObject> placed;

    // Stats
    int terrain_tris = 0;
    int hkx_tris = 0;
    int nif_tris = 0;
    int prim_tris = 0;
    int total_objects = 0;
    int objects_with_geo = 0;
    int carvers = 0;

    // Points the navmesh must reach: the zone's spawn point and every placed
    // object that is not itself geometry (spawners, NPCs, interactables...).
    // A build that prunes keeps only pieces of the mesh under one of these.
    std::vector<NavVertex> seeds;

    // Merge geometry objects into flat vertex/triangle arrays for Recast.
    // Call this after loading or after deleting objects.
    void merge(std::vector<NavVertex>& out_verts,
               std::vector<NavTriangle>& out_tris,
               float* bmin, float* bmax) const;
};

// Load all geometry for a zone using the full pipeline:
// LUZ → terrain + LVL scenes → CDClient LOT resolution → HKX / NIF loading.
ZoneGeometry load_zone_geometry(const CdClientDb& cdclient, uint32_t zone_id);

// The zone's .luz from ZoneTable.zoneName (folder case ignored); empty if missing.
std::filesystem::path find_zone_file(const CdClientDb& cdclient, uint32_t zone_id);

// Load just terrain heightmap triangles from a .raw file.
// Returns an ObjectGeo for the terrain.
ObjectGeo load_terrain(const std::filesystem::path& raw_path);

// An object's placement from its LVL entry: world = T * R * S.
struct Placement {
    float pos[3] = {0, 0, 0};
    float rot[4] = {0, 0, 0, 1};   // quaternion x, y, z, w
    float scale = 1.0f;
};

// Load HKX collision shapes from a single .hkx file, placed in the world.
ObjectGeo load_hkx_collision(const std::filesystem::path& hkx_path, const Placement& at = {});

// The HKX file for a physics asset name (PhysicsComponent.physics_asset or a
// level's hkx_name): under res/physics/, else under res/, case ignored. Empty
// if missing, NO_PHYSICS or blank.
std::filesystem::path find_physics_file(const std::filesystem::path& client_root, const std::string& name);

// Load NIF mesh geometry from a single .nif file, placed in the world.
ObjectGeo load_nif_mesh(const std::filesystem::path& nif_path, const Placement& at = {});

} // namespace navmesh
