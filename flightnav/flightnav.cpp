#include "flightnav.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace flightnav {
namespace fs = std::filesystem;
namespace {
using Bytes = std::vector<std::uint8_t>;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

// BSP30 uses little-endian scalar fields, frequently at unaligned offsets.
struct View {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;

    View slice(std::size_t start, std::size_t length) const {
        require(start <= size && length <= size - start, "Invalid file offset or length.");
        return {data + start, length};
    }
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
    Vector xyz(std::size_t p) const { return {real(p), real(p+4), real(p+8)}; }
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


Vector parseOrigin(const Entity& entity) {
    Vector point{};
    std::istringstream input(field(entity, "origin"));
    if (input >> point[0] >> point[1] >> point[2] &&
        std::all_of(point.begin(), point.end(), [](float v) { return std::isfinite(v); }))
        return point;
    return {};
}

bool blocksNavigation(const Entity& entity, std::string_view type, DynamicBrush extraDynamic) {
    constexpr std::string_view ignoredPrefixes[] {
        "trigger_", "info_", "cycler", "light", "func_door", "func_plat", "func_train",
        "func_track", "func_rot", "func_tank", "momentary_"
    };
    for (auto prefix : ignoredPrefixes)
        if (type.substr(0, prefix.size()) == prefix) return false;
    constexpr std::string_view ignoredClasses[] {
        "", "worldspawn", "env_bubbles", "func_bomb_target", "func_breakable", "func_button",
        "func_escapezone", "func_friction", "func_hostage_rescue", "func_illusionary", "func_ladder",
        "func_monsterclip", "func_mortar_field", "func_pendulum", "func_pushable",
        "func_vehicle", "func_vehiclecontrols", "func_vip_safetyzone", "func_wall_toggle", "func_water",
        "func_buyzone", "func_guntarget", "func_pushable_breakable", "func_elevator"
    };
    for (auto ignored : ignoredClasses)
        if (type == ignored) return false;
    int flags = 0;
    std::istringstream(field(entity, "spawnflags")) >> flags;
    if ((type == "func_conveyor" && (flags & 2)) || (type == "monster_generic" && (flags & 4))) return false;
    return !extraDynamic || !extraDynamic(type);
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

bool traversable(int contents) {
    // Empty, water, and the six directional water currents.
    return contents == -1 || contents == -3 || (contents >= -14 && contents <= -9);
}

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

ConvexVolume cutVolume(const ConvexVolume& volume, const ClipPlane& plane, Polygon* separator = nullptr) {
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
        if (separator) *separator = cap;
        result.push_back(std::move(cap));
    }
    return result;
}

std::array<bool, 2> volumeSides(const ConvexVolume& volume, const ClipPlane& plane) {
    std::array<bool, 2> sides{};
    for (const auto& face : volume) for (auto point : face) {
        const auto distance = plane.distance(point);
        sides[0] |= distance > volumeEpsilon;
        sides[1] |= distance < -volumeEpsilon;
    }
    return sides;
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


Polygon clip(const Polygon& polygon, const ClipPlane& plane, double epsilon = hullEpsilon) {
    if (polygon.empty()) return {};
    Polygon result;
    auto prev = polygon.back();
    double before = plane.distance(prev);
    for (auto p : polygon) {
        double after = plane.distance(p);
        if (std::abs(before) > epsilon && std::abs(after) > epsilon &&
            (before < 0) != (after < 0))
            result.push_back(add(prev, add(p, prev, -1), before / (before - after)));
        if (after >= -epsilon) result.push_back(p);
        prev = p;
        before = after;
    }
    return result;
}

double squaredDistance(Point a, Point b) {
    const auto delta = add(a, b, -1);
    return dot(delta, delta);
}

Vector asVector(Point p) { return {float(p[0]), float(p[1]), float(p[2])}; }
Point asPoint(const float p[3]) { return {p[0], p[1], p[2]}; }

Point polygonNormal(const Polygon& face) {
    Point normal{};
    for (std::size_t i = 1; i + 1 < face.size(); ++i)
        normal = add(normal, cross(add(face[i], face[0], -1), add(face[i+1], face[0], -1)));
    return normal;
}

struct FlightBounds {
    Point mins, maxs;

    bool overlaps(const FlightBounds& other) const {
        for (int i = 0; i < 3; ++i)
            if (maxs[i] < other.mins[i] || mins[i] > other.maxs[i]) return false;
        return true;
    }
    double distance(Point p) const {
        Point nearest{};
        for (int i = 0; i < 3; ++i) nearest[i] = std::clamp(p[i], mins[i], maxs[i]);
        return squaredDistance(p, nearest);
    }
};

FlightBounds boundsOf(const ConvexVolume& volume) {
    FlightBounds bounds{volume.front().front(), volume.front().front()};
    for (const auto& face : volume) for (auto p : face) for (int i = 0; i < 3; ++i) {
        bounds.mins[i] = std::min(bounds.mins[i], p[i]);
        bounds.maxs[i] = std::max(bounds.maxs[i], p[i]);
    }
    return bounds;
}

struct FlightCell {
    FlightBounds bounds;
    Point interior{};
    ConvexVolume faces;
    std::vector<ClipPlane> planes;
    std::vector<int> exits;
    int hull;

    FlightCell(const ConvexVolume& volume, int hullIndex) : bounds(boundsOf(volume)), hull(hullIndex) {
        std::size_t count = 0;
        for (const auto& face : volume) for (auto point : face) {
            interior = add(interior, point);
            ++count;
        }
        interior = add({}, interior, 1.0 / count);
        for (const auto& face : volume) {
            auto normal = polygonNormal(face);
            const auto length = std::sqrt(dot(normal, normal));
            if (length <= volumeEpsilon) continue;
            normal = add({}, normal, 1 / length);
            ClipPlane plane{normal, dot(normal, face.front())};
            planes.push_back(plane.distance(interior) >= 0 ? plane : plane.reversed());
            faces.push_back(face);
        }
    }

    bool contains(Point p) const {
        return std::all_of(planes.begin(), planes.end(), [&](const auto& plane) {
            return plane.distance(p) >= -volumeEpsilon;
        });
    }

    std::optional<std::pair<double, double>> segmentInterval(Point start, Point end) const {
        double enter = 0, exit = 1;
        for (const auto& plane : planes) {
            const auto from = plane.distance(start) + volumeEpsilon;
            const auto to = plane.distance(end) + volumeEpsilon;
            if (from < 0 && to < 0) return {};
            if (from < 0) enter = std::max(enter, from / (from - to));
            else if (to < 0) exit = std::min(exit, from / (from - to));
            if (enter > exit) return {};
        }
        return {{enter, exit}};
    }

    Point closest(Point p) const {
        if (contains(p)) return p;
        Point nearest = faces.front().front();
        auto best = squaredDistance(p, nearest);
        const auto consider = [&](Point candidate) {
            const auto distance = squaredDistance(p, candidate);
            if (distance < best) { best = distance; nearest = candidate; }
        };
        for (std::size_t i = 0; i < faces.size(); ++i) {
            const auto& plane = planes[i];
            const auto projection = add(p, plane.normal, -plane.distance(p));
            if (contains(projection)) {
                consider(projection);
                continue;
            }
            const auto& face = faces[i];
            auto before = face.back();
            for (auto after : face) {
                const auto edge = add(after, before, -1);
                const auto length = dot(edge, edge);
                if (length > volumeEpsilon * volumeEpsilon)
                    consider(add(before, edge, std::clamp(dot(add(p, before, -1), edge) / length, 0., 1.)));
                before = after;
            }
        }
        return nearest;
    }

    std::optional<Point> closestOutput(Point p) const {
        const auto onHull = closest(p);
        const auto inward = add(interior, onHull, -1);
        // Float rounding can put a point on an oblique boundary back inside solid space.
        for (double fraction = 0; fraction <= 1; fraction = fraction == 0 ? 0x1p-30 : 2*fraction) {
            const auto candidate = asVector(add(onHull, inward, fraction));
            const auto rounded = asPoint(candidate.data());
            if (contains(rounded)) return rounded;
        }
        return {};
    }
};

struct FlightPortal {
    Point center;
    std::array<int, 2> cells;
    Polygon opening;
    Point normal{};

    bool crossesInterior(Point from, Point to) const {
        const auto direction = add(to, from, -1);
        const auto denominator = dot(direction, normal);
        if (std::abs(denominator) <= volumeEpsilon) return false;
        const auto t = dot(add(center, from, -1), normal) / denominator;
        if (t < -volumeEpsilon || t > 1 + volumeEpsilon) return false;
        const auto crossing = add(from, direction, std::clamp(t, 0., 1.));
        auto previous = opening.back();
        for (auto point : opening) {
            const auto edge = add(point, previous, -1);
            const auto length = std::sqrt(dot(edge, edge));
            if (length > volumeEpsilon) {
                const auto side = cross(normal, edge);
                const auto distance = dot(side, add(crossing, previous, -1));
                const auto inside = dot(side, add(center, previous, -1));
                if ((inside < 0 ? -distance : distance) <= volumeEpsilon * length) return false;
            }
            previous = point;
        }
        return true;
    }
};

struct FlightWaypoint {
    Point position;
    int cell;
};

struct FlightGraph {
    std::vector<FlightCell> cells;
    std::vector<FlightPortal> portals;

    void link(int a, int b, Point center, Polygon opening = {}, Point normal = {}) {
        const int portal = int(portals.size());
        portals.push_back({center, {a, b}, std::move(opening), normal});
        cells[a].exits.push_back(2 * portal);
        cells[b].exits.push_back(2 * portal + 1);
    }

    bool route(Point start, Point end, int preferred, int fallback, double maxShortfall,
               std::vector<Vector>& points, std::vector<int>* segmentHulls) const;
    void shorten(std::vector<FlightWaypoint>& path) const;
};

struct FlightModel {
    int root;
    Point origin;
    FlightBounds bounds;
};

FlightModel flightModel(View model, Vector position, int hull) {
    FlightModel result{model.i32(36 + 4*hull), {position[0], position[1], position[2]}, {}};
    const auto mins = model.xyz(0), maxs = model.xyz(12);
    // Allow for the expanded hull and the padding around BSP model bounds.
    for (int i = 0; i < 3; ++i) {
        require(mins[i] <= maxs[i], "Invalid BSP model bounds.");
        result.bounds.mins[i] = mins[i] + result.origin[i] - 64;
        result.bounds.maxs[i] = maxs[i] + result.origin[i] + 64;
    }
    return result;
}

struct FlightTree {
    struct Branch {
        int cell = -1;
        ClipPlane plane{};
        std::array<int, 2> children{};
        Polygon separator;
    };

    const ClipTree& tree;
    const std::vector<FlightModel>& models;
    FlightGraph& graph;
    int hull;
    std::vector<Branch> branches;
    std::size_t visits = 0;

    int partition(std::size_t modelIndex, int index, const ConvexVolume& volume, int depth) {
        require(depth < 512 && ++visits <= 8000000, "Flight collision tree is too complex or cyclic.");
        if (volume.empty()) return -1;
        if (index < 0) {
            if (modelIndex == 0 ? !traversable(index) : index == solidContents) return -1;
            const auto bounds = boundsOf(volume);
            while (++modelIndex < models.size()) {
                if (bounds.overlaps(models[modelIndex].bounds))
                    return partition(modelIndex, models[modelIndex].root, volume, depth + 1);
            }
            const auto leaf = int(branches.size());
            Branch branch;
            branch.cell = int(graph.cells.size());
            branches.push_back(std::move(branch));
            graph.cells.emplace_back(volume, hull);
            return leaf;
        }

        require(std::size_t(index) < tree.nodes.size(), "Invalid flight collision hull root.");
        const auto& node = tree.nodes[index];
        auto plane = tree.planes[node.plane];
        plane.dist += dot(plane.normal, models[modelIndex].origin);
        const auto [front, back] = volumeSides(volume, plane);
        if (!(front && back)) return partition(modelIndex, node.children[back], volume, depth + 1);

        Polygon separator;
        const auto frontChild = partition(modelIndex, node.children[0], cutVolume(volume, plane, &separator), depth + 1);
        const auto backChild = partition(modelIndex, node.children[1], cutVolume(volume, plane.reversed()), depth + 1);
        if (frontChild < 0 && backChild < 0) return -1;
        const auto branch = int(branches.size());
        branches.push_back({-1, plane, {frontChild, backChild}, std::move(separator)});
        return branch;
    }

    // Restrict each split face to the navigable cells touching both sides of it.
    void connect(const Polygon& opening, std::array<int, 2> sides, Point normal) {
        if (opening.size() < 3 || sides[0] < 0 || sides[1] < 0) return;
        require(++visits <= 8000000, "Flight portal graph is too complex.");
        for (int side = 0; side < 2; ++side) {
            const auto& branch = branches[sides[side]];
            if (branch.cell >= 0) continue;
            bool front = false, back = false;
            for (auto point : opening) {
                const auto distance = branch.plane.distance(point);
                front |= distance > volumeEpsilon;
                back |= distance < -volumeEpsilon;
            }
            if (front && back) {
                sides[side] = branch.children[0];
                connect(clip(opening, branch.plane, volumeEpsilon), sides, normal);
                sides[side] = branch.children[1];
                connect(clip(opening, branch.plane.reversed(), volumeEpsilon), sides, normal);
            } else {
                if (!front && !back) back = (dot(branch.plane.normal, normal) < 0) != (side == 1);
                sides[side] = branch.children[back];
                connect(opening, sides, normal);
            }
            return;
        }
        const auto area = polygonNormal(opening);
        if (dot(area, area) <= hullEpsilon * hullEpsilon) return;
        Point center{};
        for (auto point : opening) center = add(center, point, 1.0 / opening.size());
        graph.link(branches[sides[0]].cell, branches[sides[1]].cell, center, opening, normal);
    }

    void connectHulls(int sourceCell, int branchIndex, const ConvexVolume& volume) {
        if (branchIndex < 0 || volume.empty()) return;
        require(++visits <= 8000000, "Flight hull overlap graph is too complex.");
        const auto& branch = branches[branchIndex];
        if (branch.cell >= 0) {
            if (measureVolume(volume) <= volumeEpsilon) return;
            Point center{};
            std::size_t count = 0;
            for (const auto& face : volume) for (auto point : face) {
                center = add(center, point);
                ++count;
            }
            const auto position = asVector(add({}, center, 1.0 / count));
            const auto rounded = asPoint(position.data());
            if (graph.cells[sourceCell].contains(rounded) && graph.cells[branch.cell].contains(rounded))
                graph.link(sourceCell, branch.cell, rounded);
            return;
        }
        const auto [front, back] = volumeSides(volume, branch.plane);
        if (front && back) {
            connectHulls(sourceCell, branch.children[0], cutVolume(volume, branch.plane));
            connectHulls(sourceCell, branch.children[1], cutVolume(volume, branch.plane.reversed()));
        } else if (front || back) {
            connectHulls(sourceCell, branch.children[back], volume);
        }
    }

    void build() {
        const int previousCells = int(graph.cells.size());
        const auto& world = models.front();
        const int root = partition(0, world.root, boxVolume(world.bounds.mins, world.bounds.maxs), 0);
        for (const auto& branch : branches)
            if (branch.cell < 0) connect(branch.separator, branch.children, branch.plane.normal);
        for (int cell = 0; cell < previousCells; ++cell)
            connectHulls(cell, root, graph.cells[cell].faces);
    }
};

void FlightGraph::shorten(std::vector<FlightWaypoint>& path) const {
    if (path.size() < 3) return;

    struct Visit { std::size_t query = 0; double enter = 0; };
    struct Span { int cell; double enter, exit; };
    std::vector<Visit> visits(cells.size());
    std::vector<Span> pending;
    std::size_t query = 0;
    const int hull = cells[path.front().cell].hull;
    const auto canFlyDirect = [&](const FlightWaypoint& from, const FlightWaypoint& to) {
        if (from.cell == to.cell) return true;
        ++query;
        pending.clear();
        const auto start = cells[from.cell].segmentInterval(from.position, to.position);
        if (!start) return false;
        pending.push_back({from.cell, 0, start->second});
        visits[from.cell] = {query, 0};

        // Cover the segment in order through portal-linked cells. A mere edge or point contact
        // between cells cannot connect two spans.
        for (std::size_t i = 0; i < pending.size(); ++i) {
            const auto span = pending[i];
            if (span.cell == to.cell && span.exit == 1) return true;
            for (const auto outgoing : cells[span.cell].exits) {
                const auto& portal = portals[outgoing/2];
                const int neighbor = portal.cells[1-outgoing%2];
                if (cells[neighbor].hull != hull) continue;
                auto& visit = visits[neighbor];
                if (visit.query == query && visit.enter <= span.enter) continue;
                const auto interval = cells[neighbor].segmentInterval(from.position, to.position);
                if (!interval) continue;
                const auto [lo, hi] = *interval;
                const auto enter = std::max(span.enter, lo);
                if (enter > std::min(span.exit, hi) || (visit.query == query && visit.enter <= enter)) continue;
                if (!portal.crossesInterior(from.position, to.position)) continue;
                visit = {query, enter};
                pending.push_back({neighbor, enter, hi});
            }
        }
        return false;
    };

    if (canFlyDirect(path.front(), path.back())) {
        path.erase(path.begin() + 1, path.end() - 1);
        return;
    }

    // Find the shortest subsequence of the A* waypoints that can be joined by straight segments.
    const auto last = path.size() - 1;
    std::vector<double> remaining(path.size());
    std::vector<std::size_t> next(last);
    const auto length = [&](std::size_t a, std::size_t b) {
        return std::sqrt(squaredDistance(path[a].position, path[b].position));
    };
    for (std::size_t from = last; from-- > 0;) {
        next[from] = from + 1;
        remaining[from] = length(from, from + 1) + remaining[from + 1];
        for (std::size_t to = from == 0 ? last - 1 : last; to > from + 1; --to) {
            const double distance = length(from, to) + remaining[to];
            if (distance > remaining[from] || (distance == remaining[from] && to < next[from])) continue;
            if (!canFlyDirect(path[from], path[to])) continue;
            remaining[from] = distance;
            next[from] = to;
            if (to == last) break;
        }
    }
    std::size_t count = 1;
    for (std::size_t i = next[0];; i = next[i]) {
        path[count++] = path[i];
        if (i == last) break;
    }
    path.resize(count);
}

bool FlightGraph::route(Point start, Point end, int preferred, int fallback, double maxShortfall,
                        std::vector<Vector>& points, std::vector<int>* segmentHulls) const {
    using Cost = std::pair<double, double>; // Fallback distance, then total distance.
    using Entry = std::pair<Cost, int>;
    constexpr double infinity = std::numeric_limits<double>::infinity();
    const auto allowed = [&](int hull) { return hull == preferred || hull == fallback; };
    const auto extend = [&](Cost cost, double distance, int cell) {
        if (cells[cell].hull != preferred) cost.first += distance;
        cost.second += distance;
        return cost;
    };

    // Each directed portal is a state. Also seed every allowed cell that contains the start.
    const int firstStart = 2 * int(portals.size());
    std::vector<int> starts;
    for (int i = 0; i < int(cells.size()); ++i)
        if (allowed(cells[i].hull) && cells[i].bounds.distance(start) <= volumeEpsilon * volumeEpsilon &&
            cells[i].contains(start))
            starts.push_back(i);
    if (starts.empty()) return false;
    const auto position = [&](int state) { return state >= firstStart ? start : portals[state/2].center; };
    const auto cellFor = [&](int state) {
        return state >= firstStart ? starts[state-firstStart] : portals[state/2].cells[1-state%2];
    };
    const auto priority = [&](Cost cost, Point p) {
        cost.second += std::sqrt(squaredDistance(p, end));
        return cost;
    };

    std::vector<Cost> costs(firstStart + starts.size(), {infinity, infinity});
    std::vector<int> previous(costs.size(), -1);
    struct Endpoint { bool checked = false; std::optional<Point> point; };
    std::vector<Endpoint> nearest(cells.size());
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;
    for (int state = firstStart; state < int(costs.size()); ++state) {
        costs[state] = {0, 0};
        open.emplace(priority(costs[state], start), state);
    }
    int bestState = -1;
    Point bestPoint{};
    double bestGap = maxShortfall * maxShortfall;
    Cost bestCost{infinity, infinity};
    while (!open.empty()) {
        const auto [estimate, state] = open.top();
        open.pop();
        if (bestGap == 0 && estimate >= bestCost) break;
        const Point pos = position(state);
        if (estimate > priority(costs[state], pos)) continue;
        const int cell = cellFor(state);
        if (cells[cell].bounds.distance(end) <= bestGap + volumeEpsilon * volumeEpsilon) {
            auto& endpoint = nearest[cell];
            if (!endpoint.checked) endpoint = {true, cells[cell].closestOutput(end)};
            if (endpoint.point) {
                const auto point = *endpoint.point;
                const double gap = squaredDistance(point, end);
                const auto cost = extend(costs[state], std::sqrt(squaredDistance(pos, point)), cell);
                if (gap < bestGap || (gap == bestGap && cost < bestCost)) {
                    bestGap = gap;
                    bestCost = cost;
                    bestPoint = point;
                    bestState = state;
                }
            }
        }
        for (const auto next : cells[cell].exits) {
            if (!allowed(cells[cellFor(next)].hull)) continue;
            const Point waypoint = position(next);
            const auto cost = extend(costs[state], std::sqrt(squaredDistance(pos, waypoint)), cell);
            if (cost >= costs[next]) continue;
            costs[next] = cost;
            previous[next] = state;
            open.emplace(priority(cost, waypoint), next);
        }
    }
    if (bestState < 0) return false;

    std::vector<int> states;
    for (int state = bestState; state >= 0; state = previous[state]) states.push_back(state);
    std::reverse(states.begin(), states.end());
    std::vector<FlightWaypoint> run{{start, cellFor(states.front())}};
    points.push_back(asVector(start));
    const auto appendRun = [&] {
        shorten(run);
        const int hull = cells[run.front().cell].hull;
        for (const auto& waypoint : run) {
            const auto p = asVector(waypoint.position);
            if (p == points.back()) continue;
            points.push_back(p);
            if (segmentHulls) segmentHulls->push_back(hull);
        }
    };
    for (std::size_t i = 1; i < states.size(); ++i) {
        const int before = cellFor(states[i-1]), after = cellFor(states[i]);
        const auto crossing = position(states[i]);
        if (cells[before].hull != cells[after].hull) {
            run.push_back({crossing, before});
            appendRun();
            run.clear();
        }
        run.push_back({crossing, after});
    }
    run.push_back({bestPoint, cellFor(bestState)});
    appendRun();
    return true;
}

} // namespace

struct Navigation::Data {
    FlightGraph graph;
};

Navigation::Navigation() = default;
Navigation::~Navigation() = default;
Navigation::Navigation(Navigation&&) noexcept = default;
Navigation& Navigation::operator=(Navigation&&) noexcept = default;

bool Navigation::loadMap(const fs::path& mapName, std::string* error, DynamicBrush extraDynamic) {
    if (error) error->clear();
    data.reset();
    try {
        require(!mapName.empty(), "Specify a BSP map name.");
        auto path = mapName;
        if (path.extension().empty()) path += ".bsp";
        const auto bytes = readFile(path);
        const auto lumps = bspLumps(bytes);
        const auto tree = readClipTree(lumps);
        const auto entities = readEntities(lumps[0]);
        std::vector<std::pair<View, Vector>> brushes{{lumps[14].record(0, 64), {}}};
        for (const auto& entity : entities) {
            const auto model = field(entity, "model");
            if (model.empty() || model.front() != '*') continue;
            if (!blocksNavigation(entity, lower(field(entity, "classname")), extraDynamic)) continue;
            unsigned index = 0;
            std::istringstream number(model.substr(1));
            if (number >> index && index > 0)
                brushes.emplace_back(lumps[14].record(index, 64), parseOrigin(entity));
        }
        auto next = std::make_unique<Data>();
        for (int hull = 1; hull <= 3; ++hull) {
            std::vector<FlightModel> models;
            models.reserve(brushes.size());
            for (const auto& brush : brushes) models.push_back(flightModel(brush.first, brush.second, hull));
            FlightTree{tree, models, next->graph, hull, {}}.build();
        }
        data = std::move(next);
        return true;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
}

bool Navigation::findPath(const float from[3], const float to[3], int preferredHull, int fallbackHull,
                          float maxShortfall, std::vector<Vector>& points, std::vector<int>* segmentHulls) const {
    const auto start = from ? asPoint(from) : Point{};
    const auto end = to ? asPoint(to) : Point{};
    points.clear();
    if (segmentHulls) segmentHulls->clear();
    const auto validHull = [](int hull) { return hull >= 1 && hull <= 3; };
    const auto finitePoint = [](Point p) {
        return std::all_of(p.begin(), p.end(), [](double value) { return std::isfinite(value); });
    };
    if (!data || !from || !to || !finitePoint(start) || !finitePoint(end) ||
        !validHull(preferredHull) || !validHull(fallbackHull) ||
        !std::isfinite(maxShortfall) || maxShortfall < 0) return false;
    return data->graph.route(start, end, preferredHull, fallbackHull, maxShortfall, points, segmentHulls);
}

} // namespace flightnav

