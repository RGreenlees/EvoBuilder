#pragma once

#include "navmesh.hpp"
#include "profiles.hpp"
#include <DetourNavMeshQuery.h>
#include <raylib.h>
#include <optional>

namespace evo {
std::optional<Vec3> pickNavmeshSurface(Ray ray, const dtNavMesh* mesh);

enum class NavTool { None, View, Paint, Test, Links, Volumes, Hints };

class NavTools {
public:
    void select(NavTool next);
    void reset();
    void click(const Vec3& hit, bool shift, Navigation&, const NavigationProfile&, int meshIndex);
    void panel(Rectangle bounds, Font font, Navigation&, const NavigationProfile&, int& meshIndex);
    void draw3D(Navigation&, const NavigationProfile&, int meshIndex, bool showMesh = true);
    void drawLabels(Camera3D camera, Rectangle viewport, Font font, Navigation&, const NavigationProfile&, int meshIndex);
    const char* help() const;

private:
    enum class Mode { Path, Wall, Ray, Circle, Shape, Local };
    enum class Random { Start, End, Anywhere, Around };
    static constexpr int maxPolys = 256;
    NavTool tool = NavTool::None;
    Mode mode = Mode::Path;
    int crossings = DT_STRAIGHTPATH_AREA_CROSSINGS, agent = 0;
    int currentMesh = -1, connection = 0, area = 4;
    bool preferBidirectional = true, reachable = true, randomAround = false, dirty = true;
    float height = 6, descent = 1, offset = 0, scroll = 0, contentHeight = 0;
    uint32_t hintTypes = 0;
    std::vector<Vec3> points, hull, randomPoints;
    std::optional<Vec3> start, end, linkStart;
    dtNavMeshQuery* currentQuery = nullptr;
    dtQueryFilter filter;
    dtPolyRef startRef = 0, endRef = 0;
    std::array<dtPolyRef,maxPolys> polygons{}, parents{}, cornersOnPoly{};
    std::array<unsigned char,maxPolys> cornerFlags{};
    std::array<float,maxPolys*3> corners{};
    std::array<float,12> shape{};
    Vec3 hitPoint{}, normal{};
    int polyCount = 0, cornerCount = 0;
    float distance = 0;
    bool wallHit = false;
    std::string notice;

    void sync(Navigation&, const NavigationProfile&, int meshIndex);
    void query(dtNavMeshQuery&, const MeshType&);
    void random(Random, dtNavMeshQuery&, const MeshType&);
    void editVolume(const Vec3&, bool shift, Navigation&, const NavigationProfile&, int);
    void drawTest(const dtNavMesh&, const dtNavMeshQuery&, const NavigationProfile&, const MeshType&) const;
};
}
