// hkt_panel.cpp — The Havok Navmesh tab.

#include "hkt_panel.h"
#include "editor_help.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace navmesh_editor {

using lu::assets::HkaiNavMesh;
using lu::assets::HkaiNavMeshFile;
using lu::assets::HkaiVec4;

namespace {

// Rows that lead somewhere: what double-clicking them goes to.
constexpr int kKindRole = Qt::UserRole, kIndexRole = Qt::UserRole + 1;
enum Kind { kNone = 0, kFace = 1, kNode = 2, kVertex = 3 };

QString num(double v) { return QString::number(v, 'g', 9); }
QString vec(const HkaiVec4& v) {
    return QString("%1, %2, %3  (w %4)").arg(num(v[0]), num(v[1]), num(v[2]), num(v[3]));
}

QTreeWidgetItem* row(QTreeWidgetItem* parent, const QString& name, const QString& value, const QString& tip = {},
                     int kind = kNone, int index = -1) {
    auto* it = new QTreeWidgetItem(parent, {name, value});
    if (!tip.isEmpty()) { it->setToolTip(0, tip); it->setToolTip(1, tip); }
    if (kind != kNone) {
        it->setData(0, kKindRole, kind);
        it->setData(0, kIndexRole, index);
        QFont f = it->font(1);
        f.setUnderline(true);
        it->setFont(1, f);
    }
    return it;
}

// "always 4", or "0 to 17", over one member of many items.
template <class List, class Get>
QString range(const List& list, Get get) {
    if (list.empty()) return "none";
    auto lo = get(list[0]), hi = lo;
    for (const auto& x : list) { lo = std::min(lo, get(x)); hi = std::max(hi, get(x)); }
    return lo == hi ? "always " + num(lo) : num(lo) + " to " + num(hi);
}

QTreeWidget* tree(const QString& a, const QString& b) {
    auto* t = new QTreeWidget;
    t->setHeaderLabels({a, b});
    t->setAlternatingRowColors(true);
    t->setUniformRowHeights(true);
    t->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    t->header()->resizeSection(0, 190);
    return t;
}

} // namespace

