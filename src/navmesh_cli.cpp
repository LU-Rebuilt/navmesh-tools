// navmesh_cli — build, inspect and compare DarkflameServer navmeshes (.bin)
// without the editor.
//
//   navmesh_cli inspect <file.bin>
//   navmesh_cli build --client <root> [--cdclient <CDServer.sqlite>] --zone <id>
//                     [--like shipped.bin] [--threads N] [--cell S] [--tile N]
//                     [--radius R] [--height H] [--climb C] [--slope deg] [--prune 0|1]
//                     [--crop 0|1] [--edits zone.json] -o <out.bin>
//   (--edits applies a JSON of object roles and build settings saved by the
//   editor; --like and the other options then override its settings.
//   --prune 1 keeps only what the zone's spawn point and placed objects stand
//   on or can walk to; the shipped meshes are not pruned)
//   navmesh_cli compare <reference.bin> <new.bin> [--cell 0.5] [--image diff.ppm]
//   (build --tilecache 1 writes a Detour TileCache set instead of the plain
//   .bin, see tilecache_io.h; --max-obstacles sets its obstacle limit)
//   navmesh_cli tilecache-check <file.tcbin> [-o plain.bin]
//                     [--box cx cy cz hx hy hz yaw] [--cylinder x y z r h]
//   (loads the set as a server would, builds every tile, optionally adds an
//   obstacle and reports the walkable area before and after)
//   navmesh_cli hkt-info <file.hkt> [--json out.json]
//   navmesh_cli convert <file.hkt> [--like shipped.bin] [--cell S] [--tile N] [--radius R]
//                     [--height H] [--climb C] [--threads N] -o <out.bin>
//   (a zone's Havok AI navmesh from an early client, turned into a server .bin;
//   see hkt_navmesh.h)
//   navmesh_cli footprints --client <root> [--cdclient <sqlite>] -o <footprints.sqlite>
//   (obstacle footprints of every physics asset; schema in footprints.h)

#include "cdclient_db.h"
#include "footprints.h"
#include "hkt_navmesh.h"
#include "tilecache_io.h"
#include "mset_writer.h"
#include "navmesh_stats.h"
#include "recast_builder.h"
#include "zone_edits.h"
#include "zone_geometry.h"

#include <DetourNavMesh.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <optional>
#include <memory>
#include <sstream>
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
        "  navmesh_cli build --client <root> [--cdclient <sqlite>] --zone <id> [--like shipped.bin]\n"
        "                    [--threads N] [--cell S] [--tile N] [--radius R] [--height H] [--climb C] [--slope deg]\n"
        "                    [--prune 0|1] [--crop 0|1] [--edits zone.json] [--objects 1] -o <out.bin>\n"
        "                    [--tilecache 1] [--max-obstacles N]\n"
        "  navmesh_cli compare <reference.bin> <new.bin> [--cell 0.5] [--image diff.ppm]\n"
        "  navmesh_cli tilecache-check <file.tcbin> [-o plain.bin] [--box cx cy cz hx hy hz yaw]\n"
        "                    [--cylinder x y z r h]\n"
        "  navmesh_cli hkt-info <file.hkt> [--json out.json]\n"
        "  navmesh_cli convert <file.hkt> [--like shipped.bin] [--cell S] [--tile N] [--radius R]\n"
        "                    [--height H] [--climb C] [--threads N] [--regions id,id...] -o <out.bin>\n"
        "  navmesh_cli footprints --client <root> [--cdclient <sqlite>] -o <footprints.sqlite>\n";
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

int cmd_hkt_info(int argc, char** argv) {
    if (argc < 1) return usage();
    const auto mesh = load_hkt(argv[0]);
    std::cout << argv[0] << "\n" << describe_hkt(mesh);
    const auto regions = hkt_regions(mesh.mesh);
    std::cout << "  largest regions (connected areas):\n";
    for (size_t i = 0; i < regions.size() && i < 15; ++i)
        std::printf("    region %5d  %12.1f m2 %6d faces  (%.1f, %.1f, %.1f) - (%.1f, %.1f, %.1f)\n", regions[i].id,
                    regions[i].area, regions[i].faces, regions[i].bmin[0], regions[i].bmin[1], regions[i].bmin[2],
                    regions[i].bmax[0], regions[i].bmax[1], regions[i].bmax[2]);
    if (argc >= 3 && !std::strcmp(argv[1], "--json")) write_hkt_json(mesh, argv[2]);
    return 0;
}

int cmd_convert(int argc, char** argv) {
    if (argc < 1) return usage();
    std::map<std::string, std::string> opt;
    for (int i = 1; i + 1 < argc; i += 2) opt[argv[i]] = argv[i + 1];
    if (!opt.count("-o")) return usage();
    const auto hkt = load_hkt(argv[0]);
    std::cout << argv[0] << "\n" << describe_hkt(hkt);

    BuildConfig cfg;
    if (opt.count("--like")) cfg = config_like(opt["--like"], cfg);
    if (opt.count("--cell")) cfg.cell_size = std::stof(opt["--cell"]);
    if (opt.count("--tile")) cfg.tile_size = std::stoi(opt["--tile"]);
    if (opt.count("--height")) cfg.agent_height = std::stof(opt["--height"]);
    if (opt.count("--climb")) cfg.agent_max_climb = std::stof(opt["--climb"]);
    if (opt.count("--threads")) cfg.threads = std::stoi(opt["--threads"]);
    const float radius = opt.count("--radius") ? std::stof(opt["--radius"]) : 0.0f;
    HktRegions only;
    if (opt.count("--regions")) {
        std::stringstream list(opt["--regions"]);
        for (std::string id; std::getline(list, id, ',');) only.insert(std::stoi(id));
        if (only.empty()) return usage();
    }
    MeshPtr mesh(convert_hkt(hkt.mesh, cfg, radius, only));
    if (!mesh) throw std::runtime_error("the conversion made no navmesh");
    write_mset(mesh.get(), opt["-o"]);
    std::cout << opt["-o"] << "\n" << describe(summarize(mesh.get()));
    return 0;
}

