#include "zone_edits.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <stdexcept>

namespace navmesh {

const char* role_name(ObjectRole r) {
    switch (r) {
        case ObjectRole::Auto: return "auto";
        case ObjectRole::Geometry: return "geometry";
        case ObjectRole::Carve: return "carve";
        case ObjectRole::Both: return "both";
        case ObjectRole::Ignore: return "ignore";
    }
    return "auto";
}

ObjectRole role_from_name(const std::string& s) {
    for (ObjectRole r : {ObjectRole::Auto, ObjectRole::Geometry, ObjectRole::Carve, ObjectRole::Both,
                         ObjectRole::Ignore})
        if (s == role_name(r)) return r;
    throw std::runtime_error("unknown object role \"" + s + "\"");
}

std::string object_key(const ObjectGeo& obj) {
    if (obj.source == "terrain") return "terrain";
    return std::to_string(obj.object_id);
}

static ObjectRole role_of(bool geometry, bool carve) {
    if (geometry && carve) return ObjectRole::Both;
    if (geometry) return ObjectRole::Geometry;
    if (carve) return ObjectRole::Carve;
    return ObjectRole::Ignore;
}

ObjectRole current_role(const ObjectGeo& obj) {
    if (obj.geometry == obj.auto_geometry && obj.carve == obj.auto_carve) return ObjectRole::Auto;
    return role_of(obj.geometry, obj.carve);
}

void set_role(ObjectGeo& obj, ObjectRole role) {
    switch (role) {
        case ObjectRole::Auto: obj.geometry = obj.auto_geometry; obj.carve = obj.auto_carve; break;
        case ObjectRole::Geometry: obj.geometry = true; obj.carve = false; break;
        case ObjectRole::Carve: obj.geometry = false; obj.carve = true; break;
        case ObjectRole::Both: obj.geometry = true; obj.carve = true; break;
        case ObjectRole::Ignore: obj.geometry = false; obj.carve = false; break;
    }
}

int apply_edits(ZoneGeometry& geo, const ZoneEdits& edits) {
    int matched = 0;
    for (auto& obj : geo.objects) {
        auto it = edits.roles.find(object_key(obj));
        if (it == edits.roles.end()) continue;
        set_role(obj, it->second);
        ++matched;
    }
    return matched;
}

ZoneEdits collect_edits(const ZoneGeometry& geo, uint32_t zone, const BuildConfig* cfg) {
    ZoneEdits e;
    e.zone = zone;
    if (cfg) e.config = *cfg;
    for (const auto& obj : geo.objects) {
        const ObjectRole r = current_role(obj);
        if (r != ObjectRole::Auto) e.roles[object_key(obj)] = r;
    }
    return e;
}

namespace {

nlohmann::json config_json(const BuildConfig& c) {
    nlohmann::json j = {
        {"cell_size", c.cell_size}, {"cell_height", c.cell_height},
        {"agent_height", c.agent_height}, {"agent_radius", c.agent_radius},
        {"agent_max_climb", c.agent_max_climb}, {"agent_max_slope", c.agent_max_slope},
        {"tile_size", c.tile_size}, {"edge_max_len", c.edge_max_len},
        {"edge_max_error", c.edge_max_error}, {"region_min_size", c.region_min_size},
        {"region_merge_size", c.region_merge_size}, {"detail_sample_dist", c.detail_sample_dist},
        {"detail_sample_max_error", c.detail_sample_max_error}, {"max_verts_per_poly", c.max_verts_per_poly},
        {"prune", c.prune}, {"crop", c.crop}, {"walker_areas", c.walker_areas},
    };
    if (c.has_origin) j["origin"] = {c.origin[0], c.origin[1], c.origin[2]};
    if (c.has_limit) j["limit"] = {c.limit[0], c.limit[1], c.limit[2]};
    if (!c.tile_mask.empty()) {
        j["tiles"] = nlohmann::json::array();
        for (const auto& [x, z] : c.tile_mask) j["tiles"].push_back({x, z});
    }
    return j;
}

BuildConfig config_from(const nlohmann::json& j) {
    BuildConfig c;
    auto get = [&](const char* k, auto& v) { if (j.contains(k)) j.at(k).get_to(v); };
    get("cell_size", c.cell_size); get("cell_height", c.cell_height);
    get("agent_height", c.agent_height); get("agent_radius", c.agent_radius);
    get("agent_max_climb", c.agent_max_climb); get("agent_max_slope", c.agent_max_slope);
    get("tile_size", c.tile_size); get("edge_max_len", c.edge_max_len);
    get("edge_max_error", c.edge_max_error); get("region_min_size", c.region_min_size);
    get("region_merge_size", c.region_merge_size); get("detail_sample_dist", c.detail_sample_dist);
    get("detail_sample_max_error", c.detail_sample_max_error); get("max_verts_per_poly", c.max_verts_per_poly);
    get("prune", c.prune); get("crop", c.crop); get("walker_areas", c.walker_areas);
    if (j.contains("origin")) {
        c.has_origin = true;
        for (int k = 0; k < 3; ++k) c.origin[k] = j["origin"][k].get<float>();
    }
    if (j.contains("limit")) {
        c.has_limit = true;
        for (int k = 0; k < 3; ++k) c.limit[k] = j["limit"][k].get<float>();
    }
    if (j.contains("tiles"))
        for (const auto& t : j["tiles"]) c.tile_mask.emplace_back(t[0].get<int>(), t[1].get<int>());
    return c;
}

} // namespace

ZoneEdits load_edits(const std::filesystem::path& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot read " + path.string());
    const nlohmann::json j = nlohmann::json::parse(f);
    ZoneEdits e;
    e.zone = j.value("zone", 0u);
    if (j.contains("config")) e.config = config_from(j["config"]);
    if (j.contains("objects"))
        for (const auto& [k, v] : j["objects"].items()) e.roles[k] = role_from_name(v.get<std::string>());
    return e;
}

void save_edits(const std::filesystem::path& path, const ZoneEdits& e) {
    nlohmann::json j;
    j["zone"] = e.zone;
    if (e.config) j["config"] = config_json(*e.config);
    j["objects"] = nlohmann::json::object();
    for (const auto& [k, r] : e.roles) j["objects"][k] = role_name(r);
    std::ofstream f(path);
    if (!f) throw std::runtime_error("cannot write " + path.string());
    f << j.dump(2) << "\n";
}

} // namespace navmesh
