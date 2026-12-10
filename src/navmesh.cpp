#include "navmesh_internal.hpp"

#include "ChunkyTriMesh.h"
#include "DetourCommon.h"
#include "DetourNavMeshBuilder.h"
#include "Recast.h"
#include "fastlz.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace evo {
namespace navdetail {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void check(dtStatus status, const char* operation) {
    if (dtStatusFailed(status)) {
        throw std::runtime_error(std::string(operation) + " (Detour status " + std::to_string(status) + ").");
    }
}
bool validPoint(const Vec3& p) {
    // GoldSrc BSP coordinates must fit the integer voxel/tile calculations.
    return std::all_of(p.begin(), p.end(), [](float x) { return std::isfinite(x) && std::abs(x) <= 16777216; });
}
void validate(const NavVolume& volume) {
    require(volume.vertices.size() >= 3 && volume.vertices.size() <= 12 &&
            std::all_of(volume.vertices.begin(), volume.vertices.end(), validPoint) &&
            std::isfinite(volume.hmin) && std::isfinite(volume.hmax) && volume.hmin <= volume.hmax &&
            volume.area >= 0 && volume.area < 64, "Invalid navigation volume.");
}
std::uint32_t fileMagic(const NavigationProfile& profile) {
    require(profile.magic.size() == 4, "Navigation magic must contain four characters.");
    std::uint32_t result = 0;
    for (unsigned char c : profile.magic) result = (result << 8) | c;
    return result;
}
int Compressor::maxCompressedSize(int size) { return std::max(66, size + (size + 19) / 20); }
dtStatus Compressor::compress(const unsigned char* src, int size, unsigned char* dst, int capacity, int* written) {
    if (capacity < maxCompressedSize(size)) return DT_FAILURE;
    *written = fastlz_compress(src, size, dst);
    return *written > 0 ? DT_SUCCESS : DT_FAILURE;
}
dtStatus Compressor::decompress(const unsigned char* src, int size, unsigned char* dst, int capacity, int* written) {
    if (size <= 0) return DT_FAILURE;
    // Detour allocates four grids. Only heights, areas and connections are serialized.
    const int expected = capacity / 4 * 3;
    *written = fastlz_decompress(src, size, dst, expected);
    return *written == expected ? DT_SUCCESS : DT_FAILURE;
}
RuntimeMesh::RuntimeMesh(const NavigationProfile& profile) {
    require(cache && mesh && query, "Could not allocate navigation mesh.");
    for (const auto& area : profile.areas) areaFlags.at(area.id) = area.flags;
}
void RuntimeMesh::init(const dtNavMeshParams& params, const dtTileCacheParams& cacheParams) {
    check(cache->init(&cacheParams, &alloc, &compressor, this), "Could not initialize tile cache");
    check(mesh->init(&params), "Could not initialize navigation mesh");
    check(query->init(mesh.get(), 65535), "Could not initialize navigation query");
}
void RuntimeMesh::process(dtNavMeshCreateParams* params, unsigned char* areas, unsigned int* flags) {
    for (int i = 0; i < params->polyCount; ++i) flags[i] = areaFlags[areas[i]];
}
void RuntimeMesh::insertTile(unsigned char* data, int size, bool buildNow) {
    dtCompressedTileRef ref = 0;
    const auto status = cache->addTile(data, size, DT_COMPRESSEDTILE_FREE_DATA, &ref);
    if (dtStatusFailed(status)) dtFree(data);
    check(status, "Could not add compressed tile");
    if (buildNow) check(cache->buildNavMeshTile(ref, mesh.get()), "Could not build navigation tile");
}
void RuntimeMesh::update() {
    bool ready = false;
    while (!ready) check(cache->update(0, mesh.get(), &ready), "Could not update navigation links");
}
std::optional<Vec3> RuntimeMesh::projectLinkEndpoint(const Vec3& point, float radius) const {
    if (!validPoint(point) || !(radius > 0) || radius > 4096) return {};
    // Match NS tile ownership and attachment, including at tile seams and stacked floors.
    const float horizontal = std::min(radius, 10.0f);
    const Vec3 ownershipExtents{horizontal, 18.0f, horizontal};
    const Vec3 attachmentExtents{horizontal, cache->getParams()->walkableClimb, horizontal};
    const dtMeshTile* tile = nullptr;
    Vec3 snapped{};
    if (!mesh->findNearestPolyInTiles(point.data(), ownershipExtents.data(), snapped.data(), &tile) ||
        !mesh->findNearestPolyInTile(tile, point.data(), attachmentExtents.data(), snapped.data())) return {};
    const float dx = point[0] - snapped[0], dz = point[2] - snapped[2];
    if (dx*dx + dz*dz > horizontal*horizontal) return {};
    return snapped;
}
void RuntimeMesh::addLink(const NavLink& link) {
    require(validPoint(link.start) && validPoint(link.end) && link.radius > 0 && link.radius <= 4096 &&
            link.area < 64, "Invalid off-mesh connection.");
    require(connections.size() < static_cast<size_t>(cache->getOffMeshCount()), "Too many off-mesh connections.");
    connections.reserve(connections.size() + 1);
    const auto* params = cache->getParams();
    // Preserve authored links even when a rebuild removes the floor under an endpoint.
    // Submitting those to the legacy tile cache would stall its request queue.
    const auto hasTile = [&](const Vec3& p) {
        Vec3 lo{p[0]-link.radius, p[1]-18, p[2]-link.radius};
        Vec3 hi{p[0]+link.radius, p[1]+18, p[2]+link.radius};
        int count = 0;
        dtCompressedTileRef tile = 0;
        require(link.radius / (params->width * params->cs) < 256, "Off-mesh radius exceeds the tile grid.");
        check(cache->queryTiles(lo.data(), hi.data(), &tile, &count, 1), "Could not locate connection endpoint");
        return count != 0;
    };
    dtOffMeshConnectionRef ref = 0;
    if (projectLinkEndpoint(link.start, link.radius) && projectLinkEndpoint(link.end, link.radius) &&
        hasTile(link.start) && hasTile(link.end)) {
        check(cache->addOffMeshConnection(link.start.data(), link.end.data(), link.radius, link.area,
                                          link.flags, link.bidirectional, &ref), "Could not add off-mesh connection");
        update();
    }
    connections.push_back({link, ref});
}
bool RuntimeMesh::removeLink(const Vec3& hit) {
    auto best = connections.end();
    float distance = std::numeric_limits<float>::infinity();
    for (auto it = connections.begin(); it != connections.end(); ++it) {
        const auto& link = it->link;
        const float d = std::min(dtVdistSqr(hit.data(), link.start.data()), dtVdistSqr(hit.data(), link.end.data()));
        if (d <= link.radius * link.radius && d < distance) { best = it; distance = d; }
    }
    if (best == connections.end()) return false;
    if (best->ref) {
        check(cache->removeOffMeshConnection(best->ref), "Could not remove off-mesh connection");
        update();
    }
    connections.erase(best);
    return true;
}
}
using namespace navdetail;
namespace {
// Tile pipeline adapted from goldsrcnaveditor's Sample_TempObstacles.
constexpr float cellSize = 2, cellHeight = 2, simplificationError = 2;
constexpr int tileSize = 48;

struct Geometry {
    std::vector<float> vertices;
    std::vector<unsigned char> markedAreas;
    bool hasPaint = false;
    rcChunkyTriMesh chunks;
    Vec3 mins{}, maxs{};
    int tilesX = 1, tilesY = 1;

