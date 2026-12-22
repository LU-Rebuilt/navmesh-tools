// navmesh_gl_widget.h — Navmesh editor GL viewport subclass.
//
// Renders source geometry (per-object, selectable/deletable) and navmesh
// polygons as an overlay. Subclasses BaseGLViewport.
#pragma once

#include "gl_viewport_widget.h"
#include "hkt_panel.h"
#include "zone_geometry.h"

#include <memory>
#include <vector>
#include <cstdint>

struct dtNavMesh;

namespace navmesh_editor {

struct EditorStats {
    int source_objects = 0;
    int source_triangles = 0;
    int terrain_tris = 0;
    int hkx_tris = 0;
    int nif_tris = 0;
    int prim_tris = 0;
    int nav_tiles = 0;
    int nav_polys = 0;
    int nav_verts = 0;
};

class NavmeshGLWidget : public gl_viewport::BaseGLViewport {
    Q_OBJECT
public:
    explicit NavmeshGLWidget(QWidget* parent = nullptr);

    // Load source geometry (per-object) for display.
    void loadSourceGeometry(const navmesh::ZoneGeometry& geo);

    // Load a built navmesh for display.
    void loadNavmesh(const dtNavMesh* mesh);

    // A second mesh (e.g. a shipped .bin) drawn as a magenta outline for comparison.
    void loadReference(const dtNavMesh* mesh);

    // A zone's Havok AI navmesh, drawn as its own layer (nullptr: none).
    void loadHkt(std::shared_ptr<const lu::assets::HkaiNavMeshFile> file, const HktView& view);
    void setHktView(const HktView& view);
    // Highlight a face, or a path graph node and its cluster's faces (-1: neither).
    void selectHktFace(int face);
    // Light up these connected areas.
    void setHktChosen(const navmesh::HktRegions& regions);
    void selectHktNode(int node);
    // Frame the Havok navmesh, or one face or node of it.
    void fitToHkt();
    void focusHktFace(int face);
    void focusHktNode(int node);

    // Colour a source object by its role: geometry (grey/brown), carve (red),
    // both (orange), ignored (faint).
    void setObjectRole(int idx, const navmesh::ObjectGeo& obj);

    // Path test: start/end markers and the straight path between them.
    void setPathStart(const float* p);
    void setPathEnd(const float* p);
    void setPath(std::vector<float> points);
    void clearPath();

    // Clear all geometry.
    void clear();

    // Delete the currently selected source object. Returns the index deleted, or -1.
    int deleteSelected();

    // Per-object visibility.
    void setObjectVisible(int idx, bool vis) { setMeshVisible(idx, vis); }
    bool isObjectVisible(int idx) const { return isMeshVisible(idx); }

    // Check if terrain overlaps with other objects.
    bool terrainOverlapsObjects(float threshold = 100.0f) const;

    const EditorStats& stats() const { return stats_; }

    bool showSourceGeo_ = true;
    bool showNavmesh_ = true;
    bool showReference_ = true;
    bool showHkt_ = true;

signals:
    void statsChanged();
    void objectSelected(int index);
    void objectDeleted(int index);
    void contextMenuRequested(int objectIndex, QPoint globalPos);
    // Shift+click (start) or Ctrl+click (end) on the navmesh or geometry.
    // Click on a face of the Havok navmesh.
    // With `add`, to add its area to the chosen ones or take it out.
    void hktFaceClicked(int face, bool add);
    void pathPointPicked(float x, float y, float z, bool isEnd);

protected:
    void mouseReleaseEvent(QMouseEvent* event) override;
    void drawBackground() override;
    void drawOverlay() override;
    bool shouldDrawMesh(int idx) const override;

private:
    void buildNavmeshMeshes(const dtNavMesh* mesh, std::vector<gl_viewport::RenderMesh>& out, bool count);
    bool pickPoint(int x, int y, float* out) const;
    int pickHktFace(int x, int y) const;
    void buildHkt();
    void colorHkt();
    void drawHkt();

    // The Havok navmesh: unshared triangle corners with a colour each, the face of
    // every triangle, and line ends for the outlines and the path graph.
    std::shared_ptr<const lu::assets::HkaiNavMeshFile> hkt_;
    HktView hktView_;
    std::vector<float> hktTris_, hktColors_;
    std::vector<int> hktTriFace_;
    std::vector<float> hktInner_, hktBorder_, hktLinks_, hktFarLinks_;
    int hktFace_ = -1, hktNode_ = -1;
    navmesh::HktRegions hktChosen_;

    std::vector<gl_viewport::RenderMesh> navMeshes_; // navmesh polygons (separate from source)
    std::vector<gl_viewport::RenderMesh> refMeshes_; // reference navmesh
    bool hasStart_ = false, hasEnd_ = false;
    float start_[3] = {0, 0, 0}, end_[3] = {0, 0, 0};
    std::vector<float> path_;
    EditorStats stats_;
    int terrainIdx_ = -1;
};

} // namespace navmesh_editor
