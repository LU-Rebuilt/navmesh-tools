// editor_window.cpp — EditorWindow implementation for the navmesh editor.

#include "editor_window.h"
#include "mset_writer.h"
#include "navmesh_stats.h"
#include "netdevil/zone/luz/luz_reader.h"

#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include "editor_help.h"
#include "hkt_panel.h"
#include "object_browser.h"
#include "file_browser.h"

#include <QMenuBar>
#include <QFileDialog>
#include <QMessageBox>
#include <QStatusBar>
#include <QDockWidget>
#include <QFrame>
#include <QScrollArea>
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
#include <QGridLayout>
#include <QTime>
#include <QFileInfo>
#include <QStyle>
#include <QToolBar>
#include <QToolButton>
#include <QWhatsThis>
#include <QEvent>
#include <QPalette>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <unordered_set>

namespace navmesh_editor {

// Bump when the docks change, so an old saved layout is not applied to new docks.
static constexpr int kLayoutVersion = 3;

EditorWindow::EditorWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowTitle("Navmesh Editor");
    resize(1280, 800);

    // Central widget — 3D viewport
    glWidget_ = new NavmeshGLWidget(this);
    setCentralWidget(glWidget_);

    // ---- Actions shared by the menus, toolbar and Start tab ----

    auto std_icon = [this](QStyle::StandardPixmap p) { return style()->standardIcon(p); };
    clientRootAct_ = new QAction(std_icon(QStyle::SP_DirOpenIcon), "Set Client &Root...", this);
    clientRootAct_->setShortcut(QKeySequence("Ctrl+R"));
    clientRootAct_->setIconText("Client Folder");
    clientRootAct_->setToolTip("Choose your unpacked LU client folder (the one with res/)");
    connect(clientRootAct_, &QAction::triggered, this, &EditorWindow::onSetClientRoot);

    openMsetAct_ = new QAction(std_icon(QStyle::SP_DialogOpenButton), "&Open Navmesh (.bin)...", this);
    openMsetAct_->setShortcut(QKeySequence::Open);
    openMsetAct_->setIconText("Open .bin");
    openMsetAct_->setToolTip("Show an existing navmesh .bin file");
    connect(openMsetAct_, &QAction::triggered, this, &EditorWindow::onLoadMset);

    saveMsetAct_ = new QAction(std_icon(QStyle::SP_DialogSaveButton), "&Save Navmesh (.bin)...", this);
    saveMsetAct_->setShortcut(QKeySequence::Save);
    saveMsetAct_->setIconText("Save .bin");
    saveMsetAct_->setToolTip("Save the navmesh as a DarkflameServer .bin (name it <zone id>.bin)");
    connect(saveMsetAct_, &QAction::triggered, this, &EditorWindow::onSaveMset);

    matchAct_ = new QAction(std_icon(QStyle::SP_FileDialogContentsView), "&Match Shipped .bin...", this);
    matchAct_->setIconText("Match Shipped");
    matchAct_->setToolTip("Copy the settings and tile grid of an existing .bin, and show it as a reference outline");
    connect(matchAct_, &QAction::triggered, this, &EditorWindow::onMatchShipped);

    generateAct_ = new QAction(std_icon(QStyle::SP_MediaPlay), "&Generate Navmesh", this);
    generateAct_->setShortcut(QKeySequence("Ctrl+G"));
    generateAct_->setIconText("Generate");
    generateAct_->setToolTip("Build the navmesh from the loaded zone with the current settings (Ctrl+G)");
    connect(generateAct_, &QAction::triggered, this, &EditorWindow::onGenerate);

    clearNavAct_ = new QAction(std_icon(QStyle::SP_DialogDiscardButton), "Clear &Navmesh", this);
    clearNavAct_->setShortcut(QKeySequence("Ctrl+Shift+N"));
    clearNavAct_->setToolTip("Remove the generated or opened navmesh from the view (the zone stays loaded)");
    connect(clearNavAct_, &QAction::triggered, this, &EditorWindow::clearNavmesh);
    clearRefAct_ = new QAction("Clear &Reference", this);
    clearRefAct_->setShortcut(QKeySequence("Ctrl+Shift+R"));
    clearRefAct_->setToolTip("Remove the magenta reference outline. A matched tile grid is kept: use Free Grid for that.");
    connect(clearRefAct_, &QAction::triggered, this, &EditorWindow::clearReference);
    clearAllAct_ = new QAction("Clear &Both", this);
    clearAllAct_->setShortcut(QKeySequence("Ctrl+Shift+Del"));
    clearAllAct_->setToolTip("Remove the navmesh, the reference and the test path, leaving only the zone");
    connect(clearAllAct_, &QAction::triggered, [this]() { clearNavmesh(); clearReference(); });

    guideAct_ = new QAction(std_icon(QStyle::SP_DialogHelpButton), "&User Guide", this);
    guideAct_->setShortcut(QKeySequence::HelpContents);
    guideAct_->setIconText("Help");
    guideAct_->setToolTip("How to use the editor (F1)");
    connect(guideAct_, &QAction::triggered, [this]() { showHelp("start"); });

    // ---- Menu bar ----

    auto* fileMenu = menuBar()->addMenu("&File");
    fileMenu->addAction(clientRootAct_);
    fileMenu->addAction("Set CDClient &Database...", this, &EditorWindow::onSetCdclient)
        ->setToolTip("Use a CDClient/CDServer SQLite file that is not in the client's res/ folder");
    fileMenu->addSeparator();
    fileMenu->addAction(openMsetAct_);
    fileMenu->addAction(saveMsetAct_);
    fileMenu->addAction("Open &Havok Navmesh (.hkt)...", QKeySequence("Ctrl+H"), this, &EditorWindow::onOpenHkt)
        ->setToolTip("Show the AI navmesh an early client has beside a zone's .luz");
    fileMenu->addSeparator();
    fileMenu->addAction("Load &Edits...", QKeySequence("Ctrl+E"), this, &EditorWindow::onLoadEdits);
    fileMenu->addAction("Save Edi&ts...", QKeySequence("Ctrl+Shift+E"), this, &EditorWindow::onSaveEdits);
    fileMenu->addSeparator();
    fileMenu->addAction("Load Re&ference Navmesh...", this, &EditorWindow::onLoadReference);
    fileMenu->addSeparator();
    fileMenu->addAction("&Quit", QKeySequence::Quit, this, &QWidget::close);
    fileMenu->setToolTipsVisible(true);

    auto* buildMenu = menuBar()->addMenu("&Build");
    buildMenu->addAction(generateAct_);
    buildMenu->addAction(matchAct_);
    buildMenu->addAction("&Compare with Reference", this, &EditorWindow::onCompare);
    buildMenu->addAction("Clear &Path Test", this, &EditorWindow::clearPathTest);
    buildMenu->addSeparator();
    buildMenu->addAction(clearNavAct_);
    buildMenu->addAction(clearRefAct_);
    buildMenu->addAction(clearAllAct_);
    buildMenu->setToolTipsVisible(true);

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

