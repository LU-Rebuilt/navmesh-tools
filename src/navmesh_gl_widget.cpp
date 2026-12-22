// navmesh_gl_widget.cpp — Navmesh editor GL viewport.
// Subclasses BaseGLViewport for shared rendering, adding navmesh overlay.

#include "navmesh_gl_widget.h"
#include "gl_helpers.h"
#include "ray_pick.h"
#include "zone_edits.h"

#include <DetourNavMesh.h>
#include <QOpenGLFunctions>
#include <cmath>
#include <algorithm>

namespace navmesh_editor {

using gl_viewport::RenderMesh;

NavmeshGLWidget::NavmeshGLWidget(QWidget* parent) : BaseGLViewport(parent) {}

void NavmeshGLWidget::clear() {
    clearMeshes();
    navMeshes_.clear();
    refMeshes_.clear();
    clearPath();
    stats_ = {};
    terrainIdx_ = -1;
    emit statsChanged();
}

// ---------------------------------------------------------------------------
// Source geometry
// ---------------------------------------------------------------------------

void NavmeshGLWidget::loadSourceGeometry(const navmesh::ZoneGeometry& geo) {
    clearMeshes();
    terrainIdx_ = -1;

    static const float terrainColor[] = {0.5f, 0.4f, 0.3f, 0.25f};
    static const float terrainWire[]  = {0.6f, 0.5f, 0.4f};
    static const float hkxColor[]     = {0.6f, 0.6f, 0.6f, 0.25f};
    static const float hkxWire[]      = {0.5f, 0.5f, 0.5f};
    static const float nifColor[]     = {0.4f, 0.5f, 0.6f, 0.25f};
    static const float nifWire[]      = {0.5f, 0.6f, 0.7f};
    static const float primColor[]    = {0.7f, 0.7f, 0.3f, 0.3f};
    static const float primWire[]     = {0.8f, 0.8f, 0.4f};

    for (size_t i = 0; i < geo.objects.size(); ++i) {
        const auto& obj = geo.objects[i];
        const float* col = hkxColor;
        const float* wire = hkxWire;
        if (obj.source == "terrain") { col = terrainColor; wire = terrainWire; terrainIdx_ = static_cast<int>(i); }
        else if (obj.source == "nif") { col = nifColor; wire = nifWire; }
        else if (obj.source == "primitive") { col = primColor; wire = primWire; }

        RenderMesh rm;
        std::copy(col, col + 4, rm.color);
        std::copy(wire, wire + 3, rm.wireColor);
        rm.label = obj.label;
        rm.vertices.reserve(obj.vertices.size() * 3);
        for (const auto& v : obj.vertices) { rm.vertices.push_back(v.x); rm.vertices.push_back(v.y); rm.vertices.push_back(v.z); }
        rm.indices.reserve(obj.triangles.size() * 3);
        for (const auto& tri : obj.triangles) { rm.indices.push_back(tri.a); rm.indices.push_back(tri.b); rm.indices.push_back(tri.c); }
        addMesh(std::move(rm));
        setObjectRole(static_cast<int>(i), obj);
    }

    // Auto-hide terrain if far from objects
    if (terrainIdx_ >= 0 && !terrainOverlapsObjects())
        setMeshVisible(terrainIdx_, false);

    stats_.source_objects = static_cast<int>(geo.objects.size());
    stats_.terrain_tris = geo.terrain_tris;
    stats_.hkx_tris = geo.hkx_tris;
    stats_.nif_tris = geo.nif_tris;
    stats_.prim_tris = geo.prim_tris;
    stats_.source_triangles = geo.terrain_tris + geo.hkx_tris + geo.nif_tris + geo.prim_tris;

    fitToVisible();
    emit statsChanged();
}

void NavmeshGLWidget::setObjectRole(int idx, const navmesh::ObjectGeo& obj) {
    if (idx < 0 || idx >= meshCount()) return;
    auto& rm = meshes_[idx];
    float c[4];
    float w[3];
    if (obj.geometry && obj.carve) { c[0]=0.9f; c[1]=0.55f; c[2]=0.1f; c[3]=0.35f; w[0]=1.0f; w[1]=0.6f; w[2]=0.2f; }
    else if (obj.carve) { c[0]=0.9f; c[1]=0.15f; c[2]=0.15f; c[3]=0.12f; w[0]=1.0f; w[1]=0.3f; w[2]=0.3f; }
    else if (!obj.geometry) { c[0]=0.4f; c[1]=0.4f; c[2]=0.4f; c[3]=0.05f; w[0]=0.3f; w[1]=0.3f; w[2]=0.3f; }
    else if (obj.source == "terrain") { c[0]=0.5f; c[1]=0.4f; c[2]=0.3f; c[3]=0.25f; w[0]=0.6f; w[1]=0.5f; w[2]=0.4f; }
    else if (obj.source == "primitive") { c[0]=0.7f; c[1]=0.7f; c[2]=0.3f; c[3]=0.3f; w[0]=0.8f; w[1]=0.8f; w[2]=0.4f; }
    else if (obj.source == "nif") { c[0]=0.4f; c[1]=0.5f; c[2]=0.6f; c[3]=0.25f; w[0]=0.5f; w[1]=0.6f; w[2]=0.7f; }
    else { c[0]=0.6f; c[1]=0.6f; c[2]=0.6f; c[3]=0.25f; w[0]=0.5f; w[1]=0.5f; w[2]=0.5f; }
    std::copy(c, c + 4, rm.color);
    std::copy(w, w + 3, rm.wireColor);
    update();
}

int NavmeshGLWidget::deleteSelected() {
    int idx = selectedIndex();
    if (idx < 0 || idx >= meshCount()) return -1;
    int deleted = idx;
    removeMesh(deleted);
    emit objectDeleted(deleted);
    return deleted;
}

bool NavmeshGLWidget::terrainOverlapsObjects(float threshold) const {
    if (terrainIdx_ < 0 || terrainIdx_ >= meshCount()) return true;
    float tb[3], tB[3]; meshBounds(meshAt(terrainIdx_), tb, tB);
    float ob[3]={1e30f,1e30f,1e30f}, oB[3]={-1e30f,-1e30f,-1e30f};
    for (int i = 0; i < meshCount(); ++i) {
        if (i == terrainIdx_ || meshAt(i).vertices.empty()) continue;
        float mb[3], mB[3]; meshBounds(meshAt(i), mb, mB);
        for (int k = 0; k < 3; k++) { ob[k]=std::min(ob[k],mb[k]); oB[k]=std::max(oB[k],mB[k]); }
    }
    if (ob[0] > oB[0]) return true;
    for (int k = 0; k < 3; k++) if (tB[k]+threshold < ob[k] || oB[k]+threshold < tb[k]) return false;
    return true;
}

// ---------------------------------------------------------------------------
// Navmesh loading
// ---------------------------------------------------------------------------

void NavmeshGLWidget::loadNavmesh(const dtNavMesh* mesh) {
    const bool first = navMeshes_.empty() && meshCount() == 0;
    navMeshes_.clear();
    stats_.nav_tiles = 0; stats_.nav_polys = 0; stats_.nav_verts = 0;
    if (mesh) buildNavmeshMeshes(mesh, navMeshes_, true);
    if (first) fitToVisible();
    emit statsChanged();
    update();
}

void NavmeshGLWidget::loadReference(const dtNavMesh* mesh) {
    refMeshes_.clear();
    if (mesh) buildNavmeshMeshes(mesh, refMeshes_, false);
    for (auto& rm : refMeshes_) {
        rm.color[0] = 1.0f; rm.color[1] = 0.2f; rm.color[2] = 1.0f; rm.color[3] = 0.2f;
        rm.wireColor[0] = 1.0f; rm.wireColor[1] = 0.3f; rm.wireColor[2] = 1.0f;
    }
    update();
}

// ---------------------------------------------------------------------------
// Havok navmesh
// ---------------------------------------------------------------------------

namespace {
// A steady, well spread colour for an index.
void index_color(int i, float* c) {
    const float h = std::fmod(static_cast<float>(i) * 0.61803399f, 1.0f) * 6.0f;
    const float x = 1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f);
    const float rgb[6][3] = {{1, x, 0}, {x, 1, 0}, {0, 1, x}, {0, x, 1}, {x, 0, 1}, {1, 0, x}};
    for (int k = 0; k < 3; ++k) c[k] = 0.25f + 0.65f * rgb[static_cast<int>(h) % 6][k];
}
} // namespace