int cmd_build(int argc, char** argv) {
    std::map<std::string, std::string> opt;
    for (int i = 0; i + 1 < argc; i += 2) {
        if (argv[i][0] != '-') return usage();
        opt[argv[i]] = argv[i + 1];
    }
    if (!opt.count("--client") || !opt.count("--zone") || !opt.count("-o")) return usage();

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
    if (opt.count("--threads")) cfg.threads = std::stoi(opt["--threads"]);

    // Without --cdclient: the client's own (res/cdclient.sqlite, or a newer res/cdclient.fdb).
    CdClientDb db;
    if (opt.count("--cdclient")) db.open(opt["--client"], opt["--cdclient"]);
    else db.open(opt["--client"]);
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
    if (opt.count("--tilecache") && opt["--tilecache"] != "0") {
        const int max_obstacles = opt.count("--max-obstacles") ? std::stoi(opt["--max-obstacles"]) : 4096;
        const TileCacheInfo info = build_tilecache(geo, cfg, max_obstacles, opt["-o"]);
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::cout << opt["-o"] << " (" << secs << " s)\n"
                  << "  tilecache: " << info.layers << " layers in " << info.tiles << " tiles, up to "
                  << info.max_layers_per_tile << " a tile, " << info.bytes << " bytes, max obstacles "
                  << info.max_obstacles << "\n";
        return 0;
    }
    MeshPtr mesh(build_navmesh(geo, cfg));
    write_mset(mesh.get(), opt["-o"]);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::cout << opt["-o"] << " (" << secs << " s)\n" << describe(summarize(mesh.get()));
    return 0;
}

int cmd_tilecache_check(int argc, char** argv) {
    if (argc < 1) return usage();
    LoadedTileCache tc;
    load_tilecache(argv[0], tc);
    const auto& cp = tc.header.cacheParams;
    std::printf("%s\n  %d layers; cell %.4f x %.4f, tile %d x %d cells, agent h %.3f r %.3f climb %.3f, "
                "max error %.2f, max tiles %d, max obstacles %d\n",
                argv[0], tc.header.numTiles, cp.cs, cp.ch, cp.width, cp.height, cp.walkableHeight,
                cp.walkableRadius, cp.walkableClimb, cp.maxSimplificationError, cp.maxTiles, cp.maxObstacles);
    std::cout << describe(summarize(tc.mesh));
    std::string out;
    for (int i = 1; i < argc; ++i) {
        const bool box = !std::strcmp(argv[i], "--box"), cyl = !std::strcmp(argv[i], "--cylinder");
        if (!std::strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if ((box && i + 7 < argc) || (cyl && i + 5 < argc)) {
            float v[7];
            const int n = box ? 7 : 5;
            for (int k = 0; k < n; ++k) v[k] = std::strtof(argv[i + 1 + k], nullptr);
            i += n;
            const double before = summarize(tc.mesh).area;
            dtObstacleRef ref = 0;
            const dtStatus st = box ? tc.cache->addBoxObstacle(v, v + 3, v[6], &ref)
                                    : tc.cache->addObstacle(v, v[3], v[4], &ref);
            if (dtStatusFailed(st)) throw std::runtime_error("obstacle not added");
            bool up = false;
            for (int k = 0; k < 1000 && !up; ++k) tc.cache->update(0, tc.mesh, &up);
            const double with = summarize(tc.mesh).area;
            tc.cache->removeObstacle(ref);
            up = false;
            for (int k = 0; k < 1000 && !up; ++k) tc.cache->update(0, tc.mesh, &up);
            const double after = summarize(tc.mesh).area;
            std::printf("  %s obstacle: walkable %.1f m2 -> %.1f m2 with it (-%.1f), %.1f m2 once removed\n",
                        box ? "box" : "cylinder", before, with, before - with, after);
        }
    }
    if (!out.empty()) write_mset(tc.mesh, out);
    return 0;
}

int cmd_footprints(int argc, char** argv) {
    std::map<std::string, std::string> opt;
    for (int i = 0; i + 1 < argc; i += 2) opt[argv[i]] = argv[i + 1];
    if (!opt.count("--client") || !opt.count("-o")) return usage();
    // Without --cdclient: the client's own (res/cdclient.sqlite, or a newer res/cdclient.fdb).
    CdClientDb db;
    if (opt.count("--cdclient")) db.open(opt["--client"], opt["--cdclient"]);
    else db.open(opt["--client"]);
    const FootprintStats st = write_footprints(db, opt["-o"]);
    std::printf("%s: %d LOTs, %d assets (%d boxes, %d cylinders); %d assets missing, %d without collision, "
                "%d not covered by their boxes\n",
                opt["-o"].c_str(), st.lots, st.assets, st.boxes, st.cylinders, st.missing, st.empty, st.uncovered);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    const std::string cmd = argv[1];
    try {
        if (cmd == "inspect") return cmd_inspect(argc - 2, argv + 2);
        if (cmd == "compare") return cmd_compare(argc - 2, argv + 2);
        if (cmd == "build") return cmd_build(argc - 2, argv + 2);
        if (cmd == "tilecache-check") return cmd_tilecache_check(argc - 2, argv + 2);
        if (cmd == "hkt-info") return cmd_hkt_info(argc - 2, argv + 2);
        if (cmd == "convert") return cmd_convert(argc - 2, argv + 2);
        if (cmd == "footprints") return cmd_footprints(argc - 2, argv + 2);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
    return usage();
}