HktPanel::HktPanel(QWidget* parent) : QWidget(parent) {
    auto* lay = new QVBoxLayout(this);
    title_ = new QLabel;
    title_->setWordWrap(true);
    title_->setTextFormat(Qt::RichText);
    lay->addWidget(title_);

    auto* buttons = new QHBoxLayout;
    auto* open = new QPushButton("Open .hkt...");
    convert_ = new QPushButton("Convert");
    export_ = new QPushButton("Export...");
    clear_ = new QPushButton("Clear");
    for (auto* b : {open, convert_, export_, clear_}) buttons->addWidget(b);
    lay->addLayout(buttons);
    convertChosen_ = new QPushButton;
    lay->addWidget(convertChosen_);
    explain(convertChosen_, "Convert only the chosen areas",
            "Makes a server navmesh of the areas lit up in the view and nothing else, for example a zone's play area "
            "without the empty ground around it.<br>Click a spot to choose the area connected to it. <b>Alt+click</b> "
            "adds another, or takes it out again.");
    connect(convertChosen_, &QPushButton::clicked, this, &HktPanel::convertChosenRequested);
    explain(open, "Open .hkt", "Show a zone's Havok AI navmesh. Early clients (up to 0.189.15) have one beside the "
                               "zone's .luz.");
    explain(convert_, "Convert to a server navmesh",
            "Turns the Havok mesh into a server navmesh covering the same ground, with the cell and tile size, grid, "
            "agent height and climb from the Build Settings tab. The agent radius is not used. Then save it with "
            "<i>File &gt; Save Navmesh</i>. After <i>Match Shipped .bin</i> it covers that file's tiles only.");
    explain(export_, "Export JSON", "Writes everything in the file as text: every vertex, face, edge and path graph node.");
    explain(clear_, "Clear", "Take the Havok navmesh off the view. A converted navmesh stays.");
    connect(open, &QPushButton::clicked, this, &HktPanel::openRequested);
    connect(convert_, &QPushButton::clicked, this, &HktPanel::convertRequested);
    connect(export_, &QPushButton::clicked, this, &HktPanel::exportRequested);
    connect(clear_, &QPushButton::clicked, this, &HktPanel::clearRequested);

    auto* grid = new QGridLayout;
    color_ = new QComboBox;
    color_->addItem("Height", int(HktColor::Height));
    color_->addItem("Region (connected area)", int(HktColor::Region));
    color_->addItem("Cluster (path graph node)", int(HktColor::Cluster));
    color_->addItem("Face data value", int(HktColor::Data));
    auto* colorLabel = new QLabel("Colour faces by");
    grid->addWidget(colorLabel, 0, 0);
    grid->addWidget(color_, 0, 1, 1, 3);
    explain(color_, "Colour faces by",
            "<b>Height</b>: one colour, darker low down and lighter high up.<br><b>Region</b>: faces you can walk "
            "between share a colour; every separate piece gets its own.<br><b>Cluster</b>: faces grouped into one node of "
            "the path graph.<br><b>Face data value</b>: the number stored in each face.", colorLabel);
    faces_ = new QCheckBox("Faces");
    edges_ = new QCheckBox("Outlines");
    graph_ = new QCheckBox("Path graph");
    faces_->setChecked(true);
    edges_->setChecked(true);
    explain(edges_, "Outlines", "The edges of every face. Borders, with nothing walkable beyond them, are bright.");
    explain(graph_, "Path graph", "The coarse map Havok searches first: a point per cluster and a line between "
                                  "clusters that touch. Red lines have the largest possible cost.");
    grid->addWidget(faces_, 1, 1);
    grid->addWidget(edges_, 1, 2);
    grid->addWidget(graph_, 1, 3);
    connect(color_, &QComboBox::currentIndexChanged, this, &HktPanel::viewChanged);
    for (auto* c : {faces_, edges_, graph_}) connect(c, &QCheckBox::toggled, this, &HktPanel::viewChanged);

    minArea_ = new QSpinBox;
    minArea_->setRange(0, 100000);
    minArea_->setSingleStep(25);
    minArea_->setSuffix(" m\u00B2");
    minArea_->setSpecialValueText("nothing");
    auto* minLabel = new QLabel("Hide areas under");
    grid->addWidget(minLabel, 2, 0);
    grid->addWidget(minArea_, 2, 1, 1, 3);
    explain(minArea_, "Hide areas under",
            "Leaves out connected areas smaller than this, such as the tops of crates and railings. Only the view "
            "changes: Convert and Export still use the whole file.", minLabel);
    connect(minArea_, &QSpinBox::valueChanged, this, &HktPanel::viewChanged);

    faceSpin_ = new QSpinBox;
    nodeSpin_ = new QSpinBox;
    faceGo_ = new QPushButton("Go");
    nodeGo_ = new QPushButton("Go");
    grid->addWidget(new QLabel("Face"), 3, 0);
    grid->addWidget(faceSpin_, 3, 1, 1, 2);
    grid->addWidget(faceGo_, 3, 3);
    grid->addWidget(new QLabel("Graph node"), 4, 0);
    grid->addWidget(nodeSpin_, 4, 1, 1, 2);
    grid->addWidget(nodeGo_, 4, 3);
    connect(faceGo_, &QPushButton::clicked, [this]() { emit faceChosen(faceSpin_->value()); });
    connect(nodeGo_, &QPushButton::clicked, [this]() { emit nodeChosen(nodeSpin_->value()); });
    lay->addLayout(grid);

    auto* split = new QSplitter(Qt::Vertical);
    fileTree_ = tree("File", "Value");
    selection_ = tree("Selection", "Value");
    split->addWidget(fileTree_);
    split->addWidget(selection_);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 1);
    lay->addWidget(split, 1);
    for (auto* t : {fileTree_, selection_})
        connect(t, &QTreeWidget::itemDoubleClicked, [this](QTreeWidgetItem* it, int) { onItemActivated(it); });

    setFile(nullptr, {});
}

HktView HktPanel::view() const {
    HktView v;
    v.color = static_cast<HktColor>(color_->currentData().toInt());
    v.faces = faces_->isChecked();
    v.edges = edges_->isChecked();
    v.graph = graph_->isChecked();
    v.min_area = minArea_->value();
    return v;
}

void HktPanel::setView(const HktView& v) {
    color_->setCurrentIndex(color_->findData(int(v.color)));
    faces_->setChecked(v.faces);
    edges_->setChecked(v.edges);
    graph_->setChecked(v.graph);
    minArea_->setValue(v.min_area);
}

