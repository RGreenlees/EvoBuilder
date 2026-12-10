#include "navmesh_internal.hpp"

#include "DetourCommon.h"
#include "fastlz.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <random>
#include <stdexcept>
#include <type_traits>

namespace evo {
namespace {
using namespace navdetail;
// Layout written by goldsrcnaveditor's SaveData. All offsets are absolute.
// Only dtOffMeshConnection changes size between the two Windows ABIs.
struct ExportHeader {
    std::uint32_t magic;
    int version, meshCount, meshDataOffset, meshOffsets[8], surfaceCount, surfaceOffset;
};
struct SetHeader {
    std::uint32_t magic;
    int version, tileCount;
    dtNavMeshParams mesh;
    dtTileCacheParams cache;
    int linkCount, linkOffset, volumeCount, volumeOffset, hintCount, hintOffset;
};
struct TileHeader { std::uint32_t ref; int size; };
struct DiskVolume { std::uint32_t mesh; float points[36], hmin, hmax; int count, area; };
struct DiskHint { std::uint32_t mesh, type; float point[3]; };
// EvoBuilder editing data follows the entire legacy payload. Consumers of the
// legacy offsets and counts finish before reaching this header.
constexpr std::uint32_t buildSettingsMagic = 0x53425645; // "EVBS" on disk
constexpr std::uint32_t buildSettingsVersion = 1;
struct BuildSettingsHeader {
    std::uint32_t magic, version;
    std::uint64_t fingerprint;
    std::uint32_t entityCount, markCount;
};
struct DiskSurfaceMark { std::uint32_t triangle, area; };
struct LinkFields {
    float start[3], end[3], radius;
    std::uint16_t poly, padding;
    std::uint32_t flags;
    std::uint8_t area, side, bidirectional, reserved;
    std::uint32_t id;
    int fromX, fromY, fromLayer, toX, toY, toLayer;
    std::uint8_t pending, dirty, based, reserved2;
};
static_assert(sizeof(int) == 4 && sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
static_assert(sizeof(ExportHeader) == 56 && sizeof(SetHeader) == 124 && sizeof(TileHeader) == 8);
static_assert(sizeof(dtNavMeshParams) == 28 && sizeof(dtTileCacheParams) == 60);
static_assert(sizeof(DiskVolume) == 164 && sizeof(DiskHint) == 20 && sizeof(LinkFields) == 72);
static_assert(sizeof(BuildSettingsHeader) == 24 && sizeof(DiskSurfaceMark) == 8);
static_assert(offsetof(dtOffMeshConnection, next) == 72);
static_assert(sizeof(dtOffMeshConnection) == (sizeof(void*) == 8 ? 88 : 84));

int checkedSize(std::int64_t n) {
    require(n >= 0 && n <= std::numeric_limits<int>::max(), "Navigation file exceeds its 32-bit offset range.");
    return static_cast<int>(n);
}
struct Reader {
    std::ifstream file;
    int size;
    explicit Reader(const std::filesystem::path& path) : file(path, std::ios::binary | std::ios::ate) {
        require(file.is_open(), "Could not open navigation file.");
        size = checkedSize(static_cast<std::streamoff>(file.tellg()));
        file.seekg(0);
    }
    int position() { return checkedSize(static_cast<std::streamoff>(file.tellg())); }
    void bytes(void* dst, int count) {
        require(count >= 0 && count <= size - position(), "Truncated navigation file.");
        if (count) require(bool(file.read(static_cast<char*>(dst), count)), "Could not read navigation file.");
    }
    template<class T> T read() {
        static_assert(std::is_trivially_copyable_v<T>);
        T value{};
        bytes(&value, sizeof(value));
        return value;
    }
};

struct Writer {
    std::filesystem::path temporary;
    std::ofstream file;
    explicit Writer(const std::filesystem::path& path) {
        temporary = path;
        temporary += "." + std::to_string(std::random_device{}()) + ".tmp";
        require(!std::filesystem::exists(temporary), "Temporary navigation file already exists.");
        file.open(temporary, std::ios::binary);
        require(file.is_open(), "Could not create navigation file in the selected directory.");
    }
    ~Writer() {
        if (!temporary.empty()) {
            file.close();
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
        }
    }
    void bytes(const void* ptr, int size) {
        if (size) require(bool(file.write(static_cast<const char*>(ptr), size)), "Could not write navigation file.");
    }
    template<class T> void write(const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        bytes(&value, sizeof(value));
    }
    int position() { return checkedSize(static_cast<std::streamoff>(file.tellp())); }
    template<class T> void patch(int at, const T& value) {
        const int end = position();
        file.seekp(at);
        write(value);
        file.seekp(end);
    }
    void finish(const std::filesystem::path& path) {
        file.close();
        require(!file.fail(), "Could not finish writing navigation file.");
        std::filesystem::rename(temporary, path);
        temporary.clear();
    }
};

void writeBuildSettings(Writer& out, const NavBuildSettings& settings) {
    const auto entities = static_cast<std::uint32_t>(checkedSize(settings.entities.size()));
    const auto marks = static_cast<std::uint32_t>(checkedSize(settings.surfaceMarks.size()));
    checkedSize(out.position() + static_cast<std::int64_t>(sizeof(BuildSettingsHeader)) +
                entities + static_cast<std::int64_t>(marks) * static_cast<std::int64_t>(sizeof(DiskSurfaceMark)));
    require(std::all_of(settings.entities.begin(), settings.entities.end(), [](auto included) { return included <= 1; }),
            "Invalid entity inclusion setting.");
    out.write(BuildSettingsHeader{buildSettingsMagic, buildSettingsVersion, settings.bspFingerprint, entities, marks});
    out.bytes(settings.entities.data(), entities);
    for (const auto& [triangle, area] : settings.surfaceMarks) {
        require(triangle <= std::numeric_limits<std::uint32_t>::max() && area >= 1 && area <= unwalkableAreaId,
                "Invalid triangle area marking.");
        out.write(DiskSurfaceMark{static_cast<std::uint32_t>(triangle), static_cast<std::uint32_t>(area)});
    }
}

std::optional<NavBuildSettings> readBuildSettings(Reader& in) {
    const auto remaining = in.size - in.position();
    if (!remaining) return {};
    require(remaining >= static_cast<int>(sizeof(BuildSettingsHeader)), "Truncated navigation build settings.");
    const auto header = in.read<BuildSettingsHeader>();
    require(header.magic == buildSettingsMagic, "Unrecognized data after the navigation mesh.");
    require(header.version == buildSettingsVersion, "Unsupported navigation build settings version.");
    const auto expected = static_cast<std::uint64_t>(sizeof(BuildSettingsHeader)) + header.entityCount +
                          static_cast<std::uint64_t>(header.markCount) * sizeof(DiskSurfaceMark);
    require(expected == static_cast<std::uint64_t>(remaining), "Invalid navigation build settings length.");
    NavBuildSettings settings;
    settings.bspFingerprint = header.fingerprint;
    settings.entities.resize(header.entityCount);
    in.bytes(settings.entities.data(), header.entityCount);
    require(std::all_of(settings.entities.begin(), settings.entities.end(), [](auto included) { return included <= 1; }),
            "Invalid entity inclusion setting.");
    auto nextTriangle = std::uint64_t{0};
    for (std::uint32_t i = 0; i < header.markCount; ++i) {
        const auto mark = in.read<DiskSurfaceMark>();
        require(mark.triangle >= nextTriangle && mark.area >= 1 && mark.area <= unwalkableAreaId,
                "Invalid triangle area marking.");
        settings.surfaceMarks.emplace_hint(settings.surfaceMarks.end(), mark.triangle, mark.area);
        nextTriangle = static_cast<std::uint64_t>(mark.triangle) + 1;
    }
    return settings;
}

Vec3 point(const float* p) { return {p[0], p[1], p[2]}; }

void writeLink(Writer& out, const RuntimeMesh& runtime, const RuntimeMesh::Connection& c, int stride) {
    LinkFields fields{};
    const auto& link = c.link;
    dtVcopy(fields.start, link.start.data()); dtVcopy(fields.end, link.end.data());
    fields.radius = link.radius; fields.flags = link.flags; fields.area = link.area;
    fields.bidirectional = link.bidirectional;
    fields.fromX = fields.fromY = fields.fromLayer = fields.toX = fields.toY = fields.toLayer = -1;
    std::uint16_t salt = 1;
    if (c.ref) {
        const auto* def = runtime.cache->getOffMeshConnection(runtime.cache->decodeOffMeshIdCon(c.ref));
        fields.poly = def->poly; fields.side = def->side; fields.id = def->userId;
        fields.fromX = def->FromTileX; fields.fromY = def->FromTileY; fields.fromLayer = def->FromTileLayer;
        fields.toX = def->ToTileX; fields.toY = def->ToTileY; fields.toLayer = def->ToTileLayer;
        fields.based = def->bBased;
        salt = def->salt;
    }
    out.write(fields);
    const std::uint64_t nullPointer = 0;
    out.bytes(&nullPointer, stride == 84 ? 4 : 8);
    out.write(static_cast<int>(DT_OFFMESH_DIRTY));
    out.write(salt);
    out.write(std::uint16_t{0});
}

void checkParams(const SetHeader& set) {
    const auto& n = set.mesh;
    const auto& c = set.cache;
    require(n.maxTiles > 0 && n.maxTiles <= (1 << 14) && n.maxPolys > 0 &&
            static_cast<std::int64_t>(n.maxTiles) * n.maxPolys <= (1 << 22) &&
            c.maxTiles > 0 && c.maxTiles <= (1 << 22) && c.maxObstacles > 0 && c.maxObstacles <= 65535 &&
            c.maxOffMeshConnections > 0 && c.maxOffMeshConnections <= 65535 &&
            set.tileCount >= 0 && set.tileCount <= c.maxTiles &&
            set.linkCount >= 0 && set.linkCount <= c.maxOffMeshConnections, "Invalid navigation cache capacities.");
    require(validPoint(point(n.orig)) && validPoint(point(c.orig)) &&
            c.cs >= 0.01f && c.cs <= 8192 && c.ch >= 0.01f && c.ch <= 8192 &&
            c.width > 0 && c.width <= 255 && c.height > 0 && c.height <= 255 &&
            n.tileWidth == c.width * c.cs && n.tileHeight == c.height * c.cs &&
            c.walkableHeight > 0 && c.walkableHeight <= 8192 && c.crouchHeight > 0 &&
            c.crouchHeight <= c.walkableHeight && c.walkableRadius >= 0 && c.walkableRadius <= 8192 &&
            c.walkableClimb >= 0 && c.walkableClimb <= 8192 &&
            c.maxSimplificationError >= 0 && c.maxSimplificationError <= 8192, "Invalid navigation cache geometry.");
}

void checkLayer(const unsigned char* data, int size, const dtTileCacheParams& cp) {
    dtTileCacheLayerHeader h{};
    require(size > static_cast<int>(sizeof(h)), "Truncated compressed navigation layer.");
    std::memcpy(&h, data, sizeof(h));
    require(h.magic == DT_TILECACHE_MAGIC && h.version == DT_TILECACHE_VERSION &&
            h.tx >= 0 && h.tx < cp.maxTiles && h.ty >= 0 && h.ty < cp.maxTiles && h.tlayer >= 0 && h.tlayer < 32 &&
            h.width == cp.width && h.height == cp.height && h.minx <= h.maxx && h.maxx < h.width &&
            h.miny <= h.maxy && h.maxy < h.height && h.hmin <= h.hmax &&
            validPoint(point(h.bmin)) && validPoint(point(h.bmax)), "Invalid compressed navigation layer header.");
    const int cells = h.width * h.height;
    const int headerSize = dtAlign4(sizeof(h));
    std::vector<unsigned char> grids(cells * 3);
    require(fastlz_decompress(data + headerSize, size - headerSize, grids.data(), static_cast<int>(grids.size())) ==
            static_cast<int>(grids.size()), "Invalid compressed navigation layer data.");
    for (int y = 0, i = 0; y < h.height; ++y) {
        for (int x = 0; x < h.width; ++x, ++i) {
            const auto con = grids[cells * 2 + i];
            require(grids[cells + i] < 64 && !(x == 0 && (con & 1)) && !(y == h.height-1 && (con & 2)) &&
                    !(x == h.width-1 && (con & 4)) && !(y == 0 && (con & 8)), "Invalid navigation layer cell.");
        }
    }
}

void readTiles(Reader& in, const SetHeader& set, RuntimeMesh& runtime) {
    for (int i = 0; i < set.tileCount; ++i) {
        const auto h = in.read<TileHeader>();
        require(h.ref && h.size > 0 && h.size <= set.linkOffset - in.position() &&
                h.size <= dtAlign4(sizeof(dtTileCacheLayerHeader)) +
                          runtime.compressor.maxCompressedSize(set.cache.width * set.cache.height * 3),
                "Invalid navigation tile size.");
        auto* bytes = static_cast<unsigned char*>(dtAlloc(h.size, DT_ALLOC_PERM));
        require(bytes, "Could not allocate compressed navigation tile.");
        std::unique_ptr<unsigned char, decltype(&dtFree)> owner(bytes, dtFree);
        in.bytes(bytes, h.size);
        checkLayer(bytes, h.size, set.cache);
        runtime.insertTile(owner.release(), h.size, true);
    }
    require(in.position() == set.linkOffset, "Incorrect navigation tile section length.");
}
}

void Navigation::save(const std::filesystem::path& path, const std::vector<int>& surfaces,
                      const NavBuildSettings* settings) const {
    using namespace navdetail;
    require(meshCount() > 0, "Build or load a navigation mesh before saving.");
    for (int i = 0; i < meshCount(); ++i) {
        const auto& runtime = *state->meshes[i];
        for (std::size_t j = 0; j < runtime.connections.size(); ++j) {
            const auto& link = runtime.connections[j].link;
            const bool startOnMesh = runtime.projectLinkEndpoint(link.start, 10.0f).has_value();
            const bool endOnMesh = runtime.projectLinkEndpoint(link.end, 10.0f).has_value();
            if (!startOnMesh || !endOnMesh) {
                const auto& point = startOnMesh ? link.end : link.start;
                throw std::runtime_error("Mesh " + std::to_string(i + 1) + ", connection " +
                    std::to_string(j + 1) + (startOnMesh ? " ends" : " starts") + " off the navigation mesh at (" +
                    std::to_string(point[0]) + ", " + std::to_string(-point[2]) + ", " +
                    std::to_string(point[1]) + "). Recreate the link on the mesh before saving.");
            }
        }
    }
    Writer out(path);
    ExportHeader header{};
    header.magic = state->magic; header.version = state->version;
    header.meshCount = meshCount(); header.surfaceCount = checkedSize(surfaces.size());
    out.write(header);
    header.surfaceOffset = out.position();
    out.bytes(surfaces.data(), checkedSize(static_cast<std::int64_t>(header.surfaceCount) * sizeof(int)));
    header.meshDataOffset = out.position();
    for (int i = 0; i < meshCount(); ++i) {
        const auto& runtime = *state->meshes[i];
        const auto& tc = *runtime.cache;
        const auto& changes = edits(i);
        SetHeader set{};
        set.magic = state->magic; set.version = state->version;
        set.mesh = *runtime.mesh->getParams(); set.cache = *tc.getParams();
        header.meshOffsets[i] = out.position();
        out.write(set);
        for (int j = 0; j < tc.getTileCount(); ++j) {
            const auto* tile = tc.getTile(j);
            if (!tile->header || !tile->dataSize) continue;
            out.write(TileHeader{tc.getTileRef(tile), tile->dataSize});
            out.bytes(tile->data, tile->dataSize);
            ++set.tileCount;
        }
        set.linkOffset = out.position();
        set.linkCount = checkedSize(runtime.connections.size());
        for (const auto& c : runtime.connections) writeLink(out, runtime, c, state->linkRecordSize);
        set.volumeOffset = out.position();
        set.volumeCount = checkedSize(changes.volumes.size());
        for (const auto& volume : changes.volumes) {
            validate(volume);
            DiskVolume v{};
            v.mesh = i; v.count = static_cast<int>(volume.vertices.size()); v.area = volume.area;
            v.hmin = volume.hmin; v.hmax = volume.hmax;
            for (int k = 0; k < v.count; ++k) dtVcopy(v.points + k*3, volume.vertices[k].data());
            out.write(v);
        }
        set.hintOffset = out.position();
        set.hintCount = checkedSize(changes.hints.size());
        for (const auto& hint : changes.hints) {
            require(validPoint(hint.position), "Invalid navigation hint position.");
            DiskHint h{};
            h.mesh = i; h.type = hint.type; dtVcopy(h.point, hint.position.data());
            out.write(h);
        }
        out.patch(header.meshOffsets[i], set);
    }
    out.patch(0, header);
    if (settings) writeBuildSettings(out, *settings);
    out.finish(path);
}

void Navigation::load(const std::filesystem::path& path, std::vector<int>& surfaces, const NavigationProfile& profile,
                      std::optional<std::size_t> minimumSurfaceCount, std::optional<NavBuildSettings>* settings) {
    using namespace navdetail;
    Reader in(path);
    const auto header = in.read<ExportHeader>();
    require(header.magic == fileMagic(profile), "Navigation file magic differs from the active profile.");
    require(header.meshCount >= 1 && header.meshCount <= 8 && header.surfaceOffset == sizeof(ExportHeader),
            "This .nav does not use the RecastDemo multi-cache layout.");
    require(header.version == profile.version, "Navigation file version differs from the active profile.");
    require(header.meshCount == static_cast<int>(profile.meshes.size()),
            "Navigation mesh count differs from the active profile.");
    require(header.surfaceCount >= 0 && static_cast<size_t>(header.surfaceCount) <= surfaces.size() &&
            static_cast<size_t>(header.surfaceCount) >= minimumSurfaceCount.value_or(surfaces.size()),
            "Navigation surface count differs from this BSP.");
    require(header.surfaceOffset + static_cast<std::int64_t>(header.surfaceCount)*4 == header.meshDataOffset &&
            header.meshDataOffset <= in.size && header.meshDataOffset == header.meshOffsets[0],
            "Invalid navigation surface table offset.");
    std::vector<int> loadedSurfaces(header.surfaceCount);
    in.bytes(loadedSurfaces.data(), header.meshDataOffset - header.surfaceOffset);
    require(std::all_of(loadedSurfaces.begin(), loadedSurfaces.end(), [](int a) { return a >= 0 && a < 64; }),
            "Invalid navigation surface type.");
    auto result = std::make_unique<State>();
    result->magic = header.magic; result->version = header.version;
    int detectedStride = 0;
    for (int i = 0; i < header.meshCount; ++i) {
        require(in.position() == header.meshOffsets[i], "Invalid navigation mesh offset.");
        const auto set = in.read<SetHeader>();
        const auto end = static_cast<std::int64_t>(set.hintOffset) +
                         static_cast<std::int64_t>(set.hintCount) * static_cast<std::int64_t>(sizeof(DiskHint));
        require(set.magic == header.magic && set.version == header.version && in.position() <= set.linkOffset &&
                set.linkOffset <= set.volumeOffset && set.volumeOffset <= set.hintOffset && set.hintOffset <= end &&
                end <= in.size && set.volumeCount >= 0 && set.hintCount >= 0 &&
                set.hintOffset - set.volumeOffset == static_cast<std::int64_t>(set.volumeCount) * sizeof(DiskVolume) &&
                (i + 1 == header.meshCount || end == header.meshOffsets[i + 1]),
                "Invalid navigation mesh section offsets or counts.");
        checkParams(set);
        const auto linkBytes = set.volumeOffset - set.linkOffset;
        int stride = 84;
        if (set.linkCount > 0) {
            stride = linkBytes / set.linkCount;
            require((stride == 84 || stride == 88) && linkBytes % set.linkCount == 0 &&
                    (!detectedStride || detectedStride == stride), "Unsupported off-mesh connection layout.");
            result->linkRecordSize = detectedStride = stride;
        } else require(linkBytes == 0, "Invalid off-mesh connection section length.");
        auto runtime = std::make_unique<RuntimeMesh>(profile);
        runtime->init(set.mesh, set.cache);
        readTiles(in, set, *runtime);
        for (int j = 0; j < set.linkCount; ++j) {
            const auto fields = in.read<LinkFields>();
            unsigned char unused[16];
            in.bytes(unused, stride - sizeof(LinkFields));
            require(fields.bidirectional <= 1, "Invalid off-mesh direction.");
            runtime->addLink({point(fields.start), point(fields.end), fields.radius, fields.area,
                              fields.flags, fields.bidirectional != 0});
        }
        auto& changes = result->annotations[i];
        for (int j = 0; j < set.volumeCount; ++j) {
            const auto v = in.read<DiskVolume>();
            require(v.mesh == static_cast<std::uint32_t>(i) && v.count >= 3 && v.count <= 12,
                    "Invalid navigation volume record.");
            NavVolume volume{};
            volume.hmin = v.hmin; volume.hmax = v.hmax; volume.area = v.area;
            for (int k = 0; k < v.count; ++k) volume.vertices.push_back(point(v.points + k*3));
            validate(volume);
            changes.volumes.push_back(std::move(volume));
        }
        for (int j = 0; j < set.hintCount; ++j) {
            const auto h = in.read<DiskHint>();
            require(h.mesh == static_cast<std::uint32_t>(i) && validPoint(point(h.point)), "Invalid navigation hint record.");
            changes.hints.push_back({point(h.point), h.type});
        }
        result->meshes.push_back(std::move(runtime));
    }
    auto loadedSettings = readBuildSettings(in);
    if (settings) settings->swap(loadedSettings);
    surfaces.swap(loadedSurfaces);
    state.swap(result);
}
}
