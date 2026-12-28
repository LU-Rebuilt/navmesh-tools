#include "zone_geometry.h"
#include "common/primitives/primitives.h"

#include "netdevil/zone/luz/luz_reader.h"
#include "netdevil/zone/lvl/lvl_reader.h"
#include "netdevil/zone/terrain/terrain_reader.h"
#include "havok/reader/hkx_reader.h"
#include "havok/converters/hkx_geometry.h"
#include "gamebryo/nif/nif_reader.h"
#include "gamebryo/nif/nif_geometry.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <iostream>
#include <unordered_map>
#include <unordered_set>

namespace navmesh {

// ---------------------------------------------------------------------------
// ZoneGeometry::merge — flatten per-object geometry for Recast
// ---------------------------------------------------------------------------

void ZoneGeometry::merge(std::vector<NavVertex>& out_verts,
                          std::vector<NavTriangle>& out_tris,
                          float* bmin, float* bmax) const {
    out_verts.clear();
    out_tris.clear();
    bmin[0] = bmin[1] = bmin[2] = 1e30f;
    bmax[0] = bmax[1] = bmax[2] = -1e30f;

    for (const auto& obj : objects) {
        if (!obj.geometry) continue;
        int base = static_cast<int>(out_verts.size());
        for (const auto& v : obj.vertices) {
            out_verts.push_back(v);
            bmin[0] = std::min(bmin[0], v.x); bmin[1] = std::min(bmin[1], v.y); bmin[2] = std::min(bmin[2], v.z);
            bmax[0] = std::max(bmax[0], v.x); bmax[1] = std::max(bmax[1], v.y); bmax[2] = std::max(bmax[2], v.z);
        }
        for (const auto& tri : obj.triangles) {
            out_tris.push_back({tri.a + base, tri.b + base, tri.c + base});
        }
    }
}

// ---------------------------------------------------------------------------
// ObjectGeo helpers
// ---------------------------------------------------------------------------

static int obj_add_vertex(ObjectGeo& obj, float x, float y, float z) {
    int idx = static_cast<int>(obj.vertices.size());
    obj.vertices.push_back({x, y, z});
    return idx;
}

static void obj_add_triangle(ObjectGeo& obj, int a, int b, int c) {
    obj.triangles.push_back({a, b, c});
}

// Move geometry built around the origin to its placement: scale, rotate by the
// quaternion, then translate.
static void place(ObjectGeo& obj, const Placement& at) {
    const float x = at.rot[0], y = at.rot[1], z = at.rot[2], w = at.rot[3];
    const float r[3][3] = {
        {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
        {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
        {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)},
    };
    for (auto& v : obj.vertices) {
        const float p[3] = {v.x * at.scale, v.y * at.scale, v.z * at.scale};
        v.x = r[0][0] * p[0] + r[0][1] * p[1] + r[0][2] * p[2] + at.pos[0];
        v.y = r[1][0] * p[0] + r[1][1] * p[1] + r[1][2] * p[2] + at.pos[1];
        v.z = r[2][0] * p[0] + r[2][1] * p[1] + r[2][2] * p[2] + at.pos[2];
    }
    obj.pos_x = at.pos[0]; obj.pos_y = at.pos[1]; obj.pos_z = at.pos[2];
    obj.scale = at.scale;
}

// ---------------------------------------------------------------------------
// Terrain loading
// ---------------------------------------------------------------------------

ObjectGeo load_terrain(const std::filesystem::path& raw_path) {
    ObjectGeo obj;
    obj.source = "terrain";
    obj.label = "Terrain";
    obj.asset_path = raw_path.filename().string();

    std::ifstream f(raw_path, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("Cannot open terrain: " + raw_path.string());
    auto sz = f.tellg(); f.seekg(0);
    std::vector<uint8_t> data(static_cast<size_t>(sz));
    f.read(reinterpret_cast<char*>(data.data()), sz);

    auto terrain = lu::assets::terrain_parse(data);
    auto mesh = lu::assets::terrain_generate_mesh(terrain);

    // Convert to ObjectGeo
    for (size_t i = 0; i + 2 < mesh.vertices.size(); i += 3)
        obj_add_vertex(obj, mesh.vertices[i], mesh.vertices[i+1], mesh.vertices[i+2]);
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
        obj_add_triangle(obj, mesh.indices[i], mesh.indices[i+1], mesh.indices[i+2]);

    // Recast takes a triangle as walkable when cross(b - a, c - a) points up.
    // Flip the heightmap's triangles if most of them face the other way.
    double up = 0;
    for (const auto& t : obj.triangles) {
        const auto &a = obj.vertices[t.a], &b = obj.vertices[t.b], &c = obj.vertices[t.c];
        up += double(b.z - a.z) * (c.x - a.x) - double(b.x - a.x) * (c.z - a.z);
    }
    if (up < 0)
        for (auto& t : obj.triangles) std::swap(t.b, t.c);

    std::cerr << "  Terrain: " << obj.triangles.size() << " triangles from "
              << terrain.chunks.size() << " chunks\n";
    return obj;
}

// ---------------------------------------------------------------------------
// HKX collision loading — delegates to shared Hkx::extractCollision()
// ---------------------------------------------------------------------------

ObjectGeo load_hkx_collision(const std::filesystem::path& hkx_path, const Placement& at) {
    ObjectGeo obj;
    obj.source = "hkx";
    obj.asset_path = hkx_path.filename().string();

    std::ifstream f(hkx_path, std::ios::binary | std::ios::ate);
    if (!f) return obj;
    auto sz = f.tellg(); f.seekg(0);
    std::vector<uint8_t> data(static_cast<size_t>(sz));
    f.read(reinterpret_cast<char*>(data.data()), sz);

    try {
        Hkx::HkxFile hkx;
        auto result = hkx.Parse(data.data(), data.size());
        // The shapes around the file's own origin, already scaled: the convex radius they
        // collide with does not grow with the object. The rest of the placement is applied below.
        auto collision = Hkx::extractCollision(result, Hkx::Transform{}, at.scale);
        for (size_t i = 0; i + 2 < collision.vertices.size(); i += 3)
            obj_add_vertex(obj, collision.vertices[i], collision.vertices[i+1], collision.vertices[i+2]);
        for (size_t i = 0; i + 2 < collision.indices.size(); i += 3)
            obj_add_triangle(obj, collision.indices[i], collision.indices[i+1], collision.indices[i+2]);
    } catch (const std::exception& e) {
        std::cerr << "  Warning: HKX parse error " << hkx_path.filename() << ": " << e.what() << "\n";
    }
    Placement unscaled = at;
    unscaled.scale = 1;
    place(obj, unscaled);
    obj.scale = at.scale;
    return obj;
}

// ---------------------------------------------------------------------------
// NIF mesh loading
// ---------------------------------------------------------------------------

ObjectGeo load_nif_mesh(const std::filesystem::path& nif_path, const Placement& at) {
    ObjectGeo obj;
    obj.source = "nif";
    obj.asset_path = nif_path.filename().string();

    std::ifstream f(nif_path, std::ios::binary | std::ios::ate);
    if (!f) return obj;
    auto sz = f.tellg(); f.seekg(0);
    std::vector<uint8_t> data(static_cast<size_t>(sz));
    f.read(reinterpret_cast<char*>(data.data()), sz);

    try {
        auto nif = lu::assets::nif_parse(data);
        auto extraction = lu::assets::extractNifGeometry(nif);
        for (auto& em : extraction.meshes) {
            // One solid model, not every LOD level on top of it.
            if (em.lod_level > 0 || em.lod_never_drawn) continue;
            int base = static_cast<int>(obj.vertices.size());
            for (size_t i = 0; i + 2 < em.vertices.size(); i += 3)
                obj_add_vertex(obj, em.vertices[i], em.vertices[i+1], em.vertices[i+2]);
            for (size_t i = 0; i + 2 < em.indices.size(); i += 3)
                obj_add_triangle(obj, base + em.indices[i], base + em.indices[i+1], base + em.indices[i+2]);
        }
    } catch (const std::exception& e) {
        std::cerr << "  Warning: NIF parse error " << nif_path.filename() << ": " << e.what() << "\n";
    }
    place(obj, at);
    return obj;
}

// ---------------------------------------------------------------------------
// LDF settings
// ---------------------------------------------------------------------------

// The level settings the client's physics components read that decide what
// an object adds to the navmesh (see the rules in load_zone_geometry).
struct ObjectLdfSettings {
    bool create_physics = true;    // create_physics: 0 = no physics at all
    // Level-editor flag, set (7:1) on ~95% of placed objects; 0 keeps an
    // object's collision out of the navmesh.
    bool add_to_navmesh = true;
    bool navmesh_carver = false;   // carve it out of the navmesh
    bool carver_only = false;      // carve only
    // primitiveModelType and primitiveModelValueX/Y/Z: a primitive shape in
    // place of the HKX (PrimitiveModelType::LoadFromConfig 0x00f80de0).
    bool has_primitive = false;
    int32_t primitive_type = 0;
    float primitive_x = 0, primitive_y = 0, primitive_z = 0;
    bool has_shape_type = false;   // shapeType: replaces PhysicsComponent.pcShapeType
    int32_t shape_type = 0;
    bool physics_user_gen = false; // physicsUserGen: the HKX of a user-built model
    std::string hkx_name;          // hkx_name: replaces PhysicsComponent.physics_asset
    // markedAsPhantom: ObjectLoader2::CreateSimplePhysicsComponent (0x0104df26)
    // makes a PhantomPhysics component in place of the SimplePhysics one.
    bool marked_as_phantom = false;
    // CreateNULLPhysics: the same function sets hkx_name to NO_PHYSICS.
    bool create_null_physics = false;
    // loadOnClientOnly: an object for the client alone (LWOGameObject::
    // LoadConfigData 0x00f86faa); the server, which answers path requests,
    // never loads it.
    bool load_on_client_only = false;
    // SmashableDoesNotCutNavmesh (LWODestroyableComponent::LoadConfigData
    // 0x00c44cb0): a smashable that leaves the navmesh alone.
    bool smashable_does_not_cut = false;
    // spawntemplate: the LOT a spawner (LOT 176) makes at its own place.
    uint32_t spawn_template = 0;
    // Feature gating (LWOResMgr2Interface::PassesFeatureGating 0x01038f20).
    std::string gating_on, gating_off, gating_events;
    bool has_gating_events = false, gating_events_on = false;
    bool has_gating_legacy = false;
    int32_t gating_major_release = -1;
};

// A config flag is set when its value parses as a non-zero integer (or reads
// "true"), as LwoNameValue::GetBool does.
static bool ldf_true(const std::string& v) {
    return v == "true" || std::atoi(v.c_str()) != 0;
}

static void apply_ldf_setting(ObjectLdfSettings& s, const std::string& k, const std::string& v) {
        if (k == "create_physics") s.create_physics = ldf_true(v);
        else if (k == "add_to_navmesh") s.add_to_navmesh = ldf_true(v);
        else if (k == "navmesh_carver") s.navmesh_carver = ldf_true(v);
        else if (k == "carver_only") s.carver_only = ldf_true(v);
        else if (k == "primitiveModelType") { s.has_primitive = true; s.primitive_type = std::atoi(v.c_str()); }
        else if (k == "primitiveModelValueX") s.primitive_x = static_cast<float>(std::atof(v.c_str()));
        else if (k == "primitiveModelValueY") s.primitive_y = static_cast<float>(std::atof(v.c_str()));
        else if (k == "primitiveModelValueZ") s.primitive_z = static_cast<float>(std::atof(v.c_str()));
        else if (k == "shapeType") { s.has_shape_type = true; s.shape_type = std::atoi(v.c_str()); }
        else if (k == "physicsUserGen") s.physics_user_gen = ldf_true(v);
        else if (k == "hkx_name") s.hkx_name = v;
        else if (k == "markedAsPhantom") s.marked_as_phantom = ldf_true(v);
        else if (k == "CreateNULLPhysics") s.create_null_physics = ldf_true(v);
        else if (k == "loadOnClientOnly") s.load_on_client_only = ldf_true(v);
        else if (k == "SmashableDoesNotCutNavmesh") s.smashable_does_not_cut = ldf_true(v);
        else if (k == "spawntemplate") s.spawn_template = static_cast<uint32_t>(std::atoi(v.c_str()));
        else if (k == "gatingOnFeature") s.gating_on = v;
        else if (k == "gatingOffFeature") s.gating_off = v;
        else if (k == "gatingEvents") { s.gating_events = v; s.has_gating_events = true; }
        else if (k == "gatingEventsOn") s.gating_events_on = ldf_true(v);
        else if (k == "gatingMajorReleaseID") { s.has_gating_legacy = true; s.gating_major_release = std::atoi(v.c_str()); }
        else if (k == "gatingValidInternal" || k == "gatingGameReleaseID" || k == "gatingHolidayEventID")
            s.has_gating_legacy = true;
}

// An LVL object's settings.
static ObjectLdfSettings parse_ldf_settings(const lu::assets::LvlObject& obj) {
    ObjectLdfSettings s;
    for (const auto& entry : obj.config) apply_ldf_setting(s, entry.key, entry.raw_value);
    return s;
}

// A LUZ spawner waypoint's settings (key, value pairs).
static ObjectLdfSettings parse_ldf_settings(const lu::assets::LdfConfig& config) {
    ObjectLdfSettings s;
    for (const auto& [k, v] : config) apply_ldf_setting(s, k, v);
    return s;
}

// The physics shape of a primitive, as the client builds it. The LDF type maps
// to a shape (PrimitiveModelType 0x00f55ed0): 1 box, 2 (cone) and 3
// cylinder, anything else a sphere. LWOSimplePhysComponent::CreatePhysics
// (0x00cb1d10) then makes: a box of X x Y x Z (times the scale), rotated with
// the object and raised by half its height (PrimitiveModelType::AdjustPosition
// 0x00f55e00), so it stands on its position; an upright cylinder of radius X
// from the position up Y; a sphere of radius X, unrotated, raised by its
// radius.
static ObjectGeo make_primitive(uint32_t lot, const ObjectLdfSettings& ldf, const Placement& at) {
    ObjectGeo obj;
    obj.lot = lot;
    obj.source = "primitive";
    const float sx = ldf.primitive_x, sy = ldf.primitive_y, sz = ldf.primitive_z;
    lu::assets::PrimitiveMesh pm;
    Placement where = at;
    if (ldf.primitive_type == 1) {
        obj.label = "LOT " + std::to_string(lot) + " — box primitive";
        pm = lu::assets::generate_box(0, 0, 0, sx * 0.5f, sy * 0.5f, sz * 0.5f);
        where.pos[1] += sy * at.scale * 0.5f;
    } else if (ldf.primitive_type == 2 || ldf.primitive_type == 3) {
        obj.label = "LOT " + std::to_string(lot) + " — cylinder primitive";
        const float a[3] = {0, 0, 0}, b[3] = {0, sy, 0};
        pm = lu::assets::generate_cylinder(a, b, sx);
    } else {
        obj.label = "LOT " + std::to_string(lot) + " — sphere primitive";
        pm = lu::assets::generate_sphere(0, 0, 0, sx);
        where.rot[0] = where.rot[1] = where.rot[2] = 0;
        where.rot[3] = 1;
        where.pos[1] += sx * at.scale;
    }
    if (sx <= 0) return obj;
    for (size_t i = 0; i + 2 < pm.vertices.size(); i += 3)
        obj_add_vertex(obj, pm.vertices[i], pm.vertices[i + 1], pm.vertices[i + 2]);
    for (size_t i = 0; i + 2 < pm.indices.size(); i += 3)
        obj_add_triangle(obj, static_cast<int>(pm.indices[i]), static_cast<int>(pm.indices[i + 1]),
                         static_cast<int>(pm.indices[i + 2]));
    place(obj, where);
    return obj;
}

// The game version the navmesh is built for: a feature is on when its
// FeatureGating version is at or below it.
constexpr FeatureVersion kGameVersion{1, 10, 64};

constexpr uint32_t kPlayerLot = 1;    // never queued (SceneLoader::ReadLvlObjectData 0x0103ba20)
constexpr uint32_t kSpawnerLot = 176; // spawner: makes spawntemplate at its place

// Whether an object's gating keys let it load, as
// LWOResMgr2Interface::PassesFeatureGating (0x01038f20) decides. No server
// events are running, so a gatingEvents list matches nothing.
static bool passes_feature_gating(const ObjectLdfSettings& s,
                                  const std::unordered_map<std::string, FeatureVersion>& features) {
    std::string on = s.gating_on;
    const std::string& off = s.gating_off;
    // Old level files: gatingMajorReleaseID 3 without events means "test".
    if (s.has_gating_legacy && s.gating_major_release == 3 && !s.has_gating_events) on = "test";
    auto version = [&](const std::string& name) -> const FeatureVersion* {
        auto it = features.find(name);
        return it == features.end() ? nullptr : &it->second;
    };
    auto enabled = [&](const std::string& name) {
        const FeatureVersion* v = version(name);
        return v && *v <= kGameVersion;
    };
    bool pass = true;
    if (!on.empty() && !off.empty()) {
        const FeatureVersion *von = version(on), *voff = version(off);
        if (!von || !voff || *von == *voff) pass = false;
        else if (*von < *voff) pass = enabled(on) && !enabled(off); // came, then went
        else pass = enabled(on);                                    // went, then came back
    } else if (!off.empty()) {
        pass = !enabled(off);
    } else if (!on.empty()) {
        pass = enabled(on);
    }
    if (!pass) return false;
    return s.gating_events.empty() || !s.gating_events_on;
}

// ---------------------------------------------------------------------------
// Normalize asset path / find asset file
// ---------------------------------------------------------------------------

static std::string normalize_asset_path(const std::string& path) {
    std::string result = path;
    for (auto& c : result) { if (c == '\\') c = '/'; }
    while (!result.empty() && result[0] == '/') result.erase(result.begin());
    return result;
}

// A path under `base`, matching each component without regard to case
// (ZoneTable names use mixed case; client folders are lowercase).
static std::filesystem::path resolve_nocase(const std::filesystem::path& base, const std::string& rel) {
    namespace fs = std::filesystem;
    auto lower = [](std::string x) {
        for (auto& c : x) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return x;
    };
    fs::path cur = base;
    std::string part;
    std::string norm = rel;
    for (auto& c : norm) if (c == '\\') c = '/';
    std::stringstream ss(norm);
    while (std::getline(ss, part, '/')) {
        if (part.empty()) continue;
        if (fs::exists(cur / part)) { cur /= part; continue; }
        bool found = false;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(cur, ec)) {
            if (lower(e.path().filename().string()) == lower(part)) { cur = e.path(); found = true; break; }
        }
        if (!found) return {};
    }
    return cur;
}

static std::filesystem::path find_asset_file(
    const std::filesystem::path& client_root, const std::string& raw_asset_path) {
    namespace fs = std::filesystem;
    if (raw_asset_path.empty()) return {};
    std::string asset_path = normalize_asset_path(raw_asset_path);

    fs::path direct = client_root / "res" / asset_path;
    if (fs::exists(direct)) return direct;

    if (asset_path.size() > 4 &&
        (asset_path.substr(0, 4) == "res/" || asset_path.substr(0, 4) == "res\\")) {
        fs::path stripped = client_root / asset_path;
        if (fs::exists(stripped)) return stripped;
    }

    fs::path parent = direct.parent_path();
    std::string target_lower = direct.filename().string();
    for (auto& c : target_lower) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (fs::exists(parent) && fs::is_directory(parent)) {
        for (const auto& entry : fs::directory_iterator(parent)) {
            std::string name = entry.path().filename().string();
            for (auto& c : name) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            if (name == target_lower) return entry.path();
        }
    }
    // Folders may differ in case too (env\R_Racing\... is env/r_racing/... on disk).
    fs::path nocase = resolve_nocase(client_root / "res", asset_path);
    if (!nocase.empty() && fs::is_regular_file(nocase)) return nocase;
    return {};
}

std::filesystem::path find_physics_file(const std::filesystem::path& client_root, const std::string& name) {
    if (name.empty() || name == "NO_PHYSICS" || name == ".hkx") return {};
    std::filesystem::path hkx_file = find_asset_file(client_root, "physics/" + name);
    if (hkx_file.empty()) hkx_file = find_asset_file(client_root, name);
    return hkx_file;
}

// ---------------------------------------------------------------------------
// Zone loading — full pipeline
// ---------------------------------------------------------------------------

const char* outcome_name(PlacedOutcome o) {
    switch (o) {
        case PlacedOutcome::Geometry: return "geometry";
        case PlacedOutcome::Carve: return "carve";
        case PlacedOutcome::Both: return "both";
        case PlacedOutcome::NoShape: return "no navmesh shape";
        case PlacedOutcome::NoFile: return "missing collision";
        case PlacedOutcome::Runtime: return "runtime";
        case PlacedOutcome::NotLoaded: return "not on the server";
    }
    return "?";
}

std::filesystem::path find_zone_file(const CdClientDb& cdclient, uint32_t zone_id) {
    for (const auto& z : cdclient.get_zones())
        if (z.zone_id == zone_id) {
            auto p = resolve_nocase(cdclient.client_root() / "res" / "maps", z.zone_name);
            return !p.empty() && std::filesystem::is_regular_file(p) ? p : std::filesystem::path{};
        }
    return {};
}

ZoneGeometry load_zone_geometry(const CdClientDb& cdclient, uint32_t zone_id) {
    namespace fs = std::filesystem;
    ZoneGeometry geo;

    fs::path client_root = cdclient.client_root();
    fs::path maps_dir = client_root / "res" / "maps";

    // Find the LUZ file
    fs::path luz_path;
    lu::assets::LuzFile luz;
    // The zone's map file from ZoneTable; failing that, any .luz with this world id.
    if (fs::path p = find_zone_file(cdclient, zone_id); !p.empty()) {
        std::ifstream f(p, std::ios::binary | std::ios::ate);
        auto sz = f.tellg(); f.seekg(0);
        std::vector<uint8_t> data(static_cast<size_t>(sz));
        f.read(reinterpret_cast<char*>(data.data()), sz);
        luz = lu::assets::luz_parse(data);
        luz_path = p;
        std::cerr << "Found zone " << zone_id << ": " << luz_path << "\n";
    }
    if (luz_path.empty())
    for (const auto& entry : fs::recursive_directory_iterator(maps_dir)) {
        if (!entry.is_regular_file()) continue;
        auto ext = entry.path().extension().string();
        for (auto& c : ext) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        if (ext != ".luz") continue;

        std::ifstream f(entry.path(), std::ios::binary | std::ios::ate);
        auto sz = f.tellg(); f.seekg(0);
        std::vector<uint8_t> data(static_cast<size_t>(sz));
        f.read(reinterpret_cast<char*>(data.data()), sz);

        try {
            auto parsed = lu::assets::luz_parse(data);
            if (parsed.world_id == zone_id) {
                luz_path = entry.path();
                luz = std::move(parsed);
                std::cerr << "Found zone " << zone_id << ": " << luz_path << "\n";
                break;
            }
        } catch (...) { continue; }
    }
    if (luz_path.empty())
        throw std::runtime_error("Zone " + std::to_string(zone_id) + " not found in " + maps_dir.string());
    geo.zone_id = zone_id;
    geo.zone_file = luz_path.lexically_relative(maps_dir).generic_string();
    geo.terrain_file = luz.raw_path;

    // Load terrain as the first object
    if (!luz.raw_path.empty()) {
        fs::path raw_full = luz_path.parent_path() / luz.raw_path;
        if (fs::exists(raw_full)) {
            auto terrain_obj = load_terrain(raw_full);
            geo.terrain_tris = static_cast<int>(terrain_obj.triangles.size());
            geo.objects.push_back(std::move(terrain_obj));
        } else {
            std::cerr << "  Warning: terrain not found: " << raw_full << "\n";
        }
    }

    geo.seeds.push_back({luz.spawn_position.x, luz.spawn_position.y, luz.spawn_position.z});

    // Collect objects from LVL scenes
    struct ObjInst {
        uint32_t lot;
        uint64_t object_id = 0;
        Placement at;
        ObjectLdfSettings ldf;
        int scene = -1, path = -1, waypoint = -1;
        uint32_t spawner_lot = 0, node_type = 0;
        std::vector<std::pair<std::string, std::string>> config;
    };
    std::vector<ObjInst> instances;
    std::unordered_set<uint32_t> unique_lots;

    for (const auto& scene : luz.scenes) {
        if (scene.filename.empty()) continue;
        const int scene_idx = static_cast<int>(geo.scenes.size());
        geo.scenes.push_back(SceneInfo{scene.id, scene.type, scene.name, scene.filename});
        fs::path lvl_path = luz_path.parent_path() / scene.filename;
        if (!fs::exists(lvl_path)) {
            std::cerr << "  Warning: scene not found: " << lvl_path << "\n";
            geo.scenes.back().missing = true;
            continue;
        }

        std::ifstream f(lvl_path, std::ios::binary | std::ios::ate);
        auto sz = f.tellg(); f.seekg(0);
        std::vector<uint8_t> data(static_cast<size_t>(sz));
        f.read(reinterpret_cast<char*>(data.data()), sz);

        try {
            auto lvl = lu::assets::lvl_parse(data);
            std::cerr << "  Scene '" << scene.name << "': " << lvl.objects.size() << " objects\n";

            geo.scenes[scene_idx].objects = static_cast<int>(lvl.objects.size());
            for (const auto& obj : lvl.objects) {
                geo.total_objects++;
                ObjInst inst;
                inst.lot = obj.lot;
                inst.scene = scene_idx;
                inst.node_type = static_cast<uint32_t>(obj.node_type);
                for (const auto& e : obj.config)
                    inst.config.emplace_back(e.key, e.type_id >= 0 && e.type_id != 255
                                                        ? std::to_string(e.type_id) + ":" + e.raw_value
                                                        : e.raw_value);
                inst.object_id = obj.object_id;
                inst.at.pos[0] = obj.position.x; inst.at.pos[1] = obj.position.y; inst.at.pos[2] = obj.position.z;
                inst.at.rot[0] = obj.rotation.x; inst.at.rot[1] = obj.rotation.y;
                inst.at.rot[2] = obj.rotation.z; inst.at.rot[3] = obj.rotation.w;
                inst.at.scale = obj.scale;
                inst.ldf = parse_ldf_settings(obj);
                // A spawner makes its template at its own place, with its own
                // settings.
                if (obj.lot == kSpawnerLot && inst.ldf.spawn_template) {
                    inst.lot = inst.ldf.spawn_template;
                    inst.spawner_lot = kSpawnerLot;
                }
                unique_lots.insert(inst.lot);
                instances.push_back(std::move(inst));
            }
        } catch (const std::exception& e) {
            std::cerr << "  Warning: LVL parse error " << scene.filename << ": " << e.what() << "\n";
        }
    }

    // Spawner paths in the LUZ: a spawner that is active on load makes its LOT
    // at each waypoint, with that waypoint's settings.
    for (const auto& path : luz.paths) {
        if (path.path_type != lu::assets::LuzPathType::Spawner) continue;
        const int path_idx = static_cast<int>(geo.paths.size());
        geo.paths.push_back(SpawnerPathInfo{path.name, path.spawner.spawned_lot, path.spawner.activate_on_load != 0,
                                            static_cast<int>(path.waypoints.size())});
        if (!path.spawner.activate_on_load || !path.spawner.spawned_lot) continue;
        int wp_idx = 0;
        for (const auto& wp : path.waypoints) {
            geo.total_objects++;
            ObjInst inst;
            inst.lot = path.spawner.spawned_lot;
            inst.path = path_idx;
            inst.waypoint = wp_idx++;
            inst.config = wp.config;
            inst.at.pos[0] = wp.position.x; inst.at.pos[1] = wp.position.y; inst.at.pos[2] = wp.position.z;
            inst.at.rot[0] = wp.rotation.x; inst.at.rot[1] = wp.rotation.y;
            inst.at.rot[2] = wp.rotation.z; inst.at.rot[3] = wp.rotation.w;
            inst.at.scale = 1.0f;
            inst.ldf = parse_ldf_settings(wp.config);
            unique_lots.insert(inst.lot);
            instances.push_back(std::move(inst));
        }
    }

    // Batch resolve LOTs
    std::vector<uint32_t> lot_list(unique_lots.begin(), unique_lots.end());
    auto asset_map = cdclient.resolve_lots(lot_list);
    auto name_map = cdclient.lot_names(lot_list);

    int hkx_loaded = 0, prim_loaded = 0, skipped = 0;
    int not_loaded = 0, runtime = 0;
    const auto features = cdclient.feature_versions();
    uint32_t zone_control_lot = 0;
    for (const auto& z : cdclient.get_zones())
        if (z.zone_id == zone_id) zone_control_lot = z.zone_control_lot;

    // The HKX the client loads: the level's hkx_name, else the CDClient
    // physics_asset, under physics/.
    auto find_hkx = [&](const LotAsset& asset, const ObjectLdfSettings& ldf) {
        return find_physics_file(client_root, !ldf.hkx_name.empty() ? ldf.hkx_name : asset.physics_asset);
    };

    for (const auto& inst : instances) {
        const auto& ldf = inst.ldf;
        auto it = asset_map.find(inst.lot);
        const LotAsset* asset = it == asset_map.end() ? nullptr : &it->second;

        // Record it, whatever the build does with it.
        const int placed_idx = static_cast<int>(geo.placed.size());
        PlacedObject& po = geo.placed.emplace_back();
        po.lot = inst.lot;
        po.object_id = inst.object_id;
        if (auto n = name_map.find(inst.lot); n != name_map.end()) { po.name = n->second.name; po.type = n->second.type; }
        po.scene = inst.scene; po.path = inst.path; po.waypoint = inst.waypoint;
        po.spawner_lot = inst.spawner_lot; po.node_type = inst.node_type;
        std::copy(inst.at.pos, inst.at.pos + 3, po.pos);
        std::copy(inst.at.rot, inst.at.rot + 4, po.rot);
        po.scale = inst.at.scale;
        po.config = inst.config;
        po.add_to_navmesh = ldf.add_to_navmesh; po.navmesh_carver = ldf.navmesh_carver;
        po.carver_only = ldf.carver_only; po.create_physics = ldf.create_physics;
        po.marked_as_phantom = ldf.marked_as_phantom;
        if (asset) {
            po.physics_component = asset->physics_component_type;
            po.physics_asset = !ldf.hkx_name.empty() ? ldf.hkx_name : asset->physics_asset;
            po.destroyable = asset->destroyable;
            po.moving_platform = asset->moving_platform;
        } else if (!ldf.hkx_name.empty()) {
            po.physics_asset = ldf.hkx_name;
        }
        if (ldf.has_primitive)
            po.primitive = ldf.primitive_type == 1 ? "box" : (ldf.primitive_type == 2 || ldf.primitive_type == 3)
                                                                 ? "cylinder" : "sphere";

        // Objects the server never has: the player, the zone control object
        // (made apart from the level), objects for the client alone and
        // objects whose feature is off at this version.
        if (inst.lot == kPlayerLot || (zone_control_lot && inst.lot == zone_control_lot) ||
            ldf.load_on_client_only || !passes_feature_gating(ldf, features)) {
            po.outcome = PlacedOutcome::NotLoaded;
            po.reason = inst.lot == kPlayerLot ? "the player object, never placed by the level"
                      : inst.lot == zone_control_lot ? "the zone control object, made apart from the level"
                      : ldf.load_on_client_only ? "loadOnClientOnly: the server never has it"
                      : "its feature is gated off at 1.10.64";
            not_loaded++;
            continue;
        }
        // Objects that change at runtime, which the server applies to the
        // navmesh as they happen rather than baking in: smashables cut it
        // while they stand (unless SmashableDoesNotCutNavmesh), and moving
        // platforms move along their path.
        if (asset && ((asset->destroyable && !ldf.smashable_does_not_cut) || asset->moving_platform)) {
            po.outcome = PlacedOutcome::Runtime;
            po.reason = asset->moving_platform ? "a moving platform: the server moves it along its path"
                                               : "a smashable: the server cuts the mesh while it stands";
            geo.seeds.push_back({inst.at.pos[0], inst.at.pos[1], inst.at.pos[2]});
            runtime++;
            continue;
        }

        // What the client's physics components send with their HKX load
        // (ResMgr2LoadHKX), which is what goes into the navmesh. Collision groups
        // play no part: the navmesh is the same for every agent, and the
        // client's path requests (RequestPathToTarget, 0x00f732e0) carry only
        // the two points and the agent's radius.
        //  - LWOSimplePhysComponent::CreatePhysics (0x00cb1d10): only an HKX
        //    shape (no primitive, shape type 0) with create_physics set and a
        //    physics asset other than NO_PHYSICS. It adds to the navmesh when
        //    add_to_navmesh is set and it is no carver; it carves when
        //    navmesh_carver or carver_only is set.
        //  - LWOPhantomPhysComponent::LoadTemplateData (0x00ccfb10) and
        //    LWORigidBodyPhantomComponent::LoadTemplateData (0x00cb90f0): an HKX
        //    shape never adds to the navmesh, and carves when navmesh_carver or
        //    carver_only is set.
        //  - Primitive shapes (primitiveModelType) carry the same level flags
        //    and are taken the same way, with the shape the client builds for
        //    them (make_primitive).
        //  - ControllablePhysics sends nothing.
        //  - markedAsPhantom swaps SimplePhysics for PhantomPhysics, and
        //    CreateNULLPhysics leaves the object without physics
        //    (ObjectLoader2::CreateSimplePhysicsComponent 0x0104df26).
        int type = asset ? asset->physics_component_type : 0;
        if (type == 3 && ldf.marked_as_phantom) type = 40;
        const int shape = ldf.has_shape_type && type == 3 ? ldf.shape_type : (asset ? asset->pc_shape_type : -1);
        const bool hkx_shape = asset && !ldf.has_primitive && !ldf.physics_user_gen && shape == 0;
        const bool primitive = asset && ldf.has_primitive;
        const bool created = ldf.create_physics && !ldf.create_null_physics && asset &&
                             asset->physics_asset != "NO_PHYSICS";
        const bool carver = ldf.navmesh_carver || ldf.carver_only;
        bool geometry = false, carve = false;
        if (hkx_shape || primitive) {
            if (type == 3 && created) {
                geometry = ldf.add_to_navmesh && !carver;
                carve = carver;
            } else if (type == 40 || type == 20) {
                carve = carver;
            }
        }
        const std::string carve_reason = !carve ? "" : ldf.carver_only ? "carver_only" : "navmesh_carver";
        if (!geometry && !carve) {
            po.outcome = PlacedOutcome::NoShape;
            po.reason = !asset || type == 0 ? "no physics component"
                      : type == 1 ? "ControllablePhysics, which sends nothing to the navmesh"
                      : !hkx_shape && !primitive ? "its physics is no HKX shape or primitive"
                      : type == 3 && !created ? (ldf.create_null_physics ? "CreateNULLPhysics is set"
                                                 : !ldf.create_physics ? "create_physics is 0"
                                                 : "its physics asset is NO_PHYSICS")
                      : type == 3 ? "add_to_navmesh is 0"
                      : "a phantom that is no carver (phantoms never add to the navmesh)";
            geo.seeds.push_back({inst.at.pos[0], inst.at.pos[1], inst.at.pos[2]});
            skipped++;
            continue;
        }

        ObjectGeo obj;
        if (primitive) {
            obj = make_primitive(inst.lot, ldf, inst.at);
            if (!obj.triangles.empty()) { geo.prim_tris += static_cast<int>(obj.triangles.size()); prim_loaded++; }
        } else if (fs::path hkx_file = find_hkx(*asset, ldf); !hkx_file.empty()) {
            // (Without a file the client falls back to a 2x2x2 box physics
            // shape, which it does not send to the navmesh.)
            obj = load_hkx_collision(hkx_file, inst.at);
            if (!obj.triangles.empty()) { geo.hkx_tris += static_cast<int>(obj.triangles.size()); hkx_loaded++; }
        }
        if (obj.triangles.empty()) {
            po.outcome = PlacedOutcome::NoFile;
            po.reason = primitive ? "its primitive shape has no size" : "its collision file is missing or empty";
            skipped++;
            continue;
        }
        po.outcome = geometry && carve ? PlacedOutcome::Both : geometry ? PlacedOutcome::Geometry : PlacedOutcome::Carve;
        po.reason = carve ? (ldf.carver_only ? "carver_only is set" : "navmesh_carver is set")
                          : "solid physics (SimplePhysics) with add_to_navmesh";
        obj.placed = placed_idx;

        obj.lot = inst.lot;
        obj.object_id = inst.object_id;
        obj.auto_geometry = geometry;
        obj.auto_carve = carve;
        if (obj.label.empty()) obj.label = "LOT " + std::to_string(inst.lot) + " — " + obj.asset_path;
        obj.geometry = geometry;
        obj.carve = carve;
        obj.carve_reason = carve_reason;
        if (carve) { geo.carvers++; obj.label += " [carve: " + carve_reason + "]"; }
        geo.objects.push_back(std::move(obj));
        geo.objects_with_geo++;
    }

    // Unused terrain: heightmap cells left at the map's floor value, a flat
    // plane far below the zone (1001's whole heightmap sits at -6308; 1102's
    // unused corners at -4970). Drop terrain triangles lying flat at the
    // heightmap's lowest height when that is more than kUnusedTerrainDrop below
    // the lowest placed geometry.
    constexpr float kUnusedTerrainDrop = 500.0f;
    if (!geo.objects.empty() && geo.objects[0].source == "terrain" && !geo.objects[0].vertices.empty()) {
        auto& t = geo.objects[0];
        float lowest = 1e30f, floor_y = 1e30f;
        for (size_t i = 1; i < geo.objects.size(); ++i)
            if (geo.objects[i].geometry)
                for (const auto& v : geo.objects[i].vertices) lowest = std::min(lowest, v.y);
        for (const auto& v : t.vertices) floor_y = std::min(floor_y, v.y);
        if (lowest < 1e29f && floor_y < lowest - kUnusedTerrainDrop) {
            const float at = floor_y + 0.01f;
            const size_t before = t.triangles.size();
            std::erase_if(t.triangles, [&](const NavTriangle& tri) {
                return t.vertices[tri.a].y <= at && t.vertices[tri.b].y <= at && t.vertices[tri.c].y <= at;
            });
            if (t.triangles.size() != before) {
                std::cerr << "  Dropped " << before - t.triangles.size() << " unused terrain triangles (flat at "
                          << floor_y << ")\n";
                geo.terrain_tris = static_cast<int>(t.triangles.size());
            }
        }
    }

    std::cerr << "Zone " << zone_id << " geometry loaded:\n"
              << "  " << geo.objects.size() << " object meshes\n"
              << "  " << geo.terrain_tris << " terrain + " << geo.hkx_tris << " HKX + " << geo.prim_tris
              << " primitive triangles\n"
              << "  " << hkx_loaded << " HKX, " << prim_loaded << " primitive, " << geo.carvers << " carvers, "
              << skipped << " skipped\n"
              << "  " << not_loaded << " not loaded by the server, " << runtime
              << " applied at runtime (smashables, moving platforms)\n";

    return geo;
}

} // namespace navmesh