void HktPanel::setConverting(bool on) {
    converting_ = on;
    convert_->setEnabled(!on && file_);
    convert_->setText(on ? "Converting..." : "Convert");
    setChosen(chosen_);
}

void HktPanel::setChosen(const navmesh::HktRegions& regions) {
    chosen_ = regions;
    convertChosen_->setEnabled(file_ && !chosen_.empty() && !converting_);
    if (!file_ || chosen_.empty()) {
        convertChosen_->setText("Convert chosen area (click one in the view)");
        return;
    }
    double area = 0;
    for (size_t i = 0; i < file_->mesh.faces.size(); ++i)
        if (chosen_.count(file_->mesh.faces[i].region) && lu::assets::hkai_face_is_closed(file_->mesh, i))
            area += navmesh::hkt_face_area(file_->mesh, i);
    convertChosen_->setText(chosen_.size() == 1 ? QString("Convert chosen area (%L1 m\u00B2)").arg(area, 0, 'f', 0)
                                                : QString("Convert %1 chosen areas (%L2 m\u00B2)").arg(chosen_.size())
                                                      .arg(area, 0, 'f', 0));
}

void HktPanel::setFile(std::shared_ptr<const HkaiNavMeshFile> file, const QString& name) {
    file_ = std::move(file);
    setChosen({});
    fileTree_->clear();
    selection_->clear();
    const bool on = file_ != nullptr;
    for (QWidget* w : std::initializer_list<QWidget*>{convert_, export_, clear_, color_, faces_, edges_, minArea_, faceSpin_, faceGo_})
        w->setEnabled(on);
    const bool graph = on && file_->has_graph && !file_->graph.nodes.empty();
    for (QWidget* w : std::initializer_list<QWidget*>{graph_, nodeSpin_, nodeGo_}) w->setEnabled(graph);
    if (!on) {
        title_->setText("Shows a zone's <b>Havok AI navmesh</b> (.hkt), which early clients have beside the zone's "
                        ".luz, and converts it to a server navmesh.");
        return;
    }
    faceSpin_->setRange(0, std::max(0, int(file_->mesh.faces.size()) - 1));
    nodeSpin_->setRange(0, std::max(0, int(file_->graph.nodes.size()) - 1));
    title_->setText(QString("<b>%1</b><br><small>Click a face in the view to see its values and light up everything connected to it; Alt+click adds another area. Double-click an underlined "
                            "value to go there.</small>").arg(QFileInfo(name).fileName().toHtmlEscaped()));
    fillFile(name);
}

