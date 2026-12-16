#pragma once
// zone_edits.h — Hand adjustments to a zone's navmesh build, saved as JSON so
// the editor and navmesh_cli build the same mesh.
//
//   {
//     "zone": 1100,
//     "config": { "cell_size": 0.2, ..., "origin": [x, y, z], "limit": [x, y, z],
//                 "tiles": [[x, z], ...] },
//     "objects": { "terrain": "ignore", "70154": "carve", ... }
//   }
//
// Objects are keyed by their LVL object id ("terrain" for the heightmap).
// A role replaces what the loader decided for that object:
//   geometry  rasterized as walkable / blocking geometry
//   carve     its area removed from the mesh
//   both      geometry and carved
//   ignore    left out
// Objects without an entry keep the loader's decision ("auto").

#include "recast_builder.h"
#include "zone_geometry.h"

#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace navmesh {

enum class ObjectRole { Auto, Geometry, Carve, Both, Ignore };

const char* role_name(ObjectRole r);
ObjectRole role_from_name(const std::string& s);   // throws on an unknown name

// The key an object is saved under.
std::string object_key(const ObjectGeo& obj);

// The role an object has now (Auto if it matches the loader's decision).
ObjectRole current_role(const ObjectGeo& obj);

// Set an object's role (Auto restores the loader's decision).
void set_role(ObjectGeo& obj, ObjectRole role);

struct ZoneEdits {
    uint32_t zone = 0;
    std::optional<BuildConfig> config;
    std::map<std::string, ObjectRole> roles;
};

// Apply the roles to loaded geometry; returns how many objects matched.
int apply_edits(ZoneGeometry& geo, const ZoneEdits& edits);

// Collect the roles that differ from the loader's decision.
ZoneEdits collect_edits(const ZoneGeometry& geo, uint32_t zone, const BuildConfig* cfg);

ZoneEdits load_edits(const std::filesystem::path& path);
void save_edits(const std::filesystem::path& path, const ZoneEdits& edits);

} // namespace navmesh
