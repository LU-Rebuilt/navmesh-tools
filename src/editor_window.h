// editor_window.h — QMainWindow for the navmesh editor.
//
// Provides client root selection (auto-finds CDClient), zone picker from
// ZoneTable, navmesh generation with tunable Recast parameters, MSET
// import/export, and a 3D viewport.
#pragma once

#include "navmesh_gl_widget.h"
#include "cdclient_db.h"
#include "recast_builder.h"
#include "zone_edits.h"
#include "zone_geometry.h"

#include <QMainWindow>
#include <QCloseEvent>
#include <QLabel>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QComboBox>
#include <QPushButton>
#include <QListWidget>
#include <QTextEdit>
#include <QAction>
#include <QMenu>
#include <QCheckBox>
#include <QThread>
#include <QFrame>
#include <QDockWidget>
#include <QLineEdit>
#include <QList>

#include <functional>
#include <memory>

struct dtNavMesh;

namespace navmesh_editor {

class HelpDialog;
class HktPanel;
class ObjectBrowser;

class EditorWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit EditorWindow(QWidget* parent = nullptr);
    ~EditorWindow();

    // Set client root and load CDClient database.
    bool setClientRoot(const std::string& path);

    // Start loading a zone in the background (client root must be set first);
    // false if it could not start. The window stays responsive; the zone appears
    // when the load finishes.
    bool loadZone(uint32_t zone_id);
    // Run `fn` once no zone load is running: now, or after the current load.
    void whenLoaded(std::function<void()> fn);

    // Load an existing MSET navmesh file.
    bool loadMset(const std::string& path);

    // Show a zone's Havok AI navmesh (.hkt).
    bool loadHkt(const std::string& path);
    // Convert the shown one to a server navmesh, with the current build settings.
    // With `chosen_only`, just the areas chosen in the view.
    void convertHkt(bool chosen_only = false);
    // Choose what to show of it; for screenshots.
    void showHktPart(const QString& color, bool graph, int min_area, int face, int node);

    // Command-line helpers: use this CDClient database; take settings, grid and
    // reference from a shipped .bin; apply an edits file; build; and save a
    // screenshot of the viewport (then quit) once the build is done.
    void setCdclientPath(const std::string& path) { cdclientPath_ = path; }
    bool matchShipped(const std::string& bin);
    bool loadEditsFile(const std::string& path);
    void generate() { onGenerate(); }
    // whole_window: the whole window instead of the 3D view.
    void setAutoScreenshot(const QString& png, bool whole_window = false) {
        autoScreenshot_ = png;
        autoScreenshotWindow_ = whole_window;
    }

private slots:
    void onSetClientRoot();
    void onZoneSelected(int index);
    void onLoadMset();
    void onSaveMset();
    void onGenerate();
    void onStatsChanged();
    void onObjectSelected(int index);
    void onObjectListClicked(int row);
    void onContextMenu(int objectIndex, QPoint globalPos);
    void onSetCdclient();
    void onMatchShipped();
    void onClearGrid();
    void onLoadReference();
    void onOpenHkt();
    void onExportHkt();
    void clearHkt();
    void chooseHktFace(int face, bool move, bool add = false);
    void chooseHktNode(int node);
    void onCompare();
    void onLoadEdits();
    void onSaveEdits();
    void onPathPoint(float x, float y, float z, bool isEnd);
    void showHelp(const QString& section);
    void clearPathTest();
    void clearNavmesh();     // drop the generated/opened navmesh (the zone stays)
    void clearReference();   // drop the reference outline (the matched grid stays)
    void flyTo(float x, float y, float z);

private:
    void closeEvent(QCloseEvent* event) override;
    bool eventFilter(QObject* obj, QEvent* ev) override;

    // Tick off the Start tab's steps and enable what can be used now.
    void updateSteps();
    // The hint in the middle of the empty viewport.
    void updateViewHint();
    void positionOverlays();

    // Read current Recast config from the UI spinboxes.
    navmesh::BuildConfig currentConfig() const;
    // Put a config into the UI.
    void applyConfig(const navmesh::BuildConfig& cfg);

    // Give an object a role and refresh its colour and list entry.
    void setRole(int idx, navmesh::ObjectRole role);
    QString objectName(int idx) const;   // "name (LOT n)" for messages
    void updateGridLabel();
    // Re-run the path test on the current navmesh.
    void updatePath();
    // Run a build on its own thread, then finishBuild.
    void startBuild(std::function<dtNavMesh*()> build);
    // Install a freshly built navmesh.
    void finishBuild(dtNavMesh* mesh, double seconds, const QString& error);
    // Install a zone loaded in the background (or report why it failed).
    void finishLoad(uint32_t zone_id, std::shared_ptr<navmesh::ZoneGeometry> geo,
                    double seconds, const QString& error);
    // Enable or disable the controls that must wait while a zone loads.
    void setLoading(bool loading);

