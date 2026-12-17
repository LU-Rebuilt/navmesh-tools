// editor_window.cpp — EditorWindow implementation for the navmesh editor.

#include "editor_window.h"
#include "mset_writer.h"
#include "navmesh_stats.h"
#include "netdevil/zone/luz/luz_reader.h"

#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include "file_browser.h"

#include <QMenuBar>
#include <QFileDialog>
#include <QMessageBox>
#include <QStatusBar>
#include <QDockWidget>
#include <QFormLayout>
#include <QGroupBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QApplication>
#include <QLineEdit>
#include <QSettings>
#include <QCloseEvent>
#include <QElapsedTimer>
#include <QPointer>

#include <filesystem>
#include <fstream>
#include <cmath>
#include <unordered_set>

namespace navmesh_editor {

EditorWindow::EditorWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowTitle("Navmesh Editor");
    resize(1280, 800);

    // Central widget — 3D viewport
    glWidget_ = new NavmeshGLWidget(this);
    setCentralWidget(glWidget_);

    // ---- Menu bar ----

    auto* fileMenu = menuBar()->addMenu("&File");

    fileMenu->addAction("Set Client &Root...", QKeySequence("Ctrl+R"),
                        this, &EditorWindow::onSetClientRoot);
    fileMenu->addAction("Set CDClient &Database...", this, &EditorWindow::onSetCdclient);

    fileMenu->addSeparator();

    fileMenu->addAction("&Open MSET...", QKeySequence::Open,
                        this, &EditorWindow::onLoadMset);

    fileMenu->addAction("&Save MSET...", QKeySequence::Save,
                        this, &EditorWindow::onSaveMset);

    fileMenu->addSeparator();
    fileMenu->addAction("Load &Edits...", QKeySequence("Ctrl+E"), this, &EditorWindow::onLoadEdits);
    fileMenu->addAction("Save Edi&ts...", QKeySequence("Ctrl+Shift+E"), this, &EditorWindow::onSaveEdits);

    fileMenu->addSeparator();
    fileMenu->addAction("Load Re&ference MSET...", this, &EditorWindow::onLoadReference);

    fileMenu->addSeparator();

    fileMenu->addAction("&Quit", QKeySequence::Quit,
                        this, &QWidget::close);

    // Build menu
    auto* buildMenu = menuBar()->addMenu("&Build");

    buildMenu->addAction("&Generate Navmesh", QKeySequence("Ctrl+G"),
                         this, &EditorWindow::onGenerate);
    buildMenu->addAction("&Match Shipped .bin...", this, &EditorWindow::onMatchShipped);
    buildMenu->addAction("&Compare with Reference", this, &EditorWindow::onCompare);
    buildMenu->addAction("Clear &Path Test", [this]() {
        hasStart_ = hasEnd_ = false;
        glWidget_->clearPath();
    });

    // View menu
    auto* viewMenu = menuBar()->addMenu("&View");

    auto* showSourceAct = viewMenu->addAction("Show &Source Geometry");
    showSourceAct->setCheckable(true);
    showSourceAct->setChecked(true);
    connect(showSourceAct, &QAction::toggled, [this](bool checked) {
        glWidget_->showSourceGeo_ = checked;
        glWidget_->update();
    });

    auto* showNavAct = viewMenu->addAction("Show &Navmesh");
    showNavAct->setCheckable(true);
    showNavAct->setChecked(true);
    connect(showNavAct, &QAction::toggled, [this](bool checked) {
        glWidget_->showNavmesh_ = checked;
        glWidget_->update();
    });

    auto* showRefAct = viewMenu->addAction("Show &Reference Navmesh");
    showRefAct->setCheckable(true);
    showRefAct->setChecked(true);
    connect(showRefAct, &QAction::toggled, [this](bool checked) {
        glWidget_->showReference_ = checked;
        glWidget_->update();
    });

    viewMenu->addSeparator();

    auto* showWireAct = viewMenu->addAction("Show &Wireframe");
    showWireAct->setCheckable(true);
    showWireAct->setChecked(true);
    connect(showWireAct, &QAction::toggled, [this](bool checked) {
        glWidget_->showWireframe = checked;
        glWidget_->update();
    });

    auto* showTerrainAct = viewMenu->addAction("Show &Terrain");
    showTerrainAct->setCheckable(true);
    showTerrainAct->setChecked(true);
    connect(showTerrainAct, &QAction::toggled, [this](bool checked) {
        // Toggle terrain visibility (index 0 if present)
        if (!geometry_.objects.empty() && geometry_.objects[0].source == "terrain") {
            glWidget_->setObjectVisible(0, checked);
        }
    });
    // Store so we can update it when terrain auto-hides
    terrainToggle_ = showTerrainAct;

    auto* showSolidAct = viewMenu->addAction("Show S&olid Fill");
    showSolidAct->setCheckable(true);
    showSolidAct->setChecked(true);
    connect(showSolidAct, &QAction::toggled, [this](bool checked) {
        glWidget_->showSolid = checked;
        glWidget_->update();
    });

    viewMenu->addSeparator();

    viewMenu->addAction("&Fit to Visible", QKeySequence("F"),
                        [this]() { glWidget_->fitToVisible(); });

    viewMenu->addAction("Fit to &Selected", QKeySequence("Shift+F"),
                        [this]() {
                            int idx = glWidget_->selectedIndex();
                            if (idx >= 0) glWidget_->fitToMesh(idx);
                        });

    // Help menu
    auto* helpMenu = menuBar()->addMenu("&Help");
    helpMenu->addAction("&Controls", [this]() {
        QMessageBox::information(this, "Navmesh Editor — Controls",
            "<h3>Camera Controls</h3>"
            "<ul>"
            "<li><b>Left-drag</b> — Orbit camera</li>"
            "<li><b>Right-drag</b> — Pan camera</li>"
            "<li><b>Scroll wheel / Middle-drag</b> — Zoom in/out</li>"
            "<li><b>Click</b> — Select object; <b>right-click</b> — object menu (role, hide, fit)</li>"
            "<li><b>Shift+click</b> / <b>Ctrl+click</b> — Path test start / end</li>"
            "</ul>"
            "<h3>Layers</h3>"
            "<ul>"
            "<li><b style='color:#999'>Grey/brown</b> — Geometry (terrain, HKX collision, primitives)</li>"
            "<li><b style='color:#e33'>Red</b> — Carvers (area removed from the mesh)</li>"
            "<li><b style='color:#e90'>Orange</b> — Geometry that is also carved</li>"
            "<li><b style='color:#666'>Faint</b> — Ignored objects</li>"
            "<li><b style='color:#44bb55'>Colored</b> — Navmesh polygons (per-tile coloring)</li>"
            "<li><b style='color:#f4f'>Magenta outline</b> — Reference navmesh (File &gt; Load Reference)</li>"
            "<li><b style='color:#ee3'>Yellow line</b> — Path test result</li>"
            "</ul>"
            "<h3>Workflow</h3>"
            "<ol>"
            "<li>File &gt; Set Client Root (point to LU client directory)</li>"
            "<li>Select a zone from the dropdown and click Load Zone</li>"
            "<li>Optionally Build &gt; Match Shipped .bin to take a shipped mesh's settings and grid</li>"
            "<li>Adjust Recast parameters in the side panel and object roles in the Objects tab</li>"
            "<li>Build &gt; Generate Navmesh (Ctrl+G); test paths with Shift/Ctrl+click</li>"
            "<li>File &gt; Save Edits to keep roles and settings (navmesh_cli --edits builds the same)</li>"
            "<li>File &gt; Save MSET to export for DarkflameServer</li>"
            "</ol>"
        );
    });
    helpMenu->addAction("&About", [this]() {
        QMessageBox::about(this, "About Navmesh Editor",
            "<b>Navmesh Editor</b><br>"
            "Part of the LU-Rebuilt project<br><br>"
            "Generates and visualizes Recast/Detour navigation meshes<br>"
            "for LEGO Universe zones. Output is DarkflameServer-compatible<br>"
            "MSET binary format.<br><br>"
            "Pipeline: LUZ &rarr; LVL scenes &rarr; CDClient LOT lookup<br>"
            "&rarr; HKX collision (preferred) / NIF mesh (fallback)");
    });

