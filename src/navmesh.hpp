#pragma once

#include "map.hpp"

#include <map>
#include <memory>

class dtNavMesh;
class dtNavMeshQuery;
class dtTileCache;

namespace evo {
struct NavigationProfile;

// All positions use Recast coordinates (GoldSrc x, z, -y).
struct NavLink {
    Vec3 start{}, end{};
    float radius = 10;
    unsigned char area = 1;
    std::uint32_t flags = 1;
    bool bidirectional = true;
};
struct NavVolume {
    std::vector<Vec3> vertices;
    float hmin = 0, hmax = 0;
    int area = 1;
};
struct NavHint {
    Vec3 position{};
    std::uint32_t type = 0;
};
struct NavEdits {
    std::vector<NavVolume> volumes;
    std::vector<NavHint> hints;
};

struct NavBuildSettings {
    std::uint64_t bspFingerprint = 0;
    std::vector<std::uint8_t> entities;
    std::map<std::size_t, int> surfaceMarks;
};

class Navigation {
public:
    Navigation();
    ~Navigation();
    Navigation(Navigation&&) noexcept;
    Navigation& operator=(Navigation&&) noexcept;

    void clear();
    void build(const std::vector<NavTriangle>& triangles, const NavigationProfile& profile);
    // surfaceTypes has one entry per triangle in the original BSP import order.
    void load(const std::filesystem::path& path, std::vector<int>& surfaceTypes, const NavigationProfile& profile,
              std::optional<std::size_t> minimumSurfaceCount = {},
              std::optional<NavBuildSettings>* settings = nullptr);
    void save(const std::filesystem::path& path, const std::vector<int>& surfaceTypes,
              const NavBuildSettings* settings = nullptr) const;

    int meshCount() const;
    dtNavMesh* mesh(int index) const;
    dtNavMeshQuery* query(int index) const;
    dtTileCache* cache(int index) const;
    NavEdits& edits(int index);
    const NavEdits& edits(int index) const;
    std::vector<NavLink> links(int index) const;
    void addLink(int index, const NavLink& link);
    bool removeLink(int index, const Vec3& hit);

private:
    struct State;
    std::unique_ptr<State> state;
};
}
