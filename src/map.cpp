#include "map.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

namespace evo {
namespace fs = std::filesystem;
namespace {
using Bytes = std::vector<std::uint8_t>;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

// BSP30 and WAD3 use little-endian scalar fields, frequently at unaligned offsets.
struct View {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    View slice(std::size_t start, std::size_t length) const {
        require(start <= size && length <= size - start, "Invalid file offset or length.");
        return {data + start, length};
    }
    std::uint8_t byte(std::size_t p) const { return *slice(p, 1).data; }
    std::uint16_t u16(std::size_t p) const {
        auto b = slice(p, 2).data;
        return std::uint16_t(b[0] | (b[1] << 8));
    }
    std::uint32_t u32(std::size_t p) const {
        return std::uint32_t(u16(p)) | (std::uint32_t(u16(p + 2)) << 16);
    }
    std::int16_t i16(std::size_t p) const { return static_cast<std::int16_t>(u16(p)); }
    std::int32_t i32(std::size_t p) const { return static_cast<std::int32_t>(u32(p)); }
    float real(std::size_t p) const {
        auto bits = u32(p);
        float f;
        std::memcpy(&f, &bits, 4);
        require(std::isfinite(f), "Invalid BSP coordinate.");
        return f;
    }
    Vec3 xyz(std::size_t p) const { return {real(p), real(p+4), real(p+8)}; }
    std::string name(std::size_t p, std::size_t length) const {
        auto b = slice(p, length);
        return {b.data, std::find(b.data, b.data + length, 0)};
    }
    View record(std::size_t index, std::size_t stride) const {
        require(index < size / stride, "Invalid BSP record index.");
        return slice(index * stride, stride);
    }
};

Bytes readFile(const fs::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    require(bool(file), "Could not open file.");
    const auto size = file.tellg();
    require(size > 0 && size <= 512 * 1024 * 1024, "Empty or oversized file.");
    Bytes bytes(static_cast<std::size_t>(size));
    file.seekg(0);
    require(bool(file.read(reinterpret_cast<char*>(bytes.data()), size)), "Incomplete file read.");
    return bytes;
}

std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}

using Entity = std::map<std::string, std::string>;
std::vector<Entity> readEntities(View data) {
    std::string_view text(reinterpret_cast<const char*>(data.data), data.size);
    std::size_t p = 0;
    auto skip = [&] {
        for (;;) {
            while (p < text.size() && static_cast<unsigned char>(text[p]) <= ' ') ++p;
            if (text.substr(p, 2) != "//") break;
            p = text.find('\n', p);
            if (p == text.npos) p = text.size();
        }
    };
    auto token = [&] {
        skip();
        require(p < text.size() && text[p++] == '"', "Invalid BSP entity field.");
        auto end = text.find('"', p);
        require(end != text.npos, "Unterminated BSP entity field.");
        std::string value(text.substr(p, end - p));
        p = end + 1;
        return value;
    };
    std::vector<Entity> entities;
    skip();
    while (p < text.size()) {
        require(text[p++] == '{', "Invalid BSP entity block.");
        Entity entity;
        skip();
        while (p < text.size() && text[p] != '}') {
            auto key = lower(token());
            entity[key] = token();
            skip();
        }
        require(p < text.size(), "Incomplete BSP entity block.");
        ++p;
        entities.push_back(std::move(entity));
        skip();
    }
    return entities;
}

std::string field(const Entity& e, const char* name) {
    auto it = e.find(name);
    return it == e.end() ? "" : it->second;
}

std::vector<std::string> wadNames(const Entity& world) {
    std::string list = field(world, "_wad");
    if (list.empty()) list = field(world, "wad");
    std::istringstream input(list);
    std::vector<std::string> names;
    for (std::string part; std::getline(input, part, ';');) {
        part.erase(0, part.find_first_not_of(" \t\r\n"));
        part.erase(part.find_last_not_of(" \t\r\n") + 1);
        auto name = lower(part.substr(part.find_last_of("\\/:") + 1));
        if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end())
            names.push_back(std::move(name));
    }
    return names;
}

