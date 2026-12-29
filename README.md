# navmesh-tools

Navmesh builder (command line) and Qt6/OpenGL editor for LEGO Universe zones, writing DarkflameServer `.bin` files.

> **Status:** Work in progress. Builds every DarkflameServer zone from the client data; see the comparison with the shipped meshes below.

> **Note:** This project was developed with significant AI assistance (Claude by Anthropic). All code has been reviewed and validated by the project maintainer, but AI-generated code may contain subtle issues. Contributions and reviews are welcome.

Part of the [LU-Rebuilt](https://github.com/LU-Rebuilt) project.

![A generated navmesh for Avant Gardens Survival in the editor](docs/images/navmesh-editor.png)

## Usage

```
navmesh_editor
```

See [Visual editor](#visual-editor).

### Command line

`navmesh_cli` builds, inspects and compares DarkflameServer `.bin` navmeshes
without the editor:

```
navmesh_cli inspect <file.bin>
navmesh_cli build --client <client root> [--cdclient <CDServer.sqlite>] --zone <id>
                  [--like shipped.bin] [--threads N] [--cell S] [--tile N]
                  [--radius R] [--height H] [--climb C] [--slope deg] [--prune 0|1]
                  [--crop 0|1] [--edits zone.json] [--tilecache 1] [--max-obstacles N] -o <out>
navmesh_cli compare <reference.bin> <new.bin> [--cell 0.5] [--image diff.ppm]
navmesh_cli tilecache-check <file.tcbin> [-o plain.bin] [--box cx cy cz hx hy hz yaw]
                  [--cylinder x y z r h]
navmesh_cli footprints --client <client root> [--cdclient <CDServer.sqlite>] -o <footprints.sqlite>
```

`--like` takes the cell size, tile size, grid origin and extent, agent height,
radius and climb, and the set of tiles from a shipped `.bin`, so the new mesh
uses the same tile grid and covers the same area.
`compare` prints both meshes' tile, polygon and area totals and how much of
their walkable footprint (on a 0.5 m XZ grid) they share; `--image` writes a
top-down picture of it (grey both, red reference only, blue new only).
`inspect` also lists the mesh's connected islands. `--prune 1` keeps only the
parts of the mesh reachable from the zone's spawn point and placed objects (the
shipped meshes are not pruned).

### TileCache output

`build --tilecache 1` writes the zone as a Detour TileCache set instead of the
plain `.bin`, so a server can add and remove obstacles (smashables, moving
platforms, spawned blockers) with `dtTileCache` at run time. The plain `.bin`
stays the default. Each tile's walkable area (the same rasterizing, carving and
erosion as the plain build) is split into height layers, one compressed
`dtTileCacheLayer` each. Built tile by tile, a set gives the same walkable
area as the plain build with the same settings (footprint IoU 1.000 on
1100, 1200 and 1400). It has no detail meshes, though, so its heights are
less exact. Cropping and pruning are not applied; use `--like` for the
shipped tile set.

- File: the Recast demo's `Sample_TempObstacles` save layout (recastnavigation
  v1.6.0): `TileCacheSetHeader` (magic `'TSET'`, version 1, layer count,
  `dtNavMeshParams`, `dtTileCacheParams`), then per layer a
  `TileCacheTileHeader` (`dtCompressedTileRef`, size) and its bytes. See
  `src/tilecache_io.h`.
- Compressor: FastLZ (`RecastDemo/Contrib/fastlz`, MIT), as in the demo.
- Mesh process: every polygon of a non-null area gets flag 1, as in the plain
  `.bin`.
- The params are in the file's header: cell size and height, tile size in
  cells, agent height, radius and climb, max simplification error, max tiles
  and max obstacles (`--max-obstacles`, default 4096). Navmesh refs are
  32-bit; the tile bits fit the layer count and the build checks that every
  layer's polygons fit the rest.
- Obstacles are not eroded: the layers were eroded by the agent radius when
  baked, so an obstacle should be grown by `walkableRadius` to keep agents
  that far from it.

`tilecache-check` loads a set as a server would and builds every tile. It
prints the totals, and `-o` writes them as a plain `.bin` for `compare`.
With `--box` or `--cylinder` it also adds an obstacle and reports the walkable
area before, with it, and after it is removed.

### Obstacle footprints

