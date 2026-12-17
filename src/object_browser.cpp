// object_browser.cpp — The Objects tab of the navmesh editor.

#include "object_browser.h"
#include "editor_help.h"

#include <QApplication>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSplitter>
#include <QStyle>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <QTreeWidgetItemIterator>

#include <algorithm>
#include <functional>
#include <map>

namespace navmesh_editor {

namespace {

enum Column { ColName, ColRole, ColLot, ColTris, ColCount };
enum Data { GeoRole = Qt::UserRole, PlacedRole, KindRole, SceneRole, PathRole };
enum Kind { KindZone, KindTerrain, KindScene, KindPath, KindGroup, KindObject };

QIcon swatch(const QColor& fill, bool hollow = false) {
    QPixmap pm(14, 14);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(fill.darker(140), 1));
    p.setBrush(hollow ? Qt::NoBrush : QBrush(fill));
    p.drawRoundedRect(QRectF(1.5, 1.5, 11, 11), 3, 3);
    return QIcon(pm);
}

const char* nodeTypeName(uint32_t t) {
    static const char* names[] = {"Environment object", "Building", "Enemy", "NPC", "Rebuilder", "Spawned",
                                  "Cannon", "Bouncer", "Exhibit", "Moving platform", "Springpad", "Sound",
                                  "Particle", "Generic placeholder", "Error marker", "Player start"};
    return t < sizeof(names) / sizeof(names[0]) ? names[t] : "Other";
}

const char* componentName(int c) {
    switch (c) {
        case 3: return "SimplePhysics (3): solid";
        case 40: return "PhantomPhysics (40): a trigger volume";
        case 20: return "RigidBodyPhantomPhysics (20)";
        case 1: return "ControllablePhysics (1): moves by itself";
        default: return "none";
    }
}

QString vec(const float* v, int n) {
    QStringList parts;
    for (int i = 0; i < n; ++i) parts << QString::number(v[i], 'f', 2);
    return "(" + parts.join(", ") + ")";
}

QString yesNo(bool b) { return b ? "yes" : "no"; }

bool inBuild(navmesh::PlacedOutcome o) {
    return o == navmesh::PlacedOutcome::Geometry || o == navmesh::PlacedOutcome::Carve ||
           o == navmesh::PlacedOutcome::Both;
}

QString placedName(const navmesh::PlacedObject& po) {
    if (!po.name.empty()) return QString::fromStdString(po.name);
    return QString("LOT %1").arg(po.lot);
}

} // namespace

QIcon ObjectBrowser::roleIcon(bool geometry, bool carve, const std::string& source) {
    if (geometry && carve) return swatch(QColor("#e68c1a"));
    if (carve) return swatch(QColor("#e62626"));
    if (!geometry) return swatch(QColor("#666666"), true);
    if (source == "terrain") return swatch(QColor("#99805f"));
    if (source == "nif") return swatch(QColor("#6680a0"));
    if (source == "primitive") return swatch(QColor("#b3b34d"));
    return swatch(QColor("#9a9a9a"));
}

