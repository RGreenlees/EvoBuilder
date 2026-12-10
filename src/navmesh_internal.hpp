#pragma once

#include "navmesh.hpp"
#include "profiles.hpp"

#include "DetourNavMesh.h"
#include "DetourNavMeshQuery.h"
#include "DetourTileCache.h"
#include "DetourTileCacheBuilder.h"

namespace evo {
namespace navdetail {
void require(bool condition, const char* message);
void check(dtStatus status, const char* operation);
bool validPoint(const Vec3& point);
void validate(const NavVolume& volume);
std::uint32_t fileMagic(const NavigationProfile& profile);

struct Compressor final : dtTileCacheCompressor {
    int maxCompressedSize(int size) override;
    dtStatus compress(const unsigned char* src, int size, unsigned char* dst, int capacity, int* written) override;
    dtStatus decompress(const unsigned char* src, int size, unsigned char* dst, int capacity, int* written) override;
};

struct RuntimeMesh final : dtTileCacheMeshProcess {
    explicit RuntimeMesh(const NavigationProfile& profile);
    void init(const dtNavMeshParams& params, const dtTileCacheParams& cacheParams);
    void process(dtNavMeshCreateParams* params, unsigned char* areas, unsigned int* flags) override;
    void insertTile(unsigned char* data, int size, bool buildNow);
    std::optional<Vec3> projectLinkEndpoint(const Vec3& point, float radius) const;
    void addLink(const NavLink& link);
    bool removeLink(const Vec3& hit);
    void update();

    struct Connection { NavLink link; dtOffMeshConnectionRef ref; };
    std::vector<Connection> connections;
    std::array<unsigned int, 64> areaFlags{};
    dtTileCacheAlloc alloc;
    Compressor compressor;
    std::unique_ptr<dtTileCache, decltype(&dtFreeTileCache)> cache{dtAllocTileCache(), dtFreeTileCache};
    std::unique_ptr<dtNavMesh, decltype(&dtFreeNavMesh)> mesh{dtAllocNavMesh(), dtFreeNavMesh};
    std::unique_ptr<dtNavMeshQuery, decltype(&dtFreeNavMeshQuery)> query{dtAllocNavMeshQuery(), dtFreeNavMeshQuery};
};
}
struct Navigation::State {
    std::vector<std::unique_ptr<navdetail::RuntimeMesh>> meshes;
    std::array<NavEdits, 8> annotations;
    std::uint32_t magic = 0;
    int version = 0;
    int linkRecordSize = 84; // GoldSrc's 32-bit ABI. Preserve a loaded file's ABI on re-export.
};
}
