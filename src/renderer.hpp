#pragma once

#include "map.hpp"
#include <raylib.h>

namespace evo {
Vector3 renderPoint(const Vec3& point);

class Scene {
public:
    Scene() = default;
    ~Scene();
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;
    void upload(const Map& map);
    void draw(bool baked, float bakedBrightness, const Camera3D& camera);
    void setHull(const std::vector<Vec3>& triangles);
    void drawHull();

private:
    struct Batch { Mesh mesh; int texture, page, additiveAmount; float scrollRate; };
    struct LiquidBatch { Batch surface; Vector3 center; float opacity, rippleSpeed, depth; };
    Material material{};
    Material hullMaterial{};
    Mesh hullMesh{};
    std::vector<Texture2D> textures, lightmaps;
    std::vector<Batch> batches;
    std::vector<LiquidBatch> liquids;
    int lightingLocation = -1;
    int brightnessLocation = -1;
    int opacityLocation = -1;
    int scrollLocation = -1;
    int timeLocation = -1;
    int rippleLocation = -1;
};
}