void NavmeshGLWidget::loadHkt(std::shared_ptr<const lu::assets::HkaiNavMeshFile> file, const HktView& view) {
    hkt_ = std::move(file);
    hktView_ = view;
    hktFace_ = hktNode_ = -1;
    hktChosen_.clear();
    buildHkt();
}

void NavmeshGLWidget::buildHkt() {
    for (auto* v : {&hktTris_, &hktColors_, &hktInner_, &hktBorder_, &hktLinks_, &hktFarLinks_}) v->clear();
    hktTriFace_.clear();
    if (hkt_) {
        const auto& m = hkt_->mesh;
        auto add = [](std::vector<float>& out, const lu::assets::HkaiVec4& v) { out.insert(out.end(), v.begin(), v.begin() + 3); };
        auto vert = [&](int32_t i) -> const lu::assets::HkaiVec4& { return m.vertices[static_cast<size_t>(i)]; };
        // Connected areas too small to show.
        std::vector<double> area;
        if (hktView_.min_area > 0) {
            for (size_t i = 0; i < m.faces.size(); ++i) {
                const auto r = static_cast<size_t>(std::max(0, m.faces[i].region));
                if (r >= area.size()) area.resize(r + 1, 0.0);
                area[r] += navmesh::hkt_face_area(m, i);
            }
        }
        for (size_t i = 0; i < m.faces.size(); ++i) {
            const auto& f = m.faces[i];
            if (!area.empty() && area[static_cast<size_t>(std::max(0, f.region))] < hktView_.min_area) continue;
            const auto* e = m.edges.data() + f.first_edge;
            for (int32_t k = 0; k < f.edge_count; ++k) {
                // An inner edge is stored by both its faces: draw it once.
                if (e[k].opposite_face >= 0 && e[k].opposite_face < static_cast<int32_t>(i)) continue;
                auto& lines = e[k].opposite_face < 0 ? hktBorder_ : hktInner_;
                add(lines, vert(e[k].a));
                add(lines, vert(e[k].b));
            }
            if (!lu::assets::hkai_face_is_closed(m, i)) continue;
            for (int32_t k = 1; k + 1 < f.edge_count; ++k) {
                add(hktTris_, vert(e[0].a));
                add(hktTris_, vert(e[k].a));
                add(hktTris_, vert(e[k].b));
                hktTriFace_.push_back(static_cast<int>(i));
            }
        }
        const auto& g = hkt_->graph;
        for (size_t i = 0; i < g.nodes.size(); ++i)
            for (int32_t k = 0; k < g.nodes[i].edge_count; ++k) {
                const auto& l = g.edges[static_cast<size_t>(g.nodes[i].first_edge + k)];
                if (static_cast<size_t>(l.target) < i) continue;   // stored both ways
                auto& lines = l.cost > 1e30f ? hktFarLinks_ : hktLinks_;
                add(lines, g.positions[i]);
                add(lines, g.positions[static_cast<size_t>(l.target)]);
            }
    }
    colorHkt();
}

