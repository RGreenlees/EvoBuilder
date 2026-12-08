#include "renderer.hpp"
#include "profiles.hpp"
#include <raymath.h>
#include <rlgl.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace evo {
namespace {
constexpr float excludedOpacity = 0.28f;
constexpr float markerSize = 0.25f;
constexpr Vector3 markerDimensions{markerSize, markerSize, markerSize};
constexpr Color markerColor{122, 178, 228, 255};
constexpr const char* vertexShader = R"(
#version 330
in vec3 vertexPosition;
in vec2 vertexTexCoord;
in vec2 vertexTexCoord2;
uniform mat4 mvp;
out vec2 uv;
out vec2 lightUV;
void main() {
    uv = vertexTexCoord;
    lightUV = vertexTexCoord2;
    gl_Position = mvp * vec4(vertexPosition, 1.0);
}
)";
constexpr const char* fragmentShader = R"(
#version 330
in vec2 uv;
in vec2 lightUV;
uniform sampler2D texture0;
uniform sampler2D lightmap;
uniform int baked;
uniform float brightness;
uniform float opacity;
uniform float scrollOffset;
uniform float time;
uniform float rippleSpeed;
uniform int ignoreTextureAlpha;
out vec4 color;
void main() {
    vec2 sampleUV = uv + vec2(scrollOffset, 0.0);
    float shimmer = 1.0;
    if (rippleSpeed > 0.0) {
        float phase = time * rippleSpeed;
        vec2 wave = sin(6.283185 * uv.yx + vec2(2.0, -1.6) * phase);
        vec2 crossWave = sin(12.56637 * uv.xy + vec2(-1.2, 2.3) * phase);
        sampleUV += 0.05 * wave + 0.015 * crossWave;
        shimmer += 0.10 * wave.x * wave.y;
    }
    vec4 texel = texture(texture0, sampleUV);
    if (ignoreTextureAlpha == 0 && texel.a < 0.5) discard;
    vec3 light = baked != 0 ? texture(lightmap, lightUV).rgb : vec3(1.0);
    vec3 rgb = min(texel.rgb * light * shimmer, vec3(1.0));
    if (brightness > 0.5) rgb = mix(rgb, sqrt(rgb), 2.0 * brightness - 1.0);
    else rgb *= 2.0 * brightness;
    color = vec4(rgb, opacity);
}
)";

constexpr const char* hullVertexShader = R"(
#version 330
in vec3 vertexPosition;
uniform mat4 mvp;
out vec3 position;
void main() {
    position = vertexPosition;
    gl_Position = mvp * vec4(vertexPosition, 1.0);
}
)";
constexpr const char* hullFragmentShader = R"(
#version 330
in vec3 position;
out vec4 color;
void main() {
    vec3 normal = abs(cross(dFdx(position), dFdy(position)));
    // Render-space positions are scaled by 1/64. Space the grid every 24 map units.
    vec2 grid = (64.0 / 24.0) * (normal.x >= max(normal.y, normal.z) ? position.yz :
                                normal.y >= normal.z ? position.xz : position.xy);
    vec2 gradient = max(fwidth(grid), vec2(0.00001));
    vec2 distance = abs(fract(grid + 0.5) - 0.5) / gradient;
    vec2 fade = 1.0 - smoothstep(vec2(0.15), vec2(0.45), gradient);
    vec2 stroke = (1.0 - smoothstep(vec2(0.85), vec2(1.65), distance)) * fade;
    vec2 core = (1.0 - smoothstep(vec2(0.18), vec2(0.78), distance)) * fade;
    float line = max(stroke.x, stroke.y);
    float lineGrey = mix(0.48, 0.83, max(core.x, core.y));
    float grey = mix(0.32, lineGrey, line);
    color = vec4(vec3(grey), mix(0.10, 0.66, line));
}
)";

constexpr const char* markingVertexShader = R"(
#version 330
in vec3 vertexPosition;
in vec2 vertexTexCoord;
in vec4 vertexColor;
uniform mat4 mvp;
out vec3 position;
noperspective out vec3 barycentric;
flat out vec4 tint;
void main() {
    position = vertexPosition;
    barycentric = vec3(vertexTexCoord, 1.0 - vertexTexCoord.x - vertexTexCoord.y);
    tint = vertexColor;
    gl_Position = mvp * vec4(position, 1.0);
}
)";