struct Wad {
    Bytes bytes;
    std::unordered_map<std::string, View> entries;
};

Wad openWad(const fs::path& path) {
    Wad wad{readFile(path), {}};
    View file{wad.bytes.data(), wad.bytes.size()};
    require(file.name(0, 4) == "WAD3", "Unsupported WAD format.");
    auto count = file.u32(4);
    auto offset = file.u32(8);
    auto dir = file.slice(offset, file.size - std::min<std::size_t>(offset, file.size));
    require(count <= dir.size / 32, "Invalid WAD directory.");
    for (std::size_t i = 0; i < count; ++i) {
        auto e = dir.record(i, 32);
        if (e.byte(12) == 0x43 && e.byte(13) == 0) {
            wad.entries.emplace(lower(e.name(16, 16)), file.slice(e.u32(0), e.u32(4)));
        }
    }
    return wad;
}

std::vector<Wad> findWads(const std::vector<std::string>& names, const fs::path& root,
                          const fs::path& baseRoot,
                          std::vector<std::string>& missing) {
    if (names.empty()) return {};
    auto scan = [&](const fs::path& dir) {
        std::map<std::string, std::vector<fs::path>> candidates;
        for (const auto& name : names) candidates[name];
        std::error_code ec;
        if (dir.empty()) return candidates;
        fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
        for (; it != end; it.increment(ec)) {
            auto found = candidates.find(lower(it->path().filename().u8string()));
            if (found != candidates.end() && it->is_regular_file(ec))
                found->second.push_back(it->path());
        }
        return candidates;
    };
    auto candidates = scan(root);
    std::error_code ec;
    auto baseCandidates = scan(fs::equivalent(root, baseRoot, ec) ? fs::path{} : baseRoot);
    std::vector<Wad> wads;
    for (const auto& name : names) {
        auto& paths = candidates[name];
        std::sort(paths.begin(), paths.end());
        auto& fallback = baseCandidates[name];
        std::sort(fallback.begin(), fallback.end());
        paths.insert(paths.end(), fallback.begin(), fallback.end());
        bool loaded = false;
        for (const auto& path : paths) {
            try {
                wads.push_back(openWad(path));
                loaded = true;
                break;
            } catch (const std::runtime_error&) { /* Try another copy, if present. */ }
        }
        if (!loaded) missing.push_back(name);
    }
    return wads;
}

Pixels checkerboard() {
    Pixels image{32, 32, Bytes(32 * 32 * 4)};
    for (int y = 0; y < 32; ++y) for (int x = 0; x < 32; ++x) {
        auto pixel = &image.rgba[(y * 32 + x) * 4];
        pixel[0] = pixel[1] = pixel[2] = ((x / 8 + y / 8) & 1) ? 151 : 91;
        pixel[3] = 255;
    }
    return image;
}

Pixels decodeMip(View mip, bool masked) {
    auto w = mip.u32(16), h = mip.u32(20);
    require(w && h && w <= 4096 && h <= 4096 && w % 8 == 0 && h % 8 == 0,
            "Invalid mip texture dimensions.");
    auto indices = mip.slice(mip.u32(24), w * h);
    auto smallest = mip.u32(36);
    mip.slice(smallest, (w / 8) * (h / 8));
    auto paletteOffset = std::size_t(smallest) + (w / 8) * (h / 8);
    auto colors = mip.u16(paletteOffset);
    require(colors > 0 && colors <= 256, "Invalid mip texture palette.");
    auto palette = mip.slice(paletteOffset + 2, colors * 3);
    Pixels image{int(w), int(h), Bytes(w * h * 4)};
    for (std::size_t i = 0; i < indices.size; ++i) {
        auto index = indices.data[i];
        require(index < colors, "Invalid palette index.");
        std::memcpy(&image.rgba[4*i], palette.data + 3*index, 3);
        image.rgba[4*i+3] = masked && index == 255 ? 0 : 255;
    }
    return image;
}

enum class Liquid { none, water, slime, lava };