    explicit Geometry(const std::vector<NavTriangle>& triangles) {
        // Regenerating with every surface excluded must clear the old mesh.
        if (triangles.empty()) return;
        require(triangles.size() <= std::numeric_limits<int>::max() / 9, "Too many navigation triangles.");
        vertices.reserve(triangles.size() * 9);
        markedAreas.reserve(triangles.size());
        std::vector<int> surfaces;
        surfaces.reserve(triangles.size());
        for (const auto& tri : triangles) {
            require(tri.surface >= 0 && tri.surface < 64, "Invalid triangle surface.");
            require(tri.markedArea >= 0 && tri.markedArea < RC_AUTOMATIC_AREA, "Invalid painted triangle area.");
            for (const auto& p : tri.vertices) {
                require(validPoint(p), "Invalid BSP navigation vertex.");
                vertices.insert(vertices.end(), p.begin(), p.end());
            }
            surfaces.push_back(tri.surface);
            markedAreas.push_back(static_cast<unsigned char>(tri.markedArea));
            hasPaint |= tri.markedArea != 0;
        }
        std::vector<int> indices(triangles.size() * 3);
        std::iota(indices.begin(), indices.end(), 0);
        rcCalcBounds(vertices.data(), static_cast<int>(indices.size()), mins.data(), maxs.data());
        int width, depth;
        rcCalcGridSize(mins.data(), maxs.data(), cellSize, &width, &depth);
        tilesX = std::max(1, (width + tileSize - 1) / tileSize);
        tilesY = std::max(1, (depth + tileSize - 1) / tileSize);
        require(static_cast<long long>(tilesX) * tilesY <= (1 << 20), "Map exceeds Detour tile cache capacity.");
        require(rcCreateChunkyTriMesh(vertices.data(), indices.data(), static_cast<int>(triangles.size()),
                                      256, &chunks, surfaces.data()), "Could not partition BSP triangles.");
    }
};

void applySurfacePaint(const rcHeightfield& solid, rcCompactHeightfield& compact) {
    // Recast packs non-null source spans in column order. Compact span indices
    // survive erosion, so a painted span can relabel survivors without restoring culled spans.
    for (int column = 0; column < solid.width * solid.height; ++column) {
        int index = compact.cells[column].index;
        for (const rcSpan* span = solid.spans[column]; span; span = span->next) {
            if (span->area == RC_NULL_AREA) continue;
            if (span->paintedArea && compact.areas[index] != RC_NULL_AREA)
                compact.areas[index] = span->paintedArea;
            ++index;
        }
    }
}

void rasterize(RuntimeMesh& runtime, const Geometry& geom, const rcConfig& cfg, const NavEdits& edits,
               int tx, int ty, std::vector<int>& chunkIds, std::vector<unsigned char>& areas,
               std::vector<unsigned char>& paint) {
    rcContext context(false);
    Vec3 lo = geom.mins, hi = geom.maxs;
    for (int axis : {0, 2}) {
        const int tile = axis == 0 ? tx : ty;
        lo[axis] = geom.mins[axis] + (tile * tileSize - cfg.borderSize) * cellSize;
        hi[axis] = geom.mins[axis] + ((tile + 1) * tileSize + cfg.borderSize) * cellSize;
    }
    float rectMin[]{lo[0],lo[2]}, rectMax[]{hi[0],hi[2]};
    const int count = rcGetChunksOverlappingRect(&geom.chunks, rectMin, rectMax, chunkIds.data(),
                                                  static_cast<int>(chunkIds.size()));
    if (!count) return;
    std::unique_ptr<rcHeightfield, decltype(&rcFreeHeightField)> solid(rcAllocHeightfield(), rcFreeHeightField);
    require(solid && rcCreateHeightfield(&context, *solid, cfg.width, cfg.height, lo.data(), hi.data(),
                                         cellSize, cellHeight), "Could not allocate raster heightfield.");
    bool tileHasPaint = false;
    for (int i = 0; i < count; ++i) {
        const auto& node = geom.chunks.nodes[chunkIds[i]];
        const int* indices = geom.chunks.tris + node.i * 3;
        const int vertexCount = static_cast<int>(geom.vertices.size() / 3);
        rcMarkWalkableTriangles(&context, cfg.walkableSlopeAngle, geom.vertices.data(), vertexCount,
                                indices, node.n, areas.data(), geom.chunks.surfTypes + node.i);
        if (geom.hasPaint) {
            for (int j = 0; j < node.n; ++j) {
                // Each source triangle has three consecutive vertices, even after chunk sorting.
                paint[j] = geom.markedAreas[indices[j * 3] / 3];
                tileHasPaint |= paint[j] != 0;
            }
        }
        require(rcRasterizeTriangles(&context, geom.vertices.data(), vertexCount, indices, areas.data(), node.n,
                                     *solid, cfg.walkableClimb, geom.hasPaint ? paint.data() : nullptr),
                "Could not rasterize BSP triangles.");
    }
    rcFilterLowHangingWalkableObstacles(&context, cfg.walkableClimb, *solid);
    rcFilterWalkableLowHeightSpans(&context, cfg.walkableHeight, cfg.crouchHeight, *solid);
    std::unique_ptr<rcCompactHeightfield, decltype(&rcFreeCompactHeightfield)> compact(
        rcAllocCompactHeightfield(), rcFreeCompactHeightfield);
    // Preserve the reference's connectivity threshold for human hulls and allow smaller agents under low ceilings.
    const int clearance = std::min(13, cfg.crouchHeight);
    require(compact && rcBuildCompactHeightfield(&context, clearance, cfg.walkableClimb, *solid, *compact),
            "Could not build compact heightfield.");
    if (!tileHasPaint) solid.reset();
    require(rcErodeWalkableArea(&context, cfg.walkableRadius, *compact), "Could not erode navigation clearance.");
    for (const auto& volume : edits.volumes) {
        float points[12 * 3];
        for (size_t i = 0; i < volume.vertices.size(); ++i) dtVcopy(points + i * 3, volume.vertices[i].data());
        rcMarkConvexPolyArea(&context, points, static_cast<int>(volume.vertices.size()), volume.hmin, volume.hmax,
                             static_cast<unsigned char>(volume.area), *compact);
    }
    if (tileHasPaint) applySurfacePaint(*solid, *compact);
    solid.reset();
    std::unique_ptr<rcHeightfieldLayerSet, decltype(&rcFreeHeightfieldLayerSet)> layers(
        rcAllocHeightfieldLayerSet(), rcFreeHeightfieldLayerSet);
    require(layers && rcBuildHeightfieldLayers(&context, *compact, cfg.borderSize, cfg.crouchHeight, *layers),
            "Could not build navigation layers.");
    require(layers->nlayers <= 32, "Tile exceeds 32 navigation layers.");
    for (int i = 0; i < layers->nlayers; ++i) {
        const auto& layer = layers->layers[i];
        dtTileCacheLayerHeader h{};
        h.magic = DT_TILECACHE_MAGIC;
        h.version = DT_TILECACHE_VERSION;
        h.tx = tx; h.ty = ty; h.tlayer = i;
        dtVcopy(h.bmin, layer.bmin); dtVcopy(h.bmax, layer.bmax);
        h.width = static_cast<unsigned char>(layer.width); h.height = static_cast<unsigned char>(layer.height);
        h.minx = static_cast<unsigned char>(layer.minx); h.maxx = static_cast<unsigned char>(layer.maxx);
        h.miny = static_cast<unsigned char>(layer.miny); h.maxy = static_cast<unsigned char>(layer.maxy);
        h.hmin = static_cast<unsigned short>(layer.hmin); h.hmax = static_cast<unsigned short>(layer.hmax);
        unsigned char* data = nullptr;
        int size = 0;
        check(dtBuildTileCacheLayer(&runtime.compressor, &h, layer.heights, layer.areas, layer.cons, &data, &size),
              "Could not compress navigation layer");
        runtime.insertTile(data, size, false);
    }
}

void buildMesh(RuntimeMesh& runtime, const Geometry& geom, const MeshType& hull, const NavEdits& edits) {
    require(hull.radius >= 0 && hull.radius <= 254 && hull.maxSlope >= 0 && hull.maxSlope <= 90 &&
            hull.crouchingHeight > 0 && hull.standingHeight >= hull.crouchingHeight && hull.standingHeight <= 8192 &&
            hull.maxStep >= 0 && hull.maxStep <= 8192, "Invalid navigation hull dimensions.");
    for (const auto& volume : edits.volumes) validate(volume);
    rcConfig cfg{};
    cfg.walkableSlopeAngle = hull.maxSlope;
    cfg.walkableHeight = static_cast<int>(std::ceil(hull.standingHeight / cellHeight));
    cfg.crouchHeight = static_cast<int>(std::ceil(hull.crouchingHeight / cellHeight));
    cfg.walkableClimb = static_cast<int>(std::floor(hull.maxStep / cellHeight));
    cfg.walkableRadius = static_cast<int>(std::ceil(hull.radius / cellSize));
    cfg.borderSize = cfg.walkableRadius + 3;
    cfg.width = cfg.height = tileSize + cfg.borderSize * 2;
    dtTileCacheParams cp{};
    dtVcopy(cp.orig, geom.mins.data());
    cp.cs = cellSize; cp.ch = cellHeight;
    cp.width = cp.height = tileSize;
    cp.walkableHeight = hull.standingHeight; cp.crouchHeight = hull.crouchingHeight;
    cp.walkableRadius = hull.radius; cp.walkableClimb = hull.maxStep;
    cp.maxSimplificationError = simplificationError;
    cp.maxTiles = geom.tilesX * geom.tilesY * 4;
    cp.maxObstacles = 128; cp.maxOffMeshConnections = 512;
    dtNavMeshParams np{};
    dtVcopy(np.orig, cp.orig);
    np.tileWidth = np.tileHeight = tileSize * cellSize;
    const int tileBits = std::min(14, static_cast<int>(dtIlog2(dtNextPow2(cp.maxTiles))));
    np.maxTiles = 1 << tileBits;
    np.maxPolys = 1 << (22 - tileBits);
    runtime.init(np, cp);
    std::vector<int> chunks(geom.chunks.nnodes);
    std::vector<unsigned char> areas(geom.chunks.maxTrisPerChunk);
    std::vector<unsigned char> paint(geom.hasPaint ? geom.chunks.maxTrisPerChunk : 0);
    for (int y = 0; y < geom.tilesY; ++y)
        for (int x = 0; x < geom.tilesX; ++x) rasterize(runtime, geom, cfg, edits, x, y, chunks, areas, paint);
    for (int y = 0; y < geom.tilesY; ++y)
        for (int x = 0; x < geom.tilesX; ++x)
            check(runtime.cache->buildNavMeshTilesAt(x, y, runtime.mesh.get()), "Could not build navigation tile");
}
}

