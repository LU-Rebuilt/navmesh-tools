#include "tilecache_io.h"

#include <DetourNavMeshBuilder.h>
#include <fastlz.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace navmesh {

int FastLzCompressor::maxCompressedSize(const int bufferSize) {
    // FastLZ needs 5% more than the input, and at least 66 bytes.
    return static_cast<int>(bufferSize * 1.05f) + 66;
}

dtStatus FastLzCompressor::compress(const unsigned char* buffer, const int bufferSize, unsigned char* compressed,
                                    const int /*maxCompressedSize*/, int* compressedSize) {
    *compressedSize = fastlz_compress(buffer, bufferSize, compressed);
    return DT_SUCCESS;
}

dtStatus FastLzCompressor::decompress(const unsigned char* compressed, const int compressedSize,
                                      unsigned char* buffer, const int maxBufferSize, int* bufferSize) {
    *bufferSize = fastlz_decompress(compressed, compressedSize, buffer, maxBufferSize);
    return *bufferSize < 0 ? DT_FAILURE : DT_SUCCESS;
}

void FlagsMeshProcess::process(dtNavMeshCreateParams* params, unsigned char* polyAreas, unsigned short* polyFlags) {
    for (int i = 0; i < params->polyCount; ++i) polyFlags[i] = polyAreas[i] != DT_TILECACHE_NULL_AREA ? 1 : 0;
}

void write_tilecache(const dtTileCache* cache, const dtNavMeshParams& mesh_params, const std::filesystem::path& path) {
    std::ofstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot write " + path.string());
    TileCacheSetHeader header;
    std::memset(&header, 0, sizeof(header));
    header.magic = kTileCacheSetMagic;
    header.version = kTileCacheSetVersion;
    for (int i = 0; i < cache->getTileCount(); ++i) {
        const dtCompressedTile* tile = cache->getTile(i);
        if (tile && tile->header && tile->dataSize) header.numTiles++;
    }
    std::memcpy(&header.cacheParams, cache->getParams(), sizeof(dtTileCacheParams));
    std::memcpy(&header.meshParams, &mesh_params, sizeof(dtNavMeshParams));
    f.write(reinterpret_cast<const char*>(&header), sizeof(header));
    for (int i = 0; i < cache->getTileCount(); ++i) {
        const dtCompressedTile* tile = cache->getTile(i);
        if (!tile || !tile->header || !tile->dataSize) continue;
        TileCacheTileHeader th;
        th.tileRef = cache->getTileRef(tile);
        th.dataSize = tile->dataSize;
        f.write(reinterpret_cast<const char*>(&th), sizeof(th));
        f.write(reinterpret_cast<const char*>(tile->data), tile->dataSize);
    }
    if (!f) throw std::runtime_error("write failed: " + path.string());
}

LoadedTileCache::~LoadedTileCache() {
    dtFreeTileCache(cache);
    dtFreeNavMesh(mesh);
}

void load_tilecache(const std::filesystem::path& path, LoadedTileCache& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path.string());
    TileCacheSetHeader& header = out.header;
    if (!f.read(reinterpret_cast<char*>(&header), sizeof(header)) || header.magic != kTileCacheSetMagic ||
        header.version != kTileCacheSetVersion)
        throw std::runtime_error("not a TileCache set: " + path.string());
    out.mesh = dtAllocNavMesh();
    if (!out.mesh || dtStatusFailed(out.mesh->init(&header.meshParams)))
        throw std::runtime_error("navmesh init failed");
    out.cache = dtAllocTileCache();
    if (!out.cache || dtStatusFailed(out.cache->init(&header.cacheParams, &out.alloc, &out.comp, &out.proc)))
        throw std::runtime_error("tile cache init failed");
    for (int i = 0; i < header.numTiles; ++i) {
        TileCacheTileHeader th;
        if (!f.read(reinterpret_cast<char*>(&th), sizeof(th)) || th.dataSize <= 0)
            throw std::runtime_error("truncated TileCache set");
        unsigned char* data = static_cast<unsigned char*>(dtAlloc(th.dataSize, DT_ALLOC_PERM));
        if (!f.read(reinterpret_cast<char*>(data), th.dataSize)) {
            dtFree(data);
            throw std::runtime_error("truncated TileCache set");
        }
        dtCompressedTileRef ref = 0;
        if (dtStatusFailed(out.cache->addTile(data, th.dataSize, DT_COMPRESSEDTILE_FREE_DATA, &ref))) {
            dtFree(data);
            throw std::runtime_error("bad layer " + std::to_string(i));
        }
        if (dtStatusFailed(out.cache->buildNavMeshTile(ref, out.mesh)))
            throw std::runtime_error("layer " + std::to_string(i) + " did not build into the navmesh");
    }
}

} // namespace navmesh
