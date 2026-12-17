#pragma once
// tilecache_io.h — Detour TileCache navmeshes: the layer compressor, the
// polygon flags, and the file format, shared by the builder and the checker.
//
// The file is the layout of the Recast demo's Sample_TempObstacles saveAll /
// loadAll (recastnavigation v1.6.0), so a server can load it with that code:
//
//   TileCacheSetHeader  magic 'TSET', version 1, numTiles,
//                       dtNavMeshParams, dtTileCacheParams
//   numTiles x { TileCacheTileHeader { dtCompressedTileRef tileRef; int dataSize; }
//                dataSize bytes: one compressed dtTileCacheLayer }
//
// All little-endian, as written by an x86-64 build. Layers are compressed with
// FastLZ (RecastDemo/Contrib/fastlz, MIT), level 1.

#include <DetourNavMesh.h>
#include <DetourTileCache.h>
#include <DetourTileCacheBuilder.h>

#include <cstdint>
#include <filesystem>

namespace navmesh {

constexpr int32_t kTileCacheSetMagic = 'T' << 24 | 'S' << 16 | 'E' << 8 | 'T';
constexpr int32_t kTileCacheSetVersion = 1;

struct TileCacheSetHeader {
    int32_t magic;
    int32_t version;
    int32_t numTiles;
    dtNavMeshParams meshParams;
    dtTileCacheParams cacheParams;
};

struct TileCacheTileHeader {
    dtCompressedTileRef tileRef;
    int32_t dataSize;
};

// FastLZ, as in the Recast demo.
struct FastLzCompressor : public dtTileCacheCompressor {
    int maxCompressedSize(const int bufferSize) override;
    dtStatus compress(const unsigned char* buffer, const int bufferSize, unsigned char* compressed,
                      const int maxCompressedSize, int* compressedSize) override;
    dtStatus decompress(const unsigned char* compressed, const int compressedSize, unsigned char* buffer,
                        const int maxBufferSize, int* bufferSize) override;
};

// Every walkable polygon gets flag 1, as in the plain .bin; obstacles and
// carved areas are DT_TILECACHE_NULL_AREA and make no polygons.
struct FlagsMeshProcess : public dtTileCacheMeshProcess {
    void process(dtNavMeshCreateParams* params, unsigned char* polyAreas, unsigned short* polyFlags) override;
};

// Write every layer of `cache` with the navmesh params it builds into.
void write_tilecache(const dtTileCache* cache, const dtNavMeshParams& mesh_params, const std::filesystem::path& path);

// A loaded TileCache with its navmesh, every tile built (no obstacles yet).
struct LoadedTileCache {
    dtTileCache* cache = nullptr;
    dtNavMesh* mesh = nullptr;
    FastLzCompressor comp;
    FlagsMeshProcess proc;
    dtTileCacheAlloc alloc;
    TileCacheSetHeader header{};
    ~LoadedTileCache();
};

// Load a file written by write_tilecache and build all its navmesh tiles.
// Throws on a bad file.
void load_tilecache(const std::filesystem::path& path, LoadedTileCache& out);

} // namespace navmesh
