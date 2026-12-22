// hkt_panel.h — The Havok Navmesh tab: everything a .hkt file holds. How the view
// draws it, the file's own values, and all members of the chosen face or path graph node.
#pragma once

#include "hkt_navmesh.h"

#include <QWidget>

#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;

namespace navmesh_editor {

// What a face's colour in the view stands for.
enum class HktColor { Height, Region, Cluster, Data };

struct HktView {
    HktColor color = HktColor::Height;
    bool faces = true;      // filled faces
    bool edges = true;      // face outlines, borders brighter
    bool graph = false;     // the path graph over them
    int min_area = 0;       // leave out connected areas smaller than this, in m2
};

class HktPanel : public QWidget {
    Q_OBJECT
public:
    explicit HktPanel(QWidget* parent = nullptr);

    // Show a file (nullptr: none). `name` is its path.
    void setFile(std::shared_ptr<const lu::assets::HkaiNavMeshFile> file, const QString& name);
    // Show a face's or a path graph node's values (-1: none).
    void showFace(int face);
    void showNode(int node);
    void setConverting(bool on);
    // The connected areas chosen in the view.
    void setChosen(const navmesh::HktRegions& regions);
    HktView view() const;
    void setView(const HktView& v);

signals:
    void openRequested();
    void convertRequested();
    void convertChosenRequested();   // only the chosen areas
    void exportRequested();
    void clearRequested();
    void viewChanged();
    void faceChosen(int face);      // picked in the panel; -1: none
    void nodeChosen(int node);
    void focusRequested(float x, float y, float z);

private:
    void fillFile(const QString& name);
    void onItemActivated(QTreeWidgetItem* item);

    std::shared_ptr<const lu::assets::HkaiNavMeshFile> file_;
    QLabel* title_ = nullptr;
    navmesh::HktRegions chosen_;
    bool converting_ = false;
    QPushButton* convertChosen_ = nullptr;
    QPushButton *convert_ = nullptr, *export_ = nullptr, *clear_ = nullptr;
    QComboBox* color_ = nullptr;
    QCheckBox *faces_ = nullptr, *edges_ = nullptr, *graph_ = nullptr;
    QSpinBox* minArea_ = nullptr;
    QSpinBox *faceSpin_ = nullptr, *nodeSpin_ = nullptr;
    QPushButton *faceGo_ = nullptr, *nodeGo_ = nullptr;
    QTreeWidget* fileTree_ = nullptr;
    QTreeWidget* selection_ = nullptr;
};

} // namespace navmesh_editor