struct TextureRef {
    int id = 0;
    float width = 32, height = 32;
    bool scrolls = false;
    Liquid liquid = Liquid::none;
    bool tool = false;
};

Liquid liquidTexture(std::string_view name) {
    if (name.empty() || (name.front() != '!' && name.front() != '*' && name.rfind("water", 0) != 0))
        return Liquid::none;
    if (name.find("lava") != name.npos) return Liquid::lava;
    if (name.find("slime") != name.npos || name.find("acid") != name.npos) return Liquid::slime;
    return Liquid::water;
}

std::vector<TextureRef> readTextures(View lump, const std::vector<Wad>& wads, Map& map) {
    map.textures.push_back(checkerboard());
    if (!lump.size) return {};
    auto count = lump.u32(0);
    require(count <= (lump.size - 4) / 4, "Invalid BSP texture directory.");
    std::vector<TextureRef> refs(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto offset = lump.i32(4 + i * 4);
        if (offset == -1) continue;
        require(offset >= 0 && std::size_t(offset) <= lump.size, "Invalid mip texture offset.");
        auto mip = lump.slice(offset, lump.size - offset);
        auto name = lower(mip.name(0, 16));
        auto w = mip.u32(16), h = mip.u32(20);
        if (w && h) refs[i] = {0, float(w), float(h), name.rfind("scroll", 0) == 0,
                             liquidTexture(name), name == "null" || name == "nodraw" || name == "skip" ||
                             name == "clip" || name == "origin" || name == "hint"};
        if (mip.u32(24) == 0) {
            mip = {};
            for (const auto& wad : wads) {
                auto found = wad.entries.find(name);
                if (found != wad.entries.end()) { mip = found->second; break; }
            }
        }
        if (mip.size) {
            try {
                auto pixels = decodeMip(mip, !name.empty() && name.front() == '{');
                refs[i].id = static_cast<int>(map.textures.size());
                map.textures.push_back(std::move(pixels));
            } catch (const std::runtime_error&) { /* Unusable texture gets the checkerboard. */ }
        }
    }
    return refs;
}

using Styles = std::array<float, 256>;
Styles initialStyles(const std::vector<Entity>& entities) {
    Styles styles;
    styles.fill(1.f);
    for (const auto& entity : entities) {
        auto type = field(entity, "classname");
        if ((type != "light" && type != "light_spot" && type != "light_environment") ||
            field(entity, "targetname").empty()) continue;
        int id = 0, flags = 0;
        std::istringstream(field(entity, "style")) >> id;
        if (id < 32 || id >= 255) continue;
        std::istringstream(field(entity, "spawnflags")) >> flags;
        auto pattern = field(entity, "pattern");
        char level = pattern.empty() ? 'm' : pattern.front();
        styles[id] = flags & 1 ? 0.f : std::clamp(level - 'a', 0, 25) / 12.f;
    }
    return styles;
}

// Shelf-pack the face samples. Half-texel UVs keep bilinear filtering within each face.
struct Atlas {
    static constexpr int side = 512;
    int x = 0, y = 1, rowHeight = 0;
    std::vector<Pixels>& pages;
    explicit Atlas(std::vector<Pixels>& p) : pages(p) { newPage(); }
    void newPage() {
        pages.push_back({side, side, Bytes(side * side * 4, 255)});
    }
    std::array<int, 3> put(View samples, int w, int h, int layers, const std::array<float, 4>& weights) {
        require(w <= side && h <= side, "Oversized face lightmap.");
        if (x + w > side) { x = 0; y += rowHeight; rowHeight = 0; }
        if (y + h > side) { newPage(); x = y = rowHeight = 0; }
        auto& pixels = pages.back().rgba;
        for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) {
            auto* pixel = pixels.data() + ((y + j) * side + x + i) * 4;
            for (int c = 0; c < 3; ++c) {
                float sum = 0;
                for (int layer = 0; layer < layers; ++layer)
                    sum += weights[layer] * samples.data[((layer * h + j) * w + i) * 3 + c];
                pixel[c] = static_cast<std::uint8_t>(std::min(sum + 0.5f, 255.f));
            }
        }
        std::array<int, 3> allocation{int(pages.size()) - 1, x, y};
        x += w;
        rowHeight = std::max(rowHeight, h);
        return allocation;
    }
};

