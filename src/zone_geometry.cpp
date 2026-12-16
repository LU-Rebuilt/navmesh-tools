#include "zone_geometry.h"
#include "collision_filter.h"

#include "netdevil/zone/luz/luz_reader.h"
#include "netdevil/zone/lvl/lvl_reader.h"
#include "netdevil/zone/terrain/terrain_reader.h"
#include "havok/reader/hkx_reader.h"
#include "havok/converters/hkx_geometry.h"
#include "gamebryo/nif/nif_reader.h"
#include "gamebryo/nif/nif_geometry.h"
#include "common/primitives/primitives.h"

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

// Fraction of an object's surface area that is near horizontal (facing up or
// down within 45 degrees): high for a flat slab, low for a wall or post.
static float flat_area_share(const ObjectGeo& obj) {
    double flat = 0, total = 0;
    for (const auto& t : obj.triangles) {
        const auto& a = obj.vertices[t.a];
        const auto& b = obj.vertices[t.b];
        const auto& c = obj.vertices[t.c];
        const double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
        const double vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
        const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
        total += len;
        if (len > 0 && std::fabs(ny) / len >= 0.7071) flat += len;
    }
    return total > 0 ? static_cast<float>(flat / total) : 0.0f;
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
        // The shapes in the file's own space; the placement is applied below.
        auto collision = Hkx::extractCollision(result, Hkx::Transform{});
        for (size_t i = 0; i + 2 < collision.vertices.size(); i += 3)
            obj_add_vertex(obj, collision.vertices[i], collision.vertices[i+1], collision.vertices[i+2]);
        for (size_t i = 0; i + 2 < collision.indices.size(); i += 3)
            obj_add_triangle(obj, collision.indices[i], collision.indices[i+1], collision.indices[i+2]);
    } catch (const std::exception& e) {
        std::cerr << "  Warning: HKX parse error " << hkx_path.filename() << ": " << e.what() << "\n";
    }
    place(obj, at);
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

struct ObjectLdfSettings {
    bool intangible = false;
    bool no_physics = false;
    bool ignore_collision = false;
    bool render_disabled = false;  // renderDisabled: placed invisible
    bool create_physics = true;
    // Level-editor flag, set (7:1) on ~95% of placed objects; 0 keeps an
    // object's collision out of the navmesh.
    bool add_to_navmesh = true;
    bool navmesh_carver = false;   // carve it out of the navmesh
    bool carver_only = false;      // carve only: the client never loads it
    bool has_group_override = false;
    int32_t collision_group = 0;   // CollisionGroupID, replaces PhysicsComponent.collisionGroup
    int primitive_type = -1;
    float primitive_x = 0, primitive_y = 0, primitive_z = 0;
};

// A config flag is set when its value parses as a non-zero integer (or reads
// "true"), as DarkflameServer's PhysicsComponent reads navmesh_carver/carver_only.
static bool ldf_true(const std::string& v) {
    return v == "true" || std::atoi(v.c_str()) != 0;
}

static ObjectLdfSettings parse_ldf_settings(const lu::assets::LvlObject& obj) {
    ObjectLdfSettings s;
    for (const auto& entry : obj.config) {
        const auto& k = entry.key;
        const auto& v = entry.raw_value;
        if (k == "is_intangible" || k == "intangible") s.intangible = ldf_true(v);
        else if (k == "nophysics" || k == "no_physics") s.no_physics = ldf_true(v);
        else if (k == "ignore_collision") s.ignore_collision = ldf_true(v);
        else if (k == "renderDisabled") s.render_disabled = ldf_true(v);
        else if (k == "create_physics") s.create_physics = ldf_true(v);
        else if (k == "add_to_navmesh") s.add_to_navmesh = ldf_true(v);
        else if (k == "navmesh_carver") s.navmesh_carver = ldf_true(v);
        else if (k == "carver_only") s.carver_only = ldf_true(v);
        else if (k == "CollisionGroupID") { s.has_group_override = true; s.collision_group = std::atoi(v.c_str()); }
        else if (k == "primitiveModelType") s.primitive_type = std::atoi(v.c_str());
        else if (k == "primitiveModelValueX") s.primitive_x = static_cast<float>(std::atof(v.c_str()));
        else if (k == "primitiveModelValueY") s.primitive_y = static_cast<float>(std::atof(v.c_str()));
        else if (k == "primitiveModelValueZ") s.primitive_z = static_cast<float>(std::atof(v.c_str()));
    }
    return s;
}