ObjectBrowser::ObjectBrowser(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);

    summary_ = new QLabel;
    summary_->setWordWrap(true);
    summary_->setTextFormat(Qt::RichText);
    summary_->setText("<i>No zone loaded.</i> The zone's contents appear here as its files lay them out: "
                      "the terrain, each scene (LVL file) and spawner path, and the objects in them.");
    connect(summary_, &QLabel::linkActivated, this, &ObjectBrowser::helpRequested);
    layout->addWidget(summary_);

    auto* filterRow = new QHBoxLayout;
    filter_ = new QLineEdit;
    filter_->setPlaceholderText("Find by name, LOT, file or type...");
    filter_->setClearButtonEnabled(true);
    explain(filter_, "Find", "Shows only objects whose name, LOT, type, collision file or reason contains this text.");
    show_ = new QComboBox;
    show_->addItem("All objects");
    show_->addItem("In the navmesh");
    show_->addItem("Left out");
    show_->addItem("Changed by you");
    explain(show_, "Show", "Which objects to list: all, only those the build uses, only those it leaves out, "
                           "or only those whose role you changed.");
    filterRow->addWidget(filter_, 1);
    filterRow->addWidget(show_);
    layout->addLayout(filterRow);
    connect(filter_, &QLineEdit::textChanged, this, &ObjectBrowser::applyFilter);
    connect(show_, &QComboBox::currentIndexChanged, this, &ObjectBrowser::applyFilter);

    auto* split = new QSplitter(Qt::Vertical);
    tree_ = new QTreeWidget;
    tree_->setColumnCount(ColCount);
    tree_->setHeaderLabels({"Name", "Role", "LOT", "Triangles"});
    tree_->setAlternatingRowColors(true);
    tree_->setUniformRowHeights(true);
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(ColName, QHeaderView::Stretch);
    for (int c : {ColRole, ColLot, ColTris}) tree_->header()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    explain(tree_, "Zone contents",
            "The zone as its files lay it out: the LUZ (zone file) holds the terrain, its scenes (LVL files) and "
            "spawner paths; scenes and paths place the objects. Each object shows what the build does with it. "
            "Click one to select it in the view; double-click to fly to it.");
    split->addWidget(tree_);

    auto* lower = new QWidget;
    auto* lowerLayout = new QVBoxLayout(lower);
    lowerLayout->setContentsMargins(0, 0, 0, 0);
    details_ = new QTreeWidget;
    details_->setColumnCount(2);
    details_->setHeaderLabels({"Property", "Value"});
    details_->setAlternatingRowColors(true);
    details_->setRootIsDecorated(true);
    details_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    details_->setWordWrap(true);
    explain(details_, "Details", "Everything known about the selected row: where it comes from in the zone's files, "
                                 "where it stands, its physics, what the build did with it and why, and its config.");
    lowerLayout->addWidget(details_, 1);

    roleHint_ = new QLabel("<b>Role</b> — what the build does with the selected object "
                           "(<a href='roles'>what do they mean?</a>):");
    roleHint_->setTextFormat(Qt::RichText);
    roleHint_->setWordWrap(true);
    connect(roleHint_, &QLabel::linkActivated, this, &ObjectBrowser::helpRequested);
    lowerLayout->addWidget(roleHint_);
    auto* roleGrid = new QGridLayout;
    const std::pair<navmesh::ObjectRole, const char*> roles[] = {
        {navmesh::ObjectRole::Auto, "Use the game's own choice for this object."},
        {navmesh::ObjectRole::Geometry, "Solid: can be walked on, and blocks walking through it."},
        {navmesh::ObjectRole::Carve, "Not walkable: the area it covers is cut out of the mesh, with the radius kept clear."},
        {navmesh::ObjectRole::Both, "Solid geometry, and carved as well."},
        {navmesh::ObjectRole::Ignore, "Left out of the build, as if it was not there."},
    };
    const QIcon icons[] = {QIcon(), roleIcon(true, false, "hkx"), roleIcon(false, true, ""), roleIcon(true, true, ""),
                           roleIcon(false, false, "")};
    int i = 0;
    for (auto [role, text] : roles) {
        auto* b = new QPushButton(icons[i], QString(navmesh::role_name(role)));
        explain(b, QString("Role: %1").arg(navmesh::role_name(role)), text);
        connect(b, &QPushButton::clicked, [this, role]() {
            auto* item = tree_->currentItem();
            const int g = item ? item->data(0, GeoRole).toInt() : -1;
            if (g >= 0) emit roleChosen(g, role);
        });
        roleGrid->addWidget(b, 0, i);
        roleButtons_.push_back(b);
        b->setEnabled(false);
        ++i;
    }
    lowerLayout->addLayout(roleGrid);
    goTo_ = new QPushButton(style()->standardIcon(QStyle::SP_ArrowForward), "Fly To");
    explain(goTo_, "Fly to", "Move the view to the selected object (also: double-click it).");
    goTo_->setEnabled(false);
    connect(goTo_, &QPushButton::clicked, [this]() {
        auto* item = tree_->currentItem();
        const int p = item ? item->data(0, PlacedRole).toInt() : -1;
        const int g = item ? item->data(0, GeoRole).toInt() : -1;
        if (g >= 0) emit flyToGeometry(g);
        else if (geo_ && p >= 0) emit focusRequested(geo_->placed[p].pos[0], geo_->placed[p].pos[1], geo_->placed[p].pos[2]);
    });
    roleGrid->addWidget(goTo_, 1, 0, 1, 5);
    split->addWidget(lower);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    layout->addWidget(split, 1);

    connect(tree_, &QTreeWidget::currentItemChanged, [this](QTreeWidgetItem* item, QTreeWidgetItem*) {
        showDetails(item);
        const int g = item ? item->data(0, GeoRole).toInt() : -1;
        const int p = item ? item->data(0, PlacedRole).toInt() : -1;
        for (auto* b : roleButtons_) b->setEnabled(g >= 0);
        goTo_->setEnabled(g >= 0 || p >= 0);
        if (!selecting_ && item && item->data(0, KindRole).toInt() != KindGroup) emit geometrySelected(g);
    });
    connect(tree_, &QTreeWidget::itemDoubleClicked, [this](QTreeWidgetItem* item, int) {
        if (goTo_->isEnabled() && item == tree_->currentItem()) goTo_->click();
    });
}

