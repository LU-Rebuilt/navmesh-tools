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
                  [--edits zone.json] -o <out.bin>
navmesh_cli compare <reference.bin> <new.bin> [--cell 0.5] [--image diff.ppm]
```

`--like` takes the cell size, tile size, grid origin and agent height,
radius and climb from a shipped `.bin`, so the new mesh uses the same tile grid.
`compare` prints both meshes' tile, polygon and area totals and how much of
their walkable footprint (on a 0.5 m XZ grid) they share; `--image` writes a
top-down picture of it (grey both, red reference only, blue new only).
`inspect` also lists the mesh's connected islands. `--prune 1` keeps only the
parts of the mesh reachable from the zone's spawn point and placed objects (the
shipped meshes are not pruned).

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
    floors.
- Each carver is carved as the convex hull of each connected piece of its
  shape, from its bottom (less the climb height) to its top.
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
| 1000 | 6280 / 6320 | 9515 / 9657 | 65478 / 67701 | 0.972 | 7 |
| 1001 | 6346 / 6136 | 8613 / 8284 | 61237 / 58974 | 0.955 | 6 |
| 1100 | 9134 / 14515 | 19502 / 26580 | 759810 / 1395072 | 0.469 | 14 |
| 1101 | 2125 / 2973 | 7652 / 10418 | 389373 / 575162 | 0.555 | 5 |
| 1102 | 343 / 182 | 1119 / 716 | 50115 / 19572 | 0.303 | 1 |
| 1150 | 343 / 182 | 1119 / 716 | 50115 / 19572 | 0.303 | 1 |
| 1151 | 206 / 254 | 671 / 877 | 28740 / 38401 | 0.636 | 1 |
| 1152 | 1780 / 2196 | 4965 / 5848 | 378205 / 499997 | 0.652 | 4 |
| 1200 | 8829 / 17792 | 23137 / 49452 | 766428 / 3342502 | 0.405 | 31 |
| 1201 | 3831 / 7115 | 7080 / 12432 | 74591 / 185889 | 0.400 | 5 |
| 1203 | 14773 / 14665 | 18380 / 17983 | 922973 / 930840 | 0.950 | 14 |
| 1204 | 10132 / 19289 | 12432 / 24833 | 189519 / 410590 | 0.355 | 8 |
| 1250 | 1254 / 1263 | 1815 / 1932 | 66878 / 69178 | 0.712 | 1 |
| 1251 | 714 / 1631 | 1136 / 2117 | 31957 / 99012 | 0.276 | 1 |
| 1260 | 13430 / 13431 | 16462 / 26452 | 1224051 / 1870251 | 0.960 | 16 |
| 1300 | 15960 / 21175 | 33531 / 37870 | 951028 / 1284215 | 0.555 | 17 |
| 1350 | 1289 / 663 | 2186 / 1343 | 63561 / 28148 | 0.310 | 0 |
| 1400 | 8169 / 38298 | 17045 / 57826 | 241169 / 1673779 | 0.144 | 47 |
| 1402 | 807 / 1133 | 1445 / 1954 | 57683 / 85473 | 0.654 | 3 |
| 1403 | 1444 / 1444 | 4540 / 3941 | 1111337 / 1107074 | 0.994 | 7 |
| 1450 | 1326 / 395 | 2248 / 1098 | 82298 / 16405 | 0.191 | 1 |
| 1600 | 1075 / 897 | 2201 / 1614 | 67854 / 51161 | 0.815 | 1 |
| 1601 | 2107 / 1963 | 4567 / 4086 | 81723 / 77188 | 0.416 | 2 |
| 1602 | 2601 / 2448 | 3535 / 4247 | 157052 / 141131 | 0.841 | 7 |
| 1603 | 3901 / 3918 | 5564 / 7290 | 227457 / 267667 | 0.848 | 6 |
| 1604 | 4700 / 4958 | 12553 / 12972 | 266905 / 283457 | 0.731 | 6 |
| 1700 | 1228 / 1170 | 2107 / 1961 | 64817 / 61349 | 0.947 | 1 |
| 1800 | 11235 / 28727 | 27710 / 51509 | 1038931 / 2985110 | 0.306 | 31 |
| 1900 | 10032 / 12529 | 24107 / 13006 | 811131 / 774338 | 0.502 | 14 |
| 2000 | 484 / 411 | 26536 / 29960 | 6694872 / 5551957 | 0.780 | 35 |
| 2001 | 1849 / 1800 | 2775 / 2705 | 164138 / 166990 | 0.927 | 1 |

IoU is the share of 0.5 m cells walkable in either mesh that are walkable in
both. The shipped meshes were baked by hand with differing settings and inputs,
so they are a reference, not ground truth:

- 1000, 1001, 1203, 1260, 1403, 1700, 2001 match closely (IoU ≥ 0.94).
- Some shipped meshes include the flat "unused terrain" plane far under the
  zone (1102/1150, 1450) and others leave it out (1000, 1001); this tool
  always drops it.
- Some leave out terrain entirely: Forbidden Valley (1400) goes from 0.14 to
  0.69 with `edits/1400.json`, which ignores its terrain.
- The large open zones (1100, 1200, 1800) were cut down to the play area by
  hand; ours also cover terrain beyond the zone's boundary walls.
- 1102 is the same map file as 1150; 1152 is a 2011 property.

## Visual editor

`navmesh_editor` is a Recast-demo style editor around the same pipeline:

- **Parameters**: agent, voxel, region, edge and detail settings; the tile grid
  (Build > *Match Shipped .bin* takes a shipped mesh's settings, origin and
  extent, and shows it as the reference); reachability pruning; threads.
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

