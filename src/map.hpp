#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace evo {
using Vec3 = std::array<float, 3>;
struct NavigationProfile;

struct Pixels {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
};

struct Vertex {
    Vec3 position;
    std::array<float, 2> uv, lightUV;
};

struct Spawn {
    Vec3 position;
    float yaw = 0;
};

// An additive amount of -1 selects the opaque pass. Scroll rate is in texture repeats per second.
inline constexpr int noEntity = -1;  // World geometry has no selectable owner.
using SurfaceBatch = std::tuple<int, int, int, float, int>;  // Texture, lightmap, additive amount, scroll rate, owner.

struct LiquidFace {
    int texture, lightmap, entity;
    std::optional<float> opacity; // func_water follows the entity's build selection.
    float rippleSpeed;
    std::vector<Vertex> vertices;
};

struct MapEntity {
    std::string type, name, targetName;
    Vec3 mins{}, maxs{};
    std::optional<Vec3> marker;
    bool included = true;
};

struct NavTriangle {
    std::array<Vec3, 3> vertices;  // Unscaled Recast coordinates.
    int surface = 61;
    int markedArea = 0; // Applied after walkability checks.
};

struct BuildTriangle {
    std::array<Vec3, 3> vertices;  // Unscaled Recast coordinates.
    // surfaceIndex is -1 for geometry outside RecastDemo's BSP surface table.
    int entity, surfaceIndex, defaultSurface;
    int markedArea = 0;
};

struct BuildGeometry {
    std::vector<BuildTriangle> triangles;
    std::vector<int> surfaceTypes;
    // Certain nonstandard entity records yield no stable legacy triangle index.
    std::optional<std::size_t> firstAmbiguousSurface;
    std::size_t portableSurfaceCount() const { return firstAmbiguousSurface.value_or(surfaceTypes.size()); }
    void setIncluded(int entity, bool included);
    std::vector<NavTriangle> selected(const std::vector<MapEntity>& entities,
                                      const NavigationProfile* profile = nullptr) const;
    std::vector<int> exportSurfaces(const std::vector<int>& previous) const;
    std::size_t applySurfaces(const std::vector<int>& saved);
};

struct Map {
    std::uint64_t bspFingerprint = 0;
    BuildGeometry build;
    std::vector<Pixels> textures;  // Index zero is the shared checkerboard.
    std::vector<Pixels> lightmaps;
    std::map<SurfaceBatch, std::vector<Vertex>> batches;
    std::vector<LiquidFace> liquids;
    std::vector<MapEntity> entities;
    std::vector<std::string> missingWads;
    std::size_t missingTextures = 0, faces = 0;
    std::optional<Spawn> spawn;
    Vec3 mins{}, maxs{};
};

std::vector<std::filesystem::path> listMaps(const std::filesystem::path& executableDir);
Map loadMap(const std::filesystem::path& file, const std::filesystem::path& wadRoot,
            const std::filesystem::path& baseWadRoot = {});
std::vector<Vec3> loadCollisionHull(const std::filesystem::path& file, int hull);
}