    auto* showHktAct = viewMenu->addAction("Show &Havok Navmesh");
    showHktAct->setCheckable(true);
    showHktAct->setChecked(true);
    connect(showHktAct, &QAction::toggled, [this](bool checked) {
        glWidget_->showHkt_ = checked;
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
                        [this]() {
                            if (geometry_.objects.empty() && hkt_) glWidget_->fitToHkt();
                            else glWidget_->fitToVisible();
                        });

    viewMenu->addAction("Fit to &Selected", QKeySequence("Shift+F"),
                        [this]() {
                            int idx = glWidget_->selectedIndex();
                            if (idx >= 0) glWidget_->fitToMesh(idx);
                        });

    // Help menu
    auto* helpMenu = menuBar()->addMenu("&Help");
    helpMenu->addAction(guideAct_);
    helpMenu->addAction("&Controls && Shortcuts", [this]() { showHelp("view"); });
    helpMenu->addAction("What the Colours &Mean", [this]() { showHelp("colors"); });
    helpMenu->addAction("Object &Roles", [this]() { showHelp("roles"); });
    helpMenu->addAction("Build &Settings", [this]() { showHelp("settings"); });
    helpMenu->addAction("&Problems", [this]() { showHelp("faq"); });
    helpMenu->addSeparator();
    auto* whatsThis = QWhatsThis::createAction(this);
    whatsThis->setText("&What's This? (click a control)");
    helpMenu->addAction(whatsThis);
    helpMenu->addSeparator();
    helpMenu->addAction("&About", [this]() {
        QMessageBox::about(this, "About Navmesh Editor",
            "<b>Navmesh Editor</b><br>"
            "Part of the LU-Rebuilt project<br><br>"
            "Builds and shows the navigation meshes (where enemies, pets and NPCs<br>"
            "can walk) for LEGO Universe zones, as DarkflameServer .bin files.<br><br>"
            "Pipeline: LUZ &rarr; LVL scenes &rarr; CDClient LOT lookup<br>"
            "&rarr; HKX collision / NIF mesh / primitive shapes &rarr; Recast/Detour");
    });

    // ---- Right side: Start / Build Settings / Objects tabs ----
    // Each panel scrolls, so a short window never squeezes its contents.
    auto scrolled = [](QWidget* w) {
        auto* sa = new QScrollArea;
        sa->setWidget(w);
        sa->setWidgetResizable(true);
        sa->setFrameShape(QFrame::NoFrame);
        sa->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        return sa;
    };

    auto* startDock = new QDockWidget("Start", this);
    startDock->setObjectName("startDock");
    startDock->setWidget(scrolled(createStartPanel()));
    startDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    addDockWidget(Qt::RightDockWidgetArea, startDock);

    auto* paramDock = new QDockWidget("Build Settings", this);
    paramDock->setObjectName("settingsDock");
    paramDock->setWidget(scrolled(createSettingsPanel()));
    paramDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    addDockWidget(Qt::RightDockWidgetArea, paramDock);

    auto* objDock = new QDockWidget("Objects", this);
    objectsDock_ = objDock;
    objDock->setObjectName("objectsDock");
    objDock->setWidget(createObjectsPanel());
    objDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    addDockWidget(Qt::RightDockWidgetArea, objDock);

    hktPanel_ = new HktPanel;
    hktDock_ = new QDockWidget("Havok Navmesh", this);
    hktDock_->setObjectName("hktDock");
    hktDock_->setWidget(hktPanel_);
    hktDock_->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    addDockWidget(Qt::RightDockWidgetArea, hktDock_);
    connect(hktPanel_, &HktPanel::openRequested, this, &EditorWindow::onOpenHkt);
    connect(hktPanel_, &HktPanel::convertRequested, [this]() { convertHkt(); });
    connect(hktPanel_, &HktPanel::convertChosenRequested, [this]() { convertHkt(true); });
    connect(hktPanel_, &HktPanel::exportRequested, this, &EditorWindow::onExportHkt);
    connect(hktPanel_, &HktPanel::clearRequested, this, &EditorWindow::clearHkt);
    connect(hktPanel_, &HktPanel::viewChanged, [this]() { glWidget_->setHktView(hktPanel_->view()); });
    connect(hktPanel_, &HktPanel::faceChosen, [this](int f) { chooseHktFace(f, true); });
    connect(hktPanel_, &HktPanel::nodeChosen, this, &EditorWindow::chooseHktNode);
    connect(hktPanel_, &HktPanel::focusRequested, this, &EditorWindow::flyTo);

    tabifyDockWidget(startDock, paramDock);
    tabifyDockWidget(paramDock, objDock);
    tabifyDockWidget(objDock, hktDock_);
    startDock->raise();
    resizeDocks({startDock}, {440}, Qt::Horizontal);

    // ---- Console dock (bottom) ----

    auto* consoleDock = new QDockWidget("Console", this);
    consoleDock->setObjectName("consoleDock");
    console_ = new QTextEdit;
    console_->setReadOnly(true);
    console_->setFont(QFont("monospace", 9));
    console_->setPlaceholderText("Messages from loading, building, comparing and path tests appear here.");
    consoleDock->setWidget(console_);
    consoleDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
    addDockWidget(Qt::BottomDockWidgetArea, consoleDock);
    // The right docks run the full height; the console sits under the
    // viewport only, so the two never share a corner.
    setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);
    resizeDocks({consoleDock}, {150}, Qt::Vertical);

    viewMenu->addSeparator();
    viewMenu->addAction(startDock->toggleViewAction());
    viewMenu->addAction(paramDock->toggleViewAction());
    viewMenu->addAction(objDock->toggleViewAction());
    viewMenu->addAction(hktDock_->toggleViewAction());
    viewMenu->addAction(consoleDock->toggleViewAction());

    // ---- Toolbar: the main steps, with words ----

    auto* tb = addToolBar("Main");
    tb->setObjectName("mainToolbar");
    tb->setMovable(false);
    tb->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    tb->addAction(clientRootAct_);
    tb->addSeparator();
    tb->addAction(openMsetAct_);
    tb->addAction(matchAct_);
    tb->addAction(generateAct_);
    tb->addAction(saveMsetAct_);
    {
        // Clear, with a menu for the reference / both.
        auto* clearBtn = new QToolButton;
        clearBtn->setDefaultAction(clearNavAct_);
        clearBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        clearBtn->setPopupMode(QToolButton::MenuButtonPopup);
        auto* clearMenu = new QMenu(clearBtn);
        clearMenu->addAction(clearNavAct_);
        clearMenu->addAction(clearRefAct_);
        clearMenu->addAction(clearAllAct_);
        clearBtn->setMenu(clearMenu);
        clearNavAct_->setIconText("Clear");
        tb->addWidget(clearBtn);
    }
    tb->addSeparator();
    tb->addAction(guideAct_);

    // ---- Viewport overlays: what to do next, and the colour legend ----

    viewHint_ = new QLabel(glWidget_);
    viewHint_->setAlignment(Qt::AlignCenter);
    viewHint_->setWordWrap(true);
    viewHint_->setTextFormat(Qt::RichText);
    viewHint_->setAttribute(Qt::WA_TransparentForMouseEvents);
    viewHint_->setStyleSheet("QLabel { color: #e8e8ee; background: rgba(20,20,26,215); border: 1px solid #555;"
                             " border-radius: 8px; padding: 18px; font-size: 13pt; }");