void NavmeshGLWidget::setHktView(const HktView& view) {
    const bool rebuild = view.min_area != hktView_.min_area;
    hktView_ = view;
    if (rebuild) buildHkt();
    else colorHkt();
}

void NavmeshGLWidget::colorHkt() {
    hktColors_.clear();
    if (hkt_) hktColors_.reserve(hktTriFace_.size() * 12);
    // Height range without the few extremes, so they do not flatten everything else.
    float low = 0, high = 1;
    if (hkt_ && hktView_.color == HktColor::Height && !hkt_->mesh.vertices.empty()) {
        std::vector<float> y;
        y.reserve(hkt_->mesh.vertices.size());
        for (const auto& v : hkt_->mesh.vertices) y.push_back(v[1]);
        std::sort(y.begin(), y.end());
        low = y[y.size() / 50];
        high = std::max(low + 1.0f, y[y.size() - 1 - y.size() / 50]);
    }
    if (hktView_.color == HktColor::Height) {
        for (size_t i = 0; i < hktTris_.size(); i += 3) {
            const float t = std::clamp((hktTris_[i + 1] - low) / (high - low), 0.0f, 1.0f);
            const float c[4] = {0.08f + 0.50f * t, 0.32f + 0.56f * t, 0.42f + 0.38f * t, 0.75f};
            hktColors_.insert(hktColors_.end(), c, c + 4);
        }
        update();
        return;
    }
    for (int face : hktTriFace_) {
        const auto& f = hkt_->mesh.faces[static_cast<size_t>(face)];
        float c[4] = {0.3f, 0.65f, 0.85f, 0.5f};
        if (hktView_.color == HktColor::Region) index_color(f.region, c);
        else if (hktView_.color == HktColor::Cluster) index_color(f.cluster, c);
        else if (hktView_.color == HktColor::Data) index_color(f.data, c);
        for (int k = 0; k < 3; ++k) hktColors_.insert(hktColors_.end(), c, c + 4);
    }
    update();
}

