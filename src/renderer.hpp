#pragma once

#include "map.hpp"
#include <raylib.h>

namespace evo {
struct NavigationProfile;

struct BuildSurfaceHit {
    Vec3 point;
    std::size_t triangle;
};

Vector3 renderPoint(const Vec3& point);
RayCollision hitFrontFace(Ray ray, Vector3 a, Vector3 b, Vector3 c);

class Scene {
public:
    Scene() = default;
    ~Scene();
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;
    void upload(const Map& map);
    void draw(bool baked, float bakedBrightness, const Camera3D& camera);
    void drawMarkedSurfaces(const BuildGeometry& geometry, const NavigationProfile& profile);
    int pick(Ray ray) const;
    std::optional<BuildSurfaceHit> pickBuildTriangle(Ray ray, const BuildGeometry& geometry) const;
    std::optional<Vec3> pickBuildSurface(Ray ray, const BuildGeometry& geometry) const;
    const std::vector<MapEntity>& mapEntities() const { return entities; }
    const MapEntity& entity(int id) const { return entities[id]; }
    void setIncluded(int id, bool included) { entities[id].included = included; }
    void drawSelection(int id) const;
    void setHull(const std::vector<Vec3>& triangles);
    void drawHull();

private:
    struct Batch { Mesh mesh; int texture, page, additiveAmount, entity; float scrollRate; Vector3 center{}; bool ignoreTextureAlpha = false; };
    struct LiquidBatch { Batch surface; std::optional<float> opacity; float rippleSpeed; };
    struct TranslucentBatch { const Batch* surface; float opacity, rippleSpeed, depth; bool twoSided; };
    float entityOpacity(int id) const;
    bool includesBuildEntity(int id) const;
    Material material{};
    Material hullMaterial{};
    Material markingMaterial{};
    Mesh hullMesh{};
    Mesh markingMesh{};
    const BuildTriangle* markingSource = nullptr;
    std::vector<Texture2D> textures, lightmaps;
    std::vector<Batch> batches;
    std::vector<LiquidBatch> liquids;
    std::vector<TranslucentBatch> translucent;
    std::vector<MapEntity> entities;
    int lightingLocation = -1;
    int brightnessLocation = -1;
    int opacityLocation = -1;
    int scrollLocation = -1;
    int timeLocation = -1;
    int rippleLocation = -1;
    int ignoreTextureAlphaLocation = -1;
};
}
