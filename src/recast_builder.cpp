#include "recast_builder.h"
#include "mset_writer.h"
#include "tilecache_io.h"

#include <Recast.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <DetourTileCache.h>
#include <DetourTileCacheBuilder.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <vector>

namespace navmesh {

namespace {

// A carved area: a convex polygon in XZ and a height range.
struct CarveVolume {
    std::vector<float> verts;   // x, y, z per vertex (y unused)
    float hmin = 0, hmax = 0;
    float bmin[2] = {0, 0}, bmax[2] = {0, 0};
};

// Convex hull (monotone chain) of points in XZ, counter-clockwise.
std::vector<std::pair<float, float>> hull_xz(std::vector<std::pair<float, float>> p) {
    std::sort(p.begin(), p.end());
    p.erase(std::unique(p.begin(), p.end()), p.end());
    if (p.size() < 3) return p;
    auto cross = [](const auto& o, const auto& a, const auto& b) {
        return (a.first - o.first) * (b.second - o.second) - (a.second - o.second) * (b.first - o.first);
    };
    std::vector<std::pair<float, float>> h(2 * p.size());
    size_t k = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        while (k >= 2 && cross(h[k - 2], h[k - 1], p[i]) <= 0) --k;
        h[k++] = p[i];
    }
    for (size_t i = p.size() - 1, t = k + 1; i > 0; --i) {
        while (k >= t && cross(h[k - 2], h[k - 1], p[i - 1]) <= 0) --k;
        h[k++] = p[i - 1];
    }
    h.resize(k - 1);
    return h;
}

// One carve volume per connected piece of each carving object.
std::vector<CarveVolume> carve_volumes(const ZoneGeometry& geo, float climb) {
    std::vector<CarveVolume> out;
    for (const auto& obj : geo.objects) {
        if (!obj.carve || obj.vertices.empty()) continue;
        std::vector<int> parent(obj.vertices.size());
        std::iota(parent.begin(), parent.end(), 0);
        auto find = [&](int x) { while (parent[x] != x) x = parent[x] = parent[parent[x]]; return x; };
        for (const auto& t : obj.triangles) {
            parent[find(t.a)] = find(t.b);
            parent[find(t.b)] = find(t.c);
        }
        std::map<int, std::vector<int>> pieces;
        for (const auto& t : obj.triangles)
            for (int v : {t.a, t.b, t.c}) pieces[find(v)].push_back(v);
        for (auto& [root, idx] : pieces) {
            std::vector<std::pair<float, float>> pts;
            float ymin = 1e30f, ymax = -1e30f;
            for (int i : idx) {
                const auto& v = obj.vertices[i];
                pts.emplace_back(v.x, v.z);
                ymin = std::min(ymin, v.y);
                ymax = std::max(ymax, v.y);
            }
            auto h = hull_xz(std::move(pts));
            if (h.size() < 3) continue;
            CarveVolume cv;
            cv.hmin = ymin - climb;
            cv.hmax = ymax;
            cv.bmin[0] = cv.bmin[1] = 1e30f;
            cv.bmax[0] = cv.bmax[1] = -1e30f;
            for (const auto& [x, z] : h) {
                cv.verts.insert(cv.verts.end(), {x, 0.0f, z});
                cv.bmin[0] = std::min(cv.bmin[0], x); cv.bmax[0] = std::max(cv.bmax[0], x);
                cv.bmin[1] = std::min(cv.bmin[1], z); cv.bmax[1] = std::max(cv.bmax[1], z);
            }
            out.push_back(std::move(cv));
        }
    }
    return out;
}

// Triangles bucketed by the tile cells their XZ bounds touch.
struct TriGrid {
    float orig[2];
    float cell;
    int w = 0, h = 0;
    std::vector<std::vector<int>> cells;
};

TriGrid bucket(const std::vector<NavVertex>& v, const std::vector<NavTriangle>& t,
               const float* orig, float cell, int w, int h) {
    TriGrid g;
    g.orig[0] = orig[0]; g.orig[1] = orig[2];
    g.cell = cell; g.w = w; g.h = h;
    g.cells.resize(static_cast<size_t>(w) * h);
    for (int i = 0; i < static_cast<int>(t.size()); ++i) {
        const NavVertex* p[3] = {&v[t[i].a], &v[t[i].b], &v[t[i].c]};
        float x0 = std::min({p[0]->x, p[1]->x, p[2]->x}), x1 = std::max({p[0]->x, p[1]->x, p[2]->x});
        float z0 = std::min({p[0]->z, p[1]->z, p[2]->z}), z1 = std::max({p[0]->z, p[1]->z, p[2]->z});
        int cx0 = std::max(0, static_cast<int>(std::floor((x0 - g.orig[0]) / cell)));
        int cx1 = std::min(w - 1, static_cast<int>(std::floor((x1 - g.orig[0]) / cell)));
        int cz0 = std::max(0, static_cast<int>(std::floor((z0 - g.orig[1]) / cell)));
        int cz1 = std::min(h - 1, static_cast<int>(std::floor((z1 - g.orig[1]) / cell)));
        for (int z = cz0; z <= cz1; ++z)
            for (int x = cx0; x <= cx1; ++x) g.cells[static_cast<size_t>(z) * w + x].push_back(i);
    }
    return g;
}

struct TileData {
    int tx = 0, tz = 0;
    unsigned char* data = nullptr;
    int size = 0;
    int polys = 0;
    bool clipped = false;
};

// Drop the polygons of a tile's poly mesh (and their detail meshes) that are
// not in `keep`, renumbering neighbours and dropping unused vertices.
void prune_poly_mesh(rcPolyMesh& pm, rcPolyMeshDetail& dm, const std::vector<uint8_t>& keep) {
    const int nvp = pm.nvp;
    std::vector<int> pmap(pm.npolys, -1);
    int n = 0;
    for (int i = 0; i < pm.npolys; ++i)
        if (keep[i]) pmap[i] = n++;
    std::vector<int> vmap(pm.nverts, -1);
    for (int i = 0; i < pm.npolys; ++i) {
        if (!keep[i]) continue;
        for (int j = 0; j < nvp; ++j) {
            const unsigned short v = pm.polys[i * 2 * nvp + j];
            if (v != RC_MESH_NULL_IDX) vmap[v] = 0;
        }
    }
    int nv = 0;
    for (int v = 0; v < pm.nverts; ++v) {
        if (vmap[v] < 0) continue;
        vmap[v] = nv;
        std::memmove(&pm.verts[nv * 3], &pm.verts[v * 3], 3 * sizeof(unsigned short));
        ++nv;
    }
    for (int i = 0; i < pm.npolys; ++i) {
        const int d = pmap[i];
        if (d < 0) continue;
        unsigned short* src = &pm.polys[i * 2 * nvp];
        unsigned short* dst = &pm.polys[d * 2 * nvp];
        for (int j = 0; j < nvp; ++j) {
            const unsigned short v = src[j];
            dst[j] = v == RC_MESH_NULL_IDX ? RC_MESH_NULL_IDX : static_cast<unsigned short>(vmap[v]);
        }
        for (int j = 0; j < nvp; ++j) {
            unsigned short nei = src[nvp + j];
            if (nei != RC_MESH_NULL_IDX && !(nei & 0x8000))
                nei = pmap[nei] < 0 ? RC_MESH_NULL_IDX : static_cast<unsigned short>(pmap[nei]);
            dst[nvp + j] = nei;
        }
        pm.regs[d] = pm.regs[i];
        pm.flags[d] = pm.flags[i];
        pm.areas[d] = pm.areas[i];
        std::memmove(&dm.meshes[d * 4], &dm.meshes[i * 4], 4 * sizeof(unsigned int));
    }
    pm.npolys = n;
    pm.nverts = nv;
    dm.nmeshes = n;
}

// A tile's walkable area: its compact heightfield, carved and eroded by the
// agent radius (null when the tile has nothing walkable), and the Recast
// config it was built with.
struct PreparedTile {
    rcConfig rc;
    rcCompactHeightfield* chf = nullptr;
    bool clipped = false;
};

PreparedTile prepare_tile(const std::vector<NavVertex>& verts, const std::vector<NavTriangle>& tris,
                          const TriGrid& grid, const std::vector<CarveVolume>& carves,
                          const BuildConfig& cfg, int tx, int tz, const float* orig) {
    PreparedTile out;
    rcConfig& rc = out.rc;
    const float cs = cfg.cell_size;
    const float ch = cfg.cell_height;
    const int ts = cfg.tile_size;
    const float tcs = ts * cs;

    std::memset(&rc, 0, sizeof(rc));
    rc.cs = cs;
    rc.ch = ch;
    rc.walkableSlopeAngle = cfg.agent_max_slope;
    rc.walkableHeight = static_cast<int>(std::ceil(cfg.agent_height / ch));
    rc.walkableClimb = static_cast<int>(std::floor(cfg.agent_max_climb / ch));
    rc.walkableRadius = static_cast<int>(std::ceil(cfg.agent_radius / cs));
    rc.maxEdgeLen = static_cast<int>(cfg.edge_max_len / cs);
    rc.maxSimplificationError = cfg.edge_max_error;
    rc.minRegionArea = cfg.region_min_size * cfg.region_min_size;
    rc.mergeRegionArea = cfg.region_merge_size * cfg.region_merge_size;
    rc.maxVertsPerPoly = cfg.max_verts_per_poly;
    rc.tileSize = ts;
    rc.borderSize = rc.walkableRadius + 3;
    rc.width = ts + rc.borderSize * 2;
    rc.height = ts + rc.borderSize * 2;
    rc.detailSampleDist = cfg.detail_sample_dist < 0.9f ? 0 : cs * cfg.detail_sample_dist;
    rc.detailSampleMaxError = ch * cfg.detail_sample_max_error;
    const float border = rc.borderSize * cs;
    rc.bmin[0] = orig[0] + tx * tcs - border;
    rc.bmin[2] = orig[2] + tz * tcs - border;
    rc.bmax[0] = orig[0] + (tx + 1) * tcs + border;
    rc.bmax[2] = orig[2] + (tz + 1) * tcs + border;

    // The triangles near this tile.
    std::vector<int> ids;
    {
        int cx0 = std::max(0, static_cast<int>(std::floor((rc.bmin[0] - grid.orig[0]) / grid.cell)));
        int cx1 = std::min(grid.w - 1, static_cast<int>(std::floor((rc.bmax[0] - grid.orig[0]) / grid.cell)));
        int cz0 = std::max(0, static_cast<int>(std::floor((rc.bmin[2] - grid.orig[1]) / grid.cell)));
        int cz1 = std::min(grid.h - 1, static_cast<int>(std::floor((rc.bmax[2] - grid.orig[1]) / grid.cell)));
        for (int z = cz0; z <= cz1; ++z)
            for (int x = cx0; x <= cx1; ++x) {
                const auto& c = grid.cells[static_cast<size_t>(z) * grid.w + x];
                ids.insert(ids.end(), c.begin(), c.end());
            }
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    }
    if (ids.empty()) return out;
    std::vector<int> tile_tris;
    tile_tris.reserve(ids.size() * 3);
    float ymin = 1e30f, ymax = -1e30f;
    for (int i : ids) {
        tile_tris.insert(tile_tris.end(), {tris[i].a, tris[i].b, tris[i].c});
        for (int vi : {tris[i].a, tris[i].b, tris[i].c}) {
            ymin = std::min(ymin, verts[vi].y);
            ymax = std::max(ymax, verts[vi].y);
        }
    }
    // The tile's own height range: spans store heights in RC_SPAN_HEIGHT_BITS
    // (8191 cells), too little for a whole zone at fine cell heights. Snap the
    // floor to the cell grid so neighbouring tiles agree on heights.
    rc.bmin[1] = orig[1] + std::floor((ymin - orig[1]) / ch) * ch - ch;
    rc.bmax[1] = ymax + cfg.agent_height + ch;
    // A tile taller than that keeps its top: geometry more than ~8000 cells
    // below the highest surface in the same column of tiles (an unused flat
    // terrain far under a zone, say) is left out.
    const float max_span = (RC_SPAN_MAX_HEIGHT - 64) * ch;
    if (rc.bmax[1] - rc.bmin[1] > max_span) {
        rc.bmin[1] = orig[1] + std::floor((rc.bmax[1] - max_span - orig[1]) / ch) * ch;
        out.clipped = true;
    }
    const int ntris = static_cast<int>(ids.size());

    rcContext ctx(false);
    rcHeightfield* hf = rcAllocHeightfield();
    if (!hf || !rcCreateHeightfield(&ctx, *hf, rc.width, rc.height, rc.bmin, rc.bmax, cs, ch)) {
        rcFreeHeightField(hf);
        return out;
    }
    // (Marked walkable with RC_WALKABLE_AREA; the build gives every polygon flag 1.)
    const float* v = reinterpret_cast<const float*>(verts.data());
    const int nv = static_cast<int>(verts.size());
    std::vector<unsigned char> areas(ntris, 0);
    if (cfg.surface_only) std::fill(areas.begin(), areas.end(), static_cast<unsigned char>(RC_WALKABLE_AREA));
    else rcMarkWalkableTriangles(&ctx, rc.walkableSlopeAngle, v, nv, tile_tris.data(), ntris, areas.data());
    bool ok = rcRasterizeTriangles(&ctx, v, nv, tile_tris.data(), areas.data(), ntris, *hf, rc.walkableClimb);
    // A surface has no walls or ceilings, and its border is not a ledge.
    if (ok && !cfg.surface_only) {
        rcFilterLowHangingWalkableObstacles(&ctx, rc.walkableClimb, *hf);
        rcFilterLedgeSpans(&ctx, rc.walkableHeight, rc.walkableClimb, *hf);
        rcFilterWalkableLowHeightSpans(&ctx, rc.walkableHeight, *hf);
    }
    rcCompactHeightfield* chf = ok ? rcAllocCompactHeightfield() : nullptr;
    ok = chf && rcBuildCompactHeightfield(&ctx, rc.walkableHeight, rc.walkableClimb, *hf, *chf);
    rcFreeHeightField(hf);

    if (ok) {
        // Carve before eroding, so the erosion keeps agents off the carved edges.
        for (const auto& cv : carves) {
            if (cv.bmax[0] < rc.bmin[0] || cv.bmin[0] > rc.bmax[0] ||
                cv.bmax[1] < rc.bmin[2] || cv.bmin[1] > rc.bmax[2]) continue;
            rcMarkConvexPolyArea(&ctx, cv.verts.data(), static_cast<int>(cv.verts.size() / 3),
                                 cv.hmin, cv.hmax, RC_NULL_AREA, *chf);
        }
        ok = rcErodeWalkableArea(&ctx, rc.walkableRadius, *chf);
    }
    if (!ok) {
        rcFreeCompactHeightfield(chf);
        chf = nullptr;
    }
    out.chf = chf;
    return out;
}

// Build one tile's Detour data, or nothing if the tile has no walkable area.
TileData build_tile(const std::vector<NavVertex>& verts, const std::vector<NavTriangle>& tris,
                    const TriGrid& grid, const std::vector<CarveVolume>& carves,
                    const BuildConfig& cfg, int tx, int tz, const float* orig, const float* bmax,
                    const std::vector<uint8_t>* keep = nullptr) {
    TileData out{tx, tz};
    (void)bmax;
    PreparedTile pt = prepare_tile(verts, tris, grid, carves, cfg, tx, tz, orig);
    out.clipped = pt.clipped;
    rcCompactHeightfield* chf = pt.chf;
    const rcConfig& rc = pt.rc;
    const float cs = rc.cs, ch = rc.ch;
    rcContext ctx(false);
    bool ok = chf && rcBuildDistanceField(&ctx, *chf) &&
              rcBuildRegions(&ctx, *chf, rc.borderSize, rc.minRegionArea, rc.mergeRegionArea);
    rcContourSet* cset = ok ? rcAllocContourSet() : nullptr;
    ok = cset && rcBuildContours(&ctx, *chf, rc.maxSimplificationError, rc.maxEdgeLen, *cset);
    rcPolyMesh* pmesh = ok ? rcAllocPolyMesh() : nullptr;
    ok = pmesh && rcBuildPolyMesh(&ctx, *cset, rc.maxVertsPerPoly, *pmesh);
    rcPolyMeshDetail* dmesh = ok ? rcAllocPolyMeshDetail() : nullptr;
    ok = dmesh && rcBuildPolyMeshDetail(&ctx, *pmesh, *chf, rc.detailSampleDist, rc.detailSampleMaxError, *dmesh);
    rcFreeCompactHeightfield(chf);
    rcFreeContourSet(cset);

    if (ok && keep && static_cast<int>(keep->size()) == pmesh->npolys) prune_poly_mesh(*pmesh, *dmesh, *keep);
    if (ok && pmesh->npolys > 0) {
        for (int i = 0; i < pmesh->npolys; ++i) pmesh->flags[i] = 1;
        dtNavMeshCreateParams params;
        std::memset(&params, 0, sizeof(params));
        params.verts = pmesh->verts;
        params.vertCount = pmesh->nverts;
        params.polys = pmesh->polys;
        params.polyAreas = pmesh->areas;
        params.polyFlags = pmesh->flags;
        params.polyCount = pmesh->npolys;
        params.nvp = pmesh->nvp;
        params.detailMeshes = dmesh->meshes;
        params.detailVerts = dmesh->verts;
        params.detailVertsCount = dmesh->nverts;
        params.detailTris = dmesh->tris;
        params.detailTriCount = dmesh->ntris;
        params.walkableHeight = cfg.agent_height;
        params.walkableRadius = cfg.agent_radius;
        params.walkableClimb = cfg.agent_max_climb;
        params.tileX = tx;
        params.tileY = tz;
        params.tileLayer = 0;
        rcVcopy(params.bmin, pmesh->bmin);
        rcVcopy(params.bmax, pmesh->bmax);
        params.cs = cs;
        params.ch = ch;
        params.buildBvTree = true;
        if (dtCreateNavMeshData(&params, &out.data, &out.size)) out.polys = pmesh->npolys;
    }
    rcFreePolyMesh(pmesh);
    rcFreePolyMeshDetail(dmesh);
    return out;
}

int ilog2_ceil(unsigned v) {
    int r = 0;
    while ((1u << r) < v) ++r;
    return r;
}

// A navmesh holding the tiles. Its tile and poly bits fit what was built; 32-bit
// refs leave 22 bits for both (Detour needs at least 10 salt bits). With `own`
// the mesh frees the tile data (on failure too); else it only borrows it.
dtNavMesh* make_navmesh(const std::vector<TileData>& tiles, const float* orig, float tcs, bool own) {
    int max_polys = 1;
    for (const auto& td : tiles) max_polys = std::max(max_polys, td.polys);
    const int poly_bits = ilog2_ceil(static_cast<unsigned>(max_polys));
    const int tile_bits = ilog2_ceil(static_cast<unsigned>(std::max<size_t>(1, tiles.size())));
    auto fail = [&](const std::string& why) {
        if (own) for (const auto& td : tiles) dtFree(td.data);
        throw std::runtime_error(why);
    };
    if (tile_bits + poly_bits > 22) {
        if (own) for (const auto& td : tiles) dtFree(td.data);
        throw TooManyTiles("navmesh too large for 32-bit refs: " + std::to_string(tiles.size()) +
                           " tiles, up to " + std::to_string(max_polys) + " polys per tile; use larger tiles");
    }
    dtNavMeshParams np;
    std::memset(&np, 0, sizeof(np));
    rcVcopy(np.orig, orig);
    np.tileWidth = tcs;
    np.tileHeight = tcs;
    np.maxTiles = 1 << tile_bits;
    np.maxPolys = 1 << poly_bits;
    dtNavMesh* mesh = dtAllocNavMesh();
    if (!mesh || dtStatusFailed(mesh->init(&np))) {
        dtFreeNavMesh(mesh);
        fail("failed to initialize navmesh");
    }
    for (const auto& td : tiles)
        if (dtStatusFailed(mesh->addTile(td.data, td.size, own ? DT_TILE_FREE_DATA : 0, 0, nullptr)) && own)
            dtFree(td.data);
    return mesh;
}

} // namespace