QTreeWidgetItem* ObjectBrowser::addGroup(QTreeWidgetItem* parent, const QString& name, const QString& tip,
                                         const QIcon& icon) {
    auto* g = new QTreeWidgetItem(parent);
    g->setText(ColName, name);
    g->setData(0, Qt::UserRole + 10, name);  // base name; counts are appended
    g->setData(0, GeoRole, -1);
    g->setData(0, PlacedRole, -1);
    g->setData(0, KindRole, KindGroup);
    g->setIcon(ColName, icon);
    g->setToolTip(ColName, tip);
    QFont f = g->font(ColName);
    f.setItalic(true);
    g->setFont(ColName, f);
    return g;
}

void ObjectBrowser::fillRow(QTreeWidgetItem* item, int geoIdx, int placedIdx) {
    const navmesh::PlacedObject* po = placedIdx >= 0 ? &geo_->placed[placedIdx] : nullptr;
    if (geoIdx >= 0) {
        const auto& obj = geo_->objects[geoIdx];
        const bool edited = navmesh::current_role(obj) != navmesh::ObjectRole::Auto;
        const char* role = obj.geometry && obj.carve ? "both" : obj.geometry ? "geometry" : obj.carve ? "carve"
                                                                                                    : "ignored";
        item->setText(ColRole, QString(role) + (edited ? " *" : ""));
        item->setIcon(ColRole, roleIcon(obj.geometry, obj.carve, obj.source));
        item->setText(ColTris, QString::number(obj.triangles.size()));
        item->setForeground(ColName, QBrush());
        QFont f = item->font(ColRole);
        f.setBold(edited);
        item->setFont(ColRole, f);
        item->setToolTip(ColRole, edited ? "Changed by you (the game's choice: " +
                                               QString(obj.auto_geometry && obj.auto_carve ? "both"
                                                       : obj.auto_geometry ? "geometry"
                                                       : obj.auto_carve ? "carve" : "ignore") + ")"
                                         : "The game's own choice");
    } else if (po) {
        item->setText(ColRole, navmesh::outcome_name(po->outcome));
        item->setIcon(ColRole, swatch(QColor("#666666"), true));
        item->setToolTip(ColRole, QString::fromStdString(po->reason));
        const QColor dim = QApplication::palette().color(QPalette::Disabled, QPalette::Text);
        item->setForeground(ColName, dim);
        item->setForeground(ColRole, dim);
    }
    if (po) {
        item->setText(ColLot, QString::number(po->lot));
        item->setToolTip(ColName, QString("%1<br>%2").arg(placedName(*po).toHtmlEscaped(),
                                                          QString::fromStdString(po->reason).toHtmlEscaped()));
    }
}