Navigation::Navigation() : state(std::make_unique<State>()) {}
Navigation::~Navigation() = default;
Navigation::Navigation(Navigation&&) noexcept = default;
Navigation& Navigation::operator=(Navigation&&) noexcept = default;
void Navigation::clear() { state = std::make_unique<State>(); }
int Navigation::meshCount() const { return static_cast<int>(state->meshes.size()); }
dtNavMesh* Navigation::mesh(int i) const { return i >= 0 && i < meshCount() ? state->meshes[i]->mesh.get() : nullptr; }
dtNavMeshQuery* Navigation::query(int i) const { return i >= 0 && i < meshCount() ? state->meshes[i]->query.get() : nullptr; }
dtTileCache* Navigation::cache(int i) const { return i >= 0 && i < meshCount() ? state->meshes[i]->cache.get() : nullptr; }
NavEdits& Navigation::edits(int i) { return state->annotations.at(i); }
const NavEdits& Navigation::edits(int i) const { return state->annotations.at(i); }
std::vector<NavLink> Navigation::links(int i) const {
    std::vector<NavLink> result;
    if (mesh(i)) for (const auto& c : state->meshes[i]->connections) result.push_back(c.link);
    return result;
}
void Navigation::addLink(int i, const NavLink& link) {
    require(mesh(i), "Build or load this navigation mesh first.");
    auto& runtime = *state->meshes[i];
    const auto start = runtime.projectLinkEndpoint(link.start, link.radius);
    const auto end = runtime.projectLinkEndpoint(link.end, link.radius);
    require(start.has_value() && end.has_value(), "Both connection endpoints must be on the navigation mesh.");
    auto snapped = link;
    snapped.start = *start;
    snapped.end = *end;
    runtime.addLink(snapped);
}
bool Navigation::removeLink(int i, const Vec3& hit) { return mesh(i) && state->meshes[i]->removeLink(hit); }
void Navigation::build(const std::vector<NavTriangle>& triangles, const NavigationProfile& profile) {
    require(!profile.meshes.empty() && profile.meshes.size() <= 8, "Select one to eight navigation meshes.");
    const Geometry geom(triangles);
    auto result = std::make_unique<State>();
    result->annotations = state->annotations;
    result->linkRecordSize = state->linkRecordSize;
    result->magic = fileMagic(profile);
    result->version = profile.version;
    for (size_t i = 0; i < profile.meshes.size(); ++i) {
        auto runtime = std::make_unique<RuntimeMesh>(profile);
        buildMesh(*runtime, geom, profile.meshes[i], result->annotations[i]);
        for (const auto& link : links(static_cast<int>(i))) runtime->addLink(link);
        result->meshes.push_back(std::move(runtime));
    }
    state.swap(result);
}
}
