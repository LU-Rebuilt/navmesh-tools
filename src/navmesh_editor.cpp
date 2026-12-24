// Navmesh Editor
// Graphical tool for generating, viewing, and editing Recast/Detour navigation
// meshes for LEGO Universe zones. Outputs DarkflameServer-compatible MSET .bin.
//
// Usage:
//   navmesh_editor                         — launch empty
//   navmesh_editor <client_root>           — set client root, show zone picker
//   navmesh_editor <client_root> <zone_id> — load zone immediately
//   navmesh_editor --mset <file.bin>       — load existing MSET file
//   navmesh_editor --hkt <file.hkt>        — show a zone's Havok AI navmesh
//
// Options: --cdclient <sqlite> (CDClient/CDServer database, when it is not in
// res/), --edits <zone.json>, --like <shipped.bin> (settings, grid and
// reference), --build (generate at once), --screenshot <png> (build, save the
// viewport, quit), --window-screenshot <png> (the whole window).

#include "editor_window.h"
#include "appearance.h"

#include <QApplication>
#include <QDockWidget>
#include <QMenuBar>
#include <QSurfaceFormat>
#include <QTimer>

#include <QStringList>
#include <cstdio>
#include <cstring>

static const char* kUsage =
    "usage: navmesh_editor [client_root [zone_id]] [--mset file.bin] [--hkt file.hkt]\n"
    "       [--cdclient db.sqlite] [--edits zone.json] [--like shipped.bin]\n"
    "       [--build] [--screenshot out.png] [--window-screenshot out.png]\n"
    "  --hkt-color height|region|cluster|data, --hkt-graph, --hkt-min-area m2, --hkt-face n, --hkt-node n\n"
    "  choose what the .hkt view shows; --hkt-convert turns it into a navmesh,\n"
    "  --hkt-convert-area only the area of the --hkt-face.\n"
    "  --screenshot saves the 3D view after the build and quits; --window-screenshot\n"
    "  saves the whole window (after the build with --build or --hkt-convert, else once loaded).\n";

int main(int argc, char* argv[]) {
    // Answer --help, and refuse unknown options, before any window opens.
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (!std::strcmp(a, "--help") || !std::strcmp(a, "-h")) { std::fputs(kUsage, stdout); return 0; }
        static const char* known[] = {"--cdclient", "--like", "--edits", "--screenshot", "--build", "--mset", "--window-screenshot",
                                      "--hkt", "--hkt-color", "--hkt-graph", "--hkt-min-area", "--hkt-face", "--hkt-node", "--hkt-convert",
                                      "--hkt-convert-area"};
        if (a[0] == '-' && a[1] == '-') {
            bool ok = false;
            for (const char* k : known) ok = ok || !std::strcmp(a, k);
            if (!ok) { std::fprintf(stderr, "unknown option %s\n%s", a, kUsage); return 2; }
        }
    }
    // Request an OpenGL compatibility profile for legacy fixed-function pipeline
    QSurfaceFormat fmt;
    fmt.setDepthBufferSize(24);
    fmt.setSamples(4);
    fmt.setVersion(2, 1);
    fmt.setProfile(QSurfaceFormat::CompatibilityProfile);
    QSurfaceFormat::setDefaultFormat(fmt);

    QApplication app(argc, argv);
    app.setOrganizationName("LU-Rebuilt");
    app.setApplicationName("NavmeshEditor");

    qt_common::applyAppearance();  // before the window is made
    navmesh_editor::EditorWindow window;
    qt_common::addAppearanceMenu(window.menuBar());
    window.show();

    // Handle command-line arguments
    QStringList args = app.arguments();
    args.removeFirst();
    QString cdclient, like, edits, shot, winShot, mset, hkt, hktColor;
    int hktFace = -1, hktNode = -1, hktMinArea = 0;
    bool hktGraph = false, hktConvert = false, hktArea = false;
    bool build = false;
    QStringList positional;
    for (int i = 0; i < args.size(); ++i) {
        const QString& a = args[i];
        auto next = [&]() { return i + 1 < args.size() ? args[++i] : QString(); };
        if (a == "--cdclient") cdclient = next();
        else if (a == "--like") like = next();
        else if (a == "--edits") edits = next();
        else if (a == "--screenshot") { shot = next(); build = true; }
        else if (a == "--window-screenshot") winShot = next();
        else if (a == "--build") build = true;
        else if (a == "--mset") mset = next();
        else if (a == "--hkt") hkt = next();
        else if (a == "--hkt-color") hktColor = next();
        else if (a == "--hkt-graph") hktGraph = true;
        else if (a == "--hkt-min-area") hktMinArea = next().toInt();
        else if (a == "--hkt-face") hktFace = next().toInt();
        else if (a == "--hkt-node") hktNode = next().toInt();
        else if (a == "--hkt-convert") hktConvert = true;
        else if (a == "--hkt-convert-area") hktConvert = hktArea = true;
        else positional << a;
    }
    if (!cdclient.isEmpty()) window.setCdclientPath(cdclient.toStdString());
    if (!mset.isEmpty()) window.loadMset(mset.toStdString());
    if (!hkt.isEmpty() && window.loadHkt(hkt.toStdString())) {
        window.showHktPart(hktColor, hktGraph, hktMinArea, hktFace, hktNode);
        if (hktConvert) window.convertHkt(hktArea);
    }
    if (!positional.isEmpty()) {
        window.setClientRoot(positional[0].toStdString());
        if (positional.size() >= 2) window.loadZone(static_cast<uint32_t>(positional[1].toULong()));
    }
    // The zone loads in the background; the remaining steps run once it is in.
    if (!shot.isEmpty()) window.setAutoScreenshot(shot);
    if (!winShot.isEmpty()) {
        if (build || hktConvert) window.setAutoScreenshot(winShot, true);
        else window.whenLoaded([&window, winShot]() {
            QTimer::singleShot(800, &window, [&window, winShot]() {
                window.grab().save(winShot);
                QApplication::quit();
            });
        });
    }
    window.whenLoaded([&window, edits, like, build]() {
        if (!edits.isEmpty()) window.loadEditsFile(edits.toStdString());
        window.whenLoaded([&window, like, build]() {
            if (!like.isEmpty()) window.matchShipped(like.toStdString());
            if (build) window.generate();
        });
    });

    return app.exec();
}