    // ---- Parameter dock (right) ----

    auto* paramDock = new QDockWidget("Zone && Parameters", this);
    paramDock->setWidget(createParamPanel());
    paramDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    addDockWidget(Qt::RightDockWidgetArea, paramDock);

    // ---- Object list dock (right, below params) ----

    auto* objDock = new QDockWidget("Objects", this);
    auto* objPanel = new QWidget;
    auto* objLayout = new QVBoxLayout(objPanel);
    objLayout->setContentsMargins(2, 2, 2, 2);

    objectList_ = new QListWidget;
    objectList_->setSelectionMode(QAbstractItemView::SingleSelection);
    objLayout->addWidget(objectList_);

    // Role buttons for the selected object
    auto* roleRow = new QHBoxLayout;
    for (auto role : {navmesh::ObjectRole::Auto, navmesh::ObjectRole::Geometry, navmesh::ObjectRole::Carve,
                      navmesh::ObjectRole::Both, navmesh::ObjectRole::Ignore}) {
        auto* b = new QPushButton(QString(navmesh::role_name(role)));
        b->setToolTip("Set the selected object's role");
        connect(b, &QPushButton::clicked, [this, role]() {
            int idx = glWidget_->selectedIndex();
            if (idx >= 0) setRole(idx, role);
        });
        roleRow->addWidget(b);
    }
    objLayout->addLayout(roleRow);

    objDock->setWidget(objPanel);
    objDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    addDockWidget(Qt::RightDockWidgetArea, objDock);
    tabifyDockWidget(paramDock, objDock);
    paramDock->raise(); // show params tab by default

    connect(objectList_, &QListWidget::currentRowChanged,
            this, &EditorWindow::onObjectListClicked);

    // ---- Console dock (bottom) ----

    auto* consoleDock = new QDockWidget("Console", this);
    console_ = new QTextEdit;
    console_->setReadOnly(true);
    console_->setFont(QFont("monospace", 9));
    console_->setMaximumHeight(200);
    consoleDock->setWidget(console_);
    consoleDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    addDockWidget(Qt::BottomDockWidgetArea, consoleDock);

    // ---- Status bar ----

    statusLabel_ = new QLabel("Set client root to begin (File > Set Client Root)");
    statusBar()->addWidget(statusLabel_, 1);

    connect(glWidget_, &NavmeshGLWidget::statsChanged,
            this, &EditorWindow::onStatsChanged);
    connect(glWidget_, &NavmeshGLWidget::meshClicked,
            this, &EditorWindow::onObjectSelected);
    connect(glWidget_, &NavmeshGLWidget::contextRequested,
            this, &EditorWindow::onContextMenu);
    connect(glWidget_, &NavmeshGLWidget::pathPointPicked,
            this, &EditorWindow::onPathPoint);

    // Restore persisted settings from previous session
    restoreSettings();
}

EditorWindow::~EditorWindow() {
    if (buildThread_) buildThread_->wait();
    if (loadThread_) loadThread_->wait();
    if (reference_) dtFreeNavMesh(reference_);
    if (navmesh_) {
        dtFreeNavMesh(navmesh_);
        navmesh_ = nullptr;
    }
}

// ---------------------------------------------------------------------------
// Parameter panel
// ---------------------------------------------------------------------------