    legend_ = new QLabel(glWidget_);
    legend_->setTextFormat(Qt::RichText);
    legend_->setAttribute(Qt::WA_TransparentForMouseEvents);
    legend_->setStyleSheet("QLabel { color: #ddd; background: rgba(20,20,26,190); border-radius: 6px; padding: 6px; }");
    legend_->setText(
        "<table cellspacing=0 cellpadding=1>"
        "<tr><td style='color:#80664d'>■</td><td>terrain</td>"
        "<td style='color:#999999'>&nbsp;■</td><td>collision</td></tr>"
        "<tr><td style='color:#6680a0'>■</td><td>model shape</td>"
        "<td style='color:#b3b34d'>&nbsp;■</td><td>simple shape</td></tr>"
        "<tr><td style='color:#e62626'>■</td><td>carver</td>"
        "<td style='color:#e68c1a'>&nbsp;■</td><td>geometry + carver</td></tr>"
        "<tr><td style='color:#44bb55'>■</td><td>navmesh</td>"
        "<td style='color:#ff44ff'>&nbsp;□</td><td>reference</td></tr>"
        "<tr><td style='color:#eeee33'>—</td><td>test path</td>"
        "<td style='color:#ffffff'>&nbsp;□</td><td>Havok navmesh border</td></tr>"
        "</table>");
    legend_->adjustSize();
    glWidget_->installEventFilter(this);

    viewMenu->addSeparator();
    auto* legendAct = viewMenu->addAction("Show Colour &Legend");
    legendAct->setCheckable(true);
    legendAct->setChecked(true);
    connect(legendAct, &QAction::toggled, legend_, &QWidget::setVisible);

    // ---- Status bar ----

    statusLabel_ = new QLabel("Choose the client folder to begin (Start tab, or Ctrl+R)");
    statusBar()->addWidget(statusLabel_, 1);

    connect(glWidget_, &NavmeshGLWidget::statsChanged,
            this, &EditorWindow::onStatsChanged);
    connect(glWidget_, &NavmeshGLWidget::meshClicked,
            this, &EditorWindow::onObjectSelected);
    connect(glWidget_, &NavmeshGLWidget::hktFaceClicked, [this](int f, bool add) { chooseHktFace(f, false, add); });
    connect(glWidget_, &NavmeshGLWidget::contextRequested,
            this, &EditorWindow::onContextMenu);
    connect(glWidget_, &NavmeshGLWidget::pathPointPicked,
            this, &EditorWindow::onPathPoint);

    // Restore persisted settings from previous session
    restoreSettings();
    updateSteps();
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
// Start tab: the workflow, one step at a time
// ---------------------------------------------------------------------------

namespace {

// Between the text and background colours, so it reads as secondary in light and dark themes
// alike, also when that changes.
class Caption : public QLabel {
public:
    explicit Caption(const QString& text) : QLabel(text) { recolor(); }

protected:
    void changeEvent(QEvent* event) override {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::ApplicationPaletteChange || event->type() == QEvent::PaletteChange) recolor();
    }

private:
    void recolor() {
        const QPalette app = QApplication::palette();
        const QColor fg = app.color(QPalette::WindowText), bg = app.color(QPalette::Window);
        const QColor between((fg.red() * 3 + bg.red()) / 4, (fg.green() * 3 + bg.green()) / 4, (fg.blue() * 3 + bg.blue()) / 4);
        if (palette().color(QPalette::WindowText) == between) return;
        QPalette pal;
        pal.setColor(QPalette::WindowText, between);
        setPalette(pal);
    }
};

// A small grey explanation under a heading.
QLabel* caption(const QString& text) {
    auto* l = new Caption(text);
    l->setWordWrap(true);
    l->setTextFormat(Qt::RichText);
    l->setOpenExternalLinks(false);
    return l;
}

QToolButton* actionButton(QAction* act, bool big = false) {
    auto* b = new QToolButton;
    b->setDefaultAction(act);
    b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (big) b->setStyleSheet("QToolButton { padding: 8px; font-weight: bold; }");
    return b;
}

} // namespace