`footprints` fits each physics asset's collision with up to three boxes
turned about the vertical axis, or one upright cylinder when the outline is
round. It writes them to SQLite with each LOT's asset, physics component and
collision group, so a server can make obstacles without reading HKX. Shapes are
in the HKX file's own space, in the terms `dtTileCache::addBoxObstacle` (center,
half extents, yaw) and `addObstacle` (bottom center, radius, height) take. The
schema is in `src/footprints.h`.

### Havok navmeshes (.hkt)

Early clients (0.179.12 to 0.189.15) have the game's own Havok AI navmesh beside each
zone's `.luz`.

```
navmesh_cli hkt-info <file.hkt> [--json out.json]
navmesh_cli convert <file.hkt> [--like shipped.bin] [--cell S] [--tile N] [--radius R]
                    [--height H] [--climb C] [--threads N] [--regions id,id...] -o <out.bin>
```

`convert` makes a DarkflameServer `.bin` of the same ground. Havok's polygons have up to 48
sides and no tiles, and Detour allows 6 sides and needs tiles, so the surface is rebuilt
through Recast: every face counts as walkable, and nothing is cropped or eroded unless
`--radius` is given. The walkable area stays within about 0.3% of the original (Avant
Gardens, Nimbus Station, Avant Gardens medium property). A zone that needs more tiles than a
`.bin` can hold gets larger tiles; Nimbus Station needs `--tile 128`.

The Havok meshes cover the whole terrain, also outside the play area. `--regions` converts only
those connected areas; `hkt-info` lists the largest, and in the editor you click them. `--like` takes a
shipped mesh's grid and tiles: converted that way, 0.179.12's Avant Gardens covers 90% of the
shipped 1100.bin, and has walkable ground in its tiles that the shipped mesh does not.

`hkt-info --json` writes everything in the file. See `src/havok/navmesh/README.md` in
lu-assets for the format.

## What goes into the mesh

One `.bin` per zone, shared by every agent size. It is built at a small radius
(the tiles record the radius they were baked with), so larger enemies use the
same mesh.

What goes in follows what the 1.10.64 client's physics components send
with each HKX load (`ResMgr2LoadHKX`): an add-to-navmesh flag and a carver
flag. Collision groups play no part. The navmesh is one mesh for every agent,
and the client's path requests (`RequestPathToTarget`) carry only the two
points and the agent's radius. Which agent a wall stops was the physics
engine's job at run time, not the navmesh's.

- **Which objects**: every object in the zone's LVL scenes, plus what the
  spawners make: a spawner (LOT 176) makes its `spawntemplate` at its own
  place with its own settings, and a LUZ spawner path that is active on load
  makes its LOT at each waypoint with that waypoint's settings. Left out, as
  the server never has them: LOT 1 and the zone control object
  (`SceneLoader::ReadLvlObjectData` never queues LOT 1), objects with
  `loadOnClientOnly`, and objects whose feature gating fails at 1.10.64
  (`gatingOnFeature`, `gatingOffFeature`, `gatingEvents`, and the old
  `gatingMajorReleaseID` 3 meaning "test", checked against the CDClient
  FeatureGating table as `PassesFeatureGating` does; no events run). The LVL
  node type plays no part: the client keeps it only as the object's type.
- **Geometry**: the terrain, plus each placed object with SimplePhysics
  (component 3) and an HKX shape (no `primitiveModelType`, `pcShapeType` or
  `shapeType` 0), with `create_physics` set, a physics asset that is not
  `NO_PHYSICS`, `add_to_navmesh` set, and neither `navmesh_carver` nor
  `carver_only` (`LWOSimplePhysComponent::CreatePhysics`). The HKX is the
  level's `hkx_name`, else the CDClient `physics_asset`. From the file count
  all rigid bodies of the first physics system in its `hkpPhysicsData`, with
  every shape they have; a scene mesh in it is not collision, and a file
  without physics data adds nothing. Boxes, convex hulls and cylinders count
  with their convex radius on every side; an object's scale does not enlarge
  that radius. ControllablePhysics
  and user-built models (`physicsUserGen`) add nothing. `markedAsPhantom`
  turns SimplePhysics into PhantomPhysics, and `CreateNULLPhysics` leaves
  the object with no physics (`ObjectLoader2::CreateSimplePhysicsComponent`).
