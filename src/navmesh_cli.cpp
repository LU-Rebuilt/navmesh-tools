// navmesh_cli — build, inspect and compare DarkflameServer navmeshes (.bin)
// without the editor.
//
//   navmesh_cli inspect <file.bin>
//   navmesh_cli build --client <root> --cdclient <CDServer.sqlite> --zone <id>
//                     [--like shipped.bin] [--threads N] [--cell S] [--tile N]
//                     [--radius R] [--height H] [--climb C] [--slope deg] [--prune 0|1]
//                     [--crop 0|1] [--areas 0|1] [--edits zone.json] -o <out.bin>
//   (--edits applies a JSON of object roles and build settings saved by the
//   editor; --like and the other options then override its settings.
//   --prune 1 keeps only what the zone's spawn point and placed objects stand
//   on or can walk to; the shipped meshes are not pruned. --areas 1 marks
//   walker areas: carves that stop only some of players, enemies and pets
//   stay in the mesh, flagged for the classes they stop; see recast_builder.h)
//   navmesh_cli compare <reference.bin> <new.bin> [--cell 0.5] [--image diff.ppm]
//   navmesh_cli path <file.bin> sx sy sz ex ey ez [--as any|player|enemy|pet]
//   (a path query, with the walker class's filter for a walker-areas mesh)

#include "cdclient_db.h"
#include "mset_writer.h"
#include "navmesh_stats.h"
#include "recast_builder.h"
#include "zone_edits.h"
#include "zone_geometry.h"

#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <optional>
#include <memory>
#include <string>

using namespace navmesh;