constexpr const char* markingFragmentShader = R"(
#version 330
in vec3 position;
noperspective in vec3 barycentric;
flat in vec4 tint;
out vec4 color;
void main() {
    // Use the surface's dominant projection. Render units are 64 GoldSrc units.
    vec3 normal = abs(normalize(cross(dFdx(position), dFdy(position))));
    vec2 grid = 2.0 * (normal.x >= max(normal.y, normal.z) ? position.yz :
                       normal.y >= normal.z ? position.xz : position.xy);
    float checker = mod(floor(grid.x) + floor(grid.y), 2.0);
    float gridFade = 1.0 - smoothstep(0.2, 0.6, max(fwidth(grid.x), fwidth(grid.y)));
    vec3 fill = vec3(0.52 + (checker - 0.5) * 0.12 * gridFade);
    fill = mix(fill, tint.rgb, 0.72 * step(0.5, tint.a));
    fill *= 0.84 + 0.15 * normal.y + 0.06 * normal.x;

    vec3 edgeDistance = barycentric / max(fwidth(barycentric), vec3(0.00001));
    float edge = min(edgeDistance.x, min(edgeDistance.y, edgeDistance.z));
    if (tint.a == 0.0) discard;
    color = vec4(mix(vec3(0.18), fill, smoothstep(0.40, 1.55, edge)), 1.0);
}
)";

Texture2D uploadPixels(const Pixels& pixels, bool lightmap) {
    Image image{const_cast<std::uint8_t*>(pixels.rgba.data()), pixels.width, pixels.height,
                1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
    auto texture = LoadTextureFromImage(image);
    if (!texture.id) throw std::runtime_error("Could not upload texture to GPU.");
    SetTextureWrap(texture, lightmap ? TEXTURE_WRAP_CLAMP : TEXTURE_WRAP_REPEAT);
    if (!lightmap) GenTextureMipmaps(&texture);
    SetTextureFilter(texture, lightmap ? TEXTURE_FILTER_BILINEAR : TEXTURE_FILTER_TRILINEAR);
    return texture;
}
}

Vector3 renderPoint(const Vec3& point) {
    return {point[0] / 64, point[2] / 64, -point[1] / 64};
}

Scene::~Scene() {
    for (auto& batch : batches) UnloadMesh(batch.mesh);
    for (auto& liquid : liquids) UnloadMesh(liquid.surface.mesh);
    UnloadMesh(hullMesh);
    UnloadMesh(markingMesh);
    if (hullMaterial.maps) UnloadMaterial(hullMaterial);
    if (markingMaterial.maps) UnloadMaterial(markingMaterial);
    for (auto t : textures) UnloadTexture(t);
    for (auto t : lightmaps) UnloadTexture(t);
    if (material.maps) {
        // Texture ownership stays with the scene; the material owns its shader and map array.
        material.maps[MATERIAL_MAP_DIFFUSE].texture = {};
        material.maps[MATERIAL_MAP_SPECULAR].texture = {};
        UnloadMaterial(material);
    }
}

void Scene::setHull(const std::vector<Vec3>& triangles) {
    UnloadMesh(hullMesh);
    hullMesh = {};
    if (triangles.empty()) return;
    if (!hullMaterial.maps) hullMaterial = LoadMaterialDefault();
    if (hullMaterial.shader.id == rlGetShaderIdDefault()) {
        if (!hullMaterial.maps) throw std::bad_alloc();
        hullMaterial.shader = LoadShaderFromMemory(hullVertexShader, hullFragmentShader);
        if (hullMaterial.shader.id == rlGetShaderIdDefault() || !IsShaderValid(hullMaterial.shader))
            throw std::runtime_error("Could not initialize the collision hull shader.");
    }
    hullMesh.vertexCount = int(triangles.size());
    hullMesh.triangleCount = hullMesh.vertexCount / 3;
    hullMesh.vertices = static_cast<float*>(MemAlloc(hullMesh.vertexCount * 3 * sizeof(float)));
    if (!hullMesh.vertices) throw std::bad_alloc();
    for (std::size_t i = 0; i < triangles.size(); ++i) {
        auto p = renderPoint(triangles[i]);
        hullMesh.vertices[3*i] = p.x;
        hullMesh.vertices[3*i+1] = p.y;
        hullMesh.vertices[3*i+2] = p.z;
    }
    UploadMesh(&hullMesh, false);
    if (!hullMesh.vaoId) throw std::runtime_error("Could not upload collision hull to GPU.");
}