float project(const Vec3& point, View info, int axis) {
    auto base = axis * 16;
    double dot = 0;
    for (int i = 0; i < 3; ++i) dot += double(point[i]) * info.real(base + 4*i);
    float v = static_cast<float>(dot + info.real(base + 12));
    require(std::abs(v) < 1e9f, "Invalid texture coordinates.");
    return v;
}

struct Geometry {
    const std::array<View, 15>& lumps;
    const std::vector<TextureRef>& textures;
    Map& map;
    Atlas atlas;
    Styles styles;
    std::set<int> missing;

    void face(View f, Vec3 origin, int additiveAmount, float conveyorSpeed,
              Liquid brushLiquid, int brushOpacity) {
        auto info = lumps[6].record(f.u16(10), 40);
        int texture = info.i32(32);
        TextureRef ref;
        if (texture >= 0 && std::size_t(texture) < textures.size()) ref = textures[texture];
        if (brushLiquid != Liquid::none && ref.tool) return;
        auto liquid = ref.liquid != Liquid::none ? ref.liquid : brushLiquid;
        if (liquid != Liquid::none && brushOpacity == 0) return;
        if (!ref.id) missing.insert(texture);
        const int blend = ref.id ? additiveAmount : -1;
        if (!ref.id || blend >= 0) liquid = Liquid::none;
        const float scrollRate = ref.id && ref.scrolls ? -conveyorSpeed / ref.width : 0.f;
        int count = f.u16(8);
        require(count >= 3, "BSP face has too few edges.");
        std::vector<Vertex> polygon;
        std::array<float, 2> mins{1e9f, 1e9f}, maxs{-1e9f, -1e9f};
        for (int i = 0; i < count; ++i) {
            auto index = lumps[13].record(std::size_t(f.u32(4)) + i, 4).i32(0);
            auto edge = lumps[12].record(index < 0 ? -std::int64_t(index) : index, 4);
            auto point = lumps[3].record(edge.u16(index < 0 ? 2 : 0), 12).xyz(0);
            Vertex v{};
            for (int a = 0; a < 2; ++a) {
                float coord = project(point, info, a);
                v.uv[a] = coord / (a ? ref.height : ref.width);
                v.lightUV[a] = coord / 16.f;
                mins[a] = std::min(mins[a], v.lightUV[a]);
                maxs[a] = std::max(maxs[a], v.lightUV[a]);
            }
            for (int a = 0; a < 3; ++a) v.position[a] = point[a] + origin[a];
            polygon.push_back(v);
        }
        int layers = 0;
        std::array<float, 4> weights{};
        while (layers < 4 && f.byte(12 + layers) != 255) {
            weights[layers] = styles[f.byte(12 + layers)];
            ++layers;
        }
        int page = 0;
        if (blend < 0 && f.i32(16) >= 0 && layers && lumps[8].size && !(info.i32(36) & 1)) {
            for (float& v : mins) v = std::floor(v);
            int w = int(std::ceil(maxs[0]) - mins[0]) + 1;
            int h = int(std::ceil(maxs[1]) - mins[1]) + 1;
            require(w > 0 && h > 0 && w <= Atlas::side && h <= Atlas::side, "Invalid lightmap extent.");
            auto slot = atlas.put(lumps[8].slice(f.u32(16), w * h * 3 * layers), w, h, layers, weights);
            page = slot[0];
            for (auto& v : polygon) for (int a = 0; a < 2; ++a)
                v.lightUV[a] = (v.lightUV[a] - mins[a] + slot[a+1] + 0.5f) / Atlas::side;
        } else {
            for (auto& v : polygon) v.lightUV = {0.5f / Atlas::side, 0.5f / Atlas::side};
        }
        // OpenGL expects counterclockwise faces. The BSP plane and side identify the visible side.
        const auto normal = lumps[1].record(f.u16(0), 20).xyz(0);
        const auto& base = polygon.front().position;
        double facing = 0;
        for (int j = 1; j + 1 < count; ++j) {
            const auto& a = polygon[j].position;
            const auto& b = polygon[j+1].position;
            const double ax = double(a[0]) - base[0], ay = double(a[1]) - base[1], az = double(a[2]) - base[2];
            const double bx = double(b[0]) - base[0], by = double(b[1]) - base[1], bz = double(b[2]) - base[2];
            facing += normal[0] * (ay*bz - az*by) + normal[1] * (az*bx - ax*bz) +
                      normal[2] * (ax*by - ay*bx);
        }
        if (f.u16(2) ? facing > 0 : facing < 0)
            std::reverse(polygon.begin() + 1, polygon.end());

        auto& batch = [&]() -> std::vector<Vertex>& {
            if (liquid == Liquid::none) return map.batches[{ref.id, page, blend, scrollRate}];
            float opacity = liquid == Liquid::lava ? 0.88f : liquid == Liquid::slime ? 0.72f : 0.55f;
            if (brushOpacity >= 0) opacity = brushOpacity / 255.f;
            float speed = liquid == Liquid::water ? 1.f : 0.65f;
            map.liquids.push_back({ref.id, page, opacity, speed, {}});
            return map.liquids.back().vertices;
        }();
        for (int j = 1; j + 1 < count; ++j)
            batch.insert(batch.end(), {polygon[0], polygon[j], polygon[j+1]});
        ++map.faces;
    }