void NavmeshGLWidget::selectHktFace(int face) { hktFace_ = face; hktNode_ = -1; update(); }
void NavmeshGLWidget::setHktChosen(const navmesh::HktRegions& regions) { hktChosen_ = regions; update(); }
void NavmeshGLWidget::selectHktNode(int node) { hktNode_ = node; hktFace_ = -1; update(); }

void NavmeshGLWidget::fitToHkt() {
    if (!hkt_) return;
    camera().frameBounds(hkt_->mesh.aabb_min.data(), hkt_->mesh.aabb_max.data());
    update();
}

void NavmeshGLWidget::focusHktFace(int face) {
    if (!hkt_ || face < 0 || static_cast<size_t>(face) >= hkt_->mesh.faces.size()) return;
    const auto& f = hkt_->mesh.faces[static_cast<size_t>(face)];
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (int32_t k = 0; k < f.edge_count; ++k) {
        const auto& v = hkt_->mesh.vertices[static_cast<size_t>(hkt_->mesh.edges[static_cast<size_t>(f.first_edge + k)].a)];
        for (size_t d = 0; d < 3; ++d) { lo[d] = std::min(lo[d], v[d] - 6.0f); hi[d] = std::max(hi[d], v[d] + 6.0f); }
    }
    if (lo[0] < hi[0]) camera().frameBounds(lo, hi);
    update();
}

void NavmeshGLWidget::focusHktNode(int node) {
    if (!hkt_ || node < 0 || static_cast<size_t>(node) >= hkt_->graph.positions.size()) return;
    const auto& p = hkt_->graph.positions[static_cast<size_t>(node)];
    const float lo[3] = {p[0] - 25, p[1] - 25, p[2] - 25}, hi[3] = {p[0] + 25, p[1] + 25, p[2] + 25};
    camera().frameBounds(lo, hi);
    update();
}

int NavmeshGLWidget::pickHktFace(int x, int y) const {
    if (!hkt_ || !showHkt_) return -1;
    float orig[3], dir[3];
    gl_viewport::unprojectMouseRay(x, y, width(), height(), camera_, orig, dir);
    float best = 1e30f;
    int face = -1;
    for (size_t i = 0; i < hktTriFace_.size(); ++i) {
        float t;
        const float* p = &hktTris_[i * 9];
        if (gl_viewport::rayTriangleIntersect(orig, dir, p, p + 3, p + 6, t) && t > 0 && t < best) {
            best = t;
            face = hktTriFace_[i];
        }
    }
    return face;
}