QWidget* EditorWindow::createStartPanel() {
    auto* panel = new QWidget;
    auto* layout = new QVBoxLayout(panel);
    layout->setSpacing(10);

    auto* intro = caption("Builds the navmesh for a LEGO Universe zone: the map of where enemies, pets and NPCs "
                          "can walk, saved as a DarkflameServer <code>.bin</code>. Follow the steps; hover over "
                          "anything for an explanation, or press <b>F1</b> for the full guide.");
    layout->addWidget(intro);

    auto addStep = [&](int n, const QString& title, const QString& text) {
        auto* box = new QFrame;
        box->setFrameShape(QFrame::StyledPanel);
        auto* v = new QVBoxLayout(box);
        v->setContentsMargins(8, 6, 8, 8);
        stepTitle_[n] = new QLabel;
        stepTitle_[n]->setTextFormat(Qt::RichText);
        stepTitle_[n]->setProperty("title", title);
        box->setObjectName("stepBox");
        v->addWidget(stepTitle_[n]);
        if (!text.isEmpty()) v->addWidget(caption(text));
        stepBox_[n] = box;
        layout->addWidget(box);
        return v;
    };

    // 1. Client folder
    auto* s1 = addStep(0, "Choose the client folder",
                       "Your unpacked LU client: the folder that holds <code>res/</code>. Its CDClient is read "
                       "from <code>res/cdclient.fdb</code> or <code>res/cdclient.sqlite</code>, whichever is newer "
                       "(the FDB is converted into a cache outside the client).");
    clientRootBtn_ = new QPushButton(style()->standardIcon(QStyle::SP_DirOpenIcon), "Choose Folder...");
    connect(clientRootBtn_, &QPushButton::clicked, this, &EditorWindow::onSetClientRoot);
    s1->addWidget(clientRootBtn_);
    rootPathLabel_ = new QLabel;
    rootPathLabel_->setWordWrap(true);
    rootPathLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    s1->addWidget(rootPathLabel_);

    // 2. Zone
    auto* s2 = addStep(1, "Load a zone",
                       "Only zones whose files are in your client are listed. Big zones take a while to load; "
                       "you can keep working meanwhile.");
    zoneCombo_ = new QComboBox;
    zoneCombo_->setEnabled(false);
    zoneCombo_->setPlaceholderText("Choose the client folder first");
    zoneCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    zoneCombo_->setMinimumContentsLength(18);
    zoneCombo_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    explain(zoneCombo_, "Zone", "The zone (world) to build a navmesh for: its id and name from the CDClient ZoneTable.");
    s2->addWidget(zoneCombo_);
    loadZoneBtn_ = new QPushButton("Load Zone");
    loadZoneBtn_->setEnabled(false);
    connect(loadZoneBtn_, &QPushButton::clicked, [this]() {
        int idx = zoneCombo_->currentIndex();
        if (idx >= 0) onZoneSelected(idx);
    });
    connect(zoneCombo_, qOverload<int>(&QComboBox::activated), [this](int) { updateSteps(); });
    s2->addWidget(loadZoneBtn_);
    zoneStatusLabel_ = new QLabel;
    zoneStatusLabel_->setWordWrap(true);
    s2->addWidget(zoneStatusLabel_);

    // 3. Match a shipped mesh (optional)
    auto* s3 = addStep(2, "Match a shipped mesh <i>(optional)</i>",
                       "If you have the zone's existing <code>.bin</code> (e.g. DarkflameServer's "
                       "<code>navmeshes/</code> folder), copy its settings and tile grid so your mesh lines up "
                       "with it. It is drawn as a magenta outline to compare against.");
    auto* row3 = new QHBoxLayout;
    row3->addWidget(actionButton(matchAct_));
    auto* freeBtn = new QPushButton("Free Grid");
    explain(freeBtn, "Free grid", "Forget the matched grid: start the tiles at the geometry's corner and cover all of it.");
    connect(freeBtn, &QPushButton::clicked, this, &EditorWindow::onClearGrid);
    row3->addWidget(freeBtn);
    s3->addLayout(row3);
    gridLabel_ = new QLabel;
    gridLabel_->setWordWrap(true);
    s3->addWidget(gridLabel_);

    // 4. Generate
    auto* s4 = addStep(3, "Generate the navmesh",
                       "Builds with the settings in the <b>Build Settings</b> tab. The walkable area appears as "
                       "coloured polygons, one colour per tile.");
    s4->addWidget(actionButton(generateAct_, true));
    buildStatusLabel_ = new QLabel;
    buildStatusLabel_->setWordWrap(true);
    s4->addWidget(buildStatusLabel_);

    // 5. Check
    auto* s5 = addStep(4, "Check it",
                       "<b>Shift+click</b> a start point and <b>Ctrl+click</b> an end point to test a path (yellow "
                       "line). Click an object to select it; right-click it to change its <b>role</b> (what the build "
                       "does with it). Generate again after changes.");
    auto* row5 = new QHBoxLayout;
    auto* clearPath = new QPushButton("Clear Path");
    connect(clearPath, &QPushButton::clicked, this, &EditorWindow::clearPathTest);
    auto* compare = new QPushButton("Compare");
    explain(compare, "Compare with the reference",
            "Logs both meshes' tiles, polygons and walkable area, and how much of the walkable area they share "
            "(footprint IoU: 1.0 = the same).");
    connect(compare, &QPushButton::clicked, this, &EditorWindow::onCompare);
    auto* rolesHelp = new QPushButton("About Roles");
    connect(rolesHelp, &QPushButton::clicked, [this]() { showHelp("roles"); });
    row5->addWidget(clearPath);
    auto* clearNav = new QToolButton;
    clearNav->setDefaultAction(clearNavAct_);
    clearNav->setToolButtonStyle(Qt::ToolButtonTextOnly);
    clearNav->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    row5->addWidget(clearNav);
    row5->addWidget(compare);
    row5->addWidget(rolesHelp);
    s5->addLayout(row5);

    // 6. Save
    auto* s6 = addStep(5, "Save",
                       "<b>Save .bin</b> writes the navmesh for the server: name it <code>&lt;zone id&gt;.bin</code> "
                       "and put it in the server's <code>navmeshes/</code> folder. <b>Save Edits</b> keeps your role "
                       "changes and settings, to load or build again later.");
    auto* row6 = new QHBoxLayout;
    row6->addWidget(actionButton(saveMsetAct_));
    auto* saveEdits = new QPushButton(style()->standardIcon(QStyle::SP_DialogSaveButton), "Save Edits...");
    connect(saveEdits, &QPushButton::clicked, this, &EditorWindow::onSaveEdits);
    row6->addWidget(saveEdits);
    s6->addLayout(row6);

    layout->addStretch();
    return panel;
}

void EditorWindow::updateSteps() {
    if (!stepTitle_[0]) return;
    const bool loading = loadThread_ != nullptr;
    const bool building = buildThread_ != nullptr;
    const bool done[6] = {
        cdclient_.is_open(),
        !geometry_.objects.empty(),
        reference_ != nullptr || !grid_.tile_mask.empty() || grid_.has_origin,
        navmesh_ != nullptr,
        hasStart_ && hasEnd_,
        savedMset_,
    };
    // The next required step (3 and 5 are optional).
    int next = -1;
    for (int i : {0, 1, 3, 5}) if (!done[i]) { next = i; break; }
    for (int i = 0; i < 6; ++i) {
        const QString title = stepTitle_[i]->property("title").toString();
        QString mark, color;
        if (done[i]) { mark = "&#10004;"; color = "#5c5"; }
        else if (i == next) { mark = "&#9654;"; color = "#4af"; }
        else { mark = QString::number(i + 1) + "."; color = "#888"; }
        stepTitle_[i]->setText(QString("<span style='font-size:12pt'><span style='color:%1'>%2</span>&nbsp; "
                                       "<b>%3</b></span>").arg(color, mark, title));
    }
    // Highlight the next step's box (by object name, so its children keep their own look).
    for (int i = 0; i < 6; ++i)
        stepBox_[i]->setStyleSheet(i == next ? "#stepBox { border: 2px solid #4af; border-radius: 5px; }" : "");

    rootPathLabel_->setText(cdclient_.is_open()
        ? QString("<small>%1</small>").arg(QString::fromStdString(cdclient_.client_root().string()).toHtmlEscaped())
        : QString());
    if (loading) zoneStatusLabel_->setText(QString("Loading zone %1...").arg(loadingZoneId_));
    else if (!geometry_.objects.empty())
        zoneStatusLabel_->setText(QString("<b>Zone %1</b> loaded: %2 objects placed in %3 scenes; <b>%4</b> go into "
                                          "the navmesh. See the <b>Objects</b> tab.")
                                  .arg(currentZoneId_).arg(geometry_.placed.size()).arg(geometry_.scenes.size())
                                  .arg(std::count_if(geometry_.placed.begin(), geometry_.placed.end(),
                                                     [](const navmesh::PlacedObject& po) {
                                                         return po.outcome == navmesh::PlacedOutcome::Geometry ||
                                                                po.outcome == navmesh::PlacedOutcome::Carve ||
                                                                po.outcome == navmesh::PlacedOutcome::Both;
                                                     })));
    else zoneStatusLabel_->clear();
    if (building) buildStatusLabel_->setText("Building... the window stays usable.");
    generateAct_->setEnabled(!loading && !building && !geometry_.objects.empty());
    saveMsetAct_->setEnabled(navmesh_ != nullptr);
    clearNavAct_->setEnabled(navmesh_ != nullptr && !building);
    clearRefAct_->setEnabled(reference_ != nullptr);
    clearAllAct_->setEnabled((navmesh_ != nullptr && !building) || reference_ != nullptr);
    updateViewHint();
}

void EditorWindow::updateViewHint() {
    if (!viewHint_) return;
    QString text;
    if (loadThread_)
        text = QString("<b>Loading zone %1...</b><br><br>Reading the terrain and every object's collision.<br>"
                       "Big zones can take a minute.").arg(loadingZoneId_);
    else if (geometry_.objects.empty() && !navmesh_ && !hkt_) {
        if (!cdclient_.is_open())
            text = "<b>Welcome to the Navmesh Editor</b><br><br>"
                   "Start by choosing your LU client folder:<br>"
                   "<b>Client Folder</b> on the toolbar, or the <b>Start</b> tab on the right.<br><br>"
                   "<small>Press F1 for the user guide.</small>";
        else
            text = "<b>Pick a zone</b><br><br>Choose one in the <b>Start</b> tab on the right<br>"
                   "and press <b>Load Zone</b>.";
    }
    viewHint_->setVisible(!text.isEmpty());
    if (!text.isEmpty()) {
        viewHint_->setText(text);
        positionOverlays();
    }
}

