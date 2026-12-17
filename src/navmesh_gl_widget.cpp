// navmesh_gl_widget.cpp — Navmesh editor GL viewport.
// Subclasses BaseGLViewport for shared rendering, adding navmesh overlay.

#include "navmesh_gl_widget.h"
#include "gl_helpers.h"
#include "ray_pick.h"
#include "recast_builder.h"
#include "zone_edits.h"

#include <DetourNavMesh.h>
#include <QOpenGLFunctions>
#include <algorithm>
#include <cmath>
#include <map>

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

void NavmeshGLWidget::buildNavmeshMeshes(const dtNavMesh* mesh, std::vector<RenderMesh>& out, bool count) {
    static const float palette[][3] = {
        {0.2f,0.7f,0.3f},{0.3f,0.6f,0.9f},{0.9f,0.6f,0.2f},{0.7f,0.3f,0.8f},
        {0.2f,0.8f,0.8f},{0.9f,0.9f,0.2f},{0.8f,0.3f,0.3f},{0.5f,0.8f,0.5f},
    };
    // Walker-area polygons (flags beyond walk: classes they stop) are drawn in
    // their own colour: red mixes in for enemies stopped, blue for pets,
    // yellow for players.
    std::map<uint16_t, RenderMesh> areaMeshes;
    auto areaMesh = [&](uint16_t flags) -> RenderMesh& {
        auto it = areaMeshes.find(flags);
        if (it != areaMeshes.end()) return it->second;
        RenderMesh& rm = areaMeshes[flags];
        float r = 0, g = 0, b = 0, n = 0;
        if (flags & navmesh::kNavFlagNoPlayer) { r += 1.0f; g += 0.9f; b += 0.1f; ++n; }
        if (flags & navmesh::kNavFlagNoEnemy) { r += 1.0f; g += 0.15f; b += 0.15f; ++n; }
        if (flags & navmesh::kNavFlagNoPet) { r += 0.2f; g += 0.4f; b += 1.0f; ++n; }
        if (n == 0) n = 1;
        rm.color[0] = r / n; rm.color[1] = g / n; rm.color[2] = b / n; rm.color[3] = 0.6f;
        rm.wireColor[0] = 1; rm.wireColor[1] = 1; rm.wireColor[2] = 1;
        return rm;
    };
    auto addPoly = [](RenderMesh& rm, const dtMeshTile* tile, int p) {
        const dtMeshHeader* hdr = tile->header;
        const dtPoly& poly = tile->polys[p];
        if (hdr->detailMeshCount > 0 && tile->detailMeshes && tile->detailVerts && tile->detailTris) {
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
        } else {
            uint32_t base = static_cast<uint32_t>(rm.vertices.size()/3);
            for (int v = 0; v < poly.vertCount; ++v) { const float* tv = &tile->verts[poly.verts[v]*3]; rm.vertices.push_back(tv[0]); rm.vertices.push_back(tv[1]); rm.vertices.push_back(tv[2]); }
            for (int v = 1; v < poly.vertCount-1; ++v) { rm.indices.push_back(base); rm.indices.push_back(base+v); rm.indices.push_back(base+v+1); }
        }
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
        for (int p = 0; p < hdr->polyCount; ++p) {
            const dtPoly& poly = tile->polys[p];
            if (poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION) continue;
            const uint16_t stops = poly.flags & (navmesh::kNavFlagNoPlayer | navmesh::kNavFlagNoEnemy | navmesh::kNavFlagNoPet);
            addPoly(stops && count ? areaMesh(stops) : rm, tile, p);
        }
        if (!rm.indices.empty()) out.push_back(std::move(rm));
        tileIdx++;
    }
    for (auto& [flags, rm] : areaMeshes)
        if (!rm.indices.empty()) out.push_back(std::move(rm));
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
    BaseGLViewport::mouseReleaseEvent(event);
}

void NavmeshGLWidget::setPathStart(const float* p) { std::copy(p, p + 3, start_); hasStart_ = true; update(); }
void NavmeshGLWidget::setPathEnd(const float* p) { std::copy(p, p + 3, end_); hasEnd_ = true; update(); }
void NavmeshGLWidget::setPath(std::vector<float> points) { path_ = std::move(points); update(); }
void NavmeshGLWidget::clearPath() { hasStart_ = hasEnd_ = false; path_.clear(); update(); }

} // namespace navmesh_editor