QTreeWidgetItem* ObjectBrowser::addPlaced(QTreeWidgetItem* parent, int placedIdx) {
    const auto& po = geo_->placed[placedIdx];
    auto* item = new QTreeWidgetItem(parent);
    const int g = geoOfPlaced_[placedIdx];
    // Inside a node of one LOT, tell the copies apart by place.
    const bool inLotNode = parent && parent->data(0, KindRole).toInt() == KindGroup && !parent->text(ColLot).isEmpty();
    QString name = inLotNode ? QString("at (%1, %2, %3)").arg(po.pos[0], 0, 'f', 1).arg(po.pos[1], 0, 'f', 1)
                                   .arg(po.pos[2], 0, 'f', 1)
                             : placedName(po);
    if (po.spawner_lot) name += "  (spawned)";
    item->setText(ColName, name);
    item->setData(0, GeoRole, g);
    item->setData(0, PlacedRole, placedIdx);
    item->setData(0, KindRole, KindObject);
    fillRow(item, g, placedIdx);
    if (g >= 0) rowOfGeo_[g] = item;
    return item;
}

void ObjectBrowser::updateGroupCounts(QTreeWidgetItem* item) {
    // Count the visible objects under each group, scene and path.
    std::function<int(QTreeWidgetItem*)> count = [&](QTreeWidgetItem* it) -> int {
        if (it->data(0, KindRole).toInt() == KindObject) return it->isHidden() ? 0 : 1;
        int n = 0;
        for (int i = 0; i < it->childCount(); ++i) n += count(it->child(i));
        const QString base = it->data(0, Qt::UserRole + 10).toString();
        if (!base.isEmpty()) it->setText(ColName, QString("%1  (%2)").arg(base).arg(n));
        return n;
    };
    count(item);
}