void EditorWindow::positionOverlays() {
    if (!glWidget_) return;
    const QSize area = glWidget_->size();
    if (viewHint_) {
        const int w = std::min(460, area.width() - 40);
        viewHint_->setFixedWidth(std::max(w, 100));
        viewHint_->adjustSize();
        viewHint_->move((area.width() - viewHint_->width()) / 2, (area.height() - viewHint_->height()) / 2);
    }
    if (legend_) legend_->move(10, area.height() - legend_->height() - 10);
}

bool EditorWindow::eventFilter(QObject* obj, QEvent* ev) {
    if (obj == glWidget_ && ev->type() == QEvent::Resize) positionOverlays();
    return QMainWindow::eventFilter(obj, ev);
}

void EditorWindow::showHelp(const QString& section) {
    if (!help_) help_ = new HelpDialog(this);
    help_->showSection(section);
}

void EditorWindow::clearNavmesh() {
    if (buildThread_) return;  // the build will install its own
    if (navmesh_) {
        dtFreeNavMesh(navmesh_);
        navmesh_ = nullptr;
        log("Navmesh cleared.");
    }
    glWidget_->loadNavmesh(nullptr);
    hasStart_ = hasEnd_ = false;
    glWidget_->clearPath();
    savedMset_ = false;
    buildStatusLabel_->clear();
    updateSteps();
}

void EditorWindow::clearReference() {
    if (reference_) {
        dtFreeNavMesh(reference_);
        reference_ = nullptr;
        log("Reference cleared.");
    }
    glWidget_->loadReference(nullptr);
    updateSteps();
}

void EditorWindow::clearPathTest() {
    hasStart_ = hasEnd_ = false;
    glWidget_->clearPath();
    updateSteps();
}

// ---------------------------------------------------------------------------
// Build Settings tab
// ---------------------------------------------------------------------------

QWidget* EditorWindow::createSettingsPanel() {
    auto* panel = new QWidget;
    auto* layout = new QVBoxLayout(panel);
    navmesh::BuildConfig defaults;

    layout->addWidget(caption("How the walkable area is worked out. Hover over a setting to see what it does. "
                              "Distances are in world units. Changes apply at the next <b>Generate</b>."));

    auto dspin = [](double lo, double hi, double step, int dec, double val, const QString& suffix = {}) {
        auto* sp = new QDoubleSpinBox;
        sp->setRange(lo, hi);
        sp->setSingleStep(step);
        sp->setDecimals(dec);
        sp->setValue(val);
        if (!suffix.isEmpty()) sp->setSuffix(suffix);
        return sp;
    };
    auto ispin = [](int lo, int hi, int val, const QString& suffix = {}) {
        auto* sp = new QSpinBox;
        sp->setRange(lo, hi);
        sp->setValue(val);
        if (!suffix.isEmpty()) sp->setSuffix(suffix);
        return sp;
    };
    auto row = [](QFormLayout* form, const QString& name, QWidget* w, const QString& title, const QString& text) {
        auto* label = new QLabel(name);
        form->addRow(label, w);
        explain(w, title, text, label);
    };
    auto group = [&](const QString& title, const QString& text) {
        auto* g = new QGroupBox(title);
        auto* v = new QVBoxLayout(g);
        if (!text.isEmpty()) v->addWidget(caption(text));
        auto* form = new QFormLayout;
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        v->addLayout(form);
        layout->addWidget(g);
        return std::make_pair(g, form);
    };

    // Agent
    auto [agentGroup, agentForm] = group("Walker size", "The size of the creature the mesh is made for. "
                                         "One mesh serves every enemy, so this is usually small.");
    agentHeightSpin_ = dspin(0.1, 10.0, 0.1, 2, defaults.agent_height);
    row(agentForm, "Height:", agentHeightSpin_, "Agent height",
        "The headroom a walker needs. Places with a lower ceiling than this are not walkable.");
    agentRadiusSpin_ = dspin(0.1, 5.0, 0.1, 2, defaults.agent_radius);
    row(agentForm, "Radius:", agentRadiusSpin_, "Agent radius",
        "How far walkers keep from walls, edges and carvers: the walkable area is shrunk by this much. "
        "Larger values close narrow gaps and doorways.");
    agentMaxClimbSpin_ = dspin(0.0, 5.0, 0.1, 2, defaults.agent_max_climb);
    row(agentForm, "Max climb:", agentMaxClimbSpin_, "Max climb",
        "The highest step that can be walked up or down. Higher ledges split the mesh into separate parts.");
    agentMaxSlopeSpin_ = dspin(0.0, 90.0, 1.0, 1, defaults.agent_max_slope, "°");
    row(agentForm, "Max slope:", agentMaxSlopeSpin_, "Max slope",
        "The steepest ground that is still walkable, in degrees. Steeper surfaces are left out.");

    // Voxels
    auto [voxelGroup, voxelForm] = group("Detail of the sampling", "The world is sampled on a grid of small boxes "
                                         "(cells). Smaller cells follow the shapes more closely but build slower "
                                         "and make a bigger file.");
    cellSizeSpin_ = dspin(0.05, 5.0, 0.05, 2, defaults.cell_size);
    row(voxelForm, "Cell size:", cellSizeSpin_, "Cell size",
        "The width of a cell across the ground. About a third to a half of the radius is typical.");
    cellHeightSpin_ = dspin(0.05, 5.0, 0.05, 2, defaults.cell_height);
    row(voxelForm, "Cell height:", cellHeightSpin_, "Cell height",
        "The height of a cell. Smaller values tell apart floors and steps that are close in height.");
    tileSizeSpin_ = ispin(8, 256, defaults.tile_size, " cells");
    row(voxelForm, "Tile size:", tileSizeSpin_, "Tile size",
        "The mesh is built in square tiles this many cells across. Tiles build in parallel; "
        "a shipped mesh's tile size is copied by Match Shipped.");

    // Area
    auto [areaGroup, areaForm] = group("Which areas to keep", QString());
    cropCheck_ = new QCheckBox("Crop at the zone's boundary");
    cropCheck_->setChecked(true);
    explain(cropCheck_, "Crop at the zone's boundary",
            "Drops land outside the zone's walls: pieces of the mesh that run out to the edge of the terrain and have "
            "nothing placed on them. Pieces inside the play area are kept. Not used while matching a shipped mesh "
            "(its tile list already carries its cropping).");
    areaForm->addRow(cropCheck_);
    pruneCheck_ = new QCheckBox("Keep only what the spawn point and objects reach");
    explain(pruneCheck_, "Keep only reachable areas",
            "Drops every piece of the mesh that the zone's spawn point and placed objects cannot walk to, such as "
            "the tops of walls and roofs. The shipped meshes were not built this way.");
    areaForm->addRow(pruneCheck_);

    // Advanced
    advancedCheck_ = new QCheckBox("Show advanced settings");
    explain(advancedCheck_, "Advanced settings",
            "Settings that shape the polygons of the mesh. The defaults rarely need changing.");
    layout->addWidget(advancedCheck_);

    auto [regionGroup, regionForm] = group("Regions", "The walkable area is split into regions before it is "
                                           "turned into polygons.");
    regionMinSizeSpin_ = ispin(1, 100, defaults.region_min_size, " cells");
    row(regionForm, "Min size:", regionMinSizeSpin_, "Region min size",
        "Walkable patches smaller than this many cells square are thrown away (small specks on props and ledges).");
    regionMergeSizeSpin_ = ispin(1, 100, defaults.region_merge_size, " cells");
    row(regionForm, "Merge size:", regionMergeSizeSpin_, "Region merge size",
        "Regions smaller than this many cells square are joined to a neighbour, giving fewer, larger polygons.");

    auto [edgeGroup, edgeForm] = group("Polygon edges", QString());
    edgeMaxLenSpin_ = dspin(0.0, 100.0, 1.0, 1, defaults.edge_max_len);
    row(edgeForm, "Max length:", edgeMaxLenSpin_, "Edge max length",
        "Outline edges longer than this (world units) are split. 0 means no limit.");
    edgeMaxErrorSpin_ = dspin(0.0, 10.0, 0.1, 2, defaults.edge_max_error, " cells");
    row(edgeForm, "Max error:", edgeMaxErrorSpin_, "Edge max error",
        "How far the simplified outline may stray from the true edge of the walkable area. "
        "Lower follows the edge more closely with more vertices.");
    maxVertsPerPolySpin_ = ispin(3, 12, defaults.max_verts_per_poly);
    row(edgeForm, "Max verts/poly:", maxVertsPerPolySpin_, "Max vertices per polygon",
        "The most corners one polygon may have. DarkflameServer meshes use 6.");

    auto [detailGroup, detailForm] = group("Height detail", "Extra triangles that make the mesh follow the "
                                           "ground's height more closely. They do not change where you can walk.");
    detailSampleDistSpin_ = dspin(0.0, 50.0, 1.0, 1, defaults.detail_sample_dist, " cells");
    row(detailForm, "Sample distance:", detailSampleDistSpin_, "Detail sample distance",
        "How far apart the height is sampled. Below 1 turns the height detail off.");
    detailSampleMaxErrorSpin_ = dspin(0.0, 10.0, 0.5, 1, defaults.detail_sample_max_error, " cells");
    row(detailForm, "Max error:", detailSampleMaxErrorSpin_, "Detail max error",
        "How far (in cell heights) the detail mesh may be from the real ground.");

    auto [perfGroup, perfForm] = group("Performance", QString());
    threadsSpin_ = ispin(0, 256, 0);
    threadsSpin_->setSpecialValueText("all cores");
    row(perfForm, "Threads:", threadsSpin_, "Threads",
        "How many tiles build at once. 'all cores' uses every CPU core.");

    advancedWidgets_ = {regionGroup, edgeGroup, detailGroup, perfGroup};
    for (QWidget* w : advancedWidgets_) w->setVisible(false);
    connect(advancedCheck_, &QCheckBox::toggled, [this](bool on) {
        for (QWidget* w : advancedWidgets_) w->setVisible(on);
    });

    auto* resetBtn = new QPushButton("Reset to Defaults");
    explain(resetBtn, "Reset to defaults", "Put every setting on this tab back to its default. The tile grid is kept.");
    connect(resetBtn, &QPushButton::clicked, [this]() {
        navmesh::BuildConfig d;
        d.has_origin = grid_.has_origin; d.has_limit = grid_.has_limit;
        std::copy(grid_.origin, grid_.origin + 3, d.origin);
        std::copy(grid_.limit, grid_.limit + 3, d.limit);
        d.tile_mask = grid_.tile_mask;
        applyConfig(d);
        threadsSpin_->setValue(0);
        log("Build settings reset to defaults.");
    });
    layout->addWidget(resetBtn);
    layout->addWidget(actionButton(generateAct_, true));

    layout->addStretch();
    updateGridLabel();
    return panel;
}