dtNavMesh* build_navmesh(const ZoneGeometry& geo, const BuildConfig& cfg) {
    std::vector<NavVertex> verts;
    std::vector<NavTriangle> tris;
    float bmin[3], bmax[3];
    geo.merge(verts, tris, bmin, bmax);
    if (verts.empty() || tris.empty()) throw std::runtime_error("No geometry to build navmesh from");

    const float tcs = cfg.tile_size * cfg.cell_size;
    float orig[3] = {bmin[0], bmin[1], bmin[2]};
    if (cfg.has_origin) {
        orig[0] = cfg.origin[0];
        orig[2] = cfg.origin[2];
        orig[1] = std::min(bmin[1], cfg.origin[1]);
    }
    // Tiles from the origin to the far edge of the geometry (none before the origin).
    float far_x = bmax[0], far_z = bmax[2];
    if (cfg.has_limit) {
        far_x = std::min(far_x, cfg.limit[0]);
        far_z = std::min(far_z, cfg.limit[2]);
    }
    const int gw = std::max(1, static_cast<int>(std::ceil((far_x - orig[0]) / tcs - 1e-3f)));
    const int gh = std::max(1, static_cast<int>(std::ceil((far_z - orig[2]) / tcs - 1e-3f)));
    const TriGrid grid = bucket(verts, tris, orig, tcs, gw, gh);
    const auto carves = carve_volumes(geo, cfg.agent_max_climb);

    std::cerr << "Building navmesh: " << gw << "x" << gh << " tiles, " << tris.size() << " triangles, "
              << carves.size() << " carve volumes\n";

    std::vector<TileData> built;
    std::mutex mu;
    std::atomic<int> next{0};
    std::atomic<int> clipped{0};
    std::unordered_set<int64_t> mask;
    for (const auto& [x, z] : cfg.tile_mask) mask.insert(static_cast<int64_t>(z) << 32 | x);
    int nthreads = cfg.threads > 0 ? cfg.threads : static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    std::vector<std::thread> pool;
    for (int t = 0; t < nthreads; ++t) {
        pool.emplace_back([&] {
            for (int i = next++; i < gw * gh; i = next++) {
                if (!mask.empty() && !mask.count(static_cast<int64_t>(i / gw) << 32 | (i % gw))) continue;
                TileData td = build_tile(verts, tris, grid, carves, cfg, i % gw, i / gw, orig, bmax);
                if (td.clipped) ++clipped;
                if (td.data) {
                    std::lock_guard<std::mutex> lock(mu);
                    built.push_back(td);
                }
            }
        });
    }
    for (auto& th : pool) th.join();
    std::sort(built.begin(), built.end(), [](const TileData& a, const TileData& b) {
        return a.tz != b.tz ? a.tz < b.tz : a.tx < b.tx;
    });

    const bool do_prune = cfg.prune && !geo.seeds.empty();
    // The terrain's extent within the grid: where "the outside" of a zone is.
    bool crop = false;
    float edge_min[2] = {0, 0}, edge_max[2] = {0, 0};
    if (cfg.crop && !geo.objects.empty() && geo.objects[0].source == "terrain" && geo.objects[0].geometry &&
        !geo.objects[0].triangles.empty()) {
        const auto& t = geo.objects[0];
        edge_min[0] = edge_min[1] = 1e30f;
        edge_max[0] = edge_max[1] = -1e30f;
        // The whole heightmap, unused parts included.
        for (const auto& v : t.vertices) {
            edge_min[0] = std::min(edge_min[0], v.x); edge_max[0] = std::max(edge_max[0], v.x);
            edge_min[1] = std::min(edge_min[1], v.z); edge_max[1] = std::max(edge_max[1], v.z);
        }
        edge_min[0] = std::max(edge_min[0], orig[0]);
        edge_min[1] = std::max(edge_min[1], orig[2]);
        edge_max[0] = std::min(edge_max[0], orig[0] + gw * tcs);
        edge_max[1] = std::min(edge_max[1], orig[2] + gh * tcs);
        crop = edge_min[0] < edge_max[0] && edge_min[1] < edge_max[1];
    }
    if (do_prune || crop) {
        // Which polygons to keep, worked out on a mesh that borrows the tile data.
        dtNavMesh* tmp = make_navmesh(built, orig, tcs, false);
        const dtNavMesh* ctmp = tmp;
        dtNavMeshQuery* q = dtAllocNavMeshQuery();
        q->init(tmp, 64);
        dtQueryFilter filter;
        std::vector<std::vector<uint8_t>> reach(tmp->getMaxTiles());
        for (int i = 0; i < tmp->getMaxTiles(); ++i) {
            const dtMeshTile* t = ctmp->getTile(i);
            if (t && t->header) reach[i].assign(t->header->polyCount, do_prune ? 0 : 1);
        }
        unsigned salt, it, ip;
        // Every polygon linked to `start` (by Detour links), as refs.
        auto flood = [&](dtPolyRef start, std::vector<std::vector<uint8_t>>& mark, uint8_t from, uint8_t to) {
            std::vector<dtPolyRef> out, stack{start};
            tmp->decodePolyId(start, salt, it, ip);
            mark[it][ip] = to;
            while (!stack.empty()) {
                const dtPolyRef r = stack.back();
                stack.pop_back();
                out.push_back(r);
                const dtMeshTile* tile = nullptr;
                const dtPoly* poly = nullptr;
                tmp->getTileAndPolyByRefUnsafe(r, &tile, &poly);
                for (unsigned l = poly->firstLink; l != DT_NULL_LINK; l = tile->links[l].next) {
                    const dtPolyRef nref = tile->links[l].ref;
                    if (!nref) continue;
                    tmp->decodePolyId(nref, salt, it, ip);
                    if (mark[it][ip] == from) {
                        mark[it][ip] = to;
                        stack.push_back(nref);
                    }
                }
            }
            return out;
        };
        auto nearest = [&](const NavVertex& sp) {
            const float p[3] = {sp.x, sp.y, sp.z};
            dtPolyRef ref = 0;
            float np[3];
            if (dtStatusFailed(q->findNearestPoly(p, cfg.seed_extent, &filter, &ref, np))) ref = 0;
            return ref;
        };
        int seeded = 0;
        if (do_prune)
            for (const auto& sp : geo.seeds) {
                const dtPolyRef ref = nearest(sp);
                if (!ref) continue;
                tmp->decodePolyId(ref, salt, it, ip);
                if (reach[it][ip]) continue;
                ++seeded;
                flood(ref, reach, 0, 1);
            }
        int cropped = 0;
        if (crop) {
            // Drop the islands that run out to the edge of the terrain with
            // nothing placed on them: the land beyond a zone's boundary walls.
            const float margin = cfg.agent_radius + 4 * cfg.cell_size + 1.0f;
            // Polygons under the zone's spawn point and its placed objects: an
            // island holding one is part of the play area.
            std::unordered_set<dtPolyRef> seeded_polys;
            for (const auto& sp : geo.seeds)
                if (const dtPolyRef r = nearest(sp)) seeded_polys.insert(r);
            std::vector<std::vector<uint8_t>> seen(reach.size());
            for (size_t i = 0; i < reach.size(); ++i) seen[i].assign(reach[i].size(), 0);
            for (int ti = 0; ti < tmp->getMaxTiles(); ++ti) {
                const dtMeshTile* t = ctmp->getTile(ti);
                if (!t || !t->header) continue;
                for (int p = 0; p < t->header->polyCount; ++p) {
                    if (seen[ti][p] || !reach[ti][p]) continue;
                    const auto island = flood(ctmp->getPolyRefBase(t) | dtPolyRef(p), seen, 0, 1);
                    bool edge = false, has_seed = false;
                    for (const dtPolyRef r : island) {
                        if (seeded_polys.count(r)) has_seed = true;
                        const dtMeshTile* tile = nullptr;
                        const dtPoly* poly = nullptr;
                        tmp->getTileAndPolyByRefUnsafe(r, &tile, &poly);
                        for (int v = 0; v < poly->vertCount && !edge; ++v) {
                            const float* pv = &tile->verts[poly->verts[v] * 3];
                            edge = pv[0] <= edge_min[0] + margin || pv[0] >= edge_max[0] - margin ||
                                   pv[2] <= edge_min[1] + margin || pv[2] >= edge_max[1] - margin;
                        }
                    }
                    if (!edge || has_seed) continue;
                    for (const dtPolyRef r : island) {
                        tmp->decodePolyId(r, salt, it, ip);
                        reach[it][ip] = 0;
                    }
                    cropped += static_cast<int>(island.size());
                }
            }
        }
        // Keep whole tiles, rebuild partly reached ones without the rest.
        std::vector<TileData> kept;
        std::vector<std::pair<TileData, std::vector<uint8_t>>> partial;
        for (auto& td : built) {
            const dtMeshTile* t = ctmp->getTileAt(td.tx, td.tz, 0);
            const auto& mask = reach[ctmp->decodePolyIdTile(ctmp->getPolyRefBase(t))];
            const int n = static_cast<int>(std::count(mask.begin(), mask.end(), 1));
            if (n == static_cast<int>(mask.size())) kept.push_back(td);
            else if (n == 0) dtFree(td.data);
            else partial.emplace_back(td, mask);
        }
        dtFreeNavMeshQuery(q);
        dtFreeNavMesh(tmp);
        std::atomic<size_t> pnext{0};
        pool.clear();
        for (int t = 0; t < nthreads; ++t) {
            pool.emplace_back([&] {
                for (size_t i = pnext++; i < partial.size(); i = pnext++) {
                    auto& [old, mask] = partial[i];
                    TileData td = build_tile(verts, tris, grid, carves, cfg, old.tx, old.tz, orig, bmax, &mask);
                    dtFree(old.data);
                    if (td.data) {
                        std::lock_guard<std::mutex> lock(mu);
                        kept.push_back(td);
                    }
                }
            });
        }
        for (auto& th : pool) th.join();
        if (do_prune) std::cerr << "Pruned to what " << seeded << " of " << geo.seeds.size() << " seeds reach\n";
        if (crop) std::cerr << "Cropped " << cropped << " polygons beyond the zone's edge\n";
        std::cerr << "Kept " << kept.size() << " of " << built.size() << " tiles (" << partial.size() << " rebuilt)\n";
        built = std::move(kept);
        std::sort(built.begin(), built.end(), [](const TileData& a, const TileData& b) {
            return a.tz != b.tz ? a.tz < b.tz : a.tx < b.tx;
        });
    }

    dtNavMesh* navmesh = make_navmesh(built, orig, tcs, true);
    std::cerr << "Built " << built.size() << " tiles of " << gw * gh << "\n";
    if (clipped)
        std::cerr << "  " << clipped << " tiles spanned more height than Recast can hold; only their top "
                  << (RC_SPAN_MAX_HEIGHT - 64) * cfg.cell_height << " m was used\n";
    return navmesh;
}