    void model(std::size_t index, Vec3 origin, int additiveAmount = -1, float conveyorSpeed = 0.f,
               Liquid brushLiquid = Liquid::none, int brushOpacity = -1) {
        auto m = lumps[14].record(index, 64);
        std::size_t first = m.u32(56), count = m.u32(60), total = lumps[7].size / 20;
        require(first <= total && count <= total - first, "Invalid brush model face range.");
        for (std::size_t i = 0; i < count; ++i)
            face(lumps[7].record(first + i, 20), origin, additiveAmount, conveyorSpeed, brushLiquid, brushOpacity);
    }
};

Vec3 parseOrigin(const Entity& entity) {
    Vec3 point{};
    std::istringstream input(field(entity, "origin"));
    input >> point[0] >> point[1] >> point[2];
    return point;
}

bool isTriggerVolume(const std::string& type) {
    return type.rfind("trigger_", 0) == 0 || type == "func_ladder" || type == "func_buyzone" ||
           type == "func_bomb_target" || type == "func_hostage_rescue" ||
           type == "func_escapezone" || type == "func_vip_safetyzone";
}

std::array<View, 15> bspLumps(const Bytes& bytes) {
    View file{bytes.data(), bytes.size()};
    require(file.i32(0) == 30, "Expected a GoldSrc BSP version 30 map.");
    std::array<View, 15> lumps;
    for (int i = 0; i < 15; ++i) lumps[i] = file.slice(file.u32(4 + 8*i), file.u32(8 + 8*i));
    // Blue Shift interchanges the entity and plane lumps.
    auto looksLikeEntities = [](View v) {
        auto i = std::find_if(v.data, v.data + v.size, [](auto c) { return c > ' '; });
        return i != v.data + v.size && *i == '{';
    };
    if (!looksLikeEntities(lumps[0]) && looksLikeEntities(lumps[1])) std::swap(lumps[0], lumps[1]);
    return lumps;
}

using Point = std::array<double, 3>;
using Polygon = std::vector<Point>;

Point add(Point a, Point b, double scale = 1) {
    return {a[0] + b[0]*scale, a[1] + b[1]*scale, a[2] + b[2]*scale};
}
double dot(Point a, Point b) {
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}
Point cross(Point a, Point b) {
    return {a[1]*b[2] - a[2]*b[1], a[2]*b[0] - a[0]*b[2], a[0]*b[1] - a[1]*b[0]};
}

