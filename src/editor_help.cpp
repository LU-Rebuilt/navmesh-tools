// editor_help.cpp — User guide and control explanations for the navmesh editor.

#include "editor_help.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace navmesh_editor {

void explain(QWidget* w, const QString& title, const QString& text, QWidget* label) {
    const QString html = QString("<p style='white-space:normal'><b>%1</b><br>%2</p>").arg(title, text);
    for (QWidget* x : {w, label}) {
        if (!x) continue;
        x->setToolTip(html);
        x->setWhatsThis(html);
    }
}

QString userGuideHtml() {
    return QStringLiteral(R"HTML(
<style>
  h2 { margin-top: 18px; }
  td { padding: 2px 8px 2px 0; vertical-align: top; }
  .k { font-family: monospace; font-weight: bold; }
  .sw { font-size: 16px; }
</style>

<h1>Navmesh Editor — User Guide</h1>
<p>The editor builds the <b>navigation mesh</b> (navmesh) for a LEGO Universe zone: the map of
where enemies, pets and NPCs can walk. DarkflameServer loads one <code>&lt;zone&gt;.bin</code>
file per zone and uses it to path enemies to players and to keep them on the ground.</p>
<p>It reads the zone straight from your LU client files (terrain, placed objects and their
collision), builds the mesh with <a href="https://github.com/recastnavigation/recastnavigation">Recast/Detour</a>,
shows it over the zone, and saves it in the format DarkflameServer reads.</p>
<p><b>Contents:</b>
<a href="#start">Getting started</a> ·
<a href="#view">Moving around</a> ·
<a href="#colors">What the colours mean</a> ·
<a href="#roles">Object roles</a> ·
<a href="#settings">Build settings</a> ·
<a href="#grid">Matching a shipped mesh</a> ·
<a href="#check">Checking the result</a> ·
<a href="#save">Saving</a> ·
<a href="#hkt">Havok navmeshes</a> ·
<a href="#cli">Command line</a> ·
<a href="#faq">Problems</a></p>

<h2><a name="start"></a>Getting started</h2>
<p>The <b>Start</b> tab on the right walks through these steps and ticks each one off.</p>
<ol>
<li><b>Choose the client folder.</b> Pick your unpacked LU client folder: the one that holds
<code>res/</code> (or <code>res/</code> itself). The editor reads the client's CDClient database:
<code>res/cdclient.sqlite</code> (or <code>CDServer.sqlite</code>), or <code>res/cdclient.fdb</code> when
that is newer or there is no SQLite copy. The FDB is converted into a cache outside the client
(<code>~/.cache/LU-Rebuilt/cdclient</code>) and converted again whenever it changes. To use another
database, choose <i>File &gt; Set CDClient Database</i>.</li>
<li><b>Load a zone.</b> Pick it in the list (only zones whose files are in your client are
listed) and press <i>Load Zone</i>. Big zones take a while; the window stays usable meanwhile.</li>
<li><b>(Optional) Match a shipped mesh.</b> If you have the zone's existing <code>.bin</code>
(for example from DarkflameServer's <code>navmeshes/</code> folder), <i>Match shipped .bin</i>
copies its settings and tile grid, so your mesh lines up with it, and draws it as a magenta
outline to compare against.</li>
<li><b>Generate.</b> Press <i>Generate Navmesh</i> (Ctrl+G). The walkable area appears as
coloured polygons.</li>
<li><b>Check it.</b> Look for missing or extra walkable areas, test paths, and fix objects
with <a href="#roles">roles</a>. Generate again after changes.</li>
<li><b>Save.</b> <i>Save Navmesh (.bin)</i> writes the file for the server.
<i>Save Edits</i> keeps your role changes and settings so you can redo the build later.</li>
</ol>

<h2><a name="view"></a>Moving around</h2>
<table>
<tr><td class="k">Left-drag</td><td>Orbit around the view centre</td></tr>
<tr><td class="k">Right-drag</td><td>Pan</td></tr>
<tr><td class="k">Mouse wheel / middle-drag</td><td>Zoom</td></tr>
<tr><td class="k">Click</td><td>Select an object (it turns orange with a yellow outline; it is also selected in the Objects tab)</td></tr>
<tr><td class="k">Right-click</td><td>Object menu: fit the view to it, hide it, change its role</td></tr>
<tr><td class="k">Shift+click</td><td>Set the start of a test path</td></tr>
<tr><td class="k">Ctrl+click</td><td>Set the end of a test path</td></tr>
<tr><td class="k">F</td><td>Fit the view to everything visible</td></tr>
<tr><td class="k">Shift+F</td><td>Fit the view to the selected object</td></tr>
<tr><td class="k">Esc</td><td>Clear the selection</td></tr>
<tr><td class="k">F1</td><td>This guide</td></tr>
<tr><td class="k">Shift+F1</td><td>"What's This?": click any control to have it explained</td></tr>
</table>
<p>Hover over any setting to see what it does. The <i>View</i> menu turns layers on and off.</p>

<h2><a name="colors"></a>What the colours mean</h2>
<table>
<tr><td class="sw" style="color:#80664d">■</td><td><b>Brown</b></td><td>Terrain</td></tr>
<tr><td class="sw" style="color:#999999">■</td><td><b>Grey</b></td><td>Object collision (HKX) that is walked on or blocks walking</td></tr>
<tr><td class="sw" style="color:#6680a0">■</td><td><b>Blue-grey</b></td><td>Object shape taken from its model (NIF) when it has no collision file</td></tr>
<tr><td class="sw" style="color:#b3b34d">■</td><td><b>Yellow-olive</b></td><td>Simple shapes (boxes, spheres, cylinders) from the object's physics settings</td></tr>
<tr><td class="sw" style="color:#e62626">■</td><td><b>Red</b></td><td>Carvers: the area under and inside them is cut out of the mesh</td></tr>
<tr><td class="sw" style="color:#e68c1a">■</td><td><b>Orange</b></td><td>Both: walkable geometry that is also carved around</td></tr>
<tr><td class="sw" style="color:#555555">■</td><td><b>Faint grey</b></td><td>Ignored objects: not used by the build</td></tr>
<tr><td class="sw" style="color:#44bb55">■</td><td><b>Bright colours</b></td><td>The navmesh: each tile has its own colour</td></tr>
<tr><td class="sw" style="color:#ff44ff">□</td><td><b>Magenta outline</b></td><td>The reference mesh (a shipped .bin), for comparison</td></tr>
<tr><td class="sw" style="color:#ffffff">□</td><td><b>White outline</b></td><td>Borders of a Havok navmesh (.hkt); its faces are coloured as chosen in its tab</td></tr>
<tr><td class="sw" style="color:#eeee33">—</td><td><b>Yellow line</b></td><td>The test path</td></tr>
</table>
<p>If the terrain is far away from every placed object it starts hidden; turn it on with
<i>View &gt; Show Terrain</i>.</p>

<h2><a name="hkt"></a>Havok navmeshes (.hkt)</h2>
<p>Early clients (up to 0.189.15) have the game's own AI navmesh beside each zone's
<code>.luz</code>. Open one with <i>File &gt; Open Havok Navmesh</i>, on its own or over a loaded zone.
The <b>Havok Navmesh</b> tab shows everything in the file:</p>
<ul>
<li>The faces are one colour, darker low down and lighter high up. Click one to light up everything you can
walk to from there, and to see all its values and those of its edges. Double-click an underlined value
to go there. <i>Face</i> and <i>Graph node</i> go to one by number.</li>
<li><i>Hide areas under</i> leaves small unconnected pieces, such as the tops of crates, out of the view.</li>
<li>You can also colour the faces by region, by cluster or by their stored data value, and turn on the <b>path graph</b>,
the coarse map the game searched first.</li>
<li><b>Convert</b> makes a server navmesh of the same ground, which you can test, compare and
save like any other. It uses the cell and tile size, agent height and climb from <i>Build Settings</i>.
Use <i>Match Shipped .bin</i> first to get that file's grid and tiles.</li>
<li><b>Convert chosen area</b> converts only the areas lit up in the view: click one, and Alt+click to add
or take out others. Use it to leave out the empty ground around a zone.</li>
<li><b>Export</b> writes the whole file as JSON text.</li>
</ul>
<p>While one is shown, clicking it selects its faces, not the objects under it. Turn it off with
<i>View &gt; Show Havok Navmesh</i> to select objects.</p>

<h2><a name="roles"></a>Object roles</h2>
<p>Every object in the zone has a role that says what the build does with it. The editor picks it
the way the live game did (<b>auto</b>), from the flags the zone gives each object's physics:
whether it is added to the navmesh, and whether it is a carver. You can override it per object
in the <b>Objects</b> tab or with right-click in the view.</p>
<table>
<tr><td><b>auto</b></td><td>Use the game's own choice (shown in brackets in the menu).</td></tr>
<tr><td><b>geometry</b></td><td>Its collision is solid: you can walk on top of it, and it blocks walking through it.</td></tr>
<tr><td><b>carve</b></td><td>Not walkable at all: the area it covers (from slightly below its bottom to its top) is cut out of the mesh, with the agent radius kept clear around it.</td></tr>
<tr><td><b>both</b></td><td>Solid geometry, and carved as well.</td></tr>
<tr><td><b>ignore</b></td><td>Left out of the build, as if it was not there.</td></tr>
</table>
<h3>The Objects tab</h3>
<p>The tab shows the zone the way its files lay it out. The zone file (LUZ) holds the <b>terrain</b>
(a RAW heightmap), its <b>scenes</b> (LVL files, each placing objects) and its <b>spawner paths</b>
(which place an object at each waypoint). Under each scene and path the objects are sorted into
<b>In the navmesh</b> and <b>Left out</b>; left-out objects are grouped by the reason, for example
no physics shape, missing collision file, changes at run time (smashables, moving platforms), or not
on the server. Three or more copies of the same LOT share one node.</p>
<p>Select a row to see its details below the tree: where it comes from, its position, its physics
and flags (<code>add_to_navmesh</code>, <code>navmesh_carver</code>, ...), what the build did and why,
and its config. Double-click a row, or press <i>Fly To</i>, to move the view there. The search
box finds objects by name, LOT, type, file or reason. The drop-down shows only objects in the
navmesh, only left-out objects, or only the ones you changed. Right-click an object in the
view and choose <i>Show Details</i> to find it in the tree.</p>
<p>Objects you changed get a <b>*</b> in the tree. Changes take effect at the next <i>Generate</i>.
Save them with <i>File &gt; Save Edits</i>.</p>

<h2><a name="settings"></a>Build settings</h2>
<p>The <b>Build Settings</b> tab holds the Recast parameters. Distances are in world units,
the units the zone files use. Hover over a setting for details. The common ones:</p>
<table>
<tr><td><b>Agent height</b></td><td>The headroom needed: places with a lower ceiling are not walkable.</td></tr>
<tr><td><b>Agent radius</b></td><td>How far walkers stay from walls and edges. The mesh is shrunk by this much.</td></tr>
<tr><td><b>Max climb</b></td><td>The highest step that can be walked up. Ledges higher than this split the mesh.</td></tr>
<tr><td><b>Max slope</b></td><td>Steeper ground than this is not walkable.</td></tr>
<tr><td><b>Cell size / height</b></td><td>The voxel grid the world is sampled on. Smaller is more exact but slower and bigger.</td></tr>
<tr><td><b>Tile size</b></td><td>The mesh is built in square tiles of this many cells.</td></tr>
</table>
<p>Tick <i>Show advanced settings</i> for the region, edge and detail settings, which shape the
polygons themselves; the defaults rarely need changing. <i>Reset to defaults</i> puts every
setting back.</p>
<p><b>Crop at the zone's boundary</b> drops land outside the zone's walls (islands that run to
the edge of the terrain with nothing placed on them). <b>Keep only what the spawn point and
objects reach</b> also drops every piece nothing can get to, such as the tops of walls.</p>

<h2><a name="grid"></a>Matching a shipped mesh</h2>
<p><i>Match shipped .bin</i> reads an existing navmesh and copies its cell size, tile size, agent
size, the position and size of its tile grid, and which tiles it has. Your build then covers the
same area on the same grid (cropping is not needed, as the tile list carries it), and the
shipped mesh is drawn as a magenta outline. <i>Free grid</i> forgets the matched grid and
covers all the geometry again.</p>

<h2><a name="check"></a>Checking the result</h2>
<ul>
<li><b>Look at it.</b> Turn off <i>View &gt; Show Source Geometry</i> to see only the mesh. Look for
missing walkable floors, walkable roofs and wall tops, and gaps in doorways.</li>
<li><b>Test a path.</b> Shift+click a start point and Ctrl+click an end point. The yellow line is the
path a walker would take; the console gives its length or says the end can't be reached.
<i>Build &gt; Clear Path Test</i> removes it.</li>
<li><b>Compare with the reference.</b> After a build, or with <i>Build &gt; Compare with Reference</i>,
the console lists both meshes' tiles, polygons and walkable area, and the
<b>footprint IoU</b>: how much of their walkable area they share seen from above (1.0 = the
same; 0.9 and up is close).</li>
</ul>

<h2><a name="save"></a>Saving</h2>
<ul>
<li><b>Save Navmesh (.bin)</b> (Ctrl+S): the mesh, in the MSET format DarkflameServer reads. Name it
<code>&lt;zone id&gt;.bin</code> and put it in the server's <code>navmeshes/</code> folder.</li>
<li><b>Save Edits</b> (Ctrl+Shift+E): a small JSON file with your role changes and the build settings.
<i>Load Edits</i> (Ctrl+E) brings them back (loading the zone first if needed), and the command-line
builder takes it too, so the build can be repeated.</li>
<li><b>Open Navmesh</b> (Ctrl+O) shows any existing <code>.bin</code>.</li>
</ul>
<p>The client folder, database and settings are remembered between sessions.</p>

<h2><a name="cli"></a>Command line</h2>
<pre>navmesh_editor [client_root [zone_id]] [--cdclient db.sqlite] [--mset file.bin]
               [--edits zone.json] [--like shipped.bin] [--build] [--screenshot out.png]</pre>
<p><code>navmesh_cli build</code> builds without the editor, with the same settings and edits files.
See the project README.</p>

<h2><a name="faq"></a>Problems</h2>
<table>
<tr><td><b>"No CDClient database found"</b></td><td>The folder has neither <code>res/cdclient.fdb</code>
nor <code>res/cdclient.sqlite</code>. Choose the folder that holds <code>res/</code>, or use
<i>File &gt; Set CDClient Database</i>.</td></tr>
<tr><td><b>Zones are missing from the list</b></td><td>Only zones in the CDClient's ZoneTable whose map file
is under <code>res/maps</code> are listed. The console says which database was read when the client
opened; if it is an old SQLite copy, the newer FDB's zones are missing until it is re-read.</td></tr>
<tr><td><b>Nothing to see after loading</b></td><td>Press <b>F</b> to fit the view.</td></tr>
<tr><td><b>Walkable areas on roofs or outside the map</b></td><td>Turn on <i>Keep only what the spawn
point and objects reach</i>, or match the shipped mesh.</td></tr>
<tr><td><b>An object should block walking but doesn't</b></td><td>Give it the <i>carve</i> or
<i>both</i> role.</td></tr>
<tr><td><b>The build is slow</b></td><td>Raise the cell size a little or set Threads to use all cores.</td></tr>
</table>
)HTML");
}

HelpDialog::HelpDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle("Navmesh Editor — User Guide");
    resize(760, 820);
    auto* layout = new QVBoxLayout(this);
    browser_ = new QTextBrowser;
    browser_->setOpenExternalLinks(true);
    browser_->setHtml(userGuideHtml());
    layout->addWidget(browser_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
    layout->addWidget(buttons);
}

void HelpDialog::showSection(const QString& anchor) {
    show();
    raise();
    activateWindow();
    if (!anchor.isEmpty()) browser_->scrollToAnchor(anchor);
}

} // namespace navmesh_editor
