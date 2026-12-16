#include "navmesh_stats.h"

#include <DetourNavMesh.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace navmesh {

namespace {

template <typename F>
void for_each_poly(const dtNavMesh* mesh, F&& f) {
    for (int i = 0; i < mesh->getMaxTiles(); ++i) {
        const dtMeshTile* tile = mesh->getTile(i);
        if (!tile || !tile->header) continue;
        for (int p = 0; p < tile->header->polyCount; ++p) {
            const dtPoly& poly = tile->polys[p];
            if (poly.getType() != DT_POLYTYPE_GROUND) continue;
            f(tile, poly);
        }
    }
}

double poly_area(const dtMeshTile* tile, const dtPoly& poly) {
    double a = 0;
    for (int i = 0, j = poly.vertCount - 1; i < poly.vertCount; j = i++) {
        const float* vi = &tile->verts[poly.verts[i] * 3];
        const float* vj = &tile->verts[poly.verts[j] * 3];
        a += double(vj[0]) * vi[2] - double(vi[0]) * vj[2];
    }
    return std::abs(a) * 0.5;
}

} // namespace

MeshSummary summarize(const dtNavMesh* mesh) {
    MeshSummary s;
    if (!mesh) return s;
    const dtNavMeshParams* np = mesh->getParams();
    std::copy(np->orig, np->orig + 3, s.orig);
    s.tile_width = np->tileWidth;
    s.max_tiles = np->maxTiles;
    s.max_polys = np->maxPolys;
    bool first = true;
    for (int i = 0; i < mesh->getMaxTiles(); ++i) {
        const dtMeshTile* tile = mesh->getTile(i);
        if (!tile || !tile->header) continue;
        const dtMeshHeader* h = tile->header;
        s.tiles++;
        s.polys += h->polyCount;
        s.verts += h->vertCount;
        s.max_polys_per_tile = std::max(s.max_polys_per_tile, h->polyCount);
        if (h->bvQuantFactor > 0) s.cell_size = 1.0f / h->bvQuantFactor;
        s.agents[{h->walkableHeight, h->walkableRadius, h->walkableClimb}] += 1;
        for (int k = 0; k < 3; ++k) {
            s.bmin[k] = first ? h->bmin[k] : std::min(s.bmin[k], h->bmin[k]);
            s.bmax[k] = first ? h->bmax[k] : std::max(s.bmax[k], h->bmax[k]);
        }
        first = false;
    }
    for_each_poly(mesh, [&](const dtMeshTile* t, const dtPoly& p) { s.area += poly_area(t, p); });
    return s;
}

Footprint footprint(const dtNavMesh* mesh, const float* bmin, const float* bmax, float cell) {
    Footprint fp;
    fp.cell = cell;
    fp.orig[0] = bmin[0];
    fp.orig[1] = bmin[2];
    fp.w = std::max(1, int(std::ceil((bmax[0] - bmin[0]) / cell)));
    fp.h = std::max(1, int(std::ceil((bmax[2] - bmin[2]) / cell)));
    fp.cells.assign(size_t(fp.w) * fp.h, 0);
    for_each_poly(mesh, [&](const dtMeshTile* tile, const dtPoly& poly) {
        float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
        for (int i = 0; i < poly.vertCount; ++i) {
            const float* v = &tile->verts[poly.verts[i] * 3];
            x0 = std::min(x0, v[0]); x1 = std::max(x1, v[0]);
            z0 = std::min(z0, v[2]); z1 = std::max(z1, v[2]);
        }
        int cx0 = std::max(0, int(std::floor((x0 - fp.orig[0]) / cell)));
        int cx1 = std::min(fp.w - 1, int(std::floor((x1 - fp.orig[0]) / cell)));
        int cz0 = std::max(0, int(std::floor((z0 - fp.orig[1]) / cell)));
        int cz1 = std::min(fp.h - 1, int(std::floor((z1 - fp.orig[1]) / cell)));
        for (int cz = cz0; cz <= cz1; ++cz) {
            const float pz = fp.orig[1] + (cz + 0.5f) * cell;
            for (int cx = cx0; cx <= cx1; ++cx) {
                const float px = fp.orig[0] + (cx + 0.5f) * cell;
                bool in = false;
                for (int i = 0, j = poly.vertCount - 1; i < poly.vertCount; j = i++) {
                    const float* vi = &tile->verts[poly.verts[i] * 3];
                    const float* vj = &tile->verts[poly.verts[j] * 3];
                    if (((vi[2] > pz) != (vj[2] > pz)) &&
                        (px < (vj[0] - vi[0]) * (pz - vi[2]) / (vj[2] - vi[2]) + vi[0]))
                        in = !in;
                }
                if (in) fp.cells[size_t(cz) * fp.w + cx] = 1;
            }
        }
    });
    return fp;
}

