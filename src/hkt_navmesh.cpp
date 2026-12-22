#include "hkt_navmesh.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <vector>

namespace navmesh {

using lu::assets::HkaiNavMesh;
using lu::assets::HkaiNavMeshFile;

HkaiNavMeshFile load_hkt(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path.string());
    const std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), {});
    return lu::assets::hkai_navmesh_parse(data);
}

ZoneGeometry hkt_geometry(const HkaiNavMesh& mesh, const HktRegions& regions) {
    ObjectGeo obj;
    obj.source = "hkt";
    obj.label = "Havok navmesh";
    obj.vertices.reserve(mesh.vertices.size());
    // Only the vertices used, so the bounds and the tile grid fit the chosen regions.
    std::vector<int> index(mesh.vertices.size(), -1);
    auto vertex = [&](int32_t v) {
        int& at = index[static_cast<size_t>(v)];
        if (at < 0) {
            const auto& p = mesh.vertices[static_cast<size_t>(v)];
            at = static_cast<int>(obj.vertices.size());
            obj.vertices.push_back({p[0], p[1], p[2]});
        }
        return at;
    };
    for (size_t i = 0; i < mesh.faces.size(); ++i) {
        if (!regions.empty() && !regions.count(mesh.faces[i].region)) continue;
        if (!lu::assets::hkai_face_is_closed(mesh, i)) continue;
        const auto* e = &mesh.edges[static_cast<size_t>(mesh.faces[i].first_edge)];
        for (int32_t k = 1; k + 1 < mesh.faces[i].edge_count; ++k) 
            obj.triangles.push_back({vertex(e[0].a), vertex(e[k].a), vertex(e[k].b)});
    }
    ZoneGeometry geo;
    geo.objects.push_back(std::move(obj));
    geo.total_objects = geo.objects_with_geo = 1;
    return geo;
}

dtNavMesh* convert_hkt(const HkaiNavMesh& mesh, const BuildConfig& cfg, float radius, const HktRegions& regions) {
    BuildConfig c = cfg;
    c.surface_only = true;
    c.agent_radius = radius;
    c.crop = false;
    c.prune = false;
    c.region_min_size = 0;   // the small pieces were meant to be there
    const ZoneGeometry geo = hkt_geometry(mesh, regions);
    for (;;) {
        try {
            return build_navmesh(geo, c);
        } catch (const TooManyTiles&) {
            if (c.has_origin || c.tile_size >= 512) throw;
            c.tile_size *= 2;
            std::cerr << "Too many tiles for a .bin; trying " << c.tile_size << " cells per tile\n";
        }
    }
}

double hkt_face_area(const HkaiNavMesh& mesh, size_t face) {
    const auto& f = mesh.faces[face];
    double twice = 0;
    for (int32_t k = 0; k < f.edge_count; ++k) {
        const auto& e = mesh.edges[static_cast<size_t>(f.first_edge + k)];
        const auto &a = mesh.vertices[static_cast<size_t>(e.a)], &b = mesh.vertices[static_cast<size_t>(e.b)];
        twice += double(a[0]) * b[2] - double(b[0]) * a[2];
    }
    return std::abs(twice) / 2;
}

std::vector<HktRegion> hkt_regions(const HkaiNavMesh& mesh) {
    std::map<int32_t, HktRegion> by_id;
    for (size_t i = 0; i < mesh.faces.size(); ++i) {
        const auto& f = mesh.faces[i];
        auto [it, added] = by_id.try_emplace(f.region);
        HktRegion& r = it->second;
        if (added) {
            r.id = f.region;
            r.first_face = static_cast<int>(i);
            for (int d = 0; d < 3; ++d) { r.bmin[d] = 1e30f; r.bmax[d] = -1e30f; }
        }
        ++r.faces;
        if (lu::assets::hkai_face_is_closed(mesh, i)) r.area += hkt_face_area(mesh, i);
        for (int32_t k = 0; k < f.edge_count; ++k) {
            const auto& v = mesh.vertices[static_cast<size_t>(mesh.edges[static_cast<size_t>(f.first_edge + k)].a)];
            for (size_t d = 0; d < 3; ++d) { r.bmin[d] = std::min(r.bmin[d], v[d]); r.bmax[d] = std::max(r.bmax[d], v[d]); }
        }
    }
    std::vector<HktRegion> out;
    for (const auto& [id, r] : by_id) out.push_back(r);
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.area > b.area; });
    return out;
}