void NavmeshGLWidget::drawHkt() {
    if (!hkt_ || !showHkt_) return;
    auto lines = [](const std::vector<float>& v, float r, float g, float b, float a, float w) {
        if (v.empty()) return;
        glLineWidth(w);
        glColor4f(r, g, b, a);
        glVertexPointer(3, GL_FLOAT, 0, v.data());
        glDrawArrays(GL_LINES, 0, static_cast<GLsizei>(v.size() / 3));
    };
    glEnableClientState(GL_VERTEX_ARRAY);
    // It lies on the ground: lift it a little, or the terrain hides it.
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glTranslatef(0.0f, 0.25f, 0.0f);
    if (hktView_.faces && !hktTris_.empty()) {
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(-1, -1);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glEnableClientState(GL_COLOR_ARRAY);
        glVertexPointer(3, GL_FLOAT, 0, hktTris_.data());
        glColorPointer(4, GL_FLOAT, 0, hktColors_.data());
        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(hktTris_.size() / 3));
        glDisableClientState(GL_COLOR_ARRAY);
        glDisable(GL_POLYGON_OFFSET_FILL);
    }
    if (hktView_.edges) {
        glTranslatef(0.0f, 0.1f, 0.0f);
        lines(hktInner_, 0.02f, 0.05f, 0.08f, 0.3f, 1.0f);
        lines(hktBorder_, 1.0f, 1.0f, 1.0f, 0.55f, 1.0f);
    }

    // The chosen connected areas.
    if (!hktChosen_.empty()) {
        std::vector<float> area;
        for (size_t i = 0; i < hktTriFace_.size(); ++i)
            if (hktChosen_.count(hkt_->mesh.faces[static_cast<size_t>(hktTriFace_[i])].region))
                area.insert(area.end(), &hktTris_[i * 9], &hktTris_[i * 9] + 9);
        if (!area.empty()) {
            glEnable(GL_POLYGON_OFFSET_FILL);
            glPolygonOffset(-2, -2);
            glColor4f(1.0f, 0.62f, 0.15f, 0.6f);
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
            glVertexPointer(3, GL_FLOAT, 0, area.data());
            glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(area.size() / 3));
            glDisable(GL_POLYGON_OFFSET_FILL);
        }
    }

    // The selection and the path graph show through everything.
    glDisable(GL_DEPTH_TEST);
    std::vector<float> picked;
    for (size_t i = 0; i < hktTriFace_.size(); ++i) {
        const int f = hktTriFace_[i];
        if (f == hktFace_ || (hktNode_ >= 0 && hkt_->mesh.faces[static_cast<size_t>(f)].cluster == hktNode_))
            picked.insert(picked.end(), &hktTris_[i * 9], &hktTris_[i * 9] + 9);
    }
    if (!picked.empty()) {
        glColor4f(1.0f, 0.95f, 0.2f, 0.6f);
        glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glVertexPointer(3, GL_FLOAT, 0, picked.data());
        glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(picked.size() / 3));
    }
    if (hktFace_ >= 0) {   // its outline too: a damaged face has no triangles
        std::vector<float> outline;
        const auto& f = hkt_->mesh.faces[static_cast<size_t>(hktFace_)];
        for (int32_t k = 0; k < f.edge_count; ++k) {
            const auto& e = hkt_->mesh.edges[static_cast<size_t>(f.first_edge + k)];
            for (int32_t v : {e.a, e.b}) {
                const auto& p = hkt_->mesh.vertices[static_cast<size_t>(v)];
                outline.insert(outline.end(), p.begin(), p.begin() + 3);
            }
        }
        lines(outline, 1.0f, 0.6f, 0.1f, 1.0f, 3.0f);
    }
    if (hktView_.graph || hktNode_ >= 0) {
        std::vector<float> points;
        for (size_t i = 0; i < hkt_->graph.positions.size(); ++i)
            if (hktView_.graph || static_cast<int>(i) == hktNode_)
                points.insert(points.end(), hkt_->graph.positions[i].begin(), hkt_->graph.positions[i].begin() + 3);
        if (hktView_.graph) {
            lines(hktLinks_, 0.2f, 0.9f, 1.0f, 0.8f, 1.5f);
            lines(hktFarLinks_, 1.0f, 0.25f, 0.2f, 0.9f, 1.5f);
        }
        auto dots = [](const float* p, size_t n, float size, float r, float g, float b) {
            glPointSize(size);
            glColor4f(r, g, b, 1.0f);
            glVertexPointer(3, GL_FLOAT, 0, p);
            glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(n));
        };
        if (!points.empty()) dots(points.data(), points.size() / 3, 3.0f, 1.0f, 1.0f, 1.0f);
        if (hktNode_ >= 0) dots(hkt_->graph.positions[static_cast<size_t>(hktNode_)].data(), 1, 10.0f, 1.0f, 0.6f, 0.1f);
        glPointSize(1.0f);
    }
    glEnable(GL_DEPTH_TEST);
    glLineWidth(1.0f);
    glPopMatrix();
    glDisableClientState(GL_VERTEX_ARRAY);
}