QWidget* EditorWindow::createParamPanel() {
    auto* panel = new QWidget;
    auto* layout = new QVBoxLayout(panel);

    // ---- Zone selector group ----
    auto* zoneGroup = new QGroupBox("Zone");
    auto* zoneLayout = new QVBoxLayout(zoneGroup);

    auto* rootLayout = new QHBoxLayout;
    clientRootBtn_ = new QPushButton("Set Client Root...");
    connect(clientRootBtn_, &QPushButton::clicked, this, &EditorWindow::onSetClientRoot);
    rootLayout->addWidget(clientRootBtn_);
    zoneLayout->addLayout(rootLayout);

    zoneCombo_ = new QComboBox;
    zoneCombo_->setEnabled(false);
    zoneCombo_->setPlaceholderText("No client root set");
    zoneCombo_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    zoneLayout->addWidget(zoneCombo_);

    loadZoneBtn_ = new QPushButton("Load Zone");
    loadZoneBtn_->setEnabled(false);
    connect(loadZoneBtn_, &QPushButton::clicked, [this]() {
        int idx = zoneCombo_->currentIndex();
        if (idx >= 0) onZoneSelected(idx);
    });
    zoneLayout->addWidget(loadZoneBtn_);

    layout->addWidget(zoneGroup);

    // ---- Recast parameters ----

    navmesh::BuildConfig defaults;

    // Agent group
    auto* agentGroup = new QGroupBox("Agent");
    auto* agentForm = new QFormLayout(agentGroup);

    agentHeightSpin_ = new QDoubleSpinBox;
    agentHeightSpin_->setRange(0.1, 10.0);
    agentHeightSpin_->setSingleStep(0.1);
    agentHeightSpin_->setValue(defaults.agent_height);
    agentForm->addRow("Height:", agentHeightSpin_);

    agentRadiusSpin_ = new QDoubleSpinBox;
    agentRadiusSpin_->setRange(0.1, 5.0);
    agentRadiusSpin_->setSingleStep(0.1);
    agentRadiusSpin_->setValue(defaults.agent_radius);
    agentForm->addRow("Radius:", agentRadiusSpin_);

    agentMaxClimbSpin_ = new QDoubleSpinBox;
    agentMaxClimbSpin_->setRange(0.0, 5.0);
    agentMaxClimbSpin_->setSingleStep(0.1);
    agentMaxClimbSpin_->setValue(defaults.agent_max_climb);
    agentForm->addRow("Max Climb:", agentMaxClimbSpin_);

    agentMaxSlopeSpin_ = new QDoubleSpinBox;
    agentMaxSlopeSpin_->setRange(0.0, 90.0);
    agentMaxSlopeSpin_->setSingleStep(1.0);
    agentMaxSlopeSpin_->setValue(defaults.agent_max_slope);
    agentMaxSlopeSpin_->setSuffix("\u00B0");
    agentForm->addRow("Max Slope:", agentMaxSlopeSpin_);

    layout->addWidget(agentGroup);

    // Voxel group
    auto* voxelGroup = new QGroupBox("Voxelization");
    auto* voxelForm = new QFormLayout(voxelGroup);

    cellSizeSpin_ = new QDoubleSpinBox;
    cellSizeSpin_->setRange(0.05, 5.0);
    cellSizeSpin_->setSingleStep(0.05);
    cellSizeSpin_->setDecimals(2);
    cellSizeSpin_->setValue(defaults.cell_size);
    voxelForm->addRow("Cell Size:", cellSizeSpin_);

    cellHeightSpin_ = new QDoubleSpinBox;
    cellHeightSpin_->setRange(0.05, 5.0);
    cellHeightSpin_->setSingleStep(0.05);
    cellHeightSpin_->setDecimals(2);
    cellHeightSpin_->setValue(defaults.cell_height);
    voxelForm->addRow("Cell Height:", cellHeightSpin_);

    tileSizeSpin_ = new QSpinBox;
    tileSizeSpin_->setRange(8, 256);
    tileSizeSpin_->setValue(defaults.tile_size);
    voxelForm->addRow("Tile Size:", tileSizeSpin_);

    layout->addWidget(voxelGroup);

    // Region group
    auto* regionGroup = new QGroupBox("Region");
    auto* regionForm = new QFormLayout(regionGroup);

    regionMinSizeSpin_ = new QSpinBox;
    regionMinSizeSpin_->setRange(1, 100);
    regionMinSizeSpin_->setValue(defaults.region_min_size);
    regionForm->addRow("Min Size:", regionMinSizeSpin_);

    regionMergeSizeSpin_ = new QSpinBox;
    regionMergeSizeSpin_->setRange(1, 100);
    regionMergeSizeSpin_->setValue(defaults.region_merge_size);
    regionForm->addRow("Merge Size:", regionMergeSizeSpin_);

    layout->addWidget(regionGroup);

    // Edge group
    auto* edgeGroup = new QGroupBox("Edge");
    auto* edgeForm = new QFormLayout(edgeGroup);

    edgeMaxLenSpin_ = new QDoubleSpinBox;
    edgeMaxLenSpin_->setRange(0.0, 100.0);
    edgeMaxLenSpin_->setSingleStep(1.0);
    edgeMaxLenSpin_->setValue(defaults.edge_max_len);
    edgeForm->addRow("Max Length:", edgeMaxLenSpin_);

    edgeMaxErrorSpin_ = new QDoubleSpinBox;
    edgeMaxErrorSpin_->setRange(0.0, 10.0);
    edgeMaxErrorSpin_->setSingleStep(0.1);
    edgeMaxErrorSpin_->setValue(defaults.edge_max_error);
    edgeForm->addRow("Max Error:", edgeMaxErrorSpin_);

    maxVertsPerPolySpin_ = new QSpinBox;
    maxVertsPerPolySpin_->setRange(3, 12);
    maxVertsPerPolySpin_->setValue(defaults.max_verts_per_poly);
    edgeForm->addRow("Max Verts/Poly:", maxVertsPerPolySpin_);

    layout->addWidget(edgeGroup);

    // Detail group
    auto* detailGroup = new QGroupBox("Detail Mesh");
    auto* detailForm = new QFormLayout(detailGroup);

    detailSampleDistSpin_ = new QDoubleSpinBox;
    detailSampleDistSpin_->setRange(0.0, 50.0);
    detailSampleDistSpin_->setSingleStep(1.0);
    detailSampleDistSpin_->setValue(defaults.detail_sample_dist);
    detailForm->addRow("Sample Dist:", detailSampleDistSpin_);

    detailSampleMaxErrorSpin_ = new QDoubleSpinBox;
    detailSampleMaxErrorSpin_->setRange(0.0, 10.0);
    detailSampleMaxErrorSpin_->setSingleStep(0.5);
    detailSampleMaxErrorSpin_->setValue(defaults.detail_sample_max_error);
    detailForm->addRow("Sample Max Error:", detailSampleMaxErrorSpin_);

    layout->addWidget(detailGroup);

    // Generate button
    // Tile grid / build options
    auto* gridGroup = new QGroupBox("Grid && Build");
    auto* gridForm = new QFormLayout(gridGroup);
    gridLabel_ = new QLabel;
    gridLabel_->setWordWrap(true);
    gridForm->addRow("Grid:", gridLabel_);
    auto* gridRow = new QHBoxLayout;
    auto* matchBtn = new QPushButton("Match shipped .bin...");
    matchBtn->setToolTip("Take cell size, tile size, agent and tile grid (origin, extent) from a shipped mesh");
    connect(matchBtn, &QPushButton::clicked, this, &EditorWindow::onMatchShipped);
    auto* clearBtn = new QPushButton("Free grid");
    clearBtn->setToolTip("Start the grid at the geometry's corner and cover all of it");
    connect(clearBtn, &QPushButton::clicked, this, &EditorWindow::onClearGrid);
    gridRow->addWidget(matchBtn);
    gridRow->addWidget(clearBtn);
    gridForm->addRow(gridRow);
    cropCheck_ = new QCheckBox("Crop at the zone's boundary (drop land outside the walls)");
    cropCheck_->setChecked(true);
    cropCheck_->setToolTip("Drops islands that run out to the terrain edge with nothing placed on them. "
                           "Not used while matching a shipped mesh: its tiles carry its cropping.");
    gridForm->addRow(cropCheck_);
    pruneCheck_ = new QCheckBox("Keep only what the spawn point and objects reach");
    gridForm->addRow(pruneCheck_);
    threadsSpin_ = new QSpinBox;
    threadsSpin_->setRange(0, 256);
    threadsSpin_->setSpecialValueText("all cores");
    gridForm->addRow("Threads:", threadsSpin_);
    layout->addWidget(gridGroup);
    updateGridLabel();

    genBtn_ = new QPushButton("Generate Navmesh");
    genBtn_->setStyleSheet("QPushButton { padding: 8px; font-weight: bold; }");
    connect(genBtn_, &QPushButton::clicked, this, &EditorWindow::onGenerate);
    layout->addWidget(genBtn_);

    layout->addStretch();
    return panel;
}

navmesh::BuildConfig EditorWindow::currentConfig() const {
    navmesh::BuildConfig cfg;
    cfg.cell_size       = static_cast<float>(cellSizeSpin_->value());
    cfg.cell_height     = static_cast<float>(cellHeightSpin_->value());
    cfg.agent_height    = static_cast<float>(agentHeightSpin_->value());
    cfg.agent_radius    = static_cast<float>(agentRadiusSpin_->value());
    cfg.agent_max_climb = static_cast<float>(agentMaxClimbSpin_->value());
    cfg.agent_max_slope = static_cast<float>(agentMaxSlopeSpin_->value());
    cfg.tile_size       = tileSizeSpin_->value();
    cfg.edge_max_len    = static_cast<float>(edgeMaxLenSpin_->value());
    cfg.edge_max_error  = static_cast<float>(edgeMaxErrorSpin_->value());
    cfg.region_min_size = regionMinSizeSpin_->value();
    cfg.region_merge_size = regionMergeSizeSpin_->value();
    cfg.detail_sample_dist      = static_cast<float>(detailSampleDistSpin_->value());
    cfg.detail_sample_max_error = static_cast<float>(detailSampleMaxErrorSpin_->value());
    cfg.max_verts_per_poly = maxVertsPerPolySpin_->value();
    cfg.has_origin = grid_.has_origin;
    cfg.has_limit = grid_.has_limit;
    std::copy(grid_.origin, grid_.origin + 3, cfg.origin);
    std::copy(grid_.limit, grid_.limit + 3, cfg.limit);
    cfg.tile_mask = grid_.tile_mask;
    cfg.prune = pruneCheck_->isChecked();
    cfg.crop = cropCheck_->isChecked() && grid_.tile_mask.empty();
    cfg.threads = threadsSpin_->value();
    return cfg;
}

