// Navmesh Editor
// Graphical tool for generating, viewing, and editing Recast/Detour navigation
// meshes for LEGO Universe zones. Outputs DarkflameServer-compatible MSET .bin.
//
// Usage:
//   navmesh_editor                         — launch empty
//   navmesh_editor <client_root>           — set client root, show zone picker
//   navmesh_editor <client_root> <zone_id> — load zone immediately
//   navmesh_editor --mset <file.bin>       — load existing MSET file
//
// Options: --cdclient <sqlite> (CDClient/CDServer database, when it is not in
// res/), --edits <zone.json>, --like <shipped.bin> (settings, grid and
// reference), --build (generate at once), --screenshot <png> (build, save the
// viewport, quit), --window-screenshot <png> (the whole window).

#include "editor_window.h"

#include <QApplication>
#include <QSurfaceFormat>
#include <QTimer>
#include <QDockWidget>

#include <QStringList>
#include <cstdio>
#include <cstring>

static const char* kUsage =
    "usage: navmesh_editor [client_root [zone_id]] [--mset file.bin]\n"
    "       [--cdclient db.sqlite] [--edits zone.json] [--like shipped.bin]\n"
    "       [--build] [--screenshot out.png] [--window-screenshot out.png]\n"
    "  --screenshot saves the 3D view after the build and quits; --window-screenshot\n"
    "  saves the whole window (after the build with --build, else once loaded).\n";

int main(int argc, char* argv[]) {
    // Answer --help, and refuse unknown options, before any window opens.
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (!std::strcmp(a, "--help") || !std::strcmp(a, "-h")) { std::fputs(kUsage, stdout); return 0; }
        static const char* known[] = {"--cdclient", "--like", "--edits", "--screenshot", "--build", "--mset", "--window-screenshot"};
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

    navmesh_editor::EditorWindow window;
    window.show();

    // Handle command-line arguments
    QStringList args = app.arguments();
    args.removeFirst();
    QString cdclient, like, edits, shot, winShot, mset;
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
        else positional << a;
    }
    if (!cdclient.isEmpty()) window.setCdclientPath(cdclient.toStdString());
    if (!mset.isEmpty()) window.loadMset(mset.toStdString());
    if (!positional.isEmpty()) {
        window.setClientRoot(positional[0].toStdString());
        if (positional.size() >= 2) window.loadZone(static_cast<uint32_t>(positional[1].toULong()));
    }
    // The zone loads in the background; the remaining steps run once it is in.
    if (!shot.isEmpty()) window.setAutoScreenshot(shot);
    if (!winShot.isEmpty()) {
        if (build) window.setAutoScreenshot(winShot, true);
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