struct ClipPlane {
    Point normal;
    double dist;
    double distance(Point p) const { return dot(normal, p) - dist; }
    ClipPlane reversed() const { return {add({}, normal, -1), -dist}; }
};
struct ClipNode { std::size_t plane; std::array<int, 2> children; };

constexpr double hullEpsilon = 0.001;
constexpr int solidContents = -2;

Polygon clip(const Polygon& polygon, const ClipPlane& plane) {
    if (polygon.empty()) return {};
    Polygon result;
    auto prev = polygon.back();
    double before = plane.distance(prev);
    for (auto p : polygon) {
        double after = plane.distance(p);
        if (std::abs(before) > hullEpsilon && std::abs(after) > hullEpsilon &&
            (before < 0) != (after < 0))
            result.push_back(add(prev, add(p, prev, -1), before / (before - after)));
        if (after >= -hullEpsilon) result.push_back(p);
        prev = p;
        before = after;
    }
    return result;
}

struct HullBuilder {
    const std::vector<ClipPlane>& planes;
    const std::vector<ClipNode>& nodes;
    std::vector<Vec3>& triangles;
    std::vector<ClipPlane> cell;
    Point center{};
    double radius = 0;
    Vec3 origin{};
    std::size_t visits = 0;

    void checkDepth(int depth) {
        require(depth < 512 && ++visits <= 8000000, "Collision hull tree is too complex or cyclic.");
    }

    void emit(const Polygon& polygon, bool frontSolid) {
        auto vertex = [&](Point p) {
            return Vec3{float(p[0] + origin[0]), float(p[1] + origin[1]), float(p[2] + origin[2])};
        };
        for (std::size_t i = 1; i + 1 < polygon.size(); ++i) {
            auto area = cross(add(polygon[i], polygon[0], -1), add(polygon[i+1], polygon[0], -1));
            if (dot(area, area) <= hullEpsilon * hullEpsilon) continue;
            require(triangles.size() < 6000000, "Collision hull mesh is too large.");
            triangles.insert(triangles.end(), {vertex(polygon[0]), vertex(polygon[i + frontSolid]),
                                                vertex(polygon[i + !frontSolid])});
        }
    }

    // Subdivide the separator using each child's tree. Draw only solid/non-solid interfaces.
    void boundary(const Polygon& polygon, int front, int back, Point normal, int depth) {
        if (polygon.size() < 3 || front == back) return;
        checkDepth(depth);
        if (front < 0 && back < 0) {
            if ((front == solidContents) != (back == solidContents))
                emit(polygon, front == solidContents);
            return;
        }
        const bool splitFront = front >= 0;
        const auto& node = nodes[splitFront ? front : back];
        const auto& plane = planes[node.plane];
        bool positive = false, negative = false;
        for (auto p : polygon) {
            const double d = plane.distance(p);
            positive |= d > hullEpsilon;
            negative |= d < -hullEpsilon;
        }
        auto visit = [&](const Polygon& part, int side) {
            boundary(part, splitFront ? node.children[side] : front,
                     splitFront ? back : node.children[side], normal, depth + 1);
        };
        if (positive && negative) {
            visit(clip(polygon, plane), 0);
            visit(clip(polygon, plane.reversed()), 1);
        } else if (positive || negative) visit(polygon, negative ? 1 : 0);
        else visit(polygon, (dot(plane.normal, normal) >= 0) == splitFront ? 0 : 1);
    }