void ObjectBrowser::setZone(const navmesh::ZoneGeometry* geo, const QString& title) {
    geo_ = geo;
    tree_->clear();
    details_->clear();
    rowOfGeo_.clear();
    geoOfPlaced_.clear();
    if (!geo_) return;

    rowOfGeo_.assign(geo_->objects.size(), nullptr);
    geoOfPlaced_.assign(geo_->placed.size(), -1);
    for (size_t i = 0; i < geo_->objects.size(); ++i)
        if (geo_->objects[i].placed >= 0 && geo_->objects[i].placed < static_cast<int>(geoOfPlaced_.size()))
            geoOfPlaced_[geo_->objects[i].placed] = static_cast<int>(i);

    int used = 0, carvers = 0;
    for (const auto& po : geo_->placed) {
        used += inBuild(po.outcome);
        carvers += po.outcome == navmesh::PlacedOutcome::Carve || po.outcome == navmesh::PlacedOutcome::Both;
    }
    summary_->setText(QString("<b>%1</b><br>%2 objects placed in %3 scenes and %4 spawner paths; "
                              "<b>%5</b> go into the navmesh (%6 carvers). "
                              "<a href='roles'>About roles</a>")
                          .arg(title.toHtmlEscaped()).arg(geo_->placed.size()).arg(geo_->scenes.size())
                          .arg(geo_->paths.size()).arg(used).arg(carvers));

    const QIcon folder = style()->standardIcon(QStyle::SP_DirIcon);
    const QIcon file = style()->standardIcon(QStyle::SP_FileIcon);

    auto* zone = new QTreeWidgetItem(tree_);
    zone->setText(ColName, title + "  —  " + QString::fromStdString(geo_->zone_file).section('/', -1));
    zone->setIcon(ColName, style()->standardIcon(QStyle::SP_DriveHDIcon));
    zone->setData(0, KindRole, KindZone);
    zone->setData(0, GeoRole, -1);
    zone->setData(0, PlacedRole, -1);
    QFont bold = zone->font(ColName);
    bold.setBold(true);
    zone->setFont(ColName, bold);

    // Terrain
    for (size_t i = 0; i < geo_->objects.size(); ++i) {
        if (geo_->objects[i].source != "terrain") continue;
        auto* t = new QTreeWidgetItem(zone);
        t->setText(ColName, "Terrain  —  " + QString::fromStdString(geo_->terrain_file).section('/', -1));
        t->setData(0, KindRole, KindTerrain);
        t->setData(0, GeoRole, static_cast<int>(i));
        t->setData(0, PlacedRole, -1);
        t->setIcon(ColName, file);
        fillRow(t, static_cast<int>(i), -1);
        rowOfGeo_[i] = t;
    }

    // Objects per scene / per path, sorted into what the build did with them.
    std::map<int, std::vector<int>> byScene, byPath;
    for (size_t p = 0; p < geo_->placed.size(); ++p) {
        const auto& po = geo_->placed[p];
        if (po.path >= 0) byPath[po.path].push_back(static_cast<int>(p));
        else byScene[po.scene].push_back(static_cast<int>(p));
    }
    auto sortByName = [&](std::vector<int>& v) {
        std::stable_sort(v.begin(), v.end(), [&](int a, int b) {
            return placedName(geo_->placed[a]).compare(placedName(geo_->placed[b]), Qt::CaseInsensitive) < 0;
        });
    };
    // Objects under a parent, sorted into what the build did with them; three
    // or more of the same LOT share a node.
    auto addObjects = [&](QTreeWidgetItem* parent, const std::vector<int>& list) {
        std::map<uint32_t, int> perLot;
        for (int p : list) perLot[geo_->placed[p].lot]++;
        std::map<uint32_t, QTreeWidgetItem*> lotNode;
        for (int p : list) {
            const auto& po = geo_->placed[p];
            QTreeWidgetItem* at = parent;
            if (perLot[po.lot] >= 3) {
                auto& n = lotNode[po.lot];
                if (!n) {
                    n = addGroup(parent, placedName(po), QString("All the LOT %1 objects here.").arg(po.lot),
                                 style()->standardIcon(QStyle::SP_DirIcon));
                    QFont f = n->font(ColName);
                    f.setItalic(false);
                    n->setFont(ColName, f);
                    n->setText(ColLot, QString::number(po.lot));
                }
                at = n;
            }
            addPlaced(at, p);
        }
    };
    auto fillObjects = [&](QTreeWidgetItem* parent, std::vector<int> list) {
        sortByName(list);
        std::vector<int> in;
        std::map<navmesh::PlacedOutcome, std::vector<int>> out;
        for (int p : list) {
            if (inBuild(geo_->placed[p].outcome)) in.push_back(p);
            else out[geo_->placed[p].outcome].push_back(p);
        }
        if (!in.empty())
            addObjects(addGroup(parent, "In the navmesh", "Objects the build uses: walkable or blocking geometry, "
                                "and carvers.", roleIcon(true, false, "hkx")), in);
        if (out.empty()) return;
        auto* left = addGroup(parent, "Left out", "Objects that add nothing to the navmesh, by reason.",
                              swatch(QColor("#666666"), true));
        static const std::map<navmesh::PlacedOutcome, std::pair<const char*, const char*>> names = {
            {navmesh::PlacedOutcome::NoShape, {"No navmesh shape",
                "Their physics sends nothing to the navmesh (no physics, a non-carving trigger volume, "
                "add_to_navmesh 0, ...)."}},
            {navmesh::PlacedOutcome::NoFile, {"Missing collision", "Their collision file is missing or empty."}},
            {navmesh::PlacedOutcome::Runtime, {"Changes at run time",
                "Smashables and moving platforms: the server applies them to the navmesh while it runs."}},
            {navmesh::PlacedOutcome::NotLoaded, {"Not on the server",
                "The player, the zone control object, client-only objects and objects whose feature is off."}},
        };
        for (auto& [outcome, items] : out) {
            const auto& n = names.at(outcome);
            addObjects(addGroup(left, n.first, n.second, swatch(QColor("#666666"), true)), items);
        }
    };

    for (size_t s = 0; s < geo_->scenes.size(); ++s) {
        const auto& sc = geo_->scenes[s];
        auto* item = new QTreeWidgetItem(zone);
        const QString base = QString("Scene %1: %2").arg(sc.id)
                                 .arg(sc.name.empty() ? QString::fromStdString(sc.file).section('/', -1)
                                                      : QString::fromStdString(sc.name));
        item->setText(ColName, base);
        item->setData(0, Qt::UserRole + 10, base);
        item->setData(0, KindRole, KindScene);
        item->setData(0, SceneRole, static_cast<int>(s));
        item->setData(0, GeoRole, -1);
        item->setData(0, PlacedRole, -1);
        item->setIcon(ColName, folder);
        item->setToolTip(ColName, QString::fromStdString(sc.file) + (sc.missing ? " (missing)" : ""));
        if (sc.layer == 1) item->setText(ColRole, "audio layer");
        if (auto it = byScene.find(static_cast<int>(s)); it != byScene.end()) fillObjects(item, it->second);
    }

    if (!geo_->paths.empty()) {
        auto* paths = new QTreeWidgetItem(zone);
        paths->setText(ColName, "Spawner paths");
        paths->setData(0, Qt::UserRole + 10, "Spawner paths");
        paths->setData(0, KindRole, KindGroup);
        paths->setData(0, GeoRole, -1);
        paths->setData(0, PlacedRole, -1);
        paths->setIcon(ColName, folder);
        paths->setToolTip(ColName, "Paths in the zone file that make an object at each waypoint when active on load.");
        for (size_t p = 0; p < geo_->paths.size(); ++p) {
            const auto& pi = geo_->paths[p];
            auto* item = new QTreeWidgetItem(paths);
            const QString base = QString::fromStdString(pi.name.empty() ? "(unnamed)" : pi.name);
            item->setText(ColName, base);
            item->setData(0, Qt::UserRole + 10, base);
            item->setData(0, KindRole, KindPath);
            item->setData(0, PathRole, static_cast<int>(p));
            item->setData(0, GeoRole, -1);
            item->setData(0, PlacedRole, -1);
            item->setIcon(ColName, style()->standardIcon(QStyle::SP_FileDialogDetailedView));
            item->setText(ColRole, pi.active_on_load ? QString("%1 waypoints").arg(pi.waypoints) : "inactive");
            if (pi.lot) item->setText(ColLot, QString::number(pi.lot));
            if (auto it = byPath.find(static_cast<int>(p)); it != byPath.end()) fillObjects(item, it->second);
        }
    }

    zone->setExpanded(true);
    for (int i = 0; i < zone->childCount(); ++i) {
        auto* c = zone->child(i);
        if (c->data(0, KindRole).toInt() != KindScene) continue;
        c->setExpanded(true);
        for (int j = 0; j < c->childCount(); ++j)
            if (c->child(j)->text(ColName).startsWith("In the navmesh")) c->child(j)->setExpanded(true);
    }
    applyFilter();
}