void EditorWindow::applyConfig(const navmesh::BuildConfig& cfg) {
    cellSizeSpin_->setValue(cfg.cell_size);
    cellHeightSpin_->setValue(cfg.cell_height);
    agentHeightSpin_->setValue(cfg.agent_height);
    agentRadiusSpin_->setValue(cfg.agent_radius);
    agentMaxClimbSpin_->setValue(cfg.agent_max_climb);
    agentMaxSlopeSpin_->setValue(cfg.agent_max_slope);
    tileSizeSpin_->setValue(cfg.tile_size);
    edgeMaxLenSpin_->setValue(cfg.edge_max_len);
    edgeMaxErrorSpin_->setValue(cfg.edge_max_error);
    regionMinSizeSpin_->setValue(cfg.region_min_size);
    regionMergeSizeSpin_->setValue(cfg.region_merge_size);
    detailSampleDistSpin_->setValue(cfg.detail_sample_dist);
    detailSampleMaxErrorSpin_->setValue(cfg.detail_sample_max_error);
    maxVertsPerPolySpin_->setValue(cfg.max_verts_per_poly);
    grid_ = cfg;
    pruneCheck_->setChecked(cfg.prune);
    if (cfg.tile_mask.empty()) cropCheck_->setChecked(cfg.crop);
    updateGridLabel();
}

void EditorWindow::updateGridLabel() {
    if (!gridLabel_) return;
    if (!grid_.has_origin && !grid_.has_limit && grid_.tile_mask.empty()) {
        gridLabel_->setText("free (covers all geometry)");
        return;
    }
    QString t;
    if (grid_.has_origin)
        t += QString("origin (%1, %2, %3)").arg(grid_.origin[0], 0, 'f', 2).arg(grid_.origin[1], 0, 'f', 2)
                 .arg(grid_.origin[2], 0, 'f', 2);
    if (grid_.has_limit)
        t += QString("%1to (%2, %3)").arg(t.isEmpty() ? "" : "\n").arg(grid_.limit[0], 0, 'f', 2)
                 .arg(grid_.limit[2], 0, 'f', 2);
    if (!grid_.tile_mask.empty())
        t += QString("\n%1 tiles from the shipped mesh").arg(grid_.tile_mask.size());
    gridLabel_->setText(t);
}

// ---------------------------------------------------------------------------
// Zone list
// ---------------------------------------------------------------------------