void NavmeshGLWidget::buildNavmeshMeshes(const dtNavMesh* mesh, std::vector<RenderMesh>& out, bool count) {
    static const float palette[][3] = {
        {0.2f,0.7f,0.3f},{0.3f,0.6f,0.9f},{0.9f,0.6f,0.2f},{0.7f,0.3f,0.8f},
        {0.2f,0.8f,0.8f},{0.9f,0.9f,0.2f},{0.8f,0.3f,0.3f},{0.5f,0.8f,0.5f},
    };
    int tileIdx = 0;
    for (int i = 0; i < mesh->getMaxTiles(); ++i) {
        const dtMeshTile* tile = mesh->getTile(i);
        if (!tile || !tile->header || tile->header->polyCount <= 0) continue;
        const dtMeshHeader* hdr = tile->header;
        if (count) { stats_.nav_tiles++; stats_.nav_polys += hdr->polyCount; stats_.nav_verts += hdr->vertCount; }
        RenderMesh rm;
        const float* col = palette[tileIdx % 8];
        rm.color[0]=col[0]; rm.color[1]=col[1]; rm.color[2]=col[2]; rm.color[3]=0.45f;
        rm.wireColor[0]=1; rm.wireColor[1]=1; rm.wireColor[2]=1;

        if (hdr->detailMeshCount > 0 && tile->detailMeshes && tile->detailVerts && tile->detailTris) {
            for (int p = 0; p < hdr->polyCount; ++p) {
                const dtPoly& poly = tile->polys[p];
                if (poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION) continue;
                const dtPolyDetail& pd = tile->detailMeshes[p];
                for (unsigned int t = 0; t < pd.triCount; ++t) {
                    const unsigned char* dtri = &tile->detailTris[(pd.triBase+t)*4];
                    uint32_t base = static_cast<uint32_t>(rm.vertices.size()/3);
                    for (int v = 0; v < 3; ++v) {
                        const float* src = (dtri[v] < poly.vertCount) ? &tile->verts[poly.verts[dtri[v]]*3] : &tile->detailVerts[(pd.vertBase+dtri[v]-poly.vertCount)*3];
                        rm.vertices.push_back(src[0]); rm.vertices.push_back(src[1]); rm.vertices.push_back(src[2]);
                    }
                    rm.indices.push_back(base); rm.indices.push_back(base+1); rm.indices.push_back(base+2);
                }
            }
        } else {
            for (int p = 0; p < hdr->polyCount; ++p) {
                const dtPoly& poly = tile->polys[p];
                if (poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION) continue;
                uint32_t base = static_cast<uint32_t>(rm.vertices.size()/3);
                for (int v = 0; v < poly.vertCount; ++v) { const float* tv = &tile->verts[poly.verts[v]*3]; rm.vertices.push_back(tv[0]); rm.vertices.push_back(tv[1]); rm.vertices.push_back(tv[2]); }
                for (int v = 1; v < poly.vertCount-1; ++v) { rm.indices.push_back(base); rm.indices.push_back(base+v); rm.indices.push_back(base+v+1); }
            }
        }
        if (!rm.indices.empty()) out.push_back(std::move(rm));
        tileIdx++;
    }
}

// ---------------------------------------------------------------------------
// Overrides
// ---------------------------------------------------------------------------

void NavmeshGLWidget::drawBackground() {
    gl_viewport::drawGrid(500.0f, 50.0f);
    gl_viewport::drawAxes(30.0f);
}

bool NavmeshGLWidget::shouldDrawMesh(int /*idx*/) const {
    return showSourceGeo_;
}