// ---------------------------------------------------------------------------
// Objects tab
// ---------------------------------------------------------------------------

QWidget* EditorWindow::createObjectsPanel() {
    objectBrowser_ = new ObjectBrowser;
    connect(objectBrowser_, &ObjectBrowser::geometrySelected, this, &EditorWindow::onObjectListClicked);
    connect(objectBrowser_, &ObjectBrowser::flyToGeometry, [this](int g) {
        glWidget_->setSelectedIndex(g);
        glWidget_->fitToMesh(g);
    });
    connect(objectBrowser_, &ObjectBrowser::focusRequested, this, &EditorWindow::flyTo);
    connect(objectBrowser_, &ObjectBrowser::roleChosen, this, &EditorWindow::setRole);
    connect(objectBrowser_, &ObjectBrowser::helpRequested, this, &EditorWindow::showHelp);
    return objectBrowser_;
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
        gridLabel_->setText("<small>Grid: free (covers all the geometry)</small>");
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
    gridLabel_->setText("<small>Grid: " + t.toHtmlEscaped().replace("\n", "<br>") + "</small>");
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
        const QString file = QString::fromStdString(z.zone_name);
        const QString name = z.display_name.empty()
            ? QFileInfo(file).completeBaseName() : QString::fromStdString(z.display_name);
        zoneCombo_->addItem(QString("%1 — %2").arg(z.zone_id).arg(name));
        zoneCombo_->setItemData(zoneCombo_->count() - 1, file, Qt::ToolTipRole);
    }

    zoneCombo_->setEnabled(!zones_.empty());
    loadZoneBtn_->setEnabled(!zones_.empty());

    if (zones_.empty()) {
        zoneCombo_->setPlaceholderText("No zones found on disk");
    } else {
        zoneCombo_->setPlaceholderText(
            QString("Choose a zone (%1 available)").arg(zones_.size()));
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
        statusBar()->showMessage("Opening the client's CDClient (a changed cdclient.fdb is converted first; "
                                 "this can take a few seconds)...");
        QApplication::processEvents();
        if (cdclientPath_.empty()) cdclient_.open(std::filesystem::path(path));
        else cdclient_.open(std::filesystem::path(path), std::filesystem::path(cdclientPath_));
        QApplication::restoreOverrideCursor();

        clientRootBtn_->setText("Change Folder...");
        log(QString("Client %1: CDClient from %2").arg(QString::fromStdString(cdclient_.client_root().string()),
                                                       QString::fromStdString(cdclient_.source())));

        populateZoneList();
        setWindowTitle(QString("Navmesh Editor — %1")
            .arg(QString::fromStdString(
                cdclient_.client_root().string())));
        saveSettings();
        updateSteps();
        return true;
    } catch (const std::exception& e) {
        QApplication::restoreOverrideCursor();
        QMessageBox::warning(this, "CDClient Error",
            QString("Could not open the client at:\n%1\n\n%2\n\nSee Help > Problems.")
                .arg(QString::fromStdString(path))
                .arg(QString::fromStdString(e.what())));
        return false;
    }
}