- **Primitives**: objects placed with `primitiveModelType` (the level
  editor's PrimitiveModel objects, LOT 10042 solid and 14505 phantom) follow
  the same flags, with the shape the client's physics builds for them:
  type 1 a box of `primitiveModelValueX` x `Y` x `Z` standing on its
  position (raised by half its height, `PrimitiveModelType::AdjustPosition`),
  types 2 and 3 an upright cylinder of radius X and height Y, anything else
  a sphere of radius X resting on its position; all times the object's scale.
  The client's own primitive branch sends no navmesh flags with these shapes,
  but levels set them on primitives (about 400 with `add_to_navmesh`, and a
  phantom primitive carver in 2001), so they are honoured.
- **Carved out**: the area under and inside each SimplePhysics,
  PhantomPhysics (40) or RigidBodyPhantom (20) object (HKX or primitive) with `navmesh_carver=1`
  or `carver_only=1` is removed before the walkable area is eroded by the
  agent radius, so agents keep that distance from it.
- Not in the static mesh: objects that change at run time. Destroyables
  (component 7) cut the live navmesh while they stand, unless the level sets
  `SmashableDoesNotCutNavmesh` (`LWODestroyableComponent::LoadConfigData`);
  that is a run-time cut for the server to make, so they are left out of the
  bake. Moving platforms (component 25) move along their path and are left
  out too.
- Each carver is carved as the convex hull of each connected piece of its
  shape, from its bottom (less the climb height) to its top.
- **Cropping** to the play area: with `--like`, only the shipped mesh's tiles
  are built, which carries its hand cropping. Without a shipped mesh, each
  island of the mesh that runs out to the edge of the terrain with nothing
  placed on it (the land beyond the zone's boundary walls) is dropped; islands
  inside the play area stay (`--crop 0` turns this off).
- Unused terrain (heightmap cells lying flat at the map's lowest height, more
  than 500 m under the lowest placed geometry) is dropped.
- Asset paths are matched without regard to case, folders included.
- Tiles are built in parallel. A tile whose geometry spans more height than
  Recast can store (8191 cells) keeps the top of it, which drops unused flat
  terrain far below a zone.

### Compared with the shipped meshes

DarkflameServer ships 31 meshes (`resources/navmeshes.zip`). Building every
one of them with `--like` gave the following with version 1.0.0. Version 1.1.0
takes in round collision shapes and complete convex hulls, so its meshes differ
from these numbers; they were not counted again:

| Zone | Tiles (shipped / built) | Polys | Walkable m² | Footprint IoU | Build s |
|---|---|---|---|---|---|
| 1000 | 6280 / 6276 | 9515 / 15959 | 65478 / 128503 | 0.797 | 7 |
| 1001 | 6346 / 6334 | 8613 / 16624 | 61237 / 133707 | 0.791 | 7 |
| 1100 | 9134 / 9089 | 19502 / 20447 | 759810 / 886409 | 0.908 | 10 |
| 1101 | 2125 / 2121 | 7652 / 8798 | 389373 / 427876 | 0.891 | 4 |
| 1102 | 343 / 159 | 1119 / 724 | 50115 / 19137 | 0.369 | 1 |
| 1150 | 343 / 159 | 1119 / 724 | 50115 / 19137 | 0.369 | 1 |
| 1151 | 206 / 203 | 671 / 715 | 28740 / 30168 | 0.914 | 1 |
| 1152 | 1780 / 1780 | 4965 / 5092 | 378205 / 415177 | 0.938 | 3 |
| 1200 | 8829 / 8829 | 23137 / 39531 | 766428 / 2100682 | 0.817 | 18 |
| 1201 | 3831 / 3818 | 7080 / 8866 | 74591 / 104864 | 0.864 | 4 |
| 1203 | 14773 / 14434 | 18380 / 17342 | 922973 / 907984 | 0.970 | 7 |
| 1204 | 10132 / 9256 | 12432 / 14522 | 189519 / 211092 | 0.804 | 4 |
| 1250 | 1254 / 1250 | 1815 / 1875 | 66878 / 69580 | 0.958 | 1 |
| 1251 | 714 / 675 | 1136 / 1248 | 31957 / 39951 | 0.803 | 1 |
| 1260 | 13430 / 13430 | 16462 / 25943 | 1224051 / 1878269 | 0.978 | 13 |
| 1300 | 15960 / 15909 | 33531 / 33125 | 951028 / 973241 | 0.958 | 14 |
| 1350 | 1289 / 657 | 2186 / 1453 | 63561 / 28526 | 0.401 | 0 |
| 1400 | 8169 / 8167 | 17045 / 24554 | 241169 / 474642 | 0.727 | 27 |
| 1402 | 807 / 807 | 1445 / 1556 | 57683 / 60815 | 0.953 | 2 |
| 1403 | 1444 / 1444 | 4540 / 3941 | 1111337 / 1107074 | 0.994 | 7 |
| 1450 | 1326 / 378 | 2248 / 1066 | 82298 / 16223 | 0.200 | 1 |
| 1600 | 1075 / 1075 | 2201 / 2227 | 67854 / 67448 | 0.998 | 1 |
| 1601 | 2107 / 2079 | 4567 / 5016 | 81723 / 96975 | 0.817 | 3 |
| 1602 | 2601 / 2600 | 3535 / 4461 | 157052 / 172863 | 0.879 | 8 |
| 1603 | 3901 / 3893 | 5564 / 7186 | 227457 / 272175 | 0.934 | 6 |
| 1604 | 4700 / 4621 | 12553 / 12484 | 266905 / 268825 | 0.948 | 6 |
| 1700 | 1228 / 1227 | 2107 / 2100 | 64817 / 64798 | 0.996 | 2 |
| 1800 | 11235 / 11006 | 27710 / 25778 | 1038931 / 1187764 | 0.887 | 18 |
| 1900 | 10032 / 10029 | 24107 / 26052 | 811131 / 903763 | 0.979 | 22 |
| 2000 | 484 / 410 | 26536 / 28994 | 6694872 / 5578698 | 0.808 | 35 |
| 2001 | 1849 / 1801 | 2775 / 2753 | 164138 / 175764 | 0.954 | 1 |

IoU is the share of 0.5 m cells walkable in either mesh that are walkable in
both. The shipped meshes were baked by hand with differing settings and inputs,
so they are a reference, not ground truth:

- 1203, 1250, 1260, 1300, 1402, 1403, 1600, 1700, 1900 and 2001 match
  closely (IoU ≥ 0.95); most other zones are 0.8–0.95. The mean is 0.826.
- 2001 (0.95) has a phantom primitive navmesh carver (LOT 14505) that the
  shipped mesh does not carve.
- 1000 and 1001 have an invisible blocker (LOT 2212) under the ship, a slab
  850 m across with `add_to_navmesh` set. By the client's rules it is in the
  mesh, as an island nothing can reach; the shipped meshes leave it out.
- The shipped property meshes (1102/1150, 1350, 1450) include the flat unused
  terrain floor far under the zone; this tool always drops it.
- Forbidden Valley (1400) was baked without its terrain; `edits/1400.json`
  ignores it (IoU 0.73 → 0.79).
- 1102 is the same map file as 1150.
- 1601 is a LEGO Universe Partner (LUP) world; its shipped mesh looks rough.
- Until 2026-12-16 the terrain came out mirrored across each chunk's diagonal
  (lu-assets read the heightmap's rows as Z); the mean IoU was 0.757.

## Visual editor

`navmesh_editor` is a Recast-demo style editor around the same pipeline.
Press **F1** in it for the user guide (getting started, controls, colours,
object roles, every setting, saving, problems). Every control explains itself
when hovered, and Help > *What's This?* (Shift+F1) explains the one clicked.

- **Start tab**: the workflow as numbered steps that tick off as you go:
  choose the client folder, load a zone, optionally match a shipped `.bin`,
  generate, check, save. The toolbar has the same main actions, and the empty
  view says what to do next. Zones load and build in the background.
- **Colour legend** in the corner of the view (View > *Show Colour Legend*).
- **Clear**: Build > *Clear Navmesh* / *Clear Reference* / *Clear Both* (also on
  the toolbar) take them off the view while the zone stays loaded; loading
  another zone clears them too.
- **CDClient**: read from `res/cdclient.sqlite`, or from `res/cdclient.fdb` when
  that is newer or there is no SQLite copy (as in modded clients whose FDB is
  edited). The FDB is converted into `$XDG_CACHE_HOME/LU-Rebuilt/cdclient`
  (never into the client) and converted again when it changes. `navmesh_cli`
  does the same.

- **Build Settings tab**: agent, voxel, region, edge and detail settings (the
  last three under *Show advanced settings*, with *Reset to Defaults*); the tile grid
  (Build > *Match Shipped .bin* takes a shipped mesh's settings, origin and
  extent and tiles, and shows it as the reference); cropping at the zone's
  boundary; reachability pruning; threads.
  Builds run in the background.
- **Object roles**: every object is coloured by what the build does with it
  (grey/brown geometry, red carver, orange both, faint ignored). Change a role
  from the Objects tab or the right-click menu. The Objects tab lays the zone
  out as its files do (LUZ > terrain, scenes (LVL), spawner paths > objects),
  lists every placed object (also those left out, grouped by the reason), and
  shows the selected one's source, placement, physics flags, build decision
  and config. Choose a role from these: *auto* (the rules above),
  *geometry*, *carve*, *both* or *ignore*.
- **Edits files**: File > *Save Edits* writes the roles you changed and the build
  settings to JSON (see `src/zone_edits.h`); `navmesh_cli build --edits` builds
  the same mesh. `edits/` holds per-zone edits.
- **Havok Navmesh tab**: File > *Open Havok Navmesh* shows a `.hkt`, alone or over a loaded
  zone, shaded by height or coloured by region, cluster or face data, with its path graph.
  Click a face to light up its connected area and see all its values; *Hide areas under*
  leaves small loose pieces out of the view; the tab lists everything in the file. *Convert* turns all of it, or
  only the areas you click, into a navmesh to test, compare and save.
- **Reference**: File > *Load Reference MSET* draws another mesh as a magenta
  outline; Build > *Compare with Reference* logs tiles, polygons, area and
  footprint IoU (also after each build).
- **Path test**: Shift+click sets the start and Ctrl+click the end, on the mesh
  or the geometry; the editor runs Detour's `findPath`/`findStraightPath` and
  draws the path (yellow), logging its length or that the end is unreachable.

Command line: `navmesh_editor [--cdclient <sqlite>] <client root> [zone]
[--edits zone.json] [--like shipped.bin] [--build] [--screenshot out.png]
[--window-screenshot out.png] [--hkt file.hkt]`; `--help` lists them.

## Building

```bash
cmake -B build
cmake --build build -j$(nproc)
```

For local development:

```bash
cmake -B build -DFETCHCONTENT_SOURCE_DIR_LU_ASSETS=/path/to/local/lu-assets \
               -DFETCHCONTENT_SOURCE_DIR_TOOL_COMMON=/path/to/local/tool-common
```

## Acknowledgments

Format parsers built from:
- **[DarkflameServer](https://github.com/DarkflameServer/DarkflameServer)** — MSET format reference (dNavMesh.cpp), agent profile parameters
- **[lcdr/lu_formats](https://github.com/lcdr/lu_formats)** — Kaitai Struct LUZ/LVL format definitions
- **[nif.xml](https://github.com/niftools/nifxml)** — NIF geometry format definitions
- **[HKXDocs](https://github.com/SimonNitzsche/HKXDocs)** — HKX collision format documentation
- **Ghidra reverse engineering** of the original LEGO Universe client binary

Third-party libraries:
- **[Recast/Detour](https://github.com/recastnavigation/recastnavigation)** v1.6.0 — Navigation mesh generation (zlib license)
- **[FastLZ](https://github.com/ariya/FastLZ)** (from Recast's demo) — TileCache layer compression (MIT license)

## License and credit

Copyright (C) 2026 [the LU-Rebuilt contributors](https://github.com/LU-Rebuilt). Free software under the [GNU Affero General Public License, version 3](LICENSE): use it, change it and pass it on, but keep the copyright line and the license, say what you changed, and offer the source code, also to people who only use it over a network. What you make with it is yours; the license is about the program, not about your mods.

You do not have to name us anywhere else. If you would like to:

> Made with [LU Navmesh Tools](https://github.com/LU-Rebuilt/navmesh-tools) by the LU-Rebuilt contributors

The libraries in it have licenses of their own: [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES).

LEGO and LEGO Universe are trademarks of the LEGO Group. This project is not affiliated with or endorsed by the LEGO Group, NetDevil or Gazillion Entertainment. The game's own files are not covered by this license.