    // The right-hand tabs.
    QWidget* createStartPanel();
    QWidget* createSettingsPanel();
    QWidget* createObjectsPanel();

    // Populate zone combo box from CDClient ZoneTable.
    void populateZoneList();

    // Populate the object list widget from current geometry.
    void populateObjectList();

    // Log a message to the console panel.
    // Kinds colour the line: info plain, ok green, warn orange.
    enum class LogKind { Info, Ok, Warn };
    void log(const QString& msg, LogKind kind = LogKind::Info);

    // Persist/restore settings via QSettings.
    void saveSettings();
    void restoreSettings();

    NavmeshGLWidget* glWidget_ = nullptr;
    QLabel* statusLabel_ = nullptr;

    // Client + CDClient state
    navmesh::CdClientDb cdclient_;
    std::vector<navmesh::ZoneInfo> zones_;

    // Current loaded state
    navmesh::ZoneGeometry geometry_;
    dtNavMesh* navmesh_ = nullptr;
    dtNavMesh* reference_ = nullptr;
    uint32_t currentZoneId_ = 0;
    std::string cdclientPath_;          // explicit CDClient sqlite (else found under res/)
    QThread* buildThread_ = nullptr;
    QThread* loadThread_ = nullptr;     // zone load in progress (reads cdclient_)
    std::vector<std::function<void()>> afterLoad_;
    QString autoScreenshot_;
    bool autoScreenshotWindow_ = false;
    uint32_t loadingZoneId_ = 0;
    bool savedMset_ = false;

    // Actions shared by the menus, toolbar and Start tab
    QAction* clientRootAct_ = nullptr;
    QAction* openMsetAct_ = nullptr;
    QAction* saveMsetAct_ = nullptr;
    QAction* matchAct_ = nullptr;
    QAction* generateAct_ = nullptr;
    QAction* guideAct_ = nullptr;
    QAction* clearNavAct_ = nullptr;
    QAction* clearRefAct_ = nullptr;
    QAction* clearAllAct_ = nullptr;

    // Start tab
    QLabel* stepTitle_[6] = {};
    QFrame* stepBox_[6] = {};
    QLabel* rootPathLabel_ = nullptr;
    QLabel* zoneStatusLabel_ = nullptr;
    QLabel* buildStatusLabel_ = nullptr;

    // Build Settings tab
    QCheckBox* advancedCheck_ = nullptr;
    QList<QWidget*> advancedWidgets_;

    // Havok Navmesh tab
    HktPanel* hktPanel_ = nullptr;
    QDockWidget* hktDock_ = nullptr;
    std::shared_ptr<const lu::assets::HkaiNavMeshFile> hkt_;
    QString hktPath_;
    navmesh::HktRegions hktChosen_;
    bool convertingHkt_ = false;

    // Objects tab
    ObjectBrowser* objectBrowser_ = nullptr;
    QDockWidget* objectsDock_ = nullptr;

    // Viewport overlays and help window
    QLabel* viewHint_ = nullptr;
    QLabel* legend_ = nullptr;
    HelpDialog* help_ = nullptr;

    // Tile grid from a shipped .bin (origin / extent), prune, threads
    navmesh::BuildConfig grid_;
    QLabel* gridLabel_ = nullptr;
    QCheckBox* pruneCheck_ = nullptr;
    QCheckBox* cropCheck_ = nullptr;
    QSpinBox* threadsSpin_ = nullptr;

    // Path test
    bool hasStart_ = false, hasEnd_ = false;
    float pathStart_[3] = {0, 0, 0}, pathEnd_[3] = {0, 0, 0};

    // Zone selector widgets
    QPushButton* clientRootBtn_ = nullptr;
    QComboBox* zoneCombo_ = nullptr;
    QPushButton* loadZoneBtn_ = nullptr;

    // Object list and console
    QTextEdit* console_ = nullptr;
    QAction* terrainToggle_ = nullptr;

    // Recast parameter spinboxes
    QDoubleSpinBox* cellSizeSpin_ = nullptr;
    QDoubleSpinBox* cellHeightSpin_ = nullptr;
    QDoubleSpinBox* agentHeightSpin_ = nullptr;
    QDoubleSpinBox* agentRadiusSpin_ = nullptr;
    QDoubleSpinBox* agentMaxClimbSpin_ = nullptr;
    QDoubleSpinBox* agentMaxSlopeSpin_ = nullptr;
    QSpinBox* tileSizeSpin_ = nullptr;
    QDoubleSpinBox* edgeMaxLenSpin_ = nullptr;
    QDoubleSpinBox* edgeMaxErrorSpin_ = nullptr;
    QSpinBox* regionMinSizeSpin_ = nullptr;
    QSpinBox* regionMergeSizeSpin_ = nullptr;
    QDoubleSpinBox* detailSampleDistSpin_ = nullptr;
    QDoubleSpinBox* detailSampleMaxErrorSpin_ = nullptr;
    QSpinBox* maxVertsPerPolySpin_ = nullptr;
};

} // namespace navmesh_editor