void Scene::drawHull() {
    if (!hullMesh.vaoId) return;
    // Find the nearest hull surface without adding color. Farther layers would clutter the grid.
    rlColorMask(false, false, false, false);
    DrawMesh(hullMesh, hullMaterial, MatrixIdentity());
    rlColorMask(true, true, true, true);
    // Keep the viewport opaque when it is composited back onto the window.
    rlSetBlendFactorsSeparate(RL_SRC_ALPHA, RL_ONE_MINUS_SRC_ALPHA, RL_ZERO, RL_ONE,
                              RL_FUNC_ADD, RL_FUNC_ADD);
    BeginBlendMode(BLEND_CUSTOM_SEPARATE);
    rlDisableDepthMask();
    DrawMesh(hullMesh, hullMaterial, MatrixIdentity());
    rlEnableDepthMask();
    EndBlendMode();
}

void Scene::upload(const Map& map) {
    entities = map.entities;
    material = LoadMaterialDefault();
    material.shader = LoadShaderFromMemory(vertexShader, fragmentShader);
    if (material.shader.id == rlGetShaderIdDefault() || !IsShaderValid(material.shader))
        throw std::runtime_error("Could not initialize the map shader. OpenGL 3.3 is required.");
    material.shader.locs[SHADER_LOC_MAP_SPECULAR] = GetShaderLocation(material.shader, "lightmap");
    lightingLocation = GetShaderLocation(material.shader, "baked");
    brightnessLocation = GetShaderLocation(material.shader, "brightness");
    opacityLocation = GetShaderLocation(material.shader, "opacity");
    scrollLocation = GetShaderLocation(material.shader, "scrollOffset");
    timeLocation = GetShaderLocation(material.shader, "time");
    rippleLocation = GetShaderLocation(material.shader, "rippleSpeed");
    ignoreTextureAlphaLocation = GetShaderLocation(material.shader, "ignoreTextureAlpha");
    textures.reserve(map.textures.size());
    lightmaps.reserve(map.lightmaps.size());
    for (const auto& image : map.textures) textures.push_back(uploadPixels(image, false));
    for (const auto& image : map.lightmaps) lightmaps.push_back(uploadPixels(image, true));

    auto uploadMesh = [](Batch& batch, const std::vector<Vertex>& vertices) {
        auto& mesh = batch.mesh;
        mesh.vertexCount = int(vertices.size());
        mesh.triangleCount = mesh.vertexCount / 3;
        mesh.vertices = static_cast<float*>(MemAlloc(mesh.vertexCount * 3 * sizeof(float)));
        mesh.texcoords = static_cast<float*>(MemAlloc(mesh.vertexCount * 2 * sizeof(float)));
        mesh.texcoords2 = static_cast<float*>(MemAlloc(mesh.vertexCount * 2 * sizeof(float)));
        if (!mesh.vertices || !mesh.texcoords || !mesh.texcoords2) throw std::bad_alloc();
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            const auto& v = vertices[i];
            auto p = renderPoint(v.position);
            batch.center = Vector3Add(batch.center, p);
            mesh.vertices[3*i] = p.x;
            mesh.vertices[3*i+1] = p.y;
            mesh.vertices[3*i+2] = p.z;
            std::copy(v.uv.begin(), v.uv.end(), mesh.texcoords + 2*i);
            std::copy(v.lightUV.begin(), v.lightUV.end(), mesh.texcoords2 + 2*i);
        }
        batch.center = Vector3Scale(batch.center, 1.f / mesh.vertexCount);
        UploadMesh(&mesh, false);
        if (!mesh.vaoId) throw std::runtime_error("Could not upload map geometry to GPU.");
    };
    batches.reserve(map.batches.size());
    for (const auto& [key, vertices] : map.batches) {
        const auto& [texture, page, additiveAmount, scrollRate, entity] = key;
        batches.push_back({{}, texture, page, additiveAmount, entity, scrollRate});
        uploadMesh(batches.back(), vertices);
    }
    liquids.reserve(map.liquids.size());
    for (const auto& liquid : map.liquids) {
        liquids.push_back({{{}, liquid.texture, liquid.lightmap, -1, liquid.entity, 0.f},
                           liquid.opacity, liquid.rippleSpeed});
        liquids.back().surface.ignoreTextureAlpha = !liquid.opacity.has_value();
        uploadMesh(liquids.back().surface, liquid.vertices);
    }
}