std::string describe_hkt(const HkaiNavMeshFile& file) {
    const HkaiNavMesh& mesh = file.mesh;
    double area = 0;
    int border = 0, open = 0;
    for (size_t i = 0; i < mesh.faces.size(); ++i) {
        if (lu::assets::hkai_face_is_closed(mesh, i)) area += hkt_face_area(mesh, i);
        else ++open;
    }
    for (const auto& e : mesh.edges) border += e.opposite_face < 0;
    char buf[640];
    std::snprintf(buf, sizeof buf,
                  "  Havok AI navmesh: %zu faces, %zu edges (%d on a border), %zu vertices, %d regions\n"
                  "  path graph: %zu nodes, %zu edges\n"
                  "  walkable area %.1f m2\n"
                  "  bounds (%.1f, %.1f, %.1f) - (%.1f, %.1f, %.1f)\n",
                  mesh.faces.size(), mesh.edges.size(), border, mesh.vertices.size(), mesh.region_count,
                  file.graph.nodes.size(), file.graph.edges.size(), area, mesh.aabb_min[0], mesh.aabb_min[1],
                  mesh.aabb_min[2], mesh.aabb_max[0], mesh.aabb_max[1], mesh.aabb_max[2]);
    std::string out = buf;
    if (open) out += "  " + std::to_string(open) + " face(s) without a closed outline (left out of conversions)\n";
    for (const auto& u : file.unmodeled) out += "  not read: " + u + "\n";
    return out;
}

void write_hkt_json(const HkaiNavMeshFile& file, const std::filesystem::path& path) {
    using json = nlohmann::ordered_json;
    const HkaiNavMesh& m = file.mesh;
    const auto& g = file.graph;
    json j;
    for (const auto& v : file.variants) j["namedVariants"].push_back({{"name", v.name}, {"className", v.class_name}});

    json& n = j["hkaiNavMesh"];
    n["classVersions"] = {{"hkaiNavMesh", m.class_version}, {"hkaiNavMeshFace", m.face_version},
                          {"hkaiNavMeshEdge", m.edge_version}};
    n["memSizeAndFlags"] = m.mem_size_and_flags;
    n["referenceCount"] = m.reference_count;
    n["sectionUid"] = m.section_uid;
    n["runtimeId"] = m.runtime_id;
    n["numRegions"] = m.region_count;
    n["sectionDependencies"] = m.section_dependencies;
    n["aabb"] = {{"min", m.aabb_min}, {"max", m.aabb_max}};
    n["vertices"] = m.vertices;
    json& faces = n["faces"] = json::array();
    for (const auto& f : m.faces)
        faces.push_back({{"startEdgeIndex", f.first_edge}, {"numEdges", f.edge_count},
                         {"startUserEdgeIndex", f.first_user_edge}, {"numUserEdges", f.user_edge_count},
                         {"regionId", f.region}, {"clusterIndex", f.cluster}, {"flags", f.flags}, {"data", f.data}});
    json& edges = n["edges"] = json::array();
    for (const auto& e : m.edges) {
        json x = {{"a", e.a}, {"b", e.b}, {"oppositeEdge", e.opposite_edge}, {"oppositeFace", e.opposite_face},
                  {"oppositeSectionUid", e.opposite_section_uid}, {"vertexClearance", e.vertex_clearance},
                  {"flags", e.flags}};
        if (m.edge_version >= 3) x["cutInfo"] = e.cut_info;
        x["data"] = e.data;
        edges.push_back(std::move(x));
    }
    json& user = n["userEdges"] = json::array();
    for (const auto& u : m.user_edges)
        user.push_back({{"startPoint", u.start}, {"endPoint", u.end}, {"faceIndex", u.face},
                        {"oppositeFace", u.opposite_face}, {"data", u.data},
                        {"oppositeSectionUid", u.opposite_section_uid}});

    if (file.has_graph) {
        json& p = j["hkaiDirectedGraphExplicitCost"];
        p["classVersions"] = {{"hkaiDirectedGraphExplicitCost", g.class_version},
                              {"hkaiDirectedGraphExplicitCostEdge", g.edge_version}};
        p["memSizeAndFlags"] = g.mem_size_and_flags;
        p["referenceCount"] = g.reference_count;
        p["sectionUid"] = g.section_uid;
        p["positions"] = g.positions;
        json& nodes = p["nodes"] = json::array();
        for (const auto& x : g.nodes) nodes.push_back({{"edgeStartIndex", x.first_edge}, {"numEdges", x.edge_count}});
        json& links = p["edges"] = json::array();
        for (const auto& x : g.edges) links.push_back({{"cost", x.cost}, {"flags", x.flags}, {"target", x.target}});
        json& ext = p["externalEdges"] = json::array();
        for (const auto& x : g.external_edges)
            ext.push_back({{"nodeIndex", x.node}, {"edgeKey", x.edge_key}, {"targetUid", x.target_uid}});
    }
    if (!file.unmodeled.empty()) j["notRead"] = file.unmodeled;

    std::ofstream out(path, std::ios::binary);
    out << j.dump(1, ' ') << "\n";
    out.close();
    if (!out) throw std::runtime_error("cannot write " + path.string());
}

} // namespace navmesh