void HktPanel::fillFile(const QString& name) {
    const HkaiNavMesh& m = file_->mesh;
    const auto& g = file_->graph;

    auto* top = new QTreeWidgetItem(fileTree_, {"File", name});
    for (size_t i = 0; i < file_->variants.size(); ++i)
        row(top, QString("namedVariants[%1]").arg(i), QString::fromStdString(file_->variants[i].name + " (" +
                                                                             file_->variants[i].class_name + ")"));
    for (const auto& u : file_->unmodeled)
        row(top, "not read", QString::fromStdString(u), "The file declares this member, but the editor does not know it.");

    int border = 0;
    double area = 0;
    std::vector<int> open;
    for (const auto& e : m.edges) border += e.opposite_face < 0;
    for (size_t i = 0; i < m.faces.size(); ++i) {
        if (lu::assets::hkai_face_is_closed(m, i)) area += navmesh::hkt_face_area(m, i);
        else open.push_back(int(i));
    }
    auto* mesh = new QTreeWidgetItem(fileTree_, {"hkaiNavMesh", QString("version %1").arg(m.class_version)});
    row(mesh, "walkable area", QString("%1 m²").arg(area, 0, 'f', 1), "Worked out from the faces, seen from above");
    row(mesh, "numRegions", num(m.region_count), "Separate connected areas");
    row(mesh, "aabb.min", vec(m.aabb_min));
    row(mesh, "aabb.max", vec(m.aabb_max));
    row(mesh, "sectionUid", num(m.section_uid));
    row(mesh, "runtimeId", num(m.runtime_id));
    auto* deps = row(mesh, "sectionDependencies", QString::number(m.section_dependencies.size()));
    for (int32_t d : m.section_dependencies) row(deps, "section", num(d));
    row(mesh, "memSizeAndFlags", num(m.mem_size_and_flags));
    row(mesh, "referenceCount", num(m.reference_count));

    row(mesh, "vertices", QString::number(m.vertices.size()));
    row(mesh->child(mesh->childCount() - 1), "w", range(m.vertices, [](const HkaiVec4& v) { return double(v[3]); }),
        "Not a coordinate: leftover values");

    using F = lu::assets::HkaiNavMeshFace;
    auto* faces = row(mesh, "faces", QString("%1, version %2").arg(m.faces.size()).arg(m.face_version));
    row(faces, "numEdges", range(m.faces, [](const F& f) { return double(f.edge_count); }));
    row(faces, "startEdgeIndex", range(m.faces, [](const F& f) { return double(f.first_edge); }));
    row(faces, "regionId", range(m.faces, [](const F& f) { return double(f.region); }));
    row(faces, "clusterIndex", range(m.faces, [](const F& f) { return double(f.cluster); }));
    row(faces, "data", range(m.faces, [](const F& f) { return double(f.data); }));
    row(faces, "flags", range(m.faces, [](const F& f) { return double(f.flags); }));
    row(faces, "startUserEdgeIndex", range(m.faces, [](const F& f) { return double(f.first_user_edge); }));
    row(faces, "numUserEdges", range(m.faces, [](const F& f) { return double(f.user_edge_count); }));
    for (int i : open)
        row(faces, "outline not closed", QString("face %1").arg(i), "Damaged in the file: left out of conversions", kFace, i);

    using E = lu::assets::HkaiNavMeshEdge;
    auto* edges = row(mesh, "edges", QString("%1, version %2").arg(m.edges.size()).arg(m.edge_version));
    row(edges, "on a border", QString::number(border), "Edges with no face on the other side (oppositeFace -1)");
    row(edges, "vertexClearance", range(m.edges, [](const E& e) { return double(e.vertex_clearance); }));
    row(edges, "flags", range(m.edges, [](const E& e) { return double(e.flags); }));
    row(edges, "cutInfo", m.edge_version >= 3 ? range(m.edges, [](const E& e) { return double(e.cut_info); })
                                              : "not in this version");
    row(edges, "data", range(m.edges, [](const E& e) { return double(e.data); }));
    row(edges, "oppositeSectionUid", range(m.edges, [](const E& e) { return double(e.opposite_section_uid); }));

    auto* user = row(mesh, "userEdges", QString::number(m.user_edges.size()), "Hand-placed links between faces");
    for (size_t i = 0; i < m.user_edges.size(); ++i) {
        const auto& u = m.user_edges[i];
        auto* it = row(user, QString("[%1]").arg(i), QString("face %1 to %2").arg(u.face).arg(u.opposite_face), {}, kFace, u.face);
        row(it, "startPoint", vec(u.start));
        row(it, "endPoint", vec(u.end));
        row(it, "data", num(u.data));
        row(it, "oppositeSectionUid", num(u.opposite_section_uid));
    }

    if (file_->has_graph) {
        using G = lu::assets::HkaiPathGraph;
        auto* gr = new QTreeWidgetItem(fileTree_, {"hkaiDirectedGraphExplicitCost", QString("version %1").arg(g.class_version)});
        gr->setToolTip(0, "The path graph");
        row(gr, "nodes and positions", QString::number(g.nodes.size()));
        auto* links = row(gr, "edges", QString("%1, version %2").arg(g.edges.size()).arg(g.edge_version));
        row(links, "cost", range(g.edges, [](const G::Edge& e) { return double(e.cost); }));
        row(links, "flags", range(g.edges, [](const G::Edge& e) { return double(e.flags); }));
        row(gr, "sectionUid", num(g.section_uid));
        auto* ext = row(gr, "externalEdges", QString::number(g.external_edges.size()));
        for (const auto& e : g.external_edges)
            row(ext, QString("node %1").arg(e.node), QString("edgeKey %1, targetUid %2").arg(e.edge_key).arg(e.target_uid),
                {}, kNode, e.node);
        row(gr, "memSizeAndFlags", num(g.mem_size_and_flags));
        row(gr, "referenceCount", num(g.reference_count));
        gr->setExpanded(true);
    }
    top->setExpanded(true);
    mesh->setExpanded(true);
}

