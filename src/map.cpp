#include "map.hpp"
#include "profiles.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <numeric>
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

struct Entity {
    std::map<std::string, std::string> fields;
    int propertyCount = 0;
    bool classnameLast = false;
};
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
            entity.fields[key] = token();
            ++entity.propertyCount;
            entity.classnameLast = key == "classname";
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
    auto it = e.fields.find(name);
    return it == e.fields.end() ? "" : it->second;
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
    struct Entry {
        std::size_t offset, size;
    };
    Bytes bytes;
    // Relative offsets stay valid when a WAD is copied or moved.
    std::unordered_map<std::string, Entry> entries;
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
            const Wad::Entry entry{e.u32(0), e.u32(4)};
            file.slice(entry.offset, entry.size);
            wad.entries.emplace(lower(e.name(16, 16)), entry);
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
    bool navIllusionary = false;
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
                             name == "clip" || name == "origin" || name == "hint",
                             name == "sky" || (!name.empty() && name.front() == '!')};
        if (mip.u32(24) == 0) {
            mip = {};
            for (const auto& wad : wads) {
                auto found = wad.entries.find(name);
                if (found != wad.entries.end()) {
                    const auto entry = found->second;
                    mip = View{wad.bytes.data(), wad.bytes.size()}.slice(entry.offset, entry.size);
                    break;
                }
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

std::pair<std::size_t, std::size_t> modelFaces(View model, View faces) {
    const std::size_t first = model.u32(56), count = model.u32(60), total = faces.size / 20;
    require(first <= total && count <= total - first, "Invalid brush model face range.");
    return {first, count};
}

Vec3 facePoint(const std::array<View, 15>& lumps, View face, int corner) {
    const auto index = lumps[13].record(std::size_t(face.u32(4)) + corner, 4).i32(0);
    const auto edge = lumps[12].record(index < 0 ? -std::int64_t(index) : index, 4);
    return lumps[3].record(edge.u16(index < 0 ? 2 : 0), 12).xyz(0);
}

bool hasLegacySurfaceTable(const std::string& type) {
    constexpr std::string_view classes[]{"func_wall", "func_ladder", "func_seethrough",
        "func_conveyor", "func_illusionary", "func_water", "func_door", "func_door_rotating",
        "func_seethroughdoor", "func_button", "func_breakable", "func_train"};
    return std::find(std::begin(classes), std::end(classes), type) != std::end(classes);
}

enum class LegacyBrush { included, omitted, ambiguous };

// RecastDemo's BSP importer uses a fixed ten-field entity record. Match the
// brush names its Windows builds retain on compiled GoldSrc maps without
// reading past those fields. Longer or unordered records have no stable index.
LegacyBrush legacyBrush(const Entity& e, const Entity* next, const std::string& type) {
    if (!hasLegacySurfaceTable(type)) return LegacyBrush::omitted;
    if (!e.classnameLast || e.propertyCount > 20) return LegacyBrush::ambiguous;
    if (e.propertyCount <= 10 || !next) return LegacyBrush::included;
    if (e.propertyCount == 11) return LegacyBrush::omitted;
    if (type.size() < 12 || next->propertyCount <= e.propertyCount - 11) return LegacyBrush::included;
    return LegacyBrush::omitted;
}

// Keep BSP face/fan order even for invisible and excluded brushes. The
// legacy editor indexes the saved surface table before filtering by type.
void appendBuildModel(Map& map, const std::array<View, 15>& lumps,
                      const std::vector<TextureRef>& textures, View model, Vec3 origin,
                      int entity, const std::vector<int>& sections, bool legacy, bool skipped = false) {
    constexpr int automatic = 61, illusionary = 62;
    const bool brushWater = entity != noEntity && lower(map.entities[entity].type) == "func_water";
    const auto [first, count] = modelFaces(model, lumps[7]);
    for (std::size_t i = 0; i < count; ++i) {
        const auto face = lumps[7].record(first + i, 20);
        const int corners = face.u16(8);
        require(corners >= 3, "BSP face has too few edges.");
        if (skipped) {
            map.build.surfaceTypes.insert(map.build.surfaceTypes.end(), corners - 2, illusionary);
            continue;
        }
        const int owner = sections.empty() ? entity : entity + sections[i];
        const auto texture = lumps[6].record(face.u16(10), 40).i32(32);
        const bool ignored = texture >= 0 && std::size_t(texture) < textures.size() &&
            textures[texture].navIllusionary && !(brushWater && textures[texture].liquid != Liquid::none);
        const int surface = ignored ? illusionary : automatic;
        const int stored = owner != noEntity && !map.entities[owner].included ? illusionary : surface;
        const auto normal = lumps[1].record(face.u16(0), 20).xyz(0);
        const auto point = [&](int j) {
            const auto p = facePoint(lumps, face, j);
            return Vec3{p[0]+origin[0], p[2]+origin[2], -p[1]-origin[1]};
        };
        auto a = point(0), b = point(1);
        for (int j = 2; j < corners; ++j) {
            const auto c = point(j);
            const Vec3 u{b[0]-a[0], b[1]-a[1], b[2]-a[2]}, v{c[0]-a[0], c[1]-a[1], c[2]-a[2]};
            const float facing = normal[0]*(u[1]*v[2]-u[2]*v[1]) +
                normal[2]*(u[2]*v[0]-u[0]*v[2]) - normal[1]*(u[0]*v[1]-u[1]*v[0]);
            const bool reverse = face.u16(2) ? facing > 0 : facing < 0;
            BuildTriangle tri{{a, reverse ? c : b, reverse ? b : c}, owner,
                              legacy ? int(map.build.surfaceTypes.size()) : -1, surface};
            map.build.triangles.push_back(tri);
            if (legacy) map.build.surfaceTypes.push_back(stored);
            b = c;
        }
    }
}

struct BrushSections {
    struct Bounds {
        Vec3 mins, maxs;
        void expand(Vec3 point) {
            for (int a = 0; a < 3; ++a) {
                mins[a] = std::min(mins[a], point[a]);
                maxs[a] = std::max(maxs[a], point[a]);
            }
        }
    };
    std::vector<Bounds> bounds;
    std::vector<int> faceSections;
};

BrushSections connectedBrushSections(const std::array<View, 15>& lumps, View model) {
    const auto [first, count] = modelFaces(model, lumps[7]);
    std::vector<std::size_t> parent(count);
    std::iota(parent.begin(), parent.end(), 0);
    const auto root = [&](std::size_t i) {
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    };
    std::map<std::pair<Vec3, Vec3>, std::size_t> edges;
    std::vector<BrushSections::Bounds> faceBounds;
    faceBounds.reserve(count);
    // Triangles from one BSP face already share edges. Join faces across
    // their original edges before texture or lightmap batching.
    for (std::size_t i = 0; i < count; ++i) {
        const auto face = lumps[7].record(first + i, 20);
        const int corners = face.u16(8);
        require(corners >= 3, "BSP face has too few edges.");
        auto previous = facePoint(lumps, face, corners - 1);
        BrushSections::Bounds bounds{previous, previous};
        for (int j = 0; j < corners; ++j) {
            const auto point = facePoint(lumps, face, j);
            if (previous != point) {
                const auto [edge, inserted] = edges.try_emplace(std::minmax(previous, point), i);
                if (!inserted) parent[root(i)] = root(edge->second);
            }
            bounds.expand(point);
            previous = point;
        }
        faceBounds.push_back(bounds);
    }

    BrushSections result;
    result.faceSections.reserve(count);
    std::vector<int> sections(count, -1);
    for (std::size_t i = 0; i < count; ++i) {
        auto& section = sections[root(i)];
        if (section < 0) {
            section = int(result.bounds.size());
            result.bounds.push_back(faceBounds[i]);
        } else {
            result.bounds[section].expand(faceBounds[i].mins);
            result.bounds[section].expand(faceBounds[i].maxs);
        }
        result.faceSections.push_back(section);
    }
    return result;
}

struct Geometry {
    const std::array<View, 15>& lumps;
    const std::vector<TextureRef>& textures;
    Map& map;
    Atlas atlas;
    Styles styles;
    std::set<int> missing;

    void face(View f, Vec3 origin, int additiveAmount, float conveyorSpeed,
              Liquid brushLiquid, int brushOpacity, int entity) {
        auto info = lumps[6].record(f.u16(10), 40);
        int texture = info.i32(32);
        TextureRef ref;
        if (texture >= 0 && std::size_t(texture) < textures.size()) ref = textures[texture];
        if (brushLiquid != Liquid::none && ref.tool) return;
        auto liquid = ref.liquid != Liquid::none ? ref.liquid : brushLiquid;
        if (liquid != Liquid::none && brushOpacity == 0) return;
        if (!ref.id) missing.insert(texture);
        const int blend = ref.id ? additiveAmount : -1;
        if (brushLiquid == Liquid::none && (!ref.id || blend >= 0)) liquid = Liquid::none;
        const float scrollRate = ref.id && ref.scrolls ? -conveyorSpeed / ref.width : 0.f;
        int count = f.u16(8);
        require(count >= 3, "BSP face has too few edges.");
        std::vector<Vertex> polygon;
        std::array<float, 2> mins{1e9f, 1e9f}, maxs{-1e9f, -1e9f};
        for (int i = 0; i < count; ++i) {
            auto point = facePoint(lumps, f, i);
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
            if (liquid == Liquid::none) return map.batches[{ref.id, page, blend, scrollRate, entity}];
            float opacity = liquid == Liquid::lava ? 0.88f : liquid == Liquid::slime ? 0.72f : 0.55f;
            if (brushOpacity >= 0) opacity = brushOpacity / 255.f;
            float speed = liquid == Liquid::water ? 1.f : 0.65f;
            map.liquids.push_back({ref.id, page, entity,
                                   brushLiquid == Liquid::none ? std::optional<float>(opacity) : std::nullopt, speed, {}});
            return map.liquids.back().vertices;
        }();
        for (int j = 1; j + 1 < count; ++j)
            batch.insert(batch.end(), {polygon[0], polygon[j], polygon[j+1]});
        if (entity != noEntity) map.entities[entity].marker.reset();
        ++map.faces;
    }

    void model(std::size_t index, Vec3 origin, int additiveAmount = -1, float conveyorSpeed = 0.f,
               Liquid brushLiquid = Liquid::none, int brushOpacity = -1, int entity = noEntity,
               const std::vector<int>& faceSections = {}) {
        const auto [first, count] = modelFaces(lumps[14].record(index, 64), lumps[7]);
        for (std::size_t i = 0; i < count; ++i)
            face(lumps[7].record(first + i, 20), origin, additiveAmount, conveyorSpeed,
                 brushLiquid, brushOpacity, faceSections.empty() ? entity : entity + faceSections[i]);
    }
};

Vec3 parseOrigin(const Entity& entity) {
    Vec3 point{};
    std::istringstream input(field(entity, "origin"));
    if (input >> point[0] >> point[1] >> point[2] &&
        std::all_of(point.begin(), point.end(), [](float v) { return std::isfinite(v); }))
        return point;
    return {};
}

bool includedByDefault(const std::string& type) {
    return type != "func_illusionary" && type != "func_plat" && type != "func_train" &&
           type != "func_door" && type != "func_button" && type != "func_water";
}

bool isTriggerVolume(const std::string& type) {
    return type.rfind("trigger_", 0) == 0 || type == "func_ladder" || type == "func_buyzone" ||
           type == "func_bomb_target" || type == "func_hostage_rescue" ||
           type == "func_escapezone" || type == "func_vip_safetyzone";
}

int entityInt(const Entity& entity, const char* key) {
    int value = 0;
    std::istringstream(field(entity, key)) >> value;
    return value;
}

bool isNonBlocking(const Entity& entity, const std::string& type) {
    constexpr std::string_view nonBlockingBrushes[]{
        "env_bubbles", "func_friction", "func_monsterclip", "func_mortar_field",
        "func_tankcontrols", "func_traincontrols", "func_vehiclecontrols"
    };
    if (type.empty() || type.rfind("info_", 0) == 0 || type == "cycler" ||
        type.rfind("cycler_", 0) == 0 || type == "light" ||
        type.rfind("light_", 0) == 0 || isTriggerVolume(type) ||
        std::find(std::begin(nonBlockingBrushes), std::end(nonBlockingBrushes), type) !=
            std::end(nonBlockingBrushes))
        return true;

    const auto flags = entityInt(entity, "spawnflags");
    if (type == "func_conveyor") return flags & 2;
    if (type == "func_rotating") return flags & 64;
    if (type == "func_rot_button") return flags & 1;
    if (type == "func_door_rotating" || type == "func_train" || type == "func_tracktrain" ||
        type == "func_pendulum") return flags & 8;
    if (type == "func_door" || type == "func_water") return (flags & 8) || entityInt(entity, "skin") != 0;
    if (type == "monster_generic") return flags & 4;
    return false;
}

bool canBlockAsPointEntity(std::string_view type) {
    // BSPs do not carry runtime bounding boxes for point entities.
    constexpr std::string_view blockingTypes[]{
        "hostage_entity", "monster_alien_controller", "monster_alien_grunt",
        "monster_alien_slave", "monster_apache", "monster_barney", "monster_bigmomma",
        "monster_bullchicken", "monster_gargantua", "monster_generic", "monster_gman",
        "monster_headcrab", "monster_houndeye", "monster_human_assassin", "monster_human_grunt",
        "monster_ichthyosaur", "monster_leech", "monster_miniturret", "monster_scientist",
        "monster_sentry", "monster_snark", "monster_tentacle", "monster_turret", "monster_zombie"
    };
    return std::find(std::begin(blockingTypes), std::end(blockingTypes), type) != std::end(blockingTypes);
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

struct ClipTree {
    std::vector<ClipPlane> planes;
    std::vector<ClipNode> nodes;
};

ClipTree readClipTree(const std::array<View, 15>& lumps) {
    ClipTree tree;
    require(lumps[1].size % 20 == 0 && lumps[9].size % 8 == 0, "Invalid collision hull lumps.");
    for (std::size_t i = 0; i < lumps[1].size / 20; ++i) {
        auto record = lumps[1].record(i, 20);
        auto n = record.xyz(0);
        Point normal{n[0], n[1], n[2]};
        const double length = std::sqrt(dot(normal, normal));
        require(length > 0, "Invalid collision hull plane.");
        tree.planes.push_back({add({}, normal, 1/length), record.real(12) / length});
    }
    const auto count = lumps[9].size / 8;
    for (std::size_t i = 0; i < count; ++i) {
        auto record = lumps[9].record(i, 8);
        auto plane = record.u32(0);
        require(plane < tree.planes.size(), "Invalid collision hull plane index.");
        auto child = [&](int offset) {
            int raw = record.u16(offset);
            int index = raw >= 0xfff0 ? record.i16(offset) : raw;
            require(index < int(count), "Invalid collision hull child index.");
            return index;
        };
        tree.nodes.push_back({plane, {child(4), child(6)}});
    }
    return tree;
}

std::vector<ClipNode> readModelNodes(const std::array<View, 15>& lumps, std::size_t planeCount) {
    const auto nodes = lumps[5], leaves = lumps[10];
    require(nodes.size % 24 == 0 && leaves.size % 28 == 0, "Invalid brush model tree.");
    std::vector<ClipNode> result;
    result.reserve(nodes.size / 24);
    for (std::size_t i = 0; i < nodes.size / 24; ++i) {
        const auto row = nodes.record(i, 24);
        const auto plane = row.u32(0);
        require(plane < planeCount, "Invalid brush model plane.");
        const auto child = [&](int offset) {
            const int index = row.i16(offset);
            if (index < 0)
                return leaves.record(-index - 1, 28).i32(0) < -1 ? solidContents : -1;
            require(std::size_t(index) < nodes.size / 24, "Invalid brush model child.");
            return index;
        };
        result.push_back({plane, {child(4), child(6)}});
    }
    return result;
}

using ConvexVolume = std::vector<Polygon>;
constexpr double volumeEpsilon = 1e-8;

ConvexVolume boxVolume(Point mins, Point maxs) {
    ConvexVolume box;
    for (int axis = 0; axis < 3; ++axis) {
        const int u = (axis + 1) % 3, v = (axis + 2) % 3;
        for (double side : {mins[axis], maxs[axis]}) {
            auto a = mins, b = mins, c = maxs, d = mins;
            a[axis] = b[axis] = c[axis] = d[axis] = side;
            b[u] = maxs[u];
            d[v] = maxs[v];
            box.push_back({a, b, c, d});
        }
    }
    return box;
}

ConvexVolume cutVolume(const ConvexVolume& volume, const ClipPlane& plane) {
    ConvexVolume result;
    Polygon cap;
    for (const auto& face : volume) {
        Polygon clipped;
        auto previous = face.back();
        auto before = plane.distance(previous);
        for (auto point : face) {
            const auto after = plane.distance(point);
            if ((before < 0) != (after < 0)) {
                const auto crossing = add(previous, add(point, previous, -1), before / (before - after));
                clipped.push_back(crossing);
                if (std::none_of(cap.begin(), cap.end(), [&](Point p) {
                    const auto delta = add(p, crossing, -1);
                    return dot(delta, delta) <= volumeEpsilon * volumeEpsilon;
                })) cap.push_back(crossing);
            }
            if (after >= 0) clipped.push_back(point);
            previous = point;
            before = after;
        }
        if (clipped.size() >= 3) result.push_back(std::move(clipped));
    }
    if (cap.size() >= 3) {
        Point center{};
        for (auto p : cap) center = add(center, p, 1.0 / cap.size());
        const Point axis = std::abs(plane.normal[2]) > 0.9 ? Point{1,0,0} : Point{0,0,1};
        const auto u = cross(plane.normal, axis), v = cross(plane.normal, u);
        const auto angle = [&](Point p) {
            const auto d = add(p, center, -1);
            return std::atan2(dot(d, v), dot(d, u));
        };
        std::sort(cap.begin(), cap.end(), [&](Point a, Point b) { return angle(a) < angle(b); });
        result.push_back(std::move(cap));
    }
    return result;
}

double measureVolume(const ConvexVolume& volume) {
    if (volume.empty()) return 0;
    Point center{};
    std::size_t count = 0;
    for (const auto& face : volume) for (auto p : face) {
        center = add(center, p);
        ++count;
    }
    center = add({}, center, 1.0 / count);
    double result = 0;
    for (const auto& face : volume) {
        const auto base = add(face[0], center, -1);
        for (std::size_t i = 1; i + 1 < face.size(); ++i)
            result += std::abs(dot(base, cross(add(face[i], center, -1), add(face[i+1], center, -1))));
    }
    return result / 6.0;
}

template<class Visit>
void visitSolidVolumes(const std::vector<ClipPlane>& planes, const std::vector<ClipNode>& nodes,
                       int index, const ConvexVolume& volume, Point origin,
                       int depth, int& visits, const Visit& visit) {
    if (volume.empty()) return;
    if (index < 0) {
        if (index == solidContents) visit(volume);
        return;
    }
    require(depth < 512 && ++visits <= 65536 && std::size_t(index) < nodes.size(),
            "Invalid or overly complex collision volume.");
    const auto& node = nodes[index];
    auto plane = planes[node.plane];
    plane.dist += dot(plane.normal, origin);
    bool front = false, back = false;
    for (const auto& face : volume) for (auto p : face) {
        const auto distance = plane.distance(p);
        front |= distance > volumeEpsilon;
        back |= distance < -volumeEpsilon;
    }
    if (front && back) {
        visitSolidVolumes(planes, nodes, node.children[0], cutVolume(volume, plane), origin, depth + 1, visits, visit);
        visitSolidVolumes(planes, nodes, node.children[1], cutVolume(volume, plane.reversed()), origin, depth + 1, visits, visit);
    } else {
        visitSolidVolumes(planes, nodes, node.children[back], volume, origin, depth + 1, visits, visit);
    }
}

bool mostlyInsideHull3(const ClipTree& tree, const std::vector<ClipNode>& modelNodes,
                       View world, View brush, const MapEntity& entity, Vec3 origin, bool compiledBounds) {
    constexpr int playerHull = 3;
    const int root = world.i32(36 + 4 * playerHull);
    if (root != solidContents && (root < 0 || std::size_t(root) >= tree.nodes.size())) return false;
    Point mins{entity.mins[0], entity.mins[1], entity.mins[2]};
    Point maxs{entity.maxs[0], entity.maxs[1], entity.maxs[2]};
    if (!compiledBounds) {
        // Single-sided sections still need a measurable volume at their plane.
        for (int a = 0; a < 3; ++a) if (mins[a] == maxs[a]) {
            mins[a] -= 1.0 / 1024;
            maxs[a] += 1.0 / 1024;
        }
    }
    double total = 0, covered = 0;
    int clipVisits = 0;
    const auto measure = [&](const ConvexVolume& piece) {
        total += measureVolume(piece);
        visitSolidVolumes(tree.planes, tree.nodes, root, piece, {}, 0, clipVisits,
                          [&](const ConvexVolume& solid) { covered += measureVolume(solid); });
    };
    const int modelRoot = brush.i32(36);
    if (modelRoot >= 0 && std::size_t(modelRoot) < modelNodes.size()) {
        int modelVisits = 0;
        visitSolidVolumes(tree.planes, modelNodes, modelRoot, boxVolume(mins, maxs),
                          {origin[0], origin[1], origin[2]}, 0, modelVisits, measure);
    }
    if (total <= volumeEpsilon) {
        // When no brush interior is available, use the bounds minus the compiler's border.
        if (compiledBounds) {
            for (int a = 0; a < 3; ++a) if (maxs[a] - mins[a] > 2.0) {
                mins[a] += 1.0;
                maxs[a] -= 1.0;
            }
        }
        total = covered = 0;
        measure(boxVolume(mins, maxs));
    }
    return covered > total * (0.5 + 1e-10);
}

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

void BuildGeometry::setIncluded(int entity, bool included) {
    for (const auto& tri : triangles)
        if (tri.entity == entity && tri.surfaceIndex >= 0)
            surfaceTypes[tri.surfaceIndex] = included ? tri.defaultSurface : 62;
}

std::vector<NavTriangle> BuildGeometry::selected(const std::vector<MapEntity>& entities,
                                                const NavigationProfile* profile) const {
    std::array<int, unwalkableAreaId + 1> marks{};
    if (profile) {
        for (const auto& area : profile->areas) {
            if (area.id > 0 && area.id <= unwalkableAreaId)
                marks[area.id] = (area.flags & disabledMovementFlag) ? unwalkableAreaId : area.id;
        }
    } else {
        std::iota(marks.begin(), marks.end(), 0);
    }
    marks[unwalkableAreaId] = unwalkableAreaId;

    std::vector<NavTriangle> input;
    input.reserve(triangles.size());
    for (const auto& tri : triangles) {
        const int mark = tri.markedArea >= 0 && tri.markedArea <= unwalkableAreaId ? marks[tri.markedArea] : 0;
        if (mark == unwalkableAreaId || (tri.entity != noEntity && !entities[tri.entity].included)) continue;
        input.push_back({tri.vertices, tri.surfaceIndex >= 0 ? surfaceTypes[tri.surfaceIndex] : tri.defaultSurface,
                         mark});
    }
    return input;
}

std::vector<int> BuildGeometry::exportSurfaces(const std::vector<int>& previous) const {
    if (!firstAmbiguousSurface || previous.size() == surfaceTypes.size()) return surfaceTypes;
    // Preserve the source file's metadata wherever BSP indices are ambiguous.
    auto result = previous;
    if (result.empty()) result.resize(portableSurfaceCount());
    std::copy_n(surfaceTypes.begin(), portableSurfaceCount(), result.begin());
    return result;
}

std::size_t BuildGeometry::applySurfaces(const std::vector<int>& saved) {
    const auto count = saved.size() == surfaceTypes.size() ? saved.size() : portableSurfaceCount();
    require(count <= saved.size(), "Navigation surface table is shorter than the BSP surface prefix.");
    std::copy_n(saved.begin(), count, surfaceTypes.begin());
    return count;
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
    // Entity indices are stable for the same BSP bytes.
    map.bspFingerprint = 14695981039346656037ull;
    for (auto byte : bytes) {
        map.bspFingerprint ^= byte;
        map.bspFingerprint *= 1099511628211ull;
    }
    auto world = std::find_if(entities.begin(), entities.end(), [](const Entity& e) {
        return lower(field(e, "classname")) == "worldspawn";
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
    appendBuildModel(map, lumps, refs, model, {}, noEntity, {}, true);
    std::optional<ClipTree> playerClip;
    std::vector<ClipNode> modelNodes;
    for (std::size_t entityIndex = 0; entityIndex < entities.size(); ++entityIndex) {
        const auto& e = entities[entityIndex];
        const auto type = field(e, "classname"), kind = lower(type), brush = field(e, "model");
        if (kind == "worldspawn") continue;
        const auto origin = parseOrigin(e);
        if (!map.spawn && (kind == "info_player_start" || kind == "info_player_deathmatch" ||
                           kind == "info_player_teamspawn" || kind == "info_player_coop" ||
                           kind == "info_player_counterterrorist" || kind == "info_player_terrorist")) {
            float yaw = 0;
            std::istringstream(field(e, "angle")) >> yaw;
            std::istringstream angles(field(e, "angles"));
            float pitch, angleYaw;
            if (angles >> pitch >> angleYaw) yaw = angleYaw;
            auto eye = origin;
            eye[2] += 28;
            map.spawn = Spawn{eye, yaw};
        }
        unsigned index = 0;
        if (!brush.empty() && brush.front() == '*') std::istringstream(brush.substr(1)) >> index;
        const bool hasBrush = index > 0 && index < lumps[14].size / 64;
        const auto* next = entityIndex + 1 < entities.size() ? &entities[entityIndex + 1] : nullptr;
        const auto membership = legacyBrush(e, next, type);
        const bool legacy = membership != LegacyBrush::omitted;
        if (membership == LegacyBrush::ambiguous && hasBrush && !map.build.firstAmbiguousSurface &&
            modelFaces(lumps[14].record(index, 64), lumps[7]).second)
            map.build.firstAmbiguousSurface = map.build.surfaceTypes.size();
        const bool brushWater = kind == "func_water";
        if (!brushWater && isNonBlocking(e, kind)) {
            if (legacy && hasBrush)
                appendBuildModel(map, lumps, refs, lumps[14].record(index, 64), origin, noEntity, {}, true, true);
            continue;
        }
        if (!hasBrush && !canBlockAsPointEntity(kind)) continue;
        const int id = int(map.entities.size());
        MapEntity entity{type, field(e, "name"), field(e, "targetname")};
        entity.included = includedByDefault(kind);
        if (!hasBrush) {
            entity.mins = entity.maxs = origin;
            entity.marker = origin;
            map.entities.push_back(std::move(entity));
            continue;
        }

        const auto brushModel = lumps[14].record(index, 64);
        const bool illusionary = kind == "func_illusionary";
        const auto sections = illusionary ? connectedBrushSections(lumps, brushModel) : BrushSections{};
        if (illusionary && !playerClip) {
            playerClip.emplace();
            try {
                *playerClip = readClipTree(lumps);
            } catch (const std::runtime_error&) {
                // Rendering still works if the collision lumps are unavailable.
            }
            try {
                modelNodes = readModelNodes(lumps, playerClip->planes.size());
            } catch (const std::runtime_error&) {
                // Bounds are still available for the overlap check.
            }
        }
        const auto addSection = [&](BrushSections::Bounds bounds, bool compiledBounds) {
            auto section = entity;
            Vec3 center{};
            for (int a = 0; a < 3; ++a) {
                section.mins[a] = bounds.mins[a] + origin[a];
                section.maxs[a] = bounds.maxs[a] + origin[a];
                center[a] = section.mins[a] * 0.5f + section.maxs[a] * 0.5f;
            }
            if (illusionary) {
                try {
                    section.included = mostlyInsideHull3(*playerClip, modelNodes, model, brushModel,
                                                        section, origin, compiledBounds);
                } catch (const std::runtime_error&) {
                    // An invalid overlap tree leaves the normal excluded default in place.
                }
            }
            section.marker = center;
            map.entities.push_back(std::move(section));
        };
        if (sections.bounds.size() > 1) {
            for (const auto& bounds : sections.bounds) addSection(bounds, false);
        } else {
            addSection({brushModel.xyz(0), brushModel.xyz(12)}, true);
        }
        appendBuildModel(map, lumps, refs, brushModel, origin, id, sections.faceSections, legacy);
        if (brushWater) {
            const int skin = entityInt(e, "skin");
            const auto liquid = skin == -5 ? Liquid::lava : skin == -4 ? Liquid::slime : Liquid::water;
            geometry.model(index, origin, -1, 0.f, liquid, -1, id, sections.faceSections);
            continue;
        }
        const auto mode = field(e, "rendermode"), amount = field(e, "renderamt");
        int additiveAmount = -1;
        if (mode == "5") {  // GoldSrc kRenderTransAdd
            int value = 255;
            if (!amount.empty()) std::istringstream(amount) >> value;
            additiveAmount = std::clamp(value, 0, 255);
        }
        const bool invisibleIllusionary = illusionary && mode != "0" && amount == "0";
        if (!invisibleIllusionary && additiveAmount != 0) {
            float speed = 0.f;
            if (kind == "func_conveyor") {
                std::istringstream(field(e, "speed")) >> speed;
                if (!std::isfinite(speed) || speed == 0.f) speed = 100.f;
            }
            int opacity = -1;
            if (mode == "2") {
                int value = 0;
                if (std::istringstream(amount) >> value) opacity = std::clamp(value, 0, 255);
            }
            geometry.model(index, origin, additiveAmount, speed, Liquid::none, opacity, id, sections.faceSections);
        }
    }
    // Separate co-located markers so each can be picked individually.
    std::set<Vec3> markerPositions;
    std::map<Vec3, int> nextMarkerSlot;
    for (auto& entity : map.entities) {
        if (!entity.marker) continue;
        const auto marker = *entity.marker;
        if (!markerPositions.insert(marker).second) {
            auto& slot = nextMarkerSlot[marker];
            do {
                ++slot;
                (*entity.marker)[0] = marker[0] + float(slot % 8) * 18.f;
                (*entity.marker)[1] = marker[1] + float(slot / 8) * 18.f;
            } while (!markerPositions.insert(*entity.marker).second && slot <= int(map.entities.size()));
        }
        if (entity.mins == entity.maxs) entity.mins = entity.maxs = *entity.marker;
    }
    map.missingTextures = geometry.missing.size();
    require(map.faces > 0, "Map contains no visible faces.");
    return map;
}

std::vector<Vec3> loadCollisionHull(const fs::path& path, int hull) {
    require(hull >= 1 && hull <= 3, "Expected expanded collision hull 1, 2 or 3.");
    auto bytes = readFile(path);
    auto lumps = bspLumps(bytes);
    const auto tree = readClipTree(lumps);
    std::vector<Vec3> triangles;
    HullBuilder builder{tree.planes, tree.nodes, triangles, {}};
    builder.model(lumps[14].record(0, 64), {}, hull);
    for (const auto& entity : readEntities(lumps[0])) {
        const auto model = field(entity, "model");
        if (model.empty() || model.front() != '*') continue;
        const auto type = lower(field(entity, "classname"));
        if (type == "worldspawn" || type == "func_illusionary" || isNonBlocking(entity, type)) continue;
        unsigned index = 0;
        std::istringstream number(model.substr(1));
        if (number >> index && index > 0)
            builder.model(lumps[14].record(index, 64), parseOrigin(entity), hull);
    }
    return triangles;
}
}
