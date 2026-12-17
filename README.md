# navmesh-tools

Navmesh builder (command line) and Qt6/OpenGL editor for LEGO Universe zones, writing DarkflameServer `.bin` files.

> **Status:** Work in progress. Builds every DarkflameServer zone from the client data; see the comparison with the shipped meshes below.

> **Note:** This project was developed with significant AI assistance (Claude by Anthropic). All code has been reviewed and validated by the project maintainer, but AI-generated code may contain subtle issues. Contributions and reviews are welcome.

Part of the [LU-Rebuilt](https://github.com/LU-Rebuilt) project.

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
navmesh_cli build --client <client root> --cdclient <CDServer.sqlite> --zone <id>
                  [--like shipped.bin] [--threads N] [--cell S] [--tile N]
                  [--radius R] [--height H] [--climb C] [--slope deg] [--prune 0|1]
                  [--crop 0|1] [--areas 0|1] [--edits zone.json] -o <out.bin>
navmesh_cli compare <reference.bin> <new.bin> [--cell 0.5] [--image diff.ppm]
navmesh_cli path <file.bin> <sx> <sy> <sz> <ex> <ey> <ez> [--as any|player|enemy|pet]
```

`--like` takes the cell size, tile size, grid origin and extent, agent height,
radius and climb, and the set of tiles from a shipped `.bin`, so the new mesh
uses the same tile grid and covers the same area.
`compare` prints both meshes' tile, polygon and area totals and how much of
their walkable footprint (on a 0.5 m XZ grid) they share; `--image` writes a
top-down picture of it (grey both, red reference only, blue new only).
`inspect` also lists the mesh's connected islands. `--prune 1` keeps only the
parts of the mesh reachable from the zone's spawn point and placed objects (the
shipped meshes are not pruned). `--areas 1` marks walker areas (below).
`path` runs a Detour path query, as a walker class with `--as`.

## What goes into the mesh

One `.bin` per zone, shared by every agent size. It is built at a small radius
(the tiles record the radius they were baked with), so larger enemies use the
same mesh.

- **Geometry**: the terrain, plus every placed object with solid collision
  (PhysicsComponent type 1 or 3, from its HKX or primitive shape, placed with
  its position, rotation and scale) whose collision group touches players or
  enemies. Phantoms (type 40), trigger shapes, camera-only volumes (group 21),
  objects with `add_to_navmesh=0`, `create_physics=0`, `no_physics`,
  `ignore_collision` or `intangible`, and `carver_only` objects (which the client
  never loads) are left out.
- **Carved out**: the area under and inside these objects is removed before
  the walkable area is eroded by the agent radius, so agents keep that distance
  from them:
  - objects with `navmesh_carver=1`, including `carver_only=1`;
  - solid objects whose collision group stops enemies but not players, as
    DarkflameServer's `dpMovementBlockers::BlockingFilter` decides it (for
    example group 18, enemy blocking volumes). The group is the
    PhysicsComponent `collisionGroup` or the object's `CollisionGroupID`
    override, tested against the client's collision table
    (`PeGameWorld::SetupCollisionFilter`, see `src/collision_filter.cpp`);
  - invisible solid collision: `misc_phys_*` and other invisible blocking
    boxes, and objects placed with `renderDisabled=1`. They are walls, not
    floors. One the level gives a `surfaceType` (a walking
    surface material, read by `LWOSimplePhysicsComponent::LoadConfigData`)
    is an invisible floor instead, such as the ice under zone 1601, and is
    walkable geometry.
  - with walker areas, also solid objects that stop pets and nothing else.
- Each carver is carved as the convex hull of each connected piece of its
  shape, from its bottom (less the climb height) to its top.
- **Walker areas** (`--areas 1`, off by default): the collision table says
  which of players (group 10), enemies (12) and pets (3, the collisionGroup
  of every CDClient object with a PetComponent) each carve stops. A carve that
  stops all three is removed as above. One that stops only some of them keeps
  its area (grown by the agent radius), and the polygons there carry the
  classes they stop:

  | Polygon flag | Meaning |
  |---|---|
  | `0x01` | walkable (every polygon) |
  | `0x02` | players stopped |
  | `0x04` | enemies stopped |
  | `0x08` | pets stopped |

  The area id is 63 less the same bits (e.g. 59 for enemies and pets stopped
  by an enemy blocking volume). Each class queries with
  `dtQueryFilter::setExcludeFlags` of its flag (`walker_filter_exclude` in
  `src/recast_builder.h`); in a `dtCrowd`, one filter per class with the
  agent's `queryFilterType`. Detour's default filter passes every polygon, so
  a server that does not set these filters must use a mesh built without
  walker areas, where every carve that stops players or enemies is removed
  and pet-only ones are left out.
  Per the client table, enemies pass invisible walls in group 1 (which stop
  only players), so with walker areas those walls stop only the player class.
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
one of them with `--like` gives:

| Zone | Tiles (shipped / built) | Polys | Walkable m² | Footprint IoU | Build s |
|---|---|---|---|---|---|
| 1000 | 6280 / 6271 | 9515 / 9607 | 65478 / 67372 | 0.978 | 5 |
| 1001 | 6346 / 6128 | 8613 / 8276 | 61237 / 58942 | 0.955 | 5 |
| 1100 | 9134 / 9011 | 19502 / 20567 | 759810 / 900380 | 0.762 | 11 |
| 1101 | 2125 / 2101 | 7652 / 8528 | 389373 / 425765 | 0.771 | 4 |
| 1102 | 343 / 181 | 1119 / 715 | 50115 / 19557 | 0.303 | 1 |
| 1150 | 343 / 181 | 1119 / 715 | 50115 / 19557 | 0.303 | 1 |
| 1151 | 206 / 204 | 671 / 748 | 28740 / 30318 | 0.797 | 1 |
| 1152 | 1780 / 1771 | 4965 / 5350 | 378205 / 412188 | 0.812 | 3 |
| 1200 | 8829 / 8829 | 23137 / 30907 | 766428 / 1708610 | 0.817 | 18 |
| 1201 | 3831 / 3701 | 7080 / 8870 | 74591 / 110226 | 0.763 | 4 |
| 1203 | 14773 / 14396 | 18380 / 17714 | 922973 / 915915 | 0.967 | 12 |
| 1204 | 10132 / 8900 | 12432 / 13591 | 189519 / 199499 | 0.726 | 5 |
| 1250 | 1254 / 1193 | 1815 / 1833 | 66878 / 65150 | 0.750 | 1 |
| 1251 | 714 / 646 | 1136 / 1076 | 31957 / 39107 | 0.702 | 1 |
| 1260 | 13430 / 13430 | 16462 / 26451 | 1224051 / 1870159 | 0.960 | 15 |
| 1300 | 15960 / 15561 | 33531 / 31511 | 951028 / 948501 | 0.752 | 15 |
| 1350 | 1289 / 623 | 2186 / 1281 | 63561 / 27045 | 0.315 | 0 |
| 1400 | 8169 / 8097 | 17045 / 24411 | 241169 / 489278 | 0.674 | 27 |
| 1402 | 807 / 807 | 1445 / 1556 | 57683 / 60815 | 0.953 | 2 |
| 1403 | 1444 / 1444 | 4540 / 3941 | 1111337 / 1107074 | 0.994 | 8 |
| 1450 | 1326 / 395 | 2248 / 1098 | 82298 / 16405 | 0.191 | 1 |
| 1600 | 1075 / 897 | 2201 / 1614 | 67854 / 51161 | 0.815 | 2 |
| 1601 | 2107 / 1814 | 4567 / 4143 | 81723 / 96948 | 0.565 | 2 |
| 1602 | 2601 / 2448 | 3535 / 4247 | 157052 / 141131 | 0.841 | 8 |
| 1603 | 3901 / 3893 | 5564 / 7235 | 227457 / 266185 | 0.852 | 7 |
| 1604 | 4700 / 4234 | 12553 / 11203 | 266905 / 266412 | 0.781 | 6 |
| 1700 | 1228 / 1167 | 2107 / 1958 | 64817 / 61342 | 0.947 | 2 |
| 1800 | 11235 / 11162 | 27710 / 27948 | 1038931 / 1225711 | 0.794 | 19 |
| 1900 | 10032 / 8337 | 24107 / 8656 | 811131 / 519919 | 0.708 | 9 |
| 2000 | 484 / 411 | 26536 / 29960 | 6694872 / 5551957 | 0.780 | 36 |
| 2001 | 1849 / 1800 | 2775 / 2705 | 164138 / 166990 | 0.927 | 1 |

IoU is the share of 0.5 m cells walkable in either mesh that are walkable in
both. The shipped meshes were baked by hand with differing settings and inputs,
so they are a reference, not ground truth:

- 1000, 1001, 1203, 1260, 1402, 1403, 1700 and 2001 match closely (IoU ≥ 0.92);
  most other zones are 0.7–0.85.
- The shipped property meshes (1102/1150, 1350, 1450) include the flat unused
  terrain floor far under the zone; this tool always drops it.
- Forbidden Valley (1400) was baked without its terrain; `edits/1400.json`
  ignores it (IoU 0.67 → 0.78).
- 1102 is the same map file as 1150.
- 1601 is a LEGO Universe Partner (LUP) world. Its shipped mesh looks rough,
  and the remaining difference is mostly at edges and ledges.

## Visual editor

`navmesh_editor` is a Recast-demo style editor around the same pipeline:

- **Parameters**: agent, voxel, region, edge and detail settings; the tile grid
  (Build > *Match Shipped .bin* takes a shipped mesh's settings, origin and
  extent and tiles, and shows it as the reference); cropping at the zone's
  boundary; reachability pruning; walker areas; threads.
  Builds run in the background.
- **Object roles**: every object is coloured by what the build does with it
  (grey/brown geometry, red carver, orange both, faint ignored). Change a role
  from the Objects tab buttons or the right-click menu: *auto* (the rules above),
  *geometry*, *carve*, *both* or *ignore*.
- **Edits files**: File > *Save Edits* writes the roles you changed and the build
  settings to JSON (see `src/zone_edits.h`); `navmesh_cli build --edits` builds
  the same mesh. `edits/` holds per-zone edits.
- **Reference**: File > *Load Reference MSET* draws another mesh as a magenta
  outline; Build > *Compare with Reference* logs tiles, polygons, area and
  footprint IoU (also after each build).
- **Path test**: Shift+click sets the start and Ctrl+click the end, on the mesh
  or the geometry; the editor runs Detour's `findPath`/`findStraightPath` and
  draws the path (yellow), logging its length or that the end is unreachable.
  *Path test as* picks the walker class whose filter it uses. With walker
  areas, polygons that stop a class are drawn yellow (players), red
  (enemies) or blue (pets), mixed where they stop several.

Command line: `navmesh_editor [--cdclient <sqlite>] <client root> [zone]
[--edits zone.json] [--like shipped.bin] [--build] [--screenshot out.png]`.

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

## License

[GNU Affero General Public License v3.0](https://www.gnu.org/licenses/agpl-3.0.html) (AGPLv3)