float Scene::entityOpacity(int id) const {
    return includesBuildEntity(id) ? 1.f : excludedOpacity;
}

bool Scene::includesBuildEntity(int id) const {
    return id == noEntity || entities[id].included;
}

void Scene::drawMarkedSurfaces(const BuildGeometry& geometry, const NavigationProfile& profile) {
    if (geometry.triangles.empty()) return;
    if (!markingMaterial.maps) {
        markingMaterial = LoadMaterialDefault();
        if (!markingMaterial.maps) throw std::bad_alloc();
    }
    if (markingMaterial.shader.id == rlGetShaderIdDefault()) {
        markingMaterial.shader = LoadShaderFromMemory(markingVertexShader, markingFragmentShader);
        if (markingMaterial.shader.id == rlGetShaderIdDefault() || !IsShaderValid(markingMaterial.shader))
            throw std::runtime_error("Could not initialize the surface marking shader.");
    }

    const auto& triangles = geometry.triangles;
    if (triangles.size() > std::numeric_limits<int>::max() / (9 * sizeof(float)))
        throw std::runtime_error("Too many triangles to display in surface marking mode.");
    const bool rebuild = !markingMesh.vaoId || markingSource != triangles.data() ||
        static_cast<std::size_t>(markingMesh.triangleCount) != triangles.size();
    if (rebuild) {
        UnloadMesh(markingMesh);
        markingMesh = {};
        markingMesh.triangleCount = static_cast<int>(triangles.size());
        markingMesh.vertexCount = markingMesh.triangleCount * 3;
        markingMesh.vertices = static_cast<float*>(MemAlloc(markingMesh.vertexCount * 3 * sizeof(float)));
        markingMesh.texcoords = static_cast<float*>(MemAlloc(markingMesh.vertexCount * 2 * sizeof(float)));
        markingMesh.colors = static_cast<unsigned char*>(MemAlloc(markingMesh.vertexCount * 4));
        if (!markingMesh.vertices || !markingMesh.texcoords || !markingMesh.colors) throw std::bad_alloc();
        constexpr std::array<std::array<float, 2>, 3> barycentric{{{1, 0}, {0, 1}, {0, 0}}};
        for (std::size_t i = 0; i < triangles.size(); ++i) {
            for (std::size_t j = 0; j < 3; ++j) {
                const auto vertex = i * 3 + j;
                const auto& point = triangles[i].vertices[j];
                for (std::size_t axis = 0; axis < 3; ++axis)
                    markingMesh.vertices[vertex * 3 + axis] = point[axis] / 64;
                std::copy(barycentric[j].begin(), barycentric[j].end(), markingMesh.texcoords + vertex * 2);
            }
        }
    }

    // Alpha distinguishes excluded, clear, and painted triangles in one draw.
    using Tint = std::array<unsigned char, 4>;
    constexpr Tint clear{0, 0, 0, 1}, hidden{};
    std::array<Tint, 64> palette;
    palette.fill(clear);
    palette[unwalkableAreaId] = {10, 10, 10, 255};
    for (const auto& area : profile.areas)
        if (area.id > 0 && area.id < static_cast<int>(palette.size()))
            palette[area.id] = {area.color[0], area.color[1], area.color[2], 255};
    bool colorsChanged = false;
    for (std::size_t i = 0; i < triangles.size(); ++i) {
        const auto& triangle = triangles[i];
        const int area = triangle.markedArea;
        const auto& color = !includesBuildEntity(triangle.entity) ? hidden :
            area > 0 && area < static_cast<int>(palette.size()) ? palette[area] : clear;
        auto* vertices = markingMesh.colors + i * 12;
        if (rebuild || !std::equal(color.begin(), color.end(), vertices)) {
            for (int corner = 0; corner < 3; ++corner) std::copy(color.begin(), color.end(), vertices + corner * 4);
            colorsChanged = true;
        }
    }
    if (rebuild) {
        UploadMesh(&markingMesh, true);
        if (!markingMesh.vaoId) throw std::runtime_error("Could not upload triangles for surface marking.");
        markingSource = triangles.data();
    } else if (colorsChanged) {
        constexpr int colorBuffer = 3;
        UpdateMeshBuffer(markingMesh, colorBuffer, markingMesh.colors, markingMesh.vertexCount * 4, 0);
    }
    rlEnableBackfaceCulling();
    DrawMesh(markingMesh, markingMaterial, MatrixIdentity());
}