bool EditorWindow::loadZone(uint32_t zone_id) {
    if (!cdclient_.is_open()) {
        QMessageBox::warning(this, "No CDClient",
            "Choose the client folder first (Start tab, step 1).");
        return false;
    }
    if (loadThread_) {
        log("A zone is already loading.");
        return false;
    }

    // Reading the zone (LUZ, LVLs, terrain, every HKX/NIF) takes seconds to
    // minutes, so it runs on a worker thread. The worker only reads cdclient_,
    // and the controls that could change it are disabled until it finishes.
    loadingZoneId_ = zone_id;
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
    updateSteps();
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
        updateSteps();
        QMessageBox::warning(this, "Load Error",
            QString("Failed to load zone %1:\n%2").arg(zone_id).arg(error));
        return;  // the steps queued behind this load need its zone
    }

    // A navmesh or reference from another zone would sit on top of this one.
    if (zone_id != currentZoneId_) {
        clearNavmesh();
        clearReference();
    }
    geometry_ = std::move(*geo);
    glWidget_->loadSourceGeometry(geometry_);
    glWidget_->clearPath();
    hasStart_ = hasEnd_ = false;
    currentZoneId_ = zone_id;
    for (size_t i = 0; i < zones_.size(); ++i)
        if (zones_[i].zone_id == zone_id) zoneCombo_->setCurrentIndex(static_cast<int>(i));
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
    log(msg, LogKind::Ok);
    statusBar()->showMessage(msg, 10000);
    setWindowTitle(QString("Navmesh Editor — Zone %1").arg(zone_id));

    savedMset_ = false;
    updateSteps();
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
    updateSteps();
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
    glWidget_->fitToVisible();
    savedMset_ = false;
    updateSteps();
    log("Opened navmesh " + QString::fromStdString(path));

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
            "There is no navmesh yet: load a zone and press Generate first.");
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
        log("Navmesh saved to " + path);
        savedMset_ = true;
        updateSteps();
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
            "Load a zone first: choose one in the Start tab and press Load Zone.");
        return;
    }
    if (buildThread_) return;  // already building

    const auto cfg = currentConfig();
    generateAct_->setText("Building...");
    statusBar()->showMessage("Building navmesh...");
    log(QString("Building: cell %1, tile %2, agent h %3 r %4 climb %5, slope %6%7")
        .arg(cfg.cell_size).arg(cfg.tile_size).arg(cfg.agent_height).arg(cfg.agent_radius)
        .arg(cfg.agent_max_climb).arg(cfg.agent_max_slope).arg(cfg.prune ? ", pruned" : ""));

    // The build reads a copy of the geometry, so the UI stays usable.
    auto geo = std::make_shared<navmesh::ZoneGeometry>(geometry_);
    startBuild([geo, cfg]() { return navmesh::build_navmesh(*geo, cfg); });
}

