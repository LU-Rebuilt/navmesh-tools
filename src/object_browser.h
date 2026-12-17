// object_browser.h — The Objects tab: the zone laid out the way its files are
// (LUZ > terrain, scenes (LVL) and spawner paths > objects), every placed object
// with what the build did with it and why, and a details view of the selection.
#pragma once

#include "zone_edits.h"
#include "zone_geometry.h"

#include <QWidget>

#include <vector>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace navmesh_editor {

class ObjectBrowser : public QWidget {
    Q_OBJECT
public:
    explicit ObjectBrowser(QWidget* parent = nullptr);

    // Show a zone (nullptr: none). `title` names it, e.g. "1100 — Avant Gardens".
    // The geometry must stay alive while shown; call again after it changes.
    void setZone(const navmesh::ZoneGeometry* geo, const QString& title);
    // Refresh one geometry object's row (after its role changed).
    void refreshGeometry(int geoIdx);
    // Select the row of a geometry object (-1: clear).
    void selectGeometry(int geoIdx);

    // The colour the view draws an object of this role in, as a small icon.
    static QIcon roleIcon(bool geometry, bool carve, const std::string& source);

signals:
    void geometrySelected(int geoIdx);                 // a row with geometry was chosen (-1: none)
    void flyToGeometry(int geoIdx);                    // move the view to a geometry object
    void focusRequested(float x, float y, float z);    // move the view to a point
    void roleChosen(int geoIdx, navmesh::ObjectRole role);
    void helpRequested(const QString& section);

private:
    QTreeWidgetItem* addPlaced(QTreeWidgetItem* parent, int placedIdx);
    QTreeWidgetItem* addGroup(QTreeWidgetItem* parent, const QString& name, const QString& tip, const QIcon& icon);
    void fillRow(QTreeWidgetItem* item, int geoIdx, int placedIdx);
    void showDetails(QTreeWidgetItem* item);
    void applyFilter();
    void updateGroupCounts(QTreeWidgetItem* item);

    const navmesh::ZoneGeometry* geo_ = nullptr;
    std::vector<int> geoOfPlaced_;                  // placed index -> geometry index (-1)
    std::vector<QTreeWidgetItem*> rowOfGeo_;        // geometry index -> row
    QLabel* summary_ = nullptr;
    QLineEdit* filter_ = nullptr;
    QComboBox* show_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QTreeWidget* details_ = nullptr;
    QLabel* roleHint_ = nullptr;
    std::vector<QPushButton*> roleButtons_;
    QPushButton* goTo_ = nullptr;
    bool selecting_ = false;
};

} // namespace navmesh_editor