namespace {

struct MeshDeleter {
    void operator()(dtNavMesh* m) const { dtFreeNavMesh(m); }
};
using MeshPtr = std::unique_ptr<dtNavMesh, MeshDeleter>;

MeshPtr load(const std::string& path) {
    MeshPtr m(read_mset(path));
    if (!m) throw std::runtime_error("cannot load " + path);
    return m;
}

int usage() {
    std::cerr <<
        "usage:\n"
        "  navmesh_cli inspect <file.bin>\n"
        "  navmesh_cli build --client <root> --cdclient <sqlite> --zone <id> [--like shipped.bin]\n"
        "                    [--threads N] [--cell S] [--tile N] [--radius R] [--height H] [--climb C] [--slope deg]\n"
        "                    [--prune 0|1] [--crop 0|1] [--areas 0|1] [--edits zone.json] [--objects 1] -o <out.bin>\n"
        "  navmesh_cli compare <reference.bin> <new.bin> [--cell 0.5] [--image diff.ppm]\n"
        "  navmesh_cli path <file.bin> <sx> <sy> <sz> <ex> <ey> <ez> [--as any|player|enemy|pet]\n";
    return 2;
}

int cmd_inspect(int argc, char** argv) {
    if (argc < 1) return usage();
    MeshPtr m = load(argv[0]);
    std::cout << argv[0] << "\n" << describe(summarize(m.get()));
    const auto isl = islands(m.get());
    std::printf("  %zu islands\n", isl.size());
    for (size_t i = 0; i < isl.size() && i < 12; ++i)
        std::printf("    %6d polys %10.1f m2  (%.1f, %.1f, %.1f) - (%.1f, %.1f, %.1f)\n", isl[i].polys, isl[i].area,
                    isl[i].bmin[0], isl[i].bmin[1], isl[i].bmin[2], isl[i].bmax[0], isl[i].bmax[1], isl[i].bmax[2]);
    // Polygon flags (walker areas: kNavFlagNo* mark the classes a polygon stops).
    std::map<uint16_t, int> flags;
    const dtNavMesh* cm = m.get();
    for (int t = 0; t < cm->getMaxTiles(); ++t) {
        const dtMeshTile* tile = cm->getTile(t);
        if (!tile || !tile->header) continue;
        for (int p = 0; p < tile->header->polyCount; ++p) flags[tile->polys[p].flags]++;
    }
    std::printf("  polygon flags:");
    for (const auto& [f, n] : flags) {
        std::printf(" 0x%02x x%d", f, n);
        if (f & kNavFlagNoPlayer) std::printf(" (no player)");
        if (f & kNavFlagNoEnemy) std::printf(" (no enemy)");
        if (f & kNavFlagNoPet) std::printf(" (no pet)");
        std::printf(";");
    }
    std::printf("\n");
    return 0;
}

int cmd_compare(int argc, char** argv) {
    if (argc < 2) return usage();
    float cell = 0.5f;
    std::string image;
    for (int i = 2; i + 1 < argc; ++i) {
        if (!std::strcmp(argv[i], "--cell")) cell = std::strtof(argv[++i], nullptr);
        else if (!std::strcmp(argv[i], "--image")) image = argv[++i];
    }
    MeshPtr a = load(argv[0]), b = load(argv[1]);
    MeshSummary sa = summarize(a.get()), sb = summarize(b.get());
    std::cout << "reference: " << argv[0] << "\n" << describe(sa);
    std::cout << "new:       " << argv[1] << "\n" << describe(sb);
    Overlap o = compare_footprints(a.get(), b.get(), cell);
    std::printf("footprint (%.2f m cells): both %lld, reference only %lld, new only %lld, IoU %.3f\n", cell,
                static_cast<long long>(o.both), static_cast<long long>(o.only_a),
                static_cast<long long>(o.only_b), o.iou());
    if (!image.empty()) write_footprint_ppm(a.get(), b.get(), cell, image);
    return 0;
}

int cmd_build(int argc, char** argv) {
    std::map<std::string, std::string> opt;
    for (int i = 0; i + 1 < argc; i += 2) {
        if (argv[i][0] != '-') return usage();
        opt[argv[i]] = argv[i + 1];
    }
    if (!opt.count("--client") || !opt.count("--cdclient") || !opt.count("--zone") || !opt.count("-o"))
        return usage();

    std::optional<ZoneEdits> edits;
    if (opt.count("--edits")) edits = load_edits(opt["--edits"]);
    BuildConfig cfg;
    if (edits && edits->config) cfg = *edits->config;
    if (opt.count("--like")) cfg = config_like(opt["--like"], cfg);
    if (opt.count("--cell")) cfg.cell_size = std::stof(opt["--cell"]);
    if (opt.count("--tile")) cfg.tile_size = std::stoi(opt["--tile"]);
    if (opt.count("--radius")) cfg.agent_radius = std::stof(opt["--radius"]);
    if (opt.count("--height")) cfg.agent_height = std::stof(opt["--height"]);
    if (opt.count("--climb")) cfg.agent_max_climb = std::stof(opt["--climb"]);
    if (opt.count("--slope")) cfg.agent_max_slope = std::stof(opt["--slope"]);
    cfg.prune = opt.count("--prune") && opt["--prune"] != "0";
    if (opt.count("--crop")) cfg.crop = opt["--crop"] != "0";
    if (opt.count("--areas")) cfg.walker_areas = opt["--areas"] != "0";
    if (opt.count("--threads")) cfg.threads = std::stoi(opt["--threads"]);

    CdClientDb db;
    db.open(opt["--client"], opt["--cdclient"]);
    const auto t0 = std::chrono::steady_clock::now();
    ZoneGeometry geo = load_zone_geometry(db, static_cast<uint32_t>(std::stoul(opt["--zone"])));
    if (edits) std::cerr << "edits: " << apply_edits(geo, *edits) << " of " << edits->roles.size() << " objects\n";
    std::cerr << "geometry: " << geo.objects.size() << " objects (" << geo.objects_with_geo << " with geometry, "
              << geo.carvers << " carving), terrain " << geo.terrain_tris << " / hkx " << geo.hkx_tris
              << " / nif " << geo.nif_tris << " / primitive " << geo.prim_tris << " triangles\n";
    if (opt.count("--objects")) {
        for (const auto& o : geo.objects) {
            float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
            for (const auto& v : o.vertices) {
                lo[0] = std::min(lo[0], v.x); lo[1] = std::min(lo[1], v.y); lo[2] = std::min(lo[2], v.z);
                hi[0] = std::max(hi[0], v.x); hi[1] = std::max(hi[1], v.y); hi[2] = std::max(hi[2], v.z);
            }
            std::printf("  %-40s %-9s %7zu tris %s%s (%.1f, %.1f, %.1f) - (%.1f, %.1f, %.1f) %s\n", o.label.c_str(),
                        o.source.c_str(), o.triangles.size(), o.geometry ? "G" : "-", o.carve ? "C" : "-", lo[0],
                        lo[1], lo[2], hi[0], hi[1], hi[2], o.carve_reason.c_str());
        }
        std::fflush(stdout);
    }
    std::cerr << "config: cell " << cfg.cell_size << " tile " << cfg.tile_size << " agent h " << cfg.agent_height
              << " r " << cfg.agent_radius << " climb " << cfg.agent_max_climb << "\n";
    MeshPtr mesh(build_navmesh(geo, cfg));
    write_mset(mesh.get(), opt["-o"]);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::cout << opt["-o"] << " (" << secs << " s)\n" << describe(summarize(mesh.get()));
    return 0;
}

int cmd_path(int argc, char** argv) {
    if (argc < 7) return usage();
    MeshPtr m = load(argv[0]);
    float s[3], e[3];
    for (int k = 0; k < 3; ++k) { s[k] = std::strtof(argv[1 + k], nullptr); e[k] = std::strtof(argv[4 + k], nullptr); }
    std::string as = "any";
    for (int i = 7; i + 1 < argc; ++i)
        if (!std::strcmp(argv[i], "--as")) as = argv[++i];
    dtQueryFilter filter;
    if (as == "player") filter.setExcludeFlags(walker_filter_exclude(kWalkerPlayer));
    else if (as == "enemy") filter.setExcludeFlags(walker_filter_exclude(kWalkerEnemy));
    else if (as == "pet") filter.setExcludeFlags(walker_filter_exclude(kWalkerPet));
    else if (as != "any") return usage();
    dtNavMeshQuery* q = dtAllocNavMeshQuery();
    std::unique_ptr<dtNavMeshQuery, void (*)(dtNavMeshQuery*)> qp(q, dtFreeNavMeshQuery);
    if (!q || dtStatusFailed(q->init(m.get(), 65535))) throw std::runtime_error("query init failed");
    const float ext[3] = {2.0f, 4.0f, 2.0f};
    dtPolyRef sref = 0, eref = 0;
    float sp[3], ep[3];
    q->findNearestPoly(s, ext, &filter, &sref, sp);
    q->findNearestPoly(e, ext, &filter, &eref, ep);
    if (!sref || !eref) {
        std::printf("%s is not on the navmesh for %s\n", !sref ? "start" : "end", as.c_str());
        return 1;
    }
    std::vector<dtPolyRef> polys(65535);
    int n = 0;
    q->findPath(sref, eref, sp, ep, &filter, polys.data(), &n, static_cast<int>(polys.size()));
    std::vector<float> straight(3 * 4096);
    int ns = 0;
    if (n > 0) {
        float end[3] = {ep[0], ep[1], ep[2]};
        if (polys[n - 1] != eref) q->closestPointOnPoly(polys[n - 1], ep, end, nullptr);
        q->findStraightPath(sp, end, polys.data(), n, straight.data(), nullptr, nullptr, &ns, 4096);
    }
    double len = 0;
    for (int i = 1; i < ns; ++i) {
        const float* a = &straight[3 * (i - 1)];
        const float* b = &straight[3 * i];
        len += std::sqrt((b[0] - a[0]) * (b[0] - a[0]) + (b[1] - a[1]) * (b[1] - a[1]) + (b[2] - a[2]) * (b[2] - a[2]));
    }
    const bool reached = n > 0 && polys[n - 1] == eref;
    std::printf("as %s: %d polys, %d corners, %.1f m, %s\n", as.c_str(), n, ns, len,
                reached ? "reached" : "end not reachable (partial path)");
    return reached ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    const std::string cmd = argv[1];
    try {
        if (cmd == "inspect") return cmd_inspect(argc - 2, argv + 2);
        if (cmd == "compare") return cmd_compare(argc - 2, argv + 2);
        if (cmd == "build") return cmd_build(argc - 2, argv + 2);
        if (cmd == "path") return cmd_path(argc - 2, argv + 2);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return usage();
}