void NavmeshGLWidget::drawOverlay() {
    auto drawSet = [&](const std::vector<RenderMesh>& set, bool solid, bool wire) {
        for (const auto& mesh : set) {
            if (mesh.vertices.empty() || mesh.indices.empty()) continue;
            glEnableClientState(GL_VERTEX_ARRAY);
            glVertexPointer(3, GL_FLOAT, 0, mesh.vertices.data());
            if (solid) {
                glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(1,1);
                glColor4f(mesh.color[0], mesh.color[1], mesh.color[2], mesh.color[3]);
                glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
                glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(mesh.indices.size()), GL_UNSIGNED_INT, mesh.indices.data());
                glDisable(GL_POLYGON_OFFSET_FILL);
            }
            if (wire) {
                glColor4f(mesh.wireColor[0], mesh.wireColor[1], mesh.wireColor[2], 1.0f);
                glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
                glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(mesh.indices.size()), GL_UNSIGNED_INT, mesh.indices.data());
            }
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
            glDisableClientState(GL_VERTEX_ARRAY);
        }
    };
    drawHkt();
    if (showNavmesh_) drawSet(navMeshes_, showSolid, showWireframe);
    if (showReference_) drawSet(refMeshes_, false, true);

    // Path test markers and path, drawn over everything.
    glDisable(GL_DEPTH_TEST);
    auto marker = [](const float* p, float r, float g, float b) {
        glColor4f(r, g, b, 1.0f);
        glBegin(GL_LINES);
        glVertex3f(p[0], p[1], p[2]); glVertex3f(p[0], p[1] + 3.0f, p[2]);
        glVertex3f(p[0] - 0.8f, p[1], p[2]); glVertex3f(p[0] + 0.8f, p[1], p[2]);
        glVertex3f(p[0], p[1], p[2] - 0.8f); glVertex3f(p[0], p[1], p[2] + 0.8f);
        glEnd();
    };
    glLineWidth(3.0f);
    if (hasStart_) marker(start_, 0.2f, 0.6f, 1.0f);
    if (hasEnd_) marker(end_, 1.0f, 0.4f, 0.8f);
    if (path_.size() >= 6) {
        glColor4f(1.0f, 1.0f, 0.2f, 1.0f);
        glBegin(GL_LINE_STRIP);
        for (size_t i = 0; i + 2 < path_.size(); i += 3) glVertex3f(path_[i], path_[i + 1] + 0.3f, path_[i + 2]);
        glEnd();
    }
    glLineWidth(1.0f);
    glEnable(GL_DEPTH_TEST);
}

// ---------------------------------------------------------------------------
// Path test picking
// ---------------------------------------------------------------------------

bool NavmeshGLWidget::pickPoint(int x, int y, float* out) const {
    float orig[3], dir[3];
    gl_viewport::unprojectMouseRay(x, y, width(), height(), camera_, orig, dir);
    float best = 1e30f;
    auto test = [&](const RenderMesh& m) {
        for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
            float t;
            if (gl_viewport::rayTriangleIntersect(orig, dir, &m.vertices[m.indices[i] * 3],
                                                  &m.vertices[m.indices[i + 1] * 3],
                                                  &m.vertices[m.indices[i + 2] * 3], t) && t > 0 && t < best)
                best = t;
        }
    };
    if (showNavmesh_) for (const auto& m : navMeshes_) test(m);
    if (best == 1e30f)
        for (int i = 0; i < meshCount(); ++i)
            if (meshes_[i].visible && showSourceGeo_) test(meshes_[i]);
    if (best == 1e30f) return false;
    for (int k = 0; k < 3; ++k) out[k] = orig[k] + dir[k] * best;
    return true;
}

void NavmeshGLWidget::mouseReleaseEvent(QMouseEvent* event) {
    const QPoint d = event->pos() - pressPos_;
    const bool click = d.x() * d.x() + d.y() * d.y() < 16;
    const auto mods = event->modifiers();
    if (event->button() == Qt::LeftButton && click && (mods & (Qt::ShiftModifier | Qt::ControlModifier))) {
        float p[3];
        if (pickPoint(event->pos().x(), event->pos().y(), p))
            emit pathPointPicked(p[0], p[1], p[2], (mods & Qt::ControlModifier) != 0);
        return;
    }
    if (event->button() == Qt::LeftButton && click) {
        // With a Havok navmesh shown, a click on it means it.
        if (const int face = pickHktFace(event->pos().x(), event->pos().y()); face >= 0) {
            emit hktFaceClicked(face, mods.testFlag(Qt::AltModifier));
            return;
        }
    }
    BaseGLViewport::mouseReleaseEvent(event);
}

void NavmeshGLWidget::setPathStart(const float* p) { std::copy(p, p + 3, start_); hasStart_ = true; update(); }
void NavmeshGLWidget::setPathEnd(const float* p) { std::copy(p, p + 3, end_); hasEnd_ = true; update(); }
void NavmeshGLWidget::setPath(std::vector<float> points) { path_ = std::move(points); update(); }
void NavmeshGLWidget::clearPath() { hasStart_ = hasEnd_ = false; path_.clear(); update(); }

} // namespace navmesh_editor
