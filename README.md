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
                  [--crop 0|1] [--edits zone.json] -o <out.bin>
navmesh_cli compare <reference.bin> <new.bin> [--cell 0.5] [--image diff.ppm]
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

- **Geometry**: the terrain, plus each placed object with SimplePhysics
  (component 3) and an HKX shape (no `primitiveModelType`, `pcShapeType` or
  `shapeType` 0), with `create_physics` set, a physics asset that is not
  `NO_PHYSICS`, `add_to_navmesh` set, and neither `navmesh_carver` nor
  `carver_only` (`LWOSimplePhysComponent::CreatePhysics`). The HKX is the
  level's `hkx_name`, else the CDClient `physics_asset`. ControllablePhysics,
  primitive shapes and user-built models (`physicsUserGen`) add nothing.
- **Carved out**: the area under and inside each HKX-shaped SimplePhysics,
  PhantomPhysics (40) or RigidBodyPhantom (20) object with `navmesh_carver=1`
  or `carver_only=1` is removed before the walkable area is eroded by the
  agent radius, so agents keep that distance from it.
- Not in the static mesh: destroyable objects also cut the live navmesh
  while they stand, unless the level sets `SmashableDoesNotCutNavmesh`
  (`LWODestroyableComponent::LoadConfigData`). That is a run-time cut for the
  server to make.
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
one of them with `--like` gives:

| Zone | Tiles (shipped / built) | Polys | Walkable m² | Footprint IoU | Build s |
|---|---|---|---|---|---|
| 1000 | 6280 / 6276 | 9515 / 15959 | 65478 / 128503 | 0.797 | 9 |
| 1001 | 6346 / 6334 | 8613 / 15797 | 61237 / 125559 | 0.800 | 9 |
| 1100 | 9134 / 8998 | 19502 / 20541 | 759810 / 899453 | 0.761 | 12 |
| 1101 | 2125 / 2101 | 7652 / 8817 | 389373 / 427775 | 0.765 | 5 |
| 1102 | 343 / 181 | 1119 / 715 | 50115 / 19557 | 0.303 | 1 |
| 1150 | 343 / 181 | 1119 / 715 | 50115 / 19557 | 0.303 | 1 |
| 1151 | 206 / 204 | 671 / 748 | 28740 / 30318 | 0.797 | 1 |
| 1152 | 1780 / 1771 | 4965 / 5350 | 378205 / 412188 | 0.812 | 4 |
| 1200 | 8829 / 8829 | 23137 / 38243 | 766428 / 2142887 | 0.817 | 23 |
| 1201 | 3831 / 3701 | 7080 / 8925 | 74591 / 110972 | 0.761 | 5 |
| 1203 | 14773 / 14434 | 18380 / 17342 | 922973 / 907984 | 0.970 | 10 |
| 1204 | 10132 / 9216 | 12432 / 14591 | 189519 / 216692 | 0.758 | 6 |
| 1250 | 1254 / 1193 | 1815 / 1833 | 66878 / 65150 | 0.750 | 1 |
| 1251 | 714 / 646 | 1136 / 1076 | 31957 / 39107 | 0.702 | 1 |
| 1260 | 13430 / 13430 | 16462 / 26451 | 1224051 / 1870160 | 0.960 | 19 |
| 1300 | 15960 / 15601 | 33531 / 32313 | 951028 / 963372 | 0.754 | 19 |
| 1350 | 1289 / 623 | 2186 / 1281 | 63561 / 27045 | 0.315 | 1 |
| 1400 | 8169 / 8134 | 17045 / 25017 | 241169 / 497909 | 0.681 | 34 |
| 1402 | 807 / 807 | 1445 / 1556 | 57683 / 60815 | 0.953 | 2 |
| 1403 | 1444 / 1444 | 4540 / 3941 | 1111337 / 1107074 | 0.994 | 8 |
| 1450 | 1326 / 395 | 2248 / 1096 | 82298 / 16382 | 0.191 | 2 |
| 1600 | 1075 / 1072 | 2201 / 2240 | 67854 / 67202 | 0.991 | 2 |
| 1601 | 2107 / 1887 | 4567 / 4515 | 81723 / 104698 | 0.554 | 3 |
| 1602 | 2601 / 2601 | 3535 / 4534 | 157052 / 169507 | 0.871 | 10 |
| 1603 | 3901 / 3893 | 5564 / 7240 | 227457 / 266265 | 0.853 | 8 |
| 1604 | 4700 / 4244 | 12553 / 11253 | 266905 / 266987 | 0.781 | 7 |
| 1700 | 1228 / 1227 | 2107 / 2098 | 64817 / 64922 | 0.994 | 2 |
| 1800 | 11235 / 11030 | 27710 / 26933 | 1038931 / 1192368 | 0.788 | 23 |
| 1900 | 10032 / 10030 | 24107 / 26015 | 811131 / 903173 | 0.979 | 27 |
| 2000 | 484 / 411 | 26536 / 29990 | 6694872 / 5552709 | 0.780 | 43 |
| 2001 | 1849 / 1849 | 2775 / 2791 | 164138 / 166570 | 0.955 | 1 |

IoU is the share of 0.5 m cells walkable in either mesh that are walkable in
both. The shipped meshes were baked by hand with differing settings and inputs,
so they are a reference, not ground truth:

- 1203, 1260, 1402, 1403, 1600, 1700, 1900 and 2001 match closely
  (IoU ≥ 0.95); most other zones are 0.7–0.87.
- 1000 and 1001 have an invisible blocker (LOT 2212) under the ship, a slab
  850 m across with `add_to_navmesh` set. By the client's rules it is in the
  mesh, as an island nothing can reach; the shipped meshes leave it out.
- The shipped property meshes (1102/1150, 1350, 1450) include the flat unused
  terrain floor far under the zone; this tool always drops it.
- Forbidden Valley (1400) was baked without its terrain; `edits/1400.json`
  ignores it (IoU 0.68 → 0.79).
- 1102 is the same map file as 1150.
- 1601 is a LEGO Universe Partner (LUP) world; its shipped mesh looks rough.

## Visual editor

`navmesh_editor` is a Recast-demo style editor around the same pipeline:

- **Parameters**: agent, voxel, region, edge and detail settings; the tile grid
  (Build > *Match Shipped .bin* takes a shipped mesh's settings, origin and
  extent and tiles, and shows it as the reference); cropping at the zone's
  boundary; reachability pruning; threads.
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