    void walk(int index, int depth) {
        if (index < 0) return;
        checkDepth(depth);
        const auto& node = nodes[index];
        const auto& plane = planes[node.plane];
        for (const auto& constraint : cell) {
            const double align = dot(plane.normal, constraint.normal);
            if (std::abs(std::abs(align) - 1) < 1e-10 &&
                std::abs(plane.dist - constraint.dist * (align < 0 ? -1 : 1)) < hullEpsilon) {
                walk(node.children[align < 0 ? 1 : 0], depth + 1);
                return;
            }
        }
        if (std::abs(plane.distance(center)) <= radius) {
            const Point axis = std::abs(plane.normal[2]) > 0.9 ? Point{0,1,0} : Point{0,0,1};
            auto u = cross(axis, plane.normal);
            auto v = cross(plane.normal, u);
            const double extent = radius / std::sqrt(dot(u, u));
            auto middle = add(center, plane.normal, -plane.distance(center));
            Polygon section{add(add(middle,u,-extent),v,-extent), add(add(middle,u,extent),v,-extent),
                            add(add(middle,u,extent),v,extent), add(add(middle,u,-extent),v,extent)};
            for (const auto& constraint : cell) {
                section = clip(section, constraint);
                if (section.size() < 3) break;
            }
            boundary(section, node.children[0], node.children[1], plane.normal, 0);
        }
        cell.push_back(plane);
        walk(node.children[0], depth + 1);
        cell.back() = plane.reversed();
        walk(node.children[1], depth + 1);
        cell.pop_back();
    }

    void model(View model, Vec3 position, int hull) {
        const int root = model.i32(36 + 4*hull);
        if (root < 0 || nodes.empty()) return;
        require(std::size_t(root) < nodes.size(), "Invalid collision hull root.");
        origin = position;
        auto mins = model.xyz(0), maxs = model.xyz(12);
        // Bound otherwise unbounded planes outside the compiled model. Do not draw the bounding box.
        constexpr double margin = 256;
        for (int i = 0; i < 3; ++i) {
            Point axis{};
            axis[i] = 1;
            cell.push_back({axis, mins[i] - margin});
            axis[i] = -1;
            cell.push_back({axis, -maxs[i] - margin});
            center[i] = (double(mins[i]) + maxs[i]) / 2;
        }
        auto corner = Point{maxs[0]+margin, maxs[1]+margin, maxs[2]+margin};
        auto diagonal = add(corner, center, -1);
        radius = std::sqrt(dot(diagonal, diagonal));
        walk(root, 0);
        cell.clear();
    }
};
}

std::vector<fs::path> listMaps(const fs::path& dir) {
    std::vector<fs::path> paths;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; it != end; it.increment(ec))
        if (lower(it->path().extension().u8string()) == ".bsp" && it->is_regular_file(ec))
            paths.push_back(it->path());
    std::sort(paths.begin(), paths.end(), [](const auto& a, const auto& b) {
        return lower(a.filename().u8string()) < lower(b.filename().u8string());
    });
    return paths;
}