RayCollision hitFrontFace(Ray ray, Vector3 a, Vector3 b, Vector3 c) {
    const auto normal = Vector3CrossProduct(Vector3Subtract(b, a), Vector3Subtract(c, a));
    if (Vector3DotProduct(ray.direction, normal) >= 0.f) return {};
    return GetRayCollisionTriangle(ray, a, b, c);
}

std::optional<BuildSurfaceHit> Scene::pickBuildTriangle(Ray ray, const BuildGeometry& geometry) const {
    // The nav tools work in GoldSrc units and can hit included invisible brushes.
    ray.position = Vector3Scale(ray.position, 64);
    RayCollision nearest{};
    const auto point = [](Vec3 p) { return Vector3{p[0], p[1], p[2]}; };
    std::size_t triangle = 0;
    for (std::size_t i = 0; i < geometry.triangles.size(); ++i) {
        const auto& tri = geometry.triangles[i];
        if (!includesBuildEntity(tri.entity)) continue;
        const auto hit = hitFrontFace(ray, point(tri.vertices[0]), point(tri.vertices[1]), point(tri.vertices[2]));
        if (hit.hit && (!nearest.hit || hit.distance < nearest.distance)) {
            nearest = hit;
            triangle = i;
        }
    }
    if (!nearest.hit) return {};
    return BuildSurfaceHit{{nearest.point.x, nearest.point.y, nearest.point.z}, triangle};
}

std::optional<Vec3> Scene::pickBuildSurface(Ray ray, const BuildGeometry& geometry) const {
    const auto hit = pickBuildTriangle(ray, geometry);
    return hit ? std::optional<Vec3>(hit->point) : std::nullopt;
}

int Scene::pick(Ray ray) const {
    int selected = noEntity;
    float nearest = std::numeric_limits<float>::infinity();
    const auto consider = [&](RayCollision hit, int entity) {
        if (hit.hit && hit.distance >= 0 &&
            (hit.distance < nearest || (hit.distance == nearest && entity == noEntity))) {
            nearest = hit.distance;
            selected = entity;
        }
    };
    const auto testMesh = [&](const Batch& batch) {
        const auto* v = batch.mesh.vertices;
        for (int i = 0; i < batch.mesh.triangleCount; ++i, v += 9) {
            const Vector3 a{v[0], v[1], v[2]}, b{v[3], v[4], v[5]}, c{v[6], v[7], v[8]};
            consider(hitFrontFace(ray, a, b, c), batch.entity);
        }
    };
    // World hits compete for the nearest distance without returning a selectable entity.
    for (const auto& batch : batches) testMesh(batch);
    for (const auto& liquid : liquids) testMesh(liquid.surface);
    constexpr Vector3 markerHalf{markerSize / 2, markerSize / 2, markerSize / 2};
    for (int id = 0; id < int(entities.size()); ++id) {
        if (const auto& marker = entities[id].marker) {
            const auto center = renderPoint(*marker);
            consider(GetRayCollisionBox(ray, {Vector3Subtract(center, markerHalf),
                                              Vector3Add(center, markerHalf)}), id);
        }
    }
    return selected;
}

void Scene::drawSelection(int id) const {
    const auto& selected = entities[id];
    const auto a = renderPoint(selected.mins), b = renderPoint(selected.maxs);
    const auto center = Vector3Lerp(a, b, 0.5f);
    const Vector3 size{std::max(markerSize, std::abs(b.x - a.x)) + 0.05f,
                       std::max(markerSize, std::abs(b.y - a.y)) + 0.05f,
                       std::max(markerSize, std::abs(b.z - a.z)) + 0.05f};
    rlDisableDepthTest();
    DrawCubeWiresV(center, size, {108, 216, 188, 255});
    rlDrawRenderBatchActive();
    rlEnableDepthTest();
}