TileCacheInfo build_tilecache(const ZoneGeometry& geo, const BuildConfig& cfg, int max_obstacles,
                              const std::filesystem::path& out_path) {
    std::vector<NavVertex> verts;
    std::vector<NavTriangle> tris;
    float bmin[3], bmax[3];
    geo.merge(verts, tris, bmin, bmax);
    if (verts.empty() || tris.empty()) throw std::runtime_error("No geometry to build navmesh from");
    if (cfg.tile_size > 255) throw std::runtime_error("TileCache layers hold at most 255 cells a side");

    const float tcs = cfg.tile_size * cfg.cell_size;
    float orig[3] = {bmin[0], bmin[1], bmin[2]};
    if (cfg.has_origin) {
        orig[0] = cfg.origin[0];
        orig[2] = cfg.origin[2];
        orig[1] = std::min(bmin[1], cfg.origin[1]);
    }
    float far_x = bmax[0], far_z = bmax[2];
    if (cfg.has_limit) {
        far_x = std::min(far_x, cfg.limit[0]);
        far_z = std::min(far_z, cfg.limit[2]);
    }
    const int gw = std::max(1, static_cast<int>(std::ceil((far_x - orig[0]) / tcs - 1e-3f)));
    const int gh = std::max(1, static_cast<int>(std::ceil((far_z - orig[2]) / tcs - 1e-3f)));
    const TriGrid grid = bucket(verts, tris, orig, tcs, gw, gh);
    const auto carves = carve_volumes(geo, cfg.agent_max_climb);
    if (cfg.prune || (cfg.crop && cfg.tile_mask.empty()))
        std::cerr << "Note: TileCache output is not cropped or pruned; use --like for the shipped tile set\n";

    struct Layer { int tx, tz, layer; unsigned char* data; int size; };
    std::vector<Layer> layers;
    std::mutex mu;
    std::atomic<int> next{0};
    std::unordered_set<int64_t> mask;
    for (const auto& [x, z] : cfg.tile_mask) mask.insert(static_cast<int64_t>(z) << 32 | x);
    const int nthreads =
        cfg.threads > 0 ? cfg.threads : static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    std::vector<std::thread> pool;
    for (int t = 0; t < nthreads; ++t) {
        pool.emplace_back([&] {
            FastLzCompressor comp;
            rcContext ctx(false);
            for (int i = next++; i < gw * gh; i = next++) {
                const int tx = i % gw, tz = i / gw;
                if (!mask.empty() && !mask.count(static_cast<int64_t>(tz) << 32 | tx)) continue;
                PreparedTile pt = prepare_tile(verts, tris, grid, carves, cfg, tx, tz, orig);
                if (!pt.chf) continue;
                rcHeightfieldLayerSet* lset = rcAllocHeightfieldLayerSet();
                if (lset && rcBuildHeightfieldLayers(&ctx, *pt.chf, pt.rc.borderSize, pt.rc.walkableHeight, *lset)) {
                    for (int l = 0; l < lset->nlayers; ++l) {
                        const rcHeightfieldLayer& hl = lset->layers[l];
                        dtTileCacheLayerHeader header;
                        std::memset(&header, 0, sizeof(header));
                        header.magic = DT_TILECACHE_MAGIC;
                        header.version = DT_TILECACHE_VERSION;
                        header.tx = tx;
                        header.ty = tz;
                        header.tlayer = l;
                        rcVcopy(header.bmin, hl.bmin);
                        rcVcopy(header.bmax, hl.bmax);
                        header.width = static_cast<unsigned char>(hl.width);
                        header.height = static_cast<unsigned char>(hl.height);
                        header.minx = static_cast<unsigned char>(hl.minx);
                        header.maxx = static_cast<unsigned char>(hl.maxx);
                        header.miny = static_cast<unsigned char>(hl.miny);
                        header.maxy = static_cast<unsigned char>(hl.maxy);
                        header.hmin = static_cast<unsigned short>(hl.hmin);
                        header.hmax = static_cast<unsigned short>(hl.hmax);
                        unsigned char* data = nullptr;
                        int size = 0;
                        if (dtStatusFailed(dtBuildTileCacheLayer(&comp, &header, hl.heights, hl.areas, hl.cons,
                                                                 &data, &size)))
                            continue;
                        std::lock_guard<std::mutex> lock(mu);
                        layers.push_back({tx, tz, l, data, size});
                    }
                }
                rcFreeHeightfieldLayerSet(lset);
                rcFreeCompactHeightfield(pt.chf);
            }
        });
    }
    for (auto& th : pool) th.join();
    std::sort(layers.begin(), layers.end(), [](const Layer& a, const Layer& b) {
        return std::tie(a.tz, a.tx, a.layer) < std::tie(b.tz, b.tx, b.layer);
    });

    TileCacheInfo info;
    info.layers = static_cast<int>(layers.size());
    info.max_obstacles = max_obstacles;
    std::map<std::pair<int, int>, int> per_tile;
    for (const auto& l : layers) {
        info.bytes += l.size;
        info.max_layers_per_tile = std::max(info.max_layers_per_tile, ++per_tile[{l.tx, l.tz}]);
    }
    info.tiles = static_cast<int>(per_tile.size());

    // Tile refs: enough tile bits for every layer, the rest of 22 bits for
    // polygons (32-bit refs, as DarkflameServer's Detour uses; checked below
    // against the polygons each layer builds).
    const int tile_bits = ilog2_ceil(static_cast<unsigned>(std::max(1, info.layers)));
    dtNavMeshParams np;
    std::memset(&np, 0, sizeof(np));
    rcVcopy(np.orig, orig);
    np.tileWidth = tcs;
    np.tileHeight = tcs;
    np.maxTiles = 1 << tile_bits;
    np.maxPolys = 1 << (22 - tile_bits);
    if (tile_bits > 21) {
        for (auto& l : layers) dtFree(l.data);
        throw std::runtime_error("too many layers for 32-bit refs: " + std::to_string(info.layers));
    }

    dtTileCacheParams tp;
    std::memset(&tp, 0, sizeof(tp));
    rcVcopy(tp.orig, orig);
    tp.cs = cfg.cell_size;
    tp.ch = cfg.cell_height;
    tp.width = cfg.tile_size;
    tp.height = cfg.tile_size;
    tp.walkableHeight = cfg.agent_height;
    tp.walkableRadius = cfg.agent_radius;
    tp.walkableClimb = cfg.agent_max_climb;
    tp.maxSimplificationError = cfg.edge_max_error;
    tp.maxTiles = np.maxTiles;
    tp.maxObstacles = max_obstacles;

    dtTileCacheAlloc alloc;
    FastLzCompressor comp;
    FlagsMeshProcess proc;
    dtTileCache* cache = dtAllocTileCache();
    if (!cache || dtStatusFailed(cache->init(&tp, &alloc, &comp, &proc))) {
        dtFreeTileCache(cache);
        for (auto& l : layers) dtFree(l.data);
        throw std::runtime_error("tile cache init failed");
    }
    for (auto& l : layers)
        if (dtStatusFailed(cache->addTile(l.data, l.size, DT_COMPRESSEDTILE_FREE_DATA, nullptr))) dtFree(l.data);
    try {
        // Build every layer as the server will, to check it fits the refs.
        dtNavMesh* check = dtAllocNavMesh();
        if (!check || dtStatusFailed(check->init(&np))) {
            dtFreeNavMesh(check);
            throw std::runtime_error("navmesh init failed");
        }
        // A layer whose regions have more than DT_LAYER_MAX_NEIS (16) neighbours
        // makes Recast v1.6.0's dtBuildTileCacheRegions write past its
        // neighbour array (heap corruption, in the server too). The patched copy
        // built here fails such a layer instead (patches/recast-tilecache-
        // region-neighbours.patch); a set with one is refused, as a server with
        // the stock library would corrupt its heap building it.
        int failed = 0;
        for (int i = 0; i < cache->getTileCount(); ++i) {
            const dtCompressedTile* t = cache->getTile(i);
            if (t && t->header && dtStatusFailed(cache->buildNavMeshTile(cache->getTileRef(t), check))) ++failed;
        }
        if (failed) {
            dtFreeNavMesh(check);
            throw std::runtime_error(std::to_string(failed) + " TileCache layers fail to build (too many regions or "
                                     "region neighbours in a layer); use a smaller tile size");
        }
        const dtNavMesh* ccheck = check;
        for (int i = 0; i < check->getMaxTiles(); ++i) {
            const dtMeshTile* t = ccheck->getTile(i);
            if (t && t->header) info.max_polys_per_layer = std::max(info.max_polys_per_layer, t->header->polyCount);
        }
        dtFreeNavMesh(check);
        if (info.max_polys_per_layer > np.maxPolys)
            throw std::runtime_error("a layer has " + std::to_string(info.max_polys_per_layer) +
                                     " polygons, more than 32-bit refs leave room for (" +
                                     std::to_string(np.maxPolys) + " with " + std::to_string(info.layers) +
                                     " layers)");
        write_tilecache(cache, np, out_path);
    } catch (...) {
        dtFreeTileCache(cache);
        throw;
    }
    dtFreeTileCache(cache);
    std::cerr << "Built " << info.layers << " layers in " << info.tiles << " of " << gw * gh << " tiles (up to "
              << info.max_layers_per_tile << " a tile, " << info.max_polys_per_layer << " polygons a layer of "
              << np.maxPolys << "), " << info.bytes << " bytes compressed\n";
    return info;
}