void ObjectBrowser::applyFilter() {
    if (!geo_ || tree_->topLevelItemCount() == 0) return;
    const QString f = filter_->text().trimmed();
    const int mode = show_->currentIndex();
    QTreeWidgetItemIterator it(tree_);
    for (; *it; ++it) {
        QTreeWidgetItem* item = *it;
        if (item->data(0, KindRole).toInt() != KindObject) continue;
        const int p = item->data(0, PlacedRole).toInt();
        const int g = item->data(0, GeoRole).toInt();
        const auto& po = geo_->placed[p];
        bool show = true;
        if (mode == 1) show = g >= 0;
        else if (mode == 2) show = g < 0;
        else if (mode == 3) show = g >= 0 && navmesh::current_role(geo_->objects[g]) != navmesh::ObjectRole::Auto;
        if (show && !f.isEmpty()) {
            const QString hay = QString("%1 %2 %3 %4 %5 %6").arg(placedName(po)).arg(po.lot)
                                    .arg(QString::fromStdString(po.type), QString::fromStdString(po.physics_asset),
                                         QString::fromStdString(po.reason), item->text(ColRole));
            show = hay.contains(f, Qt::CaseInsensitive);
        }
        item->setHidden(!show);
        if (show && (!f.isEmpty() || mode != 0))
            for (auto* up = item->parent(); up; up = up->parent()) up->setExpanded(true);
    }
    // Hide groups with nothing left in them.
    std::function<bool(QTreeWidgetItem*)> anyVisible = [&](QTreeWidgetItem* item) -> bool {
        const int kind = item->data(0, KindRole).toInt();
        if (kind == KindObject || kind == KindTerrain) return !item->isHidden();
        bool any = false;
        for (int i = 0; i < item->childCount(); ++i) any = anyVisible(item->child(i)) || any;
        if (kind == KindGroup) item->setHidden(!any && (mode != 0 || !f.isEmpty()));
        return any;
    };
    anyVisible(tree_->topLevelItem(0));
    updateGroupCounts(tree_->topLevelItem(0));
}