Overlap compare_footprints(const dtNavMesh* a, const dtNavMesh* b, float cell) {
    MeshSummary sa = summarize(a), sb = summarize(b);
    float bmin[3], bmax[3];
    for (int k = 0; k < 3; ++k) {
        bmin[k] = std::min(sa.bmin[k], sb.bmin[k]);
        bmax[k] = std::max(sa.bmax[k], sb.bmax[k]);
    }
    Footprint fa = footprint(a, bmin, bmax, cell), fb = footprint(b, bmin, bmax, cell);
    Overlap o;
    for (size_t i = 0; i < fa.cells.size(); ++i) {
        if (fa.cells[i] && fb.cells[i]) o.both++;
        else if (fa.cells[i]) o.only_a++;
        else if (fb.cells[i]) o.only_b++;
    }
    return o;
}

std::vector<Island> islands(const dtNavMesh* mesh) {
    std::vector<Island> out;
    if (!mesh) return out;
    std::vector<std::vector<uint8_t>> seen(mesh->getMaxTiles());
    for (int i = 0; i < mesh->getMaxTiles(); ++i) {
        const dtMeshTile* t = mesh->getTile(i);
        if (t && t->header) seen[i].assign(t->header->polyCount, 0);
    }
    std::vector<dtPolyRef> stack;
    for (int i = 0; i < mesh->getMaxTiles(); ++i) {
        const dtMeshTile* t = mesh->getTile(i);
        if (!t || !t->header) continue;
        for (int p = 0; p < t->header->polyCount; ++p) {
            if (seen[i][p] || t->polys[p].getType() != DT_POLYTYPE_GROUND) continue;
            Island isl;
            bool first = true;
            seen[i][p] = 1;
            stack.push_back(mesh->getPolyRefBase(t) | dtPolyRef(p));
            while (!stack.empty()) {
                const dtPolyRef ref = stack.back();
                stack.pop_back();
                const dtMeshTile* tile = nullptr;
                const dtPoly* poly = nullptr;
                mesh->getTileAndPolyByRefUnsafe(ref, &tile, &poly);
                isl.polys++;
                isl.area += poly_area(tile, *poly);
                for (int v = 0; v < poly->vertCount; ++v) {
                    const float* pv = &tile->verts[poly->verts[v] * 3];
                    for (int k = 0; k < 3; ++k) {
                        isl.bmin[k] = first ? pv[k] : std::min(isl.bmin[k], pv[k]);
                        isl.bmax[k] = first ? pv[k] : std::max(isl.bmax[k], pv[k]);
                    }
                    first = false;
                }
                for (unsigned l = poly->firstLink; l != DT_NULL_LINK; l = tile->links[l].next) {
                    const dtPolyRef nref = tile->links[l].ref;
                    if (!nref) continue;
                    unsigned salt, it, ip;
                    mesh->decodePolyId(nref, salt, it, ip);
                    if (it < seen.size() && ip < seen[it].size() && !seen[it][ip]) {
                        seen[it][ip] = 1;
                        stack.push_back(nref);
                    }
                }
            }
            out.push_back(isl);
        }
    }
    std::sort(out.begin(), out.end(), [](const Island& a, const Island& b) { return a.area > b.area; });
    return out;
}

void write_footprint_ppm(const dtNavMesh* a, const dtNavMesh* b, float cell, const std::string& path) {
    MeshSummary sa = summarize(a), sb = summarize(b);
    float bmin[3], bmax[3];
    for (int k = 0; k < 3; ++k) {
        bmin[k] = std::min(sa.bmin[k], sb.bmin[k]);
        bmax[k] = std::max(sa.bmax[k], sb.bmax[k]);
    }
    Footprint fa = footprint(a, bmin, bmax, cell), fb = footprint(b, bmin, bmax, cell);
    std::ofstream f(path, std::ios::binary);
    f << "P6\n" << fa.w << " " << fa.h << "\n255\n";
    for (int z = fa.h - 1; z >= 0; --z)
        for (int x = 0; x < fa.w; ++x) {
            const bool ia = fa.cells[size_t(z) * fa.w + x], ib = fb.cells[size_t(z) * fa.w + x];
            unsigned char px[3] = {20, 20, 24};
            if (ia && ib) px[0] = px[1] = px[2] = 170;
            else if (ia) { px[0] = 230; px[1] = 50; px[2] = 50; }
            else if (ib) { px[0] = 60; px[1] = 110; px[2] = 240; }
            f.write(reinterpret_cast<const char*>(px), 3);
        }
}

std::string describe(const MeshSummary& s) {
    std::ostringstream o;
    o.setf(std::ios::fixed);
    o.precision(2);
    o << "tiles " << s.tiles << ", polys " << s.polys << " (max " << s.max_polys_per_tile << "/tile), verts "
      << s.verts << ", area " << s.area << " m2\n";
    o << "  bounds (" << s.bmin[0] << ", " << s.bmin[1] << ", " << s.bmin[2] << ") - (" << s.bmax[0] << ", "
      << s.bmax[1] << ", " << s.bmax[2] << ")\n";
    o << "  params orig (" << s.orig[0] << ", " << s.orig[1] << ", " << s.orig[2] << ") tileWidth "
      << s.tile_width << " maxTiles " << s.max_tiles << " maxPolys " << s.max_polys << " cell " << s.cell_size
      << "\n";
    for (const auto& [k, n] : s.agents)
        o << "  agent h " << std::get<0>(k) << " r " << std::get<1>(k) << " climb " << std::get<2>(k) << ": "
          << n << " tiles\n";
    return o.str();
}

} // namespace navmesh