Map loadMap(const fs::path& path, const fs::path& wadRoot, const fs::path& baseWadRoot) {
    auto bytes = readFile(path);
    auto lumps = bspLumps(bytes);
    auto entities = readEntities(lumps[0]);
    Map map;
    auto world = std::find_if(entities.begin(), entities.end(), [](const Entity& e) {
        return field(e, "classname") == "worldspawn";
    });
    auto names = world == entities.end() ? std::vector<std::string>{} : wadNames(*world);
    std::vector<TextureRef> refs;
    {
        auto wads = findWads(names, wadRoot, baseWadRoot, map.missingWads);
        refs = readTextures(lumps[2], wads, map);
    }
    auto model = lumps[14].record(0, 64);
    map.mins = model.xyz(0);
    map.maxs = model.xyz(12);
    Geometry geometry{lumps, refs, map, Atlas(map.lightmaps), initialStyles(entities), {}};
    geometry.model(0, {});
    for (const auto& e : entities) {
        auto type = field(e, "classname"), brush = field(e, "model");
        auto origin = parseOrigin(e);
        if (!map.spawn && (type == "info_player_start" || type == "info_player_deathmatch" ||
                           type == "info_player_teamspawn" || type == "info_player_coop" ||
                           type == "info_player_counterterrorist" || type == "info_player_terrorist")) {
            float yaw = 0;
            std::istringstream(field(e, "angle")) >> yaw;
            std::istringstream angles(field(e, "angles"));
            float pitch, angleYaw;
            if (angles >> pitch >> angleYaw) yaw = angleYaw;
            origin[2] += 28;
            map.spawn = Spawn{origin, yaw};
        }
        if (brush.size() < 2 || brush.front() != '*' || isTriggerVolume(type) || (type == "func_illusionary" &&
            field(e, "rendermode") != "0" && field(e, "renderamt") == "0"))
            continue;
        unsigned index = 0;
        std::istringstream number(brush.substr(1));
        if (number >> index && index > 0) {
            int additiveAmount = -1;
            if (field(e, "rendermode") == "5") {  // GoldSrc kRenderTransAdd
                int amount = 255;
                auto value = field(e, "renderamt");
                if (!value.empty()) std::istringstream(value) >> amount;
                additiveAmount = std::clamp(amount, 0, 255);
                if (additiveAmount == 0) continue;
            }
            float speed = 0.f;
            if (type == "func_conveyor") {
                std::istringstream(field(e, "speed")) >> speed;
                if (!std::isfinite(speed) || speed == 0.f) speed = 100.f;
            }
            Liquid brushLiquid = Liquid::none;
            if (type == "func_water") {
                auto skin = field(e, "skin");
                brushLiquid = skin == "-5" ? Liquid::lava : skin == "-4" ? Liquid::slime : Liquid::water;
            }
            int opacity = -1;
            if (field(e, "rendermode") == "2") {
                int amount = 0;
                if (std::istringstream(field(e, "renderamt")) >> amount) opacity = std::clamp(amount, 0, 255);
            }
            geometry.model(index, origin, additiveAmount, speed, brushLiquid, opacity);
        }
    }
    map.missingTextures = geometry.missing.size();
    require(map.faces > 0, "Map contains no visible faces.");
    return map;
}

std::vector<Vec3> loadCollisionHull(const fs::path& path, int hull) {
    require(hull >= 1 && hull <= 3, "Expected expanded collision hull 1, 2 or 3.");
    auto bytes = readFile(path);
    auto lumps = bspLumps(bytes);
    std::vector<ClipPlane> planes;
    std::vector<ClipNode> nodes;
    require(lumps[1].size % 20 == 0 && lumps[9].size % 8 == 0, "Invalid collision hull lumps.");
    for (std::size_t i = 0; i < lumps[1].size / 20; ++i) {
        auto record = lumps[1].record(i, 20);
        auto n = record.xyz(0);
        Point normal{n[0], n[1], n[2]};
        const double length = std::sqrt(dot(normal, normal));
        require(length > 0, "Invalid collision hull plane.");
        planes.push_back({add({}, normal, 1/length), record.real(12) / length});
    }
    const auto count = lumps[9].size / 8;
    for (std::size_t i = 0; i < count; ++i) {
        auto record = lumps[9].record(i, 8);
        auto plane = record.u32(0);
        require(plane < planes.size(), "Invalid collision hull plane index.");
        auto child = [&](int offset) {
            int raw = record.u16(offset);
            int index = raw >= 0xfff0 ? record.i16(offset) : raw;
            require(index < int(count), "Invalid collision hull child index.");
            return index;
        };
        nodes.push_back({plane, {child(4), child(6)}});
    }
    std::vector<Vec3> triangles;
    HullBuilder builder{planes, nodes, triangles, {}};
    builder.model(lumps[14].record(0, 64), {}, hull);
    for (const auto& entity : readEntities(lumps[0])) {
        const auto model = field(entity, "model");
        if (model.empty() || model.front() != '*') continue;
        const auto type = field(entity, "classname");
        // Natural Selection uses room-sized info_location models as non-solid labels.
        if (isTriggerVolume(type) || type == "func_illusionary" || type == "info_location") continue;
        if (type == "func_conveyor") {
            int flags = 0;
            std::istringstream(field(entity, "spawnflags")) >> flags;
            if (flags & 2) continue;  // Non-solid conveyor.
        }
        unsigned index = 0;
        std::istringstream number(model.substr(1));
        if (number >> index && index > 0)
            builder.model(lumps[14].record(index, 64), parseOrigin(entity), hull);
    }
    return triangles;
}
}