void EditorWindow::startBuild(std::function<dtNavMesh*()> build) {
    QPointer<EditorWindow> self(this);
    buildThread_ = QThread::create([self, build = std::move(build)]() {
        QElapsedTimer timer;
        timer.start();
        dtNavMesh* mesh = nullptr;
        QString error;
        try {
            mesh = build();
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
    updateSteps();
}

// ---- Havok navmesh ----

bool EditorWindow::loadHkt(const std::string& path) {
    try {
        hkt_ = std::make_shared<const lu::assets::HkaiNavMeshFile>(navmesh::load_hkt(path));
    } catch (const std::exception& e) {
        QMessageBox::warning(this, "Load Error", QString("Cannot open %1:\n%2")
                             .arg(QString::fromStdString(path), QString::fromStdString(e.what())));
        return false;
    }
    hktPath_ = QString::fromStdString(path);
    hktChosen_.clear();
    hktPanel_->setFile(hkt_, hktPath_);
    glWidget_->loadHkt(hkt_, hktPanel_->view());
    if (geometry_.objects.empty()) glWidget_->fitToHkt();
    hktDock_->show();
    hktDock_->raise();
    log("Opened Havok navmesh " + hktPath_ + "\n" + QString::fromStdString(navmesh::describe_hkt(*hkt_)).trimmed());
    updateSteps();
    return true;
}

void EditorWindow::onOpenHkt() {
    const QString path = qt_common::FileBrowserDialog::getOpenFileName(
        this, "Open Havok Navmesh", QString(), "Havok navmesh (*.hkt);;All Files (*)");
    if (!path.isEmpty()) loadHkt(path.toStdString());
}

void EditorWindow::onExportHkt() {
    if (!hkt_) return;
    const QString path = qt_common::FileBrowserDialog::getSaveFileName(
        this, "Export Havok Navmesh as JSON", QFileInfo(hktPath_).completeBaseName() + ".json", "JSON (*.json);;All Files (*)");
    if (path.isEmpty()) return;
    try {
        navmesh::write_hkt_json(*hkt_, path.toStdString());
        log("Exported to " + path, LogKind::Ok);
    } catch (const std::exception& e) {
        QMessageBox::warning(this, "Export Error", QString::fromStdString(e.what()));
    }
}

void EditorWindow::clearHkt() {
    hkt_.reset();
    hktPath_.clear();
    hktChosen_.clear();
    hktPanel_->setFile(nullptr, {});
    glWidget_->loadHkt(nullptr, hktPanel_->view());
    updateSteps();
}

void EditorWindow::chooseHktFace(int face, bool move, bool add) {
    if (!hkt_ || face < 0 || static_cast<size_t>(face) >= hkt_->mesh.faces.size()) return;
    const int32_t region = hkt_->mesh.faces[static_cast<size_t>(face)].region;
    if (!add) hktChosen_ = {region};
    else if (!hktChosen_.erase(region)) hktChosen_.insert(region);
    hktPanel_->setChosen(hktChosen_);
    glWidget_->setHktChosen(hktChosen_);
    hktPanel_->showFace(face);
    glWidget_->selectHktFace(face);
    if (move) glWidget_->focusHktFace(face);
    hktDock_->raise();
}

void EditorWindow::chooseHktNode(int node) {
    hktPanel_->showNode(node);
    glWidget_->selectHktNode(node);
    glWidget_->focusHktNode(node);
}

void EditorWindow::showHktPart(const QString& color, bool graph, int min_area, int face, int node) {
    HktView v = hktPanel_->view();
    if (color == "region") v.color = HktColor::Region;
    else if (color == "cluster") v.color = HktColor::Cluster;
    else if (color == "data") v.color = HktColor::Data;
    v.graph = graph;
    v.min_area = min_area;
    hktPanel_->setView(v);
    if (face >= 0) chooseHktFace(face, true);
    if (node >= 0) chooseHktNode(node);
}

void EditorWindow::convertHkt(bool chosen_only) {
    if (!hkt_ || buildThread_ || (chosen_only && hktChosen_.empty())) return;
    const navmesh::HktRegions only = chosen_only ? hktChosen_ : navmesh::HktRegions{};
    const auto cfg = currentConfig();
    log(QString("Converting %1 of the Havok navmesh: cell %2, tile %3, agent h %4 climb %5%6")
        .arg(only.empty() ? QString("all") : QString("%1 connected area(s)").arg(only.size())).arg(cfg.cell_size).arg(cfg.tile_size).arg(cfg.agent_height).arg(cfg.agent_max_climb)
        .arg(cfg.tile_mask.empty() ? "" : ", tiles of the matched .bin only"));
    statusBar()->showMessage("Converting the Havok navmesh...");
    convertingHkt_ = true;
    hktPanel_->setConverting(true);
    auto file = hkt_;
    startBuild([file, cfg, only]() { return navmesh::convert_hkt(file->mesh, cfg, 0.0f, only); });
}

void EditorWindow::finishBuild(dtNavMesh* mesh, double seconds, const QString& error) {
    if (buildThread_) buildThread_->wait();
    buildThread_ = nullptr;
    generateAct_->setText("&Generate Navmesh");
    const bool converted = convertingHkt_;
    convertingHkt_ = false;
    hktPanel_->setConverting(false);
    if (!mesh) {
        statusBar()->clearMessage();
        buildStatusLabel_->setText("<span style='color:#e55'>The build failed; see the console.</span>");
        updateSteps();
        QMessageBox::warning(this, "Build Error", "Navmesh generation failed:\n" + error);
        return;
    }
    if (navmesh_) dtFreeNavMesh(navmesh_);
    navmesh_ = mesh;
    glWidget_->loadNavmesh(navmesh_);
    const auto sum = navmesh::summarize(navmesh_);
    const auto isl = navmesh::islands(navmesh_);
    const QString msg = QString("%1 in %2 s: %3 tiles, %4 polys, %5 m2 walkable, %6 islands")
        .arg(converted ? "Converted" : "Generated").arg(seconds, 0, 'f', 1).arg(sum.tiles).arg(sum.polys).arg(sum.area, 0, 'f', 0).arg(isl.size());
    statusBar()->showMessage(msg, 10000);
    log(msg, LogKind::Ok);
    buildStatusLabel_->setText(QString("Built in %1 s: %2 tiles, %3 polygons, %4 m\u00B2 walkable in %5 separate "
                                       "areas.").arg(seconds, 0, 'f', 1).arg(sum.tiles).arg(sum.polys)
                               .arg(sum.area, 0, 'f', 0).arg(isl.size()));
    savedMset_ = false;
    updateSteps();
    if (reference_) onCompare();
    updatePath();
    if (!autoScreenshot_.isEmpty()) {
        glWidget_->fitToVisible();
        if (autoScreenshotWindow_) grab().save(autoScreenshot_);
        else glWidget_->grabFramebuffer().save(autoScreenshot_);
        log("Screenshot: " + autoScreenshot_);
        QApplication::quit();
    }
}

void EditorWindow::onStatsChanged() {
    auto& s = glWidget_->stats();
    QString text;

    if (s.source_objects > 0) {
        text = QString("Zone: %1 objects, %2 triangles (terrain %3, collision %4, model %5, shapes %6)")
            .arg(s.source_objects)
            .arg(s.source_triangles)
            .arg(s.terrain_tris)
            .arg(s.hkx_tris)
            .arg(s.nif_tris)
            .arg(s.prim_tris);
    }

    if (s.nav_tiles > 0) {
        if (!text.isEmpty()) text += "  |  ";
        text += QString("Navmesh: %1 tiles, %2 polygons, %3 vertices")
            .arg(s.nav_tiles)
            .arg(s.nav_polys)
            .arg(s.nav_verts);
    }

    if (text.isEmpty()) {
        text = cdclient_.is_open()
            ? "Client loaded: choose a zone in the Start tab"
            : "Choose the client folder to begin (Start tab, or Ctrl+R)";
    }

    statusLabel_->setText(text);
}

// ---------------------------------------------------------------------------
// Object list / selection / delete
// ---------------------------------------------------------------------------

QString EditorWindow::objectName(int idx) const {
    const auto& obj = geometry_.objects[idx];
    if (obj.placed >= 0 && obj.placed < static_cast<int>(geometry_.placed.size())) {
        const auto& po = geometry_.placed[obj.placed];
        if (!po.name.empty()) return QString("%1 (LOT %2)").arg(QString::fromStdString(po.name)).arg(po.lot);
    }
    return QString::fromStdString(obj.label.empty() ? obj.source : obj.label);
}

void EditorWindow::setRole(int idx, navmesh::ObjectRole role) {
    if (idx < 0 || idx >= static_cast<int>(geometry_.objects.size())) return;
    auto& obj = geometry_.objects[idx];
    navmesh::set_role(obj, role);
    glWidget_->setObjectRole(idx, obj);
    objectBrowser_->refreshGeometry(idx);
    log(QString("%1 → %2 (takes effect at the next Generate)").arg(objectName(idx)).arg(navmesh::role_name(role)));
}

void EditorWindow::populateObjectList() {
    QString title = QString("Zone %1").arg(geometry_.zone_id);
    for (const auto& z : zones_)
        if (z.zone_id == geometry_.zone_id && !z.display_name.empty())
            title = QString("%1 — %2").arg(z.zone_id).arg(QString::fromStdString(z.display_name));
    objectBrowser_->setZone(geometry_.objects.empty() ? nullptr : &geometry_, title);
}

void EditorWindow::onObjectSelected(int index) {
    // View selection -> tree
    objectBrowser_->selectGeometry(index);
    if (index >= 0 && index < static_cast<int>(geometry_.objects.size()))
        statusBar()->showMessage(QString("Selected %1: %2 triangles. Right-click it for its role; the Objects tab "
                                         "has its details.").arg(objectName(index))
                                     .arg(geometry_.objects[index].triangles.size()), 8000);
}

void EditorWindow::onObjectListClicked(int row) {
    // Tree selection -> view
    glWidget_->setSelectedIndex(row);
}

void EditorWindow::flyTo(float x, float y, float z) {
    const float r = 12.0f;
    const float bmin[3] = {x - r, y - r, z - r}, bmax[3] = {x + r, y + r, z + r};
    glWidget_->camera().frameBounds(bmin, bmax);
    glWidget_->update();
}

void EditorWindow::log(const QString& msg, LogKind kind) {
    if (!console_) return;
    const QString color = kind == LogKind::Ok ? "#5c5" : kind == LogKind::Warn ? "#e93" : "";
    QString body = msg.toHtmlEscaped().replace("\n", "<br>");
    if (!color.isEmpty()) body = QString("<span style='color:%1'>%2</span>").arg(color, body);
    console_->append(QString("<span style='color:#888'>%1</span>&nbsp; %2")
                         .arg(QTime::currentTime().toString("HH:mm:ss"), body));
}

void EditorWindow::onContextMenu(int objectIndex, QPoint globalPos) {
    QMenu menu;

    if (objectIndex >= 0 && objectIndex < static_cast<int>(geometry_.objects.size())) {
        const auto& obj = geometry_.objects[objectIndex];
        menu.addAction(QString("LOT %1 — %2")
            .arg(obj.lot).arg(QString::fromStdString(obj.label)))->setEnabled(false);
        menu.addSeparator();

        menu.addAction("Show Details", [this, objectIndex]() {
            objectsDock_->show();
            objectsDock_->raise();
            objectBrowser_->selectGeometry(objectIndex);
        });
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
        updateSteps();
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
    updateSteps();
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
    updateSteps();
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
    updateSteps();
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
        log(QString("Path: the %1 point is not on the navmesh").arg(!sref ? "start" : "end"), LogKind::Warn);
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
        .arg(reached ? "" : " (end not reachable; partial path to the closest point)"),
        reached ? LogKind::Ok : LogKind::Warn);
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
    s.setValue("window/state", saveState(kLayoutVersion));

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
        restoreState(s.value("window/state").toByteArray(), kLayoutVersion);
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
