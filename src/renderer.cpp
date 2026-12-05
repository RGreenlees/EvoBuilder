#include "renderer.hpp"
#include <raymath.h>
#include <rlgl.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace evo {
namespace {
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
    if (texel.a < 0.5) discard;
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
    if (hullMaterial.maps) UnloadMaterial(hullMaterial);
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
    textures.reserve(map.textures.size());
    lightmaps.reserve(map.lightmaps.size());
    for (const auto& image : map.textures) textures.push_back(uploadPixels(image, false));
    for (const auto& image : map.lightmaps) lightmaps.push_back(uploadPixels(image, true));

    auto uploadMesh = [](Mesh& mesh, const std::vector<Vertex>& vertices) {
        mesh.vertexCount = int(vertices.size());
        mesh.triangleCount = mesh.vertexCount / 3;
        mesh.vertices = static_cast<float*>(MemAlloc(mesh.vertexCount * 3 * sizeof(float)));
        mesh.texcoords = static_cast<float*>(MemAlloc(mesh.vertexCount * 2 * sizeof(float)));
        mesh.texcoords2 = static_cast<float*>(MemAlloc(mesh.vertexCount * 2 * sizeof(float)));
        if (!mesh.vertices || !mesh.texcoords || !mesh.texcoords2) throw std::bad_alloc();
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            const auto& v = vertices[i];
            auto p = renderPoint(v.position);
            mesh.vertices[3*i] = p.x;
            mesh.vertices[3*i+1] = p.y;
            mesh.vertices[3*i+2] = p.z;
            std::copy(v.uv.begin(), v.uv.end(), mesh.texcoords + 2*i);
            std::copy(v.lightUV.begin(), v.lightUV.end(), mesh.texcoords2 + 2*i);
        }
        UploadMesh(&mesh, false);
        if (!mesh.vaoId) throw std::runtime_error("Could not upload map geometry to GPU.");
    };
    batches.reserve(map.batches.size());
    for (const auto& [key, vertices] : map.batches) {
        const auto& [texture, page, additiveAmount, scrollRate] = key;
        batches.push_back({{}, texture, page, additiveAmount, scrollRate});
        uploadMesh(batches.back().mesh, vertices);
    }
    liquids.reserve(map.liquids.size());
    for (const auto& liquid : map.liquids) {
        Vector3 center{};
        for (const auto& v : liquid.vertices) center = Vector3Add(center, renderPoint(v.position));
        center = Vector3Scale(center, 1.f / float(liquid.vertices.size()));
        liquids.push_back({{{}, liquid.texture, liquid.lightmap, -1, 0.f},
                           center, liquid.opacity, liquid.rippleSpeed, 0.f});
        uploadMesh(liquids.back().surface.mesh, liquid.vertices);
    }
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
        material.maps[MATERIAL_MAP_DIFFUSE].texture = textures[batch.texture];
        material.maps[MATERIAL_MAP_SPECULAR].texture = lightmaps[batch.page];
        DrawMesh(batch.mesh, material, MatrixIdentity());
    };
    for (const auto& batch : batches)
        if (batch.additiveAmount < 0) drawBatch(batch, 1.f);

    // Test against solid geometry while leaving the depth buffer available for other effects.
    BeginBlendMode(BLEND_ADDITIVE);
    rlDisableDepthMask();
    for (const auto& batch : batches)
        if (batch.additiveAmount >= 0) drawBatch(batch, batch.additiveAmount / 255.f);
    EndBlendMode();

    if (!liquids.empty()) {
        auto direction = Vector3Subtract(camera.target, camera.position);
        for (auto& liquid : liquids) liquid.depth = Vector3DotProduct(liquid.center, direction);
        std::stable_sort(liquids.begin(), liquids.end(), [](const auto& a, const auto& b) { return a.depth > b.depth; });
        // Preserve render-target alpha so the final window blit does not darken the surface.
        rlSetBlendFactorsSeparate(RL_SRC_ALPHA, RL_ONE_MINUS_SRC_ALPHA, RL_ZERO, RL_ONE,
                                  RL_FUNC_ADD, RL_FUNC_ADD);
        BeginBlendMode(BLEND_CUSTOM_SEPARATE);
        // A single liquid surface can be visible from above and below.
        rlDisableBackfaceCulling();
        for (const auto& liquid : liquids) drawBatch(liquid.surface, liquid.opacity, liquid.rippleSpeed);
        rlEnableBackfaceCulling();
        EndBlendMode();
    }
    rlEnableDepthMask();
}
}