static bool node_type_can_contribute(lu::assets::LvlNodeType stored) {
    using NT = lu::assets::LvlNodeType;
    switch (lu::assets::lvl_client_node_type(stored)) {
        case NT::EnvironmentObj: case NT::Building: case NT::Rebuilder:
        case NT::Bouncer: case NT::Exhibit: case NT::Springpad:
            return true;
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------
// Primitive geometry generation (built at the origin, then placed)
// ---------------------------------------------------------------------------

static ObjectGeo make_primitive(uint32_t lot, const ObjectLdfSettings& ldf, const Placement& at) {
    ObjectGeo obj;
    obj.lot = lot; obj.source = "primitive";
    lu::assets::PrimitiveMesh pm;
    if (ldf.primitive_type == 3) {
        obj.label = "LOT " + std::to_string(lot) + " — sphere primitive";
        pm = lu::assets::generate_sphere(0, 0, 0, ldf.primitive_x > 0 ? ldf.primitive_x : 1.0f);
    } else {
        // Box (1), cylinder (2) and capsule (4) are approximated by their box.
        obj.label = "LOT " + std::to_string(lot) + " — box primitive";
        pm = lu::assets::generate_box(0, 0, 0, ldf.primitive_x * 0.5f, ldf.primitive_y * 0.5f,
                                      ldf.primitive_z * 0.5f);
    }
    for (size_t i = 0; i + 2 < pm.vertices.size(); i += 3)
        obj_add_vertex(obj, pm.vertices[i], pm.vertices[i+1], pm.vertices[i+2]);
    for (size_t i = 0; i + 2 < pm.indices.size(); i += 3)
        obj_add_triangle(obj, pm.indices[i], pm.indices[i+1], pm.indices[i+2]);
    place(obj, at);
    return obj;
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

// ---------------------------------------------------------------------------
// Zone loading — full pipeline
// ---------------------------------------------------------------------------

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
        bool node_ok;
        ObjectLdfSettings ldf;
    };
    std::vector<ObjInst> instances;
    std::unordered_set<uint32_t> unique_lots;

    for (const auto& scene : luz.scenes) {
        if (scene.filename.empty()) continue;
        fs::path lvl_path = luz_path.parent_path() / scene.filename;
        if (!fs::exists(lvl_path)) { std::cerr << "  Warning: scene not found: " << lvl_path << "\n"; continue; }

        std::ifstream f(lvl_path, std::ios::binary | std::ios::ate);
        auto sz = f.tellg(); f.seekg(0);
        std::vector<uint8_t> data(static_cast<size_t>(sz));
        f.read(reinterpret_cast<char*>(data.data()), sz);

        try {
            auto lvl = lu::assets::lvl_parse(data);
            std::cerr << "  Scene '" << scene.name << "': " << lvl.objects.size() << " objects\n";

            for (const auto& obj : lvl.objects) {
                geo.total_objects++;
                ObjInst inst;
                inst.lot = obj.lot;
                inst.object_id = obj.object_id;
                inst.at.pos[0] = obj.position.x; inst.at.pos[1] = obj.position.y; inst.at.pos[2] = obj.position.z;
                inst.at.rot[0] = obj.rotation.x; inst.at.rot[1] = obj.rotation.y;
                inst.at.rot[2] = obj.rotation.z; inst.at.rot[3] = obj.rotation.w;
                inst.at.scale = obj.scale;
                inst.node_ok = node_type_can_contribute(obj.node_type);
                inst.ldf = parse_ldf_settings(obj);
                instances.push_back(std::move(inst));
                unique_lots.insert(obj.lot);
            }
        } catch (const std::exception& e) {
            std::cerr << "  Warning: LVL parse error " << scene.filename << ": " << e.what() << "\n";
        }
    }

    // Batch resolve LOTs
    std::vector<uint32_t> lot_list(unique_lots.begin(), unique_lots.end());
    auto asset_map = cdclient.resolve_lots(lot_list);

    int hkx_loaded = 0, prim_loaded = 0, nif_loaded = 0, skipped = 0;

    auto is_invisible_render = [](const std::string& path) {
        std::string lower = path;
        for (auto& c : lower) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return lower.find("misc_phys_") != std::string::npos || lower.find("invisible") != std::string::npos ||
               lower.find("invisable") != std::string::npos || lower.find("empty.nif") != std::string::npos;
    };

    auto is_trigger_asset = [](const std::string& path) {
        std::string lower = path;
        for (auto& c : lower) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return lower.find("trigger") != std::string::npos;
    };

    // The HKX for an asset: the CDClient physics_asset (under physics/ or as
    // given), else derived from the render asset (mesh/x.nif -> physics/x.hkx).
    auto find_hkx = [&](const LotAsset& asset) {
        fs::path hkx_file;
        if (!asset.physics_asset.empty() && asset.physics_asset != "NO_PHYSICS") {
            hkx_file = find_asset_file(client_root, "physics/" + asset.physics_asset);
            if (hkx_file.empty()) hkx_file = find_asset_file(client_root, asset.physics_asset);
        }
        if (hkx_file.empty() && !asset.render_asset.empty()) {
            std::string derived = normalize_asset_path(asset.render_asset);
            auto meshPos = derived.find("mesh/");
            if (meshPos != std::string::npos) {
                derived.replace(meshPos, 5, "physics/");
                if (derived.size() >= 4 && derived.substr(derived.size() - 4) == ".nif")
                    derived = derived.substr(0, derived.size() - 4) + ".hkx";
                hkx_file = find_asset_file(client_root, derived);
            }
        }
        return hkx_file;
    };

    for (const auto& inst : instances) {
        const auto& ldf = inst.ldf;
        auto it = asset_map.find(inst.lot);
        const LotAsset* asset = it == asset_map.end() ? nullptr : &it->second;

        // Carving, as DarkflameServer's movement blockers decide it
        // (dpMovementBlockers::BlockingFilter): any navmesh_carver, and any solid
        // (SimplePhysics) object whose collision group stops enemies but not players.
        int32_t group = ldf.has_group_override ? ldf.collision_group : (asset ? asset->collision_group : 0);
        const bool solid = asset && asset->physics_component_type == 3;
        std::string carve_reason;
        if (ldf.navmesh_carver) carve_reason = ldf.carver_only ? "carver_only" : "navmesh_carver";
        else if (solid && is_enemy_only_blocker(static_cast<uint32_t>(group)))
            carve_reason = "enemy blocker (group " + std::to_string(group) + ")";
        // Invisible solid collision (blocking volumes: misc_phys_* boxes, invisible
        // boxes, renderDisabled primitives) is a wall, not a floor: carving it
        // keeps walkers out without making its top or underside walkable.
        const bool invisible = ldf.render_disabled || (asset && is_invisible_render(asset->render_asset));
        if (carve_reason.empty() && solid && invisible && touches_walkers(static_cast<uint32_t>(group)) &&
            inst.node_ok && !ldf.no_physics && !ldf.ignore_collision && ldf.create_physics)
            carve_reason = "invisible blocker (group " + std::to_string(group) + ")";
        const bool carve = !carve_reason.empty();

        // Geometry: solid collision the client builds (never carver_only
        // objects, which it does not load), unless the level opts it out with
        // add_to_navmesh=0. Phantoms (40) and trigger shapes are volumes
        // nothing stands on.
        const bool geometry = !invisible && inst.node_ok && !ldf.carver_only && !ldf.intangible && !ldf.no_physics &&
                              !ldf.ignore_collision && ldf.create_physics && ldf.add_to_navmesh && asset &&
                              (asset->physics_component_type == 3 || asset->physics_component_type == 1) &&
                              !is_trigger_asset(asset->physics_asset) && !is_trigger_asset(asset->render_asset) &&
                              touches_walkers(static_cast<uint32_t>(group));
        if (!geometry && !carve)
            geo.seeds.push_back({inst.at.pos[0], inst.at.pos[1], inst.at.pos[2]});
        if (!geometry && !carve) { skipped++; continue; }

        ObjectGeo obj;
        if (ldf.primitive_type >= 1 && ldf.primitive_type <= 4) {
            obj = make_primitive(inst.lot, ldf, inst.at);
            if (!obj.triangles.empty()) { geo.prim_tris += static_cast<int>(obj.triangles.size()); prim_loaded++; }
        } else if (asset) {
            fs::path hkx_file = find_hkx(*asset);
            if (!hkx_file.empty()) {
                obj = load_hkx_collision(hkx_file, inst.at);
                if (!obj.triangles.empty()) { geo.hkx_tris += static_cast<int>(obj.triangles.size()); hkx_loaded++; }
            } else if (carve && !asset->render_asset.empty()) {
                // A carver without a collision shape: its render mesh gives the area.
                fs::path nif_file = find_asset_file(client_root, asset->render_asset);
                if (!nif_file.empty()) {
                    obj = load_nif_mesh(nif_file, inst.at);
                    if (!obj.triangles.empty()) { geo.nif_tris += static_cast<int>(obj.triangles.size()); nif_loaded++; }
                }
            }
        }
        if (obj.triangles.empty()) { skipped++; continue; }

        // An invisible slab lying flat (most of its surface facing up or down) is
        // not a wall: carving it cuts out the walkable ground it lies in or
        // under. It is left out of the mesh instead. Making it walkable
        // geometry was tried and adds invisible ceilings and ledges (1000, 1001).
        bool geometry_final = geometry;
        if (carve_reason.rfind("invisible blocker", 0) == 0 && flat_area_share(obj) >= 0.5f) {
            carve_reason.clear();
            skipped++; continue;
        }
        const bool carve_final = !carve_reason.empty();

        obj.lot = inst.lot;
        obj.object_id = inst.object_id;
        obj.auto_geometry = geometry_final;
        obj.auto_carve = carve_final;
        if (obj.label.empty()) obj.label = "LOT " + std::to_string(inst.lot) + " — " + obj.asset_path;
        obj.geometry = geometry_final;
        obj.carve = carve_final;
        obj.carve_reason = carve_reason;
        if (carve_final) { geo.carvers++; obj.label += " [carve: " + carve_reason + "]"; }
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
              << "  " << geo.terrain_tris << " terrain + " << geo.hkx_tris << " HKX + "
              << geo.nif_tris << " NIF + " << geo.prim_tris << " primitive\n"
              << "  " << hkx_loaded << " HKX, " << prim_loaded << " primitive, "
              << nif_loaded << " NIF, " << geo.carvers << " carvers, " << skipped << " skipped\n";

    return geo;
}

} // namespace navmesh