void ObjectBrowser::refreshGeometry(int geoIdx) {
    if (!geo_ || geoIdx < 0 || geoIdx >= static_cast<int>(rowOfGeo_.size()) || !rowOfGeo_[geoIdx]) return;
    fillRow(rowOfGeo_[geoIdx], geoIdx, geo_->objects[geoIdx].placed);
    if (tree_->currentItem() == rowOfGeo_[geoIdx]) showDetails(rowOfGeo_[geoIdx]);
    if (show_->currentIndex() == 3) applyFilter();
}

void ObjectBrowser::selectGeometry(int geoIdx) {
    selecting_ = true;
    if (geoIdx >= 0 && geoIdx < static_cast<int>(rowOfGeo_.size()) && rowOfGeo_[geoIdx]) {
        auto* item = rowOfGeo_[geoIdx];
        if (item->isHidden()) { filter_->clear(); show_->setCurrentIndex(0); }
        for (auto* up = item->parent(); up; up = up->parent()) up->setExpanded(true);
        tree_->setCurrentItem(item);
        tree_->scrollToItem(item);
    } else {
        tree_->setCurrentItem(nullptr);
        tree_->clearSelection();
    }
    selecting_ = false;
}

void ObjectBrowser::showDetails(QTreeWidgetItem* item) {
    details_->clear();
    if (!geo_ || !item) return;
    auto section = [&](const QString& name, bool open = true) {
        auto* s = new QTreeWidgetItem(details_);
        s->setText(0, name);
        s->setFirstColumnSpanned(true);
        QFont f = s->font(0);
        f.setBold(true);
        s->setFont(0, f);
        s->setExpanded(open);
        return s;
    };
    auto prop = [](QTreeWidgetItem* parent, const QString& k, const QString& v, const QString& tip = {}) {
        auto* p = new QTreeWidgetItem(parent);
        p->setText(0, k);
        p->setText(1, v);
        p->setToolTip(1, tip.isEmpty() ? v : tip);
        return p;
    };

    const int kind = item->data(0, KindRole).toInt();
    const int g = item->data(0, GeoRole).toInt();
    const int p = item->data(0, PlacedRole).toInt();

    if (kind == KindZone) {
        auto* s = section("Zone");
        prop(s, "Id", QString::number(geo_->zone_id));
        prop(s, "Zone file (LUZ)", QString::fromStdString(geo_->zone_file), "Relative to res/maps");
        prop(s, "Terrain (RAW)", QString::fromStdString(geo_->terrain_file));
        prop(s, "Scenes (LVL)", QString::number(geo_->scenes.size()));
        prop(s, "Spawner paths", QString::number(geo_->paths.size()));
        prop(s, "Objects placed", QString::number(geo_->placed.size()));
        auto* t = section("Triangles loaded");
        prop(t, "Terrain", QString::number(geo_->terrain_tris));
        prop(t, "Collision (HKX)", QString::number(geo_->hkx_tris));
        prop(t, "Model shape (NIF)", QString::number(geo_->nif_tris));
        prop(t, "Primitive shapes", QString::number(geo_->prim_tris));
        return;
    }
    if (kind == KindScene) {
        const auto& sc = geo_->scenes[item->data(0, SceneRole).toInt()];
        auto* s = section("Scene");
        prop(s, "Id", QString::number(sc.id));
        prop(s, "Name", QString::fromStdString(sc.name));
        prop(s, "File (LVL)", QString::fromStdString(sc.file) + (sc.missing ? " — missing" : ""));
        prop(s, "Layer", sc.layer == 1 ? "1 (audio)" : QString("%1 (general)").arg(sc.layer));
        prop(s, "Objects", QString::number(sc.objects));
        return;
    }
    if (kind == KindPath) {
        const auto& pi = geo_->paths[item->data(0, PathRole).toInt()];
        auto* s = section("Spawner path");
        prop(s, "Name", QString::fromStdString(pi.name));
        prop(s, "Spawns LOT", QString::number(pi.lot));
        prop(s, "Waypoints", QString::number(pi.waypoints));
        prop(s, "Active on load", yesNo(pi.active_on_load),
             pi.active_on_load ? "Makes its LOT at each waypoint when the zone loads"
                               : "Makes nothing until a script starts it, so nothing goes into the navmesh");
        return;
    }
    if (kind == KindGroup) {
        auto* s = section(item->data(0, Qt::UserRole + 10).toString());
        prop(s, "About", item->toolTip(ColName));
        return;
    }

    if (g >= 0) {
        const auto& obj = geo_->objects[g];
        if (kind == KindTerrain) {
            auto* s = section("Terrain");
            prop(s, "File (RAW)", QString::fromStdString(geo_->terrain_file));
            prop(s, "Triangles", QString::number(obj.triangles.size()));
            prop(s, "Vertices", QString::number(obj.vertices.size()));
        }
        auto* s = section("In the navmesh");
        const navmesh::ObjectRole now = navmesh::current_role(obj);
        prop(s, "Role", QString(obj.geometry && obj.carve ? "both" : obj.geometry ? "geometry"
                                : obj.carve ? "carve" : "ignore") +
                            (now != navmesh::ObjectRole::Auto ? "  (changed by you)" : "  (the game's choice)"));
        prop(s, "Game's choice", obj.auto_geometry && obj.auto_carve ? "both" : obj.auto_geometry ? "geometry"
                                 : obj.auto_carve ? "carve" : "ignore");
        prop(s, "Shape from", obj.source == "hkx" ? "collision file (HKX)" : obj.source == "nif" ? "model (NIF)"
                              : obj.source == "primitive" ? "primitive shape" : QString::fromStdString(obj.source));
        if (!obj.asset_path.empty()) prop(s, "File", QString::fromStdString(obj.asset_path));
        prop(s, "Triangles", QString::number(obj.triangles.size()));
    }
    if (p < 0) return;
    const auto& po = geo_->placed[p];

    auto* o = section("Object");
    prop(o, "Name", placedName(po), "CDClient Objects.name");
    if (!po.type.empty()) prop(o, "Type", QString::fromStdString(po.type), "CDClient Objects.type");
    prop(o, "LOT", QString::number(po.lot), "The object template id (CDClient Objects.id)");
    if (po.object_id) prop(o, "Object id", QString::number(po.object_id));
    if (po.path >= 0) {
        prop(o, "From", QString("Spawner path \"%1\", waypoint %2")
                            .arg(QString::fromStdString(geo_->paths[po.path].name)).arg(po.waypoint));
    } else if (po.scene >= 0) {
        const auto& sc = geo_->scenes[po.scene];
        prop(o, "From", QString("%1scene %2 (%3)").arg(po.spawner_lot ? "a spawner (LOT 176) in " : "")
                            .arg(sc.id).arg(QString::fromStdString(sc.file)));
        prop(o, "Node type", QString("%1 (%2)").arg(nodeTypeName(po.node_type)).arg(po.node_type),
             "The LVL node type: kept by the client as the object's type only");
    }

    auto* pl = section("Placement");
    prop(pl, "Position", vec(po.pos, 3));
    prop(pl, "Rotation", vec(po.rot, 4), "Quaternion x, y, z, w");
    prop(pl, "Scale", QString::number(po.scale, 'f', 3));

    auto* ph = section("Physics");
    prop(ph, "Component", componentName(po.physics_component));
    if (!po.primitive.empty()) prop(ph, "Shape", "primitive " + QString::fromStdString(po.primitive));
    if (!po.physics_asset.empty()) prop(ph, "Collision file", QString::fromStdString(po.physics_asset));
    prop(ph, "add_to_navmesh", yesNo(po.add_to_navmesh));
    prop(ph, "navmesh_carver", yesNo(po.navmesh_carver));
    prop(ph, "carver_only", yesNo(po.carver_only));
    prop(ph, "create_physics", yesNo(po.create_physics));
    if (po.marked_as_phantom) prop(ph, "markedAsPhantom", "yes");
    if (po.destroyable) prop(ph, "Smashable", "yes");
    if (po.moving_platform) prop(ph, "Moving platform", "yes");

    auto* d = section("Build decision");
    prop(d, "Outcome", navmesh::outcome_name(po.outcome));
    prop(d, "Why", QString::fromStdString(po.reason));

    if (!po.config.empty()) {
        auto* c = section(QString("Config (%1 entries)").arg(po.config.size()), false);
        for (const auto& [k, v] : po.config) prop(c, QString::fromStdString(k), QString::fromStdString(v));
    }
}

} // namespace navmesh_editor