void Scene::draw(bool baked, float bakedBrightness, const Camera3D& camera) {
    int enabled = baked ? 1 : 0;
    const float brightness = baked ? bakedBrightness : 0.5f;
    SetShaderValue(material.shader, lightingLocation, &enabled, SHADER_UNIFORM_INT);
    SetShaderValue(material.shader, brightnessLocation, &brightness, SHADER_UNIFORM_FLOAT);
    rlEnableBackfaceCulling();
    const double time = GetTime();
    const float shaderTime = static_cast<float>(time);
    SetShaderValue(material.shader, timeLocation, &shaderTime, SHADER_UNIFORM_FLOAT);
    auto drawBatch = [&](const Batch& batch, float opacity, float rippleSpeed = 0.f) {
        const float offset = static_cast<float>(std::fmod(time * batch.scrollRate, 1.0));
        SetShaderValue(material.shader, opacityLocation, &opacity, SHADER_UNIFORM_FLOAT);
        SetShaderValue(material.shader, scrollLocation, &offset, SHADER_UNIFORM_FLOAT);
        SetShaderValue(material.shader, rippleLocation, &rippleSpeed, SHADER_UNIFORM_FLOAT);
        const int ignoreTextureAlpha = batch.ignoreTextureAlpha;
        SetShaderValue(material.shader, ignoreTextureAlphaLocation, &ignoreTextureAlpha, SHADER_UNIFORM_INT);
        material.maps[MATERIAL_MAP_DIFFUSE].texture = textures[batch.texture];
        material.maps[MATERIAL_MAP_SPECULAR].texture = lightmaps[batch.page];
        DrawMesh(batch.mesh, material, MatrixIdentity());
    };
    translucent.clear();
    const auto viewDirection = Vector3Subtract(camera.target, camera.position);
    const auto queue = [&](const Batch& batch, float opacity, float rippleSpeed, bool twoSided) {
        const auto depth = Vector3DotProduct(batch.center, viewDirection);
        translucent.push_back({&batch, opacity, rippleSpeed, depth, twoSided});
    };
    for (const auto& batch : batches) {
        if (batch.additiveAmount >= 0) continue;
        const auto opacity = entityOpacity(batch.entity);
        if (opacity == 1.f) drawBatch(batch, opacity);
        else queue(batch, opacity, 0.f, false);
    }
    for (const auto& liquid : liquids) {
        const float opacity = entityOpacity(liquid.surface.entity);
        if (!liquid.opacity && opacity == 1.f) {
            rlDisableBackfaceCulling();
            drawBatch(liquid.surface, opacity, liquid.rippleSpeed);
            rlEnableBackfaceCulling();
        } else {
            queue(liquid.surface, liquid.opacity.value_or(1.f) * opacity, liquid.rippleSpeed, true);
        }
    }
    for (const auto& entity : entities)
        if (entity.included && entity.marker)
            DrawCubeWiresV(renderPoint(*entity.marker), markerDimensions, markerColor);
    rlDrawRenderBatchActive();

    // Test against solid geometry while leaving the depth buffer available for other effects.
    BeginBlendMode(BLEND_ADDITIVE);
    rlDisableDepthMask();
    for (const auto& batch : batches)
        if (batch.additiveAmount >= 0)
            drawBatch(batch, batch.additiveAmount / 255.f * entityOpacity(batch.entity));
    EndBlendMode();

    std::stable_sort(translucent.begin(), translucent.end(), [](const auto& a, const auto& b) {
        return a.depth > b.depth;
    });
    // Preserve viewport alpha while blending ghosted entities and liquid surfaces.
    rlSetBlendFactorsSeparate(RL_SRC_ALPHA, RL_ONE_MINUS_SRC_ALPHA, RL_ZERO, RL_ONE, RL_FUNC_ADD, RL_FUNC_ADD);
    BeginBlendMode(BLEND_CUSTOM_SEPARATE);
    for (const auto& item : translucent) {
        if (item.twoSided) rlDisableBackfaceCulling();
        drawBatch(*item.surface, item.opacity, item.rippleSpeed);
        if (item.twoSided) rlEnableBackfaceCulling();
    }
    for (const auto& entity : entities)
        if (!entity.included && entity.marker)
            DrawCubeWiresV(renderPoint(*entity.marker), markerDimensions, Fade(markerColor, excludedOpacity));
    EndBlendMode();
    rlEnableDepthMask();
}
}