void EditorWindow::populateZoneList() {
    namespace fs = std::filesystem;
    zoneCombo_->clear();

    auto all_zones = cdclient_.get_zones();

    // Zones whose map file (ZoneTable.zoneName) is on disk
    zones_.clear();
    for (auto& z : all_zones)
        if (!navmesh::find_zone_file(cdclient_, z.zone_id).empty()) zones_.push_back(z);

    for (const auto& z : zones_) {
        QString label = QString("%1 — %2")
            .arg(z.zone_id)
            .arg(z.zone_name.empty()
                ? QString("Zone %1").arg(z.zone_id)
                : QString::fromStdString(z.zone_name));
        zoneCombo_->addItem(label);
    }

    zoneCombo_->setEnabled(!zones_.empty());
    loadZoneBtn_->setEnabled(!zones_.empty());

    if (zones_.empty()) {
        zoneCombo_->setPlaceholderText("No zones found on disk");
    } else {
        zoneCombo_->setPlaceholderText(
            QString("Select zone (%1 available)").arg(zones_.size()));
    }

    statusBar()->showMessage(
        QString("CDClient loaded: %1 zones on disk (of %2 in database)")
            .arg(zones_.size()).arg(all_zones.size()), 5000);
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

bool EditorWindow::setClientRoot(const std::string& path) {
    if (loadThread_) {
        log("Wait for the zone to finish loading before changing the client.");
        return false;
    }
    try {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        if (cdclientPath_.empty()) cdclient_.open(std::filesystem::path(path));
        else cdclient_.open(std::filesystem::path(path), std::filesystem::path(cdclientPath_));
        QApplication::restoreOverrideCursor();

        // Update UI to reflect the loaded client root
        QString rootName = QString::fromStdString(
            cdclient_.client_root().filename().string());
        clientRootBtn_->setText(rootName.isEmpty() ? "Change Client Root..." : rootName);
        clientRootBtn_->setToolTip(QString::fromStdString(
            cdclient_.client_root().string()));

        populateZoneList();
        setWindowTitle(QString("Navmesh Editor — %1")
            .arg(QString::fromStdString(
                cdclient_.client_root().string())));
        saveSettings();
        return true;
    } catch (const std::exception& e) {
        QApplication::restoreOverrideCursor();
        QMessageBox::warning(this, "CDClient Error",
            QString("Failed to load CDClient from:\n%1\n\n%2")
                .arg(QString::fromStdString(path))
                .arg(QString::fromStdString(e.what())));
        return false;
    }
}

bool EditorWindow::loadZone(uint32_t zone_id) {
    if (!cdclient_.is_open()) {
        QMessageBox::warning(this, "No CDClient",
            "Set the client root directory first.");
        return false;
    }
    if (loadThread_) {
        log("A zone is already loading.");
        return false;
    }

    // Reading the zone (LUZ, LVLs, terrain, every HKX/NIF) takes seconds to
    // minutes, so it runs on a worker thread. The worker only reads cdclient_,
    // and the controls that could change it are disabled until it finishes.
    setLoading(true);
    statusBar()->showMessage(QString("Loading zone %1...").arg(zone_id));
    log(QString("Loading zone %1...").arg(zone_id));
    QPointer<EditorWindow> self(this);
    const navmesh::CdClientDb* db = &cdclient_;
    loadThread_ = QThread::create([self, db, zone_id]() {
        QElapsedTimer timer;
        timer.start();
        auto geo = std::make_shared<navmesh::ZoneGeometry>();
        QString error;
        try {
            *geo = navmesh::load_zone_geometry(*db, zone_id);
        } catch (const std::exception& e) {
            error = QString::fromStdString(e.what());
        }
        const double secs = timer.elapsed() / 1000.0;
        QMetaObject::invokeMethod(qApp, [self, zone_id, geo, secs, error]() {
            if (self) self->finishLoad(zone_id, geo, secs, error);
        }, Qt::QueuedConnection);
    });
    connect(loadThread_, &QThread::finished, loadThread_, &QObject::deleteLater);
    loadThread_->start();
    return true;
}

void EditorWindow::finishLoad(uint32_t zone_id, std::shared_ptr<navmesh::ZoneGeometry> geo,
                              double seconds, const QString& error) {
    if (loadThread_) loadThread_->wait();
    loadThread_ = nullptr;
    setLoading(false);
    auto pending = std::move(afterLoad_);
    afterLoad_.clear();
    if (!error.isEmpty()) {
        statusBar()->clearMessage();
        QMessageBox::warning(this, "Load Error",
            QString("Failed to load zone %1:\n%2").arg(zone_id).arg(error));
        return;  // the steps queued behind this load need its zone
    }

    geometry_ = std::move(*geo);
    glWidget_->loadSourceGeometry(geometry_);
    glWidget_->clearPath();
    hasStart_ = hasEnd_ = false;
    currentZoneId_ = zone_id;
    populateObjectList();

    // Sync terrain toggle with auto-hide state
    if (terrainToggle_ && !geometry_.objects.empty() &&
        geometry_.objects[0].source == "terrain") {
        bool terrainVis = glWidget_->isObjectVisible(0);
        terrainToggle_->setChecked(terrainVis);
        if (!terrainVis) log("Terrain auto-hidden (far from objects)");
    }

    const QString msg = QString("Zone %1 loaded in %2 s: %3 objects, %4 terrain + %5 HKX + %6 NIF + %7 primitive tris")
        .arg(zone_id).arg(seconds, 0, 'f', 1).arg(geometry_.objects.size())
        .arg(geometry_.terrain_tris).arg(geometry_.hkx_tris)
        .arg(geometry_.nif_tris).arg(geometry_.prim_tris);
    log(msg);
    statusBar()->showMessage(msg, 10000);
    setWindowTitle(QString("Navmesh Editor — Zone %1").arg(zone_id));

    for (auto& fn : pending) fn();
}

void EditorWindow::whenLoaded(std::function<void()> fn) {
    if (loadThread_) afterLoad_.push_back(std::move(fn));
    else fn();
}

void EditorWindow::setLoading(bool loading) {
    zoneCombo_->setEnabled(!loading && !zones_.empty());
    loadZoneBtn_->setEnabled(!loading && !zones_.empty());
    clientRootBtn_->setEnabled(!loading);
    genBtn_->setEnabled(!loading && !buildThread_);
    if (loading) QApplication::setOverrideCursor(Qt::BusyCursor);
    else QApplication::restoreOverrideCursor();
}

bool EditorWindow::loadMset(const std::string& path) {
    dtNavMesh* mesh = navmesh::read_mset(std::filesystem::path(path));
    if (!mesh) {
        QMessageBox::warning(this, "Load Error",
            QString("Failed to load MSET file:\n%1")
                .arg(QString::fromStdString(path)));
        return false;
    }

    if (navmesh_) dtFreeNavMesh(navmesh_);
    navmesh_ = mesh;

    glWidget_->loadNavmesh(navmesh_);

    setWindowTitle(QString("Navmesh Editor — %1")
        .arg(QString::fromStdString(
            std::filesystem::path(path).filename().string())));
    return true;
}

void EditorWindow::onSetClientRoot() {
    QString dir = QFileDialog::getExistingDirectory(
        this, "Select LEGO Universe Client Root Directory",
        QString(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontUseNativeDialog);
    if (!dir.isEmpty()) {
        setClientRoot(dir.toStdString());
    }
}

void EditorWindow::onZoneSelected(int index) {
    if (index < 0 || index >= static_cast<int>(zones_.size())) return;
    loadZone(zones_[index].zone_id);
}

void EditorWindow::onLoadMset() {
    QString path = qt_common::FileBrowserDialog::getOpenFileName(
        this, "Open MSET Navmesh File", QString(),
        "MSET Files (*.bin);;All Files (*)");
    if (!path.isEmpty()) {
        loadMset(path.toStdString());
    }
}

void EditorWindow::onSaveMset() {
    if (!navmesh_) {
        QMessageBox::warning(this, "No Navmesh",
            "Generate or load a navmesh first.");
        return;
    }

    QString defaultName;
    if (currentZoneId_ > 0) {
        defaultName = QString("%1.bin").arg(currentZoneId_);
    }

    QString path = qt_common::FileBrowserDialog::getSaveFileName(
        this, "Save MSET Navmesh File", defaultName,
        "MSET Files (*.bin);;All Files (*)");
    if (path.isEmpty()) return;

    try {
        navmesh::write_mset(navmesh_, std::filesystem::path(path.toStdString()));
        statusBar()->showMessage(
            QString("Saved: %1").arg(path), 5000);
    } catch (const std::exception& e) {
        QMessageBox::warning(this, "Save Error",
            QString("Failed to save MSET:\n%1")
                .arg(QString::fromStdString(e.what())));
    }
}

void EditorWindow::onGenerate() {
    if (loadThread_) {
        whenLoaded([this]() { onGenerate(); });
        log("The build will start when the zone has loaded.");
        return;
    }
    if (geometry_.objects.empty()) {
        QMessageBox::warning(this, "No Geometry",
            "Load a zone first (select zone and click Load Zone).");
        return;
    }
    if (buildThread_) return;  // already building

    const auto cfg = currentConfig();
    genBtn_->setEnabled(false);
    genBtn_->setText("Building...");
    statusBar()->showMessage("Building navmesh...");
    log(QString("Building: cell %1, tile %2, agent h %3 r %4 climb %5, slope %6%7")
        .arg(cfg.cell_size).arg(cfg.tile_size).arg(cfg.agent_height).arg(cfg.agent_radius)
        .arg(cfg.agent_max_climb).arg(cfg.agent_max_slope).arg(cfg.prune ? ", pruned" : ""));

    // The build reads a copy of the geometry, so the UI stays usable.
    auto geo = std::make_shared<navmesh::ZoneGeometry>(geometry_);
    QPointer<EditorWindow> self(this);
    buildThread_ = QThread::create([self, geo, cfg]() {
        QElapsedTimer timer;
        timer.start();
        dtNavMesh* mesh = nullptr;
        QString error;
        try {
            mesh = navmesh::build_navmesh(*geo, cfg);
        } catch (const std::exception& e) {
            error = QString::fromStdString(e.what());
        }
        const double secs = timer.elapsed() / 1000.0;
        QMetaObject::invokeMethod(qApp, [self, mesh, secs, error]() {
            if (self) self->finishBuild(mesh, secs, error);
            else if (mesh) dtFreeNavMesh(mesh);
        }, Qt::QueuedConnection);
    });
    connect(buildThread_, &QThread::finished, buildThread_, &QObject::deleteLater);
    buildThread_->start();
}

void EditorWindow::finishBuild(dtNavMesh* mesh, double seconds, const QString& error) {
    if (buildThread_) buildThread_->wait();
    buildThread_ = nullptr;
    genBtn_->setEnabled(true);
    genBtn_->setText("Generate Navmesh");
    if (!mesh) {
        statusBar()->clearMessage();
        QMessageBox::warning(this, "Build Error", "Navmesh generation failed:\n" + error);
        return;
    }
    if (navmesh_) dtFreeNavMesh(navmesh_);
    navmesh_ = mesh;
    glWidget_->loadNavmesh(navmesh_);
    const auto sum = navmesh::summarize(navmesh_);
    const auto isl = navmesh::islands(navmesh_);
    const QString msg = QString("Generated in %1 s: %2 tiles, %3 polys, %4 m2 walkable, %5 islands")
        .arg(seconds, 0, 'f', 1).arg(sum.tiles).arg(sum.polys).arg(sum.area, 0, 'f', 0).arg(isl.size());
    statusBar()->showMessage(msg, 10000);
    log(msg);
    if (reference_) onCompare();
    updatePath();
    if (!autoScreenshot_.isEmpty()) {
        glWidget_->fitToVisible();
        glWidget_->grabFramebuffer().save(autoScreenshot_);
        log("Screenshot: " + autoScreenshot_);
        QApplication::quit();
    }
}

void EditorWindow::onStatsChanged() {
    auto& s = glWidget_->stats();
    QString text;

    if (s.source_objects > 0) {
        text = QString("Source: %1 objects, %2 tris (%3t + %4h + %5n + %6p)")
            .arg(s.source_objects)
            .arg(s.source_triangles)
            .arg(s.terrain_tris)
            .arg(s.hkx_tris)
            .arg(s.nif_tris)
            .arg(s.prim_tris);
    }

    if (s.nav_tiles > 0) {
        if (!text.isEmpty()) text += "  |  ";
        text += QString("Navmesh: %1 tiles, %2 polys, %3 verts")
            .arg(s.nav_tiles)
            .arg(s.nav_polys)
            .arg(s.nav_verts);
    }

    if (text.isEmpty()) {
        text = cdclient_.is_open()
            ? "CDClient loaded — select a zone"
            : "Set client root to begin (File > Set Client Root)";
    }

    statusLabel_->setText(text);
}

// ---------------------------------------------------------------------------
// Object list / selection / delete
// ---------------------------------------------------------------------------

QString EditorWindow::objectItemText(int i) const {
    const auto& obj = geometry_.objects[i];
    const char* tag = obj.geometry && obj.carve ? "G+C" : obj.geometry ? "G" : obj.carve ? "C" : "-";
    const bool edited = navmesh::current_role(obj) != navmesh::ObjectRole::Auto;
    return QString("[%1] %2%3 %4 — %5 tris @ (%6, %7, %8)")
        .arg(i).arg(tag).arg(edited ? "*" : "")
        .arg(obj.label.empty() ? QString::fromStdString(obj.source + " " + obj.asset_path)
                               : QString::fromStdString(obj.label))
        .arg(obj.triangles.size())
        .arg(static_cast<double>(obj.pos_x), 0, 'f', 1)
        .arg(static_cast<double>(obj.pos_y), 0, 'f', 1)
        .arg(static_cast<double>(obj.pos_z), 0, 'f', 1);
}

void EditorWindow::setRole(int idx, navmesh::ObjectRole role) {
    if (idx < 0 || idx >= static_cast<int>(geometry_.objects.size())) return;
    auto& obj = geometry_.objects[idx];
    navmesh::set_role(obj, role);
    glWidget_->setObjectRole(idx, obj);
    if (idx < objectList_->count()) objectList_->item(idx)->setText(objectItemText(idx));
    log(QString("[%1] %2 → %3").arg(idx).arg(QString::fromStdString(obj.label))
        .arg(navmesh::role_name(role)));
}

void EditorWindow::populateObjectList() {
    objectList_->clear();
    for (size_t i = 0; i < geometry_.objects.size(); ++i)
        objectList_->addItem(objectItemText(static_cast<int>(i)));

    // Log all objects to console
    log(QString("--- %1 objects loaded ---").arg(geometry_.objects.size()));
    for (size_t i = 0; i < geometry_.objects.size(); ++i) {
        const auto& obj = geometry_.objects[i];
        log(QString("  [%1] LOT %2 | %3 | %4 | %5 tris | pos (%6, %7, %8) | scale %9")
            .arg(i).arg(obj.lot)
            .arg(QString::fromStdString(obj.source))
            .arg(QString::fromStdString(obj.asset_path))
            .arg(obj.triangles.size())
            .arg(static_cast<double>(obj.pos_x), 0, 'f', 1)
            .arg(static_cast<double>(obj.pos_y), 0, 'f', 1)
            .arg(static_cast<double>(obj.pos_z), 0, 'f', 1)
            .arg(static_cast<double>(obj.scale), 0, 'f', 2));
    }
}

void EditorWindow::onObjectSelected(int index) {
    // Sync GL widget selection → object list
    if (index >= 0 && index < objectList_->count()) {
        objectList_->setCurrentRow(index);
        const auto& obj = geometry_.objects[index];
        log(QString("Selected [%1] LOT %2 — %3 — %4 tris")
            .arg(index).arg(obj.lot)
            .arg(QString::fromStdString(obj.label.empty() ? obj.source : obj.label))
            .arg(obj.triangles.size()));
    } else {
        objectList_->clearSelection();
    }
}

void EditorWindow::onObjectListClicked(int row) {
    // Sync object list click → GL widget selection
    glWidget_->setSelectedIndex(row);
}

void EditorWindow::onDeleteSelected() {
    int idx = glWidget_->selectedIndex();
    if (idx < 0 || idx >= static_cast<int>(geometry_.objects.size())) {
        log("No object selected to delete.");
        return;
    }

    const auto& obj = geometry_.objects[idx];
    log(QString("Deleted [%1] LOT %2 — %3")
        .arg(idx).arg(obj.lot)
        .arg(QString::fromStdString(obj.label.empty() ? obj.source : obj.label)));

    // Remove from geometry and GL widget
    geometry_.objects.erase(geometry_.objects.begin() + idx);
    glWidget_->deleteSelected();
    populateObjectList();
}

void EditorWindow::log(const QString& msg) {
    if (console_) {
        console_->append(msg);
    }
}

void EditorWindow::onContextMenu(int objectIndex, QPoint globalPos) {
    QMenu menu;

    if (objectIndex >= 0 && objectIndex < static_cast<int>(geometry_.objects.size())) {
        const auto& obj = geometry_.objects[objectIndex];
        menu.addAction(QString("LOT %1 — %2")
            .arg(obj.lot).arg(QString::fromStdString(obj.label)))->setEnabled(false);
        menu.addSeparator();

        menu.addAction("Fit to Object", [this, objectIndex]() {
            glWidget_->fitToMesh(objectIndex);
        });

        bool vis = glWidget_->isObjectVisible(objectIndex);
        menu.addAction(vis ? "Hide Object" : "Show Object", [this, objectIndex, vis]() {
            glWidget_->setObjectVisible(objectIndex, !vis);
        });

        auto* roleMenu = menu.addMenu(QString("Role (now: %1)")
            .arg(navmesh::role_name(navmesh::current_role(obj)) == std::string("auto")
                ? QString("auto — %1").arg(obj.geometry && obj.carve ? "both" : obj.geometry ? "geometry"
                                           : obj.carve ? "carve" : "ignore")
                : QString(navmesh::role_name(navmesh::current_role(obj)))));
        for (auto role : {navmesh::ObjectRole::Auto, navmesh::ObjectRole::Geometry, navmesh::ObjectRole::Carve,
                          navmesh::ObjectRole::Both, navmesh::ObjectRole::Ignore})
            roleMenu->addAction(navmesh::role_name(role), [this, objectIndex, role]() { setRole(objectIndex, role); });
    } else {
        menu.addAction("(no object under cursor)")->setEnabled(false);
    }

    menu.addSeparator();
    menu.addAction("Fit to Visible", [this]() { glWidget_->fitToVisible(); });

    menu.exec(globalPos);
}

// ---------------------------------------------------------------------------
// CDClient, shipped meshes, edits, path test
// ---------------------------------------------------------------------------

void EditorWindow::onSetCdclient() {
    QString path = qt_common::FileBrowserDialog::getOpenFileName(
        this, "Select CDClient / CDServer SQLite Database", QString(),
        "SQLite (*.sqlite *.db);;All Files (*)");
    if (path.isEmpty()) return;
    cdclientPath_ = path.toStdString();
    QSettings().setValue("cdclient_path", path);
    if (!cdclient_.client_root().empty()) setClientRoot(cdclient_.client_root().string());
    else log("CDClient database set; now set the client root.");
}

void EditorWindow::onMatchShipped() {
    QString path = qt_common::FileBrowserDialog::getOpenFileName(
        this, "Shipped Navmesh to Match", currentZoneId_ ? QString("%1.bin").arg(currentZoneId_) : QString(),
        "MSET Files (*.bin);;All Files (*)");
    if (!path.isEmpty()) matchShipped(path.toStdString());
}

bool EditorWindow::matchShipped(const std::string& bin) {
    const QString path = QString::fromStdString(bin);
    try {
        auto cfg = navmesh::config_like(bin, currentConfig());
        applyConfig(cfg);
        log(QString("Matched %1: cell %2, tile %3, agent h %4 r %5 climb %6")
            .arg(path).arg(cfg.cell_size).arg(cfg.tile_size).arg(cfg.agent_height)
            .arg(cfg.agent_radius).arg(cfg.agent_max_climb));
        // Show it as the reference too.
        if (dtNavMesh* ref = navmesh::read_mset(path.toStdString())) {
            if (reference_) dtFreeNavMesh(reference_);
            reference_ = ref;
            glWidget_->loadReference(reference_);
        }
        return true;
    } catch (const std::exception& e) {
        QMessageBox::warning(this, "Match Error", QString::fromStdString(e.what()));
        return false;
    }
}

void EditorWindow::onClearGrid() {
    grid_.has_origin = grid_.has_limit = false;
    grid_.tile_mask.clear();
    updateGridLabel();
}

void EditorWindow::onLoadReference() {
    QString path = qt_common::FileBrowserDialog::getOpenFileName(
        this, "Reference Navmesh", QString(), "MSET Files (*.bin);;All Files (*)");
    if (path.isEmpty()) return;
    dtNavMesh* ref = navmesh::read_mset(path.toStdString());
    if (!ref) {
        QMessageBox::warning(this, "Load Error", "Not an MSET navmesh: " + path);
        return;
    }
    if (reference_) dtFreeNavMesh(reference_);
    reference_ = ref;
    glWidget_->loadReference(reference_);
    log("Reference: " + path + "\n" + QString::fromStdString(navmesh::describe(navmesh::summarize(reference_))));
    if (navmesh_) onCompare();
}

void EditorWindow::onCompare() {
    if (!reference_ || !navmesh_) {
        log("Compare needs a reference (File > Load Reference MSET) and a built or loaded navmesh.");
        return;
    }
    const auto a = navmesh::summarize(reference_), b = navmesh::summarize(navmesh_);
    const auto o = navmesh::compare_footprints(reference_, navmesh_, 0.5f);
    log(QString("Compare (reference / current): tiles %1 / %2, polys %3 / %4, area %5 / %6 m2; "
                "footprint IoU %7 (reference only %8 m2, current only %9 m2)")
        .arg(a.tiles).arg(b.tiles).arg(a.polys).arg(b.polys).arg(a.area, 0, 'f', 0).arg(b.area, 0, 'f', 0)
        .arg(o.iou(), 0, 'f', 3).arg(o.only_a * 0.25, 0, 'f', 0).arg(o.only_b * 0.25, 0, 'f', 0));
}

void EditorWindow::onLoadEdits() {
    QString path = qt_common::FileBrowserDialog::getOpenFileName(
        this, "Load Navmesh Edits", currentZoneId_ ? QString("%1.json").arg(currentZoneId_) : QString(),
        "Navmesh Edits (*.json);;All Files (*)");
    if (!path.isEmpty()) loadEditsFile(path.toStdString());
}

bool EditorWindow::loadEditsFile(const std::string& file) {
    const QString path = QString::fromStdString(file);
    try {
        auto edits = navmesh::load_edits(file);
        if (edits.zone && edits.zone != currentZoneId_) {
            // Load the edits' zone first, then apply them.
            if (!loadZone(edits.zone)) return false;
            whenLoaded([this, file]() {
                if (currentZoneId_ != 0) loadEditsFile(file);
            });
            return true;
        }
        if (edits.config) applyConfig(*edits.config);
        for (auto& obj : geometry_.objects) navmesh::set_role(obj, navmesh::ObjectRole::Auto);
        const int n = navmesh::apply_edits(geometry_, edits);
        for (size_t i = 0; i < geometry_.objects.size(); ++i)
            glWidget_->setObjectRole(static_cast<int>(i), geometry_.objects[i]);
        populateObjectList();
        log(QString("Edits loaded from %1: %2 of %3 object roles applied").arg(path).arg(n).arg(edits.roles.size()));
        return true;
    } catch (const std::exception& e) {
        QMessageBox::warning(this, "Edits Error", QString::fromStdString(e.what()));
        return false;
    }
}

void EditorWindow::onSaveEdits() {
    if (geometry_.objects.empty()) {
        QMessageBox::warning(this, "No Zone", "Load a zone first.");
        return;
    }
    QString path = qt_common::FileBrowserDialog::getSaveFileName(
        this, "Save Navmesh Edits", QString("%1.json").arg(currentZoneId_),
        "Navmesh Edits (*.json);;All Files (*)");
    if (path.isEmpty()) return;
    try {
        auto cfg = currentConfig();
        cfg.threads = 0;
        auto edits = navmesh::collect_edits(geometry_, currentZoneId_, &cfg);
        navmesh::save_edits(path.toStdString(), edits);
        log(QString("Edits saved to %1 (%2 object roles)").arg(path).arg(edits.roles.size()));
    } catch (const std::exception& e) {
        QMessageBox::warning(this, "Edits Error", QString::fromStdString(e.what()));
    }
}

void EditorWindow::onPathPoint(float x, float y, float z, bool isEnd) {
    const float p[3] = {x, y, z};
    if (isEnd) { std::copy(p, p + 3, pathEnd_); hasEnd_ = true; glWidget_->setPathEnd(p); }
    else { std::copy(p, p + 3, pathStart_); hasStart_ = true; glWidget_->setPathStart(p); }
    log(QString("Path %1 at (%2, %3, %4)").arg(isEnd ? "end" : "start")
        .arg(x, 0, 'f', 2).arg(y, 0, 'f', 2).arg(z, 0, 'f', 2));
    updatePath();
}

void EditorWindow::updatePath() {
    glWidget_->setPath({});
    if (!navmesh_ || !hasStart_ || !hasEnd_) return;
    dtNavMeshQuery* q = dtAllocNavMeshQuery();
    if (!q || dtStatusFailed(q->init(navmesh_, 4096))) { dtFreeNavMeshQuery(q); return; }
    dtQueryFilter filter;
    const float ext[3] = {2.0f, 4.0f, 2.0f};
    dtPolyRef sref = 0, eref = 0;
    float s[3], e[3];
    q->findNearestPoly(pathStart_, ext, &filter, &sref, s);
    q->findNearestPoly(pathEnd_, ext, &filter, &eref, e);
    if (!sref || !eref) {
        log(QString("Path: %1 is not on the navmesh").arg(!sref ? "start" : "end"));
        dtFreeNavMeshQuery(q);
        return;
    }
    std::vector<dtPolyRef> polys(4096);
    int npolys = 0;
    q->findPath(sref, eref, s, e, &filter, polys.data(), &npolys, static_cast<int>(polys.size()));
    std::vector<float> straight(3 * 1024);
    int nstraight = 0;
    if (npolys > 0) {
        float end[3] = {e[0], e[1], e[2]};
        if (polys[npolys - 1] != eref) q->closestPointOnPoly(polys[npolys - 1], e, end, nullptr);
        q->findStraightPath(s, end, polys.data(), npolys, straight.data(), nullptr, nullptr, &nstraight, 1024);
    }
    straight.resize(3 * nstraight);
    double len = 0;
    for (int i = 1; i < nstraight; ++i) {
        const float* a = &straight[3 * (i - 1)];
        const float* b = &straight[3 * i];
        len += std::sqrt((b[0]-a[0])*(b[0]-a[0]) + (b[1]-a[1])*(b[1]-a[1]) + (b[2]-a[2])*(b[2]-a[2]));
    }
    const bool reached = npolys > 0 && polys[npolys - 1] == eref;
    log(QString("Path: %1 polys, %2 corners, %3 m%4").arg(npolys).arg(nstraight).arg(len, 0, 'f', 1)
        .arg(reached ? "" : " (end not reachable; partial path to the closest point)"));
    glWidget_->setPath(std::move(straight));
    dtFreeNavMeshQuery(q);
}

// ---------------------------------------------------------------------------
// Settings persistence
// ---------------------------------------------------------------------------

void EditorWindow::closeEvent(QCloseEvent* event) {
    saveSettings();
    QMainWindow::closeEvent(event);
}

void EditorWindow::saveSettings() {
    QSettings s;

    // Window state
    s.setValue("window/geometry", saveGeometry());
    s.setValue("window/state", saveState());

    // Client root
    if (cdclient_.is_open()) {
        s.setValue("client_root", QString::fromStdString(
            cdclient_.client_root().string()));
    }

    // Last selected zone
    if (currentZoneId_ > 0) {
        s.setValue("last_zone_id", currentZoneId_);
    }
    s.setValue("zone_combo_index", zoneCombo_->currentIndex());

    // Recast parameters
    s.beginGroup("recast");
    s.setValue("cell_size", cellSizeSpin_->value());
    s.setValue("cell_height", cellHeightSpin_->value());
    s.setValue("agent_height", agentHeightSpin_->value());
    s.setValue("agent_radius", agentRadiusSpin_->value());
    s.setValue("agent_max_climb", agentMaxClimbSpin_->value());
    s.setValue("agent_max_slope", agentMaxSlopeSpin_->value());
    s.setValue("tile_size", tileSizeSpin_->value());
    s.setValue("edge_max_len", edgeMaxLenSpin_->value());
    s.setValue("edge_max_error", edgeMaxErrorSpin_->value());
    s.setValue("region_min_size", regionMinSizeSpin_->value());
    s.setValue("region_merge_size", regionMergeSizeSpin_->value());
    s.setValue("detail_sample_dist", detailSampleDistSpin_->value());
    s.setValue("detail_sample_max_error", detailSampleMaxErrorSpin_->value());
    s.setValue("max_verts_per_poly", maxVertsPerPolySpin_->value());
    s.setValue("prune", pruneCheck_->isChecked());
    s.setValue("threads", threadsSpin_->value());
    s.endGroup();
}

void EditorWindow::restoreSettings() {
    QSettings s;

    // Window state
    if (s.contains("window/geometry")) {
        restoreGeometry(s.value("window/geometry").toByteArray());
    }
    if (s.contains("window/state")) {
        restoreState(s.value("window/state").toByteArray());
    }

    // Recast parameters — restore before loading zones so they're ready
    if (s.childGroups().contains("recast")) {
        s.beginGroup("recast");
        if (s.contains("cell_size"))       cellSizeSpin_->setValue(s.value("cell_size").toDouble());
        if (s.contains("cell_height"))     cellHeightSpin_->setValue(s.value("cell_height").toDouble());
        if (s.contains("agent_height"))    agentHeightSpin_->setValue(s.value("agent_height").toDouble());
        if (s.contains("agent_radius"))    agentRadiusSpin_->setValue(s.value("agent_radius").toDouble());
        if (s.contains("agent_max_climb")) agentMaxClimbSpin_->setValue(s.value("agent_max_climb").toDouble());
        if (s.contains("agent_max_slope")) agentMaxSlopeSpin_->setValue(s.value("agent_max_slope").toDouble());
        if (s.contains("tile_size"))       tileSizeSpin_->setValue(s.value("tile_size").toInt());
        if (s.contains("edge_max_len"))    edgeMaxLenSpin_->setValue(s.value("edge_max_len").toDouble());
        if (s.contains("edge_max_error"))  edgeMaxErrorSpin_->setValue(s.value("edge_max_error").toDouble());
        if (s.contains("region_min_size")) regionMinSizeSpin_->setValue(s.value("region_min_size").toInt());
        if (s.contains("region_merge_size")) regionMergeSizeSpin_->setValue(s.value("region_merge_size").toInt());
        if (s.contains("detail_sample_dist")) detailSampleDistSpin_->setValue(s.value("detail_sample_dist").toDouble());
        if (s.contains("detail_sample_max_error")) detailSampleMaxErrorSpin_->setValue(s.value("detail_sample_max_error").toDouble());
        if (s.contains("max_verts_per_poly")) maxVertsPerPolySpin_->setValue(s.value("max_verts_per_poly").toInt());
        s.endGroup();
    }

    cdclientPath_ = s.value("cdclient_path").toString().toStdString();
    pruneCheck_->setChecked(s.value("recast/prune", false).toBool());
    threadsSpin_->setValue(s.value("recast/threads", 0).toInt());

    // Client root — reopen CDClient and repopulate zone list
    QString clientRoot = s.value("client_root").toString();
    if (!clientRoot.isEmpty()) {
        if (setClientRoot(clientRoot.toStdString())) {
            // Restore zone combo selection
            int comboIdx = s.value("zone_combo_index", -1).toInt();
            if (comboIdx >= 0 && comboIdx < zoneCombo_->count()) {
                zoneCombo_->setCurrentIndex(comboIdx);
            }
        }
    }
}

} // namespace navmesh_editor