void HktPanel::showFace(int index) {
    selection_->clear();
    if (!file_ || index < 0 || index >= int(file_->mesh.faces.size())) return;
    const HkaiNavMesh& m = file_->mesh;
    const auto& f = m.faces[size_t(index)];
    faceSpin_->setValue(index);
    const bool closed = lu::assets::hkai_face_is_closed(m, size_t(index));

    auto* top = new QTreeWidgetItem(selection_, {QString("Face %1").arg(index),
                                                 closed ? QString("%1 m²").arg(navmesh::hkt_face_area(m, size_t(index)), 0, 'f', 2)
                                                        : QString("outline not closed")});
    row(top, "regionId", num(f.region));
    row(top, "clusterIndex", num(f.cluster), "Its path graph node", kNode, f.cluster);
    row(top, "data", num(f.data));
    row(top, "flags", num(f.flags));
    row(top, "startEdgeIndex", num(f.first_edge));
    row(top, "numEdges", num(f.edge_count));
    row(top, "startUserEdgeIndex", num(f.first_user_edge));
    row(top, "numUserEdges", num(f.user_edge_count));
    for (int32_t k = 0; k < f.edge_count; ++k) {
        const auto& e = m.edges[size_t(f.first_edge + k)];
        auto* it = row(top, QString("edge %1").arg(f.first_edge + k),
                       e.opposite_face < 0 ? QString("border") : QString("to face %1").arg(e.opposite_face), {},
                       e.opposite_face < 0 ? kNone : kFace, e.opposite_face);
        row(it, QString("a = vertex %1").arg(e.a), vec(m.vertices[size_t(e.a)]), {}, kVertex, e.a);
        row(it, QString("b = vertex %1").arg(e.b), vec(m.vertices[size_t(e.b)]), {}, kVertex, e.b);
        row(it, "oppositeEdge", num(e.opposite_edge));
        row(it, "oppositeFace", num(e.opposite_face));
        row(it, "vertexClearance", num(e.vertex_clearance));
        row(it, "flags", num(e.flags));
        if (m.edge_version >= 3) row(it, "cutInfo", num(e.cut_info));
        row(it, "data", num(e.data));
        row(it, "oppositeSectionUid", num(e.opposite_section_uid));
    }
    top->setExpanded(true);
}

void HktPanel::showNode(int index) {
    selection_->clear();
    if (!file_ || index < 0 || index >= int(file_->graph.nodes.size())) return;
    const auto& g = file_->graph;
    const auto& n = g.nodes[size_t(index)];
    nodeSpin_->setValue(index);
    auto* top = new QTreeWidgetItem(selection_, {QString("Path graph node %1").arg(index),
                                                 QString("%1 links").arg(n.edge_count)});
    row(top, "position", vec(g.positions[size_t(index)]));
    row(top, "edgeStartIndex", num(n.first_edge));
    row(top, "numEdges", num(n.edge_count));
    for (int32_t k = 0; k < n.edge_count; ++k) {
        const auto& e = g.edges[size_t(n.first_edge + k)];
        auto* it = row(top, QString("edge %1").arg(n.first_edge + k), QString("to node %1, cost %2").arg(e.target).arg(num(e.cost)),
                       {}, kNode, e.target);
        row(it, "target", num(e.target));
        row(it, "cost", num(e.cost));
        row(it, "flags", num(e.flags));
    }
    auto* faces = row(top, "faces in the cluster", {});
    int count = 0;
    for (size_t i = 0; i < file_->mesh.faces.size(); ++i) {
        if (file_->mesh.faces[i].cluster != index) continue;
        row(faces, QString("face %1").arg(i), QString("%1 edges").arg(file_->mesh.faces[i].edge_count), {}, kFace, int(i));
        ++count;
    }
    faces->setText(1, QString::number(count));
    top->setExpanded(true);
}

void HktPanel::onItemActivated(QTreeWidgetItem* item) {
    const int kind = item->data(0, kKindRole).toInt(), index = item->data(0, kIndexRole).toInt();
    if (kind == kFace) emit faceChosen(index);
    else if (kind == kNode) emit nodeChosen(index);
    else if (kind == kVertex) {
        const auto& v = file_->mesh.vertices[size_t(index)];
        emit focusRequested(v[0], v[1], v[2]);
    }
}

} // namespace navmesh_editor