BuildConfig config_like(const std::filesystem::path& shipped_bin, const BuildConfig& base) {
    MsetFile mset = read_mset_raw(shipped_bin);
    if (mset.tiles.empty()) throw std::runtime_error("No tiles in " + shipped_bin.string());
    BuildConfig cfg = base;
    cfg.has_limit = true;
    cfg.limit[0] = cfg.limit[2] = -1e30f;
    // The shipped tiles already carry the zone's cropping.
    cfg.crop = false;
    cfg.tile_mask.clear();
    std::map<std::tuple<float, float, float>, int> agents;
    float quant = 0;
    for (const auto& t : mset.tiles) {
        if (t.data.size() < sizeof(dtMeshHeader)) continue;
        dtMeshHeader h;
        std::memcpy(&h, t.data.data(), sizeof(h));
        agents[{h.walkableHeight, h.walkableRadius, h.walkableClimb}] += 1;
        cfg.tile_mask.emplace_back(h.x, h.y);
        cfg.limit[0] = std::max(cfg.limit[0], h.bmax[0]);
        cfg.limit[2] = std::max(cfg.limit[2], h.bmax[2]);
        quant = h.bvQuantFactor;
    }
    auto best = std::max_element(agents.begin(), agents.end(),
                                 [](const auto& a, const auto& b) { return a.second < b.second; });
    cfg.agent_height = std::get<0>(best->first);
    cfg.agent_radius = std::get<1>(best->first);
    cfg.agent_max_climb = std::get<2>(best->first);
    if (quant > 0) cfg.cell_size = 1.0f / quant;
    cfg.tile_size = static_cast<int>(std::lround(mset.params.tileWidth / cfg.cell_size));
    cfg.has_origin = true;
    cfg.origin[0] = mset.params.orig[0];
    cfg.origin[1] = mset.params.orig[1];
    cfg.origin[2] = mset.params.orig[2];
    return cfg;
}

NavmeshStats get_navmesh_stats(const dtNavMesh* mesh) {
    NavmeshStats stats;
    if (!mesh) return stats;
    for (int i = 0; i < mesh->getMaxTiles(); ++i) {
        const dtMeshTile* tile = mesh->getTile(i);
        if (!tile || !tile->header) continue;
        stats.total_tiles++;
        stats.total_polys += tile->header->polyCount;
        stats.total_verts += tile->header->vertCount;
    }
    return stats;
}

} // namespace navmesh
