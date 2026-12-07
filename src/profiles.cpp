#include "profiles.hpp"
#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace evo {
namespace {
namespace fs = std::filesystem;
constexpr int fallConnectionId = 4;

std::string lower(std::string value) {
    for (char& c : value)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return value;
}

std::string profileStem(const std::string& name) {
    constexpr std::string_view invalidCharacters = R"(<>:"/\|?*)";
    std::string stem;
    for (unsigned char c : name) {
        if (c >= 32 && c != 127 && invalidCharacters.find(c) == std::string_view::npos)
            stem += static_cast<char>(c);
    }
    const auto last = stem.find_last_not_of(" .");
    if (last == std::string::npos) return {};
    stem.resize(last + 1);

    // Windows reserves these device names even when they have an extension.
    auto device = lower(stem.substr(0, stem.find('.')));
    device.erase(device.find_last_not_of(' ') + 1);
    if (device == "con" || device == "prn" || device == "aux" || device == "nul") return {};
    const auto suffix = device.size() > 3 ? device.substr(3) : std::string{};
    if ((device.compare(0, 3, "com") == 0 || device.compare(0, 3, "lpt") == 0) &&
        ((suffix.size() == 1 && suffix[0] >= '1' && suffix[0] <= '9') ||
         suffix == u8"\u00b9" || suffix == u8"\u00b2" || suffix == u8"\u00b3"))
        return {};
    return stem;
}

bool hasDirectory(const fs::path& path) {
    std::error_code ec;
    return path.is_absolute() && path.native().find(fs::path::value_type{}) == fs::path::string_type::npos &&
           fs::is_directory(path, ec);
}

fs::path normalizedDirectory(const fs::path& path) {
    auto normalized = path.lexically_normal();
    if (normalized.has_relative_path() && !normalized.has_filename())
        normalized = normalized.parent_path();
    return normalized;
}

// Keep unfinished YAML out of discovery and release the save lock if the app exits.
class ProfileSave {
public:
    explicit ProfileSave(const fs::path& directory) : staged(directory / ".evobuilder-profile.tmp") {
#ifdef _WIN32
        const auto lockFile = directory / ".evobuilder-profile.lock";
        lock = CreateFileW(lockFile.c_str(), GENERIC_WRITE | DELETE, 0, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (lock == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Could not start a profile save beside the app.");
#else
        lock = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (lock == -1)
            throw std::runtime_error("Could not open the application directory.");
        if (::flock(lock, LOCK_EX | LOCK_NB) != 0) {
            ::close(lock);
            throw std::runtime_error("Could not start a profile save beside the app.");
        }
#endif
    }

    ProfileSave(const ProfileSave&) = delete;
    ProfileSave& operator=(const ProfileSave&) = delete;

    ~ProfileSave() {
        std::error_code ec;
        fs::remove(staged, ec);
#ifdef _WIN32
        CloseHandle(lock);
#else
        ::close(lock);
#endif
    }

    std::ofstream open() const {
        std::error_code ec;
        fs::remove(staged, ec);
        if (ec) throw std::runtime_error("Could not clear the unfinished profile save.");
        return std::ofstream(staged, std::ios::binary);
    }

    const fs::path& file() const { return staged; }

private:
    fs::path staged;
#ifdef _WIN32
    HANDLE lock;
#else
    int lock;
#endif
};

void writeProfileYaml(const ProfileSave& staging, const YAML::Emitter& yaml, const fs::path& destination) {
    if (!yaml.good()) throw std::runtime_error("Could not encode the profile.");
    auto output = staging.open();
    output << yaml.c_str() << '\n';
    output.close();
    if (!output) throw std::runtime_error("Could not write the profile beside the app.");

    std::error_code ec;
    fs::rename(staging.file(), destination, ec);
    if (ec) throw std::runtime_error("Could not save the profile beside the app.");
}

YAML::Node readProfileYaml(const fs::path& file) {
    if (!fs::is_regular_file(fs::symlink_status(file)))
        throw std::runtime_error("The active profile file is missing.");
    std::ifstream input(file, std::ios::binary);
    if (!input) throw std::runtime_error("Could not read the active profile.");
    auto yaml = YAML::Load(input);
    if (!yaml.IsMap() || !yaml["name"].IsScalar() || !yaml["mod_directory"].IsScalar())
        throw std::runtime_error("The active profile file is invalid.");
    return yaml;
}

std::map<std::string, MapBuildChoices> decodeBuildChoices(const YAML::Node& yaml) {
    std::map<std::string, MapBuildChoices> choices;
    if (!yaml || !yaml.IsMap()) return choices;
    for (const auto& entry : yaml) {
        if (!entry.first.IsScalar() || !entry.second.IsMap()) continue;
        const auto entities = entry.second["entities"];
        const auto fingerprint = entry.second["fingerprint"].as<std::uint64_t>(0);
        if (!entities || !entities.IsMap()) continue;
        auto& map = choices[entry.first.Scalar()];
        map.fingerprint = fingerprint;
        for (const auto& entity : entities) {
            const int id = entity.first.as<int>(-1);
            if (id < 0) continue;
            try {
                map.entities[id] = entity.second.as<bool>();
            } catch (const YAML::BadConversion&) {
                // Ignore an unreadable preference without dropping the profile.
            }
        }
    }
    return choices;
}

YAML::Node encodeBuildChoices(const std::map<std::string, MapBuildChoices>& choices) {
    YAML::Node yaml(YAML::NodeType::Map);
    for (const auto& [bsp, map] : choices) {
        auto entry = yaml[bsp];
        entry["fingerprint"] = map.fingerprint;
        entry["entities"] = YAML::Node(YAML::NodeType::Map);
        for (const auto& [id, included] : map.entities) entry["entities"][id] = included;
    }
    return yaml;
}

YAML::Node encodeColor(ProfileColor color) {
    YAML::Node rgb;
    rgb.SetStyle(YAML::EmitterStyle::Flow);
    for (const auto channel : color) rgb.push_back(int(channel));
    return rgb;
}

YAML::Node encodeNavigation(const NavigationProfile& nav) {
    YAML::Node yaml;
    yaml["magic"] = nav.magic;
    yaml["version"] = nav.version;
    for (auto key : {"flags", "areas", "connections", "meshes", "agents", "hints"})
        yaml[key] = YAML::Node(YAML::NodeType::Sequence);
    for (const auto& f : nav.flags) {
        YAML::Node item;
        item["mask"] = f.mask;
        item["name"] = f.name;
        item["technical_name"] = f.technicalName;
        item["color"] = encodeColor(f.color);
        item["teleport"] = f.teleport;
        yaml["flags"].push_back(item);
    }
    for (const auto& a : nav.areas) {
        YAML::Node item;
        item["id"] = a.id;
        item["name"] = a.name;
        item["technical_name"] = a.technicalName;
        item["flags"] = a.flags;
        item["color"] = encodeColor(a.color);
        yaml["areas"].push_back(item);
    }
    for (const auto& c : nav.connections) {
        YAML::Node item;
        item["id"] = c.id;
        item["name"] = c.name;
        item["area"] = c.area;
        item["flags"] = c.flags;
        item["allow_bidirectional"] = c.allowBidirectional;
        yaml["connections"].push_back(item);
    }
    for (const auto& m : nav.meshes) {
        YAML::Node item;
        item["name"] = m.name;
        item["technical_name"] = m.technicalName;
        item["radius"] = m.radius;
        item["standing_height"] = m.standingHeight;
        item["crouching_height"] = m.crouchingHeight;
        item["max_step"] = m.maxStep;
        item["max_slope"] = m.maxSlope;
        yaml["meshes"].push_back(item);
    }
    for (const auto& a : nav.agents) {
        YAML::Node item;
        item["name"] = a.name;
        item["technical_name"] = a.technicalName;
        item["mesh"] = a.mesh;
        item["flags"] = a.flags;
        item["costs"] = YAML::Node(YAML::NodeType::Map);
        for (size_t i = 0; i < a.costs.size(); ++i)
            if (a.costs[i] != 1.f) item["costs"][int(i)] = a.costs[i];
        yaml["agents"].push_back(item);
    }
    for (const auto& h : nav.hints) {
        YAML::Node item;
        item["mask"] = h.mask;
        item["name"] = h.name;
        item["technical_name"] = h.technicalName;
        yaml["hints"].push_back(item);
    }
    return yaml;
}

ProfileColor decodeColor(const YAML::Node& node) {
    const auto channels = node.as<std::array<int, 3>>();
    ProfileColor color;
    for (size_t i = 0; i < channels.size(); ++i) {
        if (channels[i] < 0 || channels[i] > 255) throw YAML::BadConversion(node.Mark());
        color[i] = static_cast<unsigned char>(channels[i]);
    }
    return color;
}

NavigationProfile decodeNavigation(const YAML::Node& yaml) {
    for (auto key : {"flags", "areas", "connections", "meshes", "agents", "hints"})
        if (!yaml[key].IsSequence()) throw YAML::BadConversion(yaml.Mark());
    NavigationProfile nav;
    nav.magic = yaml["magic"].as<std::string>();
    nav.version = yaml["version"].as<int>();
    for (const auto& n : yaml["flags"])
        nav.flags.push_back({n["mask"].as<uint32_t>(), n["name"].as<std::string>(),
                             n["technical_name"].as<std::string>(), decodeColor(n["color"]), n["teleport"].as<bool>()});
    const auto walk = std::find_if(nav.flags.begin(), nav.flags.end(), [](const auto& flag) { return flag.mask == 1; });
    const auto readMovementFlag = [&](const YAML::Node& field) {
        const auto mask = field.as<uint32_t>();
        if (mask) return mask & (0u - mask);
        if (walk != nav.flags.end()) return walk->mask;
        return nav.flags.empty() ? 0u : nav.flags.front().mask;
    };
    for (const auto& n : yaml["areas"])
        nav.areas.push_back({n["id"].as<int>(), n["name"].as<std::string>(), n["technical_name"].as<std::string>(),
                             readMovementFlag(n["flags"]), decodeColor(n["color"])});
    for (const auto& n : yaml["connections"]) {
        const int id = n["id"].as<int>();
        nav.connections.push_back({id, n["name"].as<std::string>(),
                                   n["area"].as<int>(), readMovementFlag(n["flags"]),
                                   id != fallConnectionId && n["allow_bidirectional"].as<bool>(true)});
    }
    for (const auto& n : yaml["meshes"])
        nav.meshes.push_back({n["name"].as<std::string>(), n["technical_name"].as<std::string>(),
                              n["radius"].as<float>(), n["standing_height"].as<float>(), n["crouching_height"].as<float>(),
                              n["max_step"].as<float>(), n["max_slope"].as<float>()});
    for (const auto& n : yaml["agents"]) {
        AgentDefinition agent;
        agent.name = n["name"].as<std::string>();
        agent.technicalName = n["technical_name"].as<std::string>();
        agent.mesh = n["mesh"].as<int>();
        agent.flags = n["flags"].as<uint32_t>() & ~disabledMovementFlag;
        const auto costs = n["costs"];
        if (!costs.IsMap()) throw YAML::BadConversion(costs.Mark());
        for (const auto& pair : costs) {
            const auto id = pair.first.as<int>();
            if (id < 0 || size_t(id) >= agent.costs.size()) throw YAML::BadConversion(costs.Mark());
            const auto cost = pair.second.as<float>();
            agent.costs[id] = std::isfinite(cost) && cost > 0
                ? std::round(std::clamp(cost, 0.1f, 20.f) * 10) / 10 : cost;
        }
        nav.agents.push_back(std::move(agent));
    }
    for (const auto& n : yaml["hints"])
        nav.hints.push_back({n["mask"].as<uint32_t>(), n["name"].as<std::string>(), n["technical_name"].as<std::string>()});
    return nav;
}

template<class T> bool validNames(const std::vector<T>& definitions) {
    std::set<std::string> technicalNames;
    for (const auto& d : definitions)
        if (d.name.find_first_not_of(" \t\r\n") == std::string::npos ||
            d.technicalName.find_first_not_of(" \t\r\n") == std::string::npos ||
            !technicalNames.insert(d.technicalName).second) return false;
    return true;
}

bool singleBit(uint32_t mask) { return mask && (mask & (mask - 1)) == 0; }
}

NavigationProfile defaultNavigationProfile() {
    NavigationProfile p;
    p.flags = {
        {disabledMovementFlag, "Disabled", "NAV_FLAG_DISABLED", {8, 8, 8}},
        {1, "Walk", "NAV_FLAG_WALK", {0, 192, 255}}, {2, "Crouch", "NAV_FLAG_CROUCH", {9, 130, 150}},
        {4, "Jump", "NAV_FLAG_JUMP", {200, 200, 0}}, {8, "Ladder", "NAV_FLAG_LADDER", {64, 64, 255}},
        {16, "Fall", "NAV_FLAG_FALL", {255, 64, 64}}, {32, "Platform", "NAV_FLAG_PLATFORM", {255, 32, 255}},
        {64, "Teleport", "NAV_FLAG_TELEPORT", {255, 255, 255}, true}
    };
    p.areas = {
        {unwalkableAreaId, "Unwalkable", "NAV_AREA_UNWALKABLE", disabledMovementFlag, {10, 10, 10}},
        {1, "Walk", "NAV_AREA_WALK", 1, {0, 192, 255}}, {2, "Crouch", "NAV_AREA_CROUCH", 2, {9, 130, 150}},
        {3, "Obstructed", "NAV_AREA_OBSTRUCTED", 4, {255, 64, 64}}, {4, "Hazard", "NAV_AREA_HAZARD", 1, {192, 32, 32}},
        {5, "Teleport", "NAV_AREA_TELEPORT", 64, {255, 255, 255}}
    };
    p.connections = {{0, "Walk", 1, 1}, {1, "Crouch", 2, 2}, {2, "Jump", 1, 4}, {3, "Ladder", 1, 8},
                     {fallConnectionId, "Fall", 1, 16, false}, {5, "Platform", 1, 32}, {6, "Teleport", 5, 64}};
    p.meshes.emplace_back();
    auto& player = p.agents.emplace_back();
    player.costs[2] = player.costs[3] = 2;
    player.costs[4] = 10;
    player.costs[5] = 0.1f;
    return p;
}

std::string navigationProblem(const NavigationProfile& p) {
    if (p.magic.size() != 4 || !std::all_of(p.magic.begin(), p.magic.end(), [](char c) { return c >= 32 && c <= 126; }))
        return "File magic must contain four printable ASCII characters.";
    if (p.version < 1) return "File version must be positive.";
    if (p.meshes.empty() || p.agents.empty()) return "Keep at least one mesh type and one agent profile.";
    if (p.meshes.size() > 8) return "A navigation file supports up to eight mesh types.";
    if (!validNames(p.meshes) || !validNames(p.agents) || !validNames(p.areas) ||
        !validNames(p.flags) || !validNames(p.hints))
        return "Enter a name and a unique technical name for each definition in its group.";
    uint32_t knownFlags = 0;
    for (const auto& f : p.flags) {
        if (!singleBit(f.mask) || (knownFlags & f.mask)) return "Each movement flag needs its own bit.";
        knownFlags |= f.mask;
    }
    std::set<int> areas, connections;
    for (const auto& a : p.areas) {
        if (a.id < 1 || a.id > 60 || !areas.insert(a.id).second) return "Area IDs must be unique and between 1 and 60.";
        if (!singleBit(a.flags) || (a.flags & ~knownFlags)) return a.name + " needs one defined movement flag.";
    }
    if (!areas.count(1) || !areas.count(2)) return "The builder needs area IDs 1 (walk) and 2 (crouch).";
    for (const auto& c : p.connections) {
        if (c.name.find_first_not_of(" \t\r\n") == std::string::npos) return "Enter a name for each connection type.";
        if (c.id < 0 || !connections.insert(c.id).second) return "Connection IDs must be unique and nonnegative.";
        if (!areas.count(c.area)) return c.name + " uses an undefined area.";
        if (!singleBit(c.flags) || (c.flags & ~knownFlags)) return c.name + " needs one defined movement flag.";
    }
    for (const auto& m : p.meshes) {
        if (!std::isfinite(m.radius) || !std::isfinite(m.standingHeight) || !std::isfinite(m.crouchingHeight) ||
            !std::isfinite(m.maxStep) || !std::isfinite(m.maxSlope)) return m.name + " needs finite dimensions.";
        if (m.radius < 0 || m.radius > 254) return m.name + " radius must be between 0 and 254 units.";
        if (m.crouchingHeight <= 0 || m.standingHeight < m.crouchingHeight || m.standingHeight > 8192)
            return m.name + " needs 0 < crouching height <= standing height <= 8192 units.";
        if (m.maxStep < 0 || m.maxStep > 8192) return m.name + " step must be between 0 and 8192 units.";
        if (m.maxSlope < 0 || m.maxSlope > 90) return m.name + " slope must be between 0 and 90 degrees.";
    }
    for (const auto& a : p.agents) {
        if (a.mesh < 0 || size_t(a.mesh) >= p.meshes.size()) return a.name + " needs a valid mesh type.";
        if (a.flags & (~knownFlags | disabledMovementFlag)) return a.name + " uses an unavailable movement flag.";
        for (float cost : a.costs)
            if (!std::isfinite(cost) || cost < 0.1f || cost > 20.f)
                return a.name + " needs area costs between 0.1 and 20.";
    }
    uint32_t hints = 0;
    for (const auto& h : p.hints) {
        if (!singleBit(h.mask) || (hints & h.mask)) return "Each hint type needs its own bit.";
        hints |= h.mask;
    }
    return {};
}

fs::path profileDirectory(const char* applicationDirectory) {
#ifdef _WIN32
    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), DWORD(executable.size()));
    if (length && length < executable.size()) {
        executable.resize(length);
        return fs::path(executable).parent_path();
    }
#endif
    return fs::path(applicationDirectory);
}

std::string profileProblem(const Profile& profile) {
    if (profileStem(profile.name).empty()) return "Enter a name that can be used as a filename.";
    if (!hasDirectory(profile.modDirectory)) return "Choose an existing mod directory.";
    return navigationProblem(profile.navigation);
}

const std::map<int, bool>& Profile::choicesFor(const std::string& bsp, std::uint64_t fingerprint) const {
    static const std::map<int, bool> empty;
    const auto it = buildChoices.find(bsp);
    return it != buildChoices.end() && it->second.fingerprint == fingerprint ? it->second.entities : empty;
}

std::vector<Profile> loadProfiles(const fs::path& directory) {
    std::vector<Profile> profiles;
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; it != end; it.increment(ec)) {
        try {
            const auto& file = it->path();
            const auto extension = lower(file.extension().u8string());
            std::error_code entryError;
            if ((extension != ".yaml" && extension != ".yml") ||
                !fs::is_regular_file(it->symlink_status(entryError))) continue;

            std::ifstream input(file, std::ios::binary);
            if (!input) continue;
            const auto yaml = YAML::Load(input);
            if (!yaml.IsMap() || !yaml["name"].IsScalar() || !yaml["mod_directory"].IsScalar()) continue;
            Profile profile{yaml["name"].as<std::string>(),
                            fs::u8path(yaml["mod_directory"].as<std::string>()), file,
                            std::clamp(yaml["brightness"].as<int>(defaultBrightness), 0, 100)};
            if (yaml["navigation"]) profile.navigation = decodeNavigation(yaml["navigation"]);
            profile.buildChoices = decodeBuildChoices(yaml["build_choices"]);
            if (!profileProblem(profile).empty()) continue;
            profile.modDirectory = normalizedDirectory(profile.modDirectory);
            profiles.push_back(std::move(profile));
        } catch (const YAML::Exception&) {
        } catch (const fs::filesystem_error&) {
        }
    }
    std::sort(profiles.begin(), profiles.end(), [](const Profile& a, const Profile& b) {
        if (a.name != b.name) return a.name < b.name;
        return a.file < b.file;
    });
    return profiles;
}

void saveProfile(const fs::path& directory, Profile& profile) {
    if (const auto problem = profileProblem(profile); !problem.empty()) throw std::runtime_error(problem);
    const auto modDirectory = normalizedDirectory(profile.modDirectory);
    const auto destination = directory / fs::u8path(profileStem(profile.name) + ".yaml");
    ProfileSave staging(directory);

    std::error_code ec;
    const auto status = fs::symlink_status(destination, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
        throw std::runtime_error("Could not check the profile filename.");
    auto sameFile = destination == profile.file;
#ifdef _WIN32
    if (!sameFile && fs::is_regular_file(status) && !profile.file.empty()) {
        // A case-only edit can still name the same file on Windows.
        const auto newName = destination.filename().native();
        const auto oldName = profile.file.filename().native();
        sameFile = CompareStringOrdinal(newName.c_str(), -1, oldName.c_str(), -1, TRUE) == CSTR_EQUAL &&
                   fs::equivalent(destination, profile.file, ec);
    }
#endif
    if (fs::exists(status) && (!sameFile || !fs::is_regular_file(status)))
        throw std::runtime_error("That profile filename is already in use. Choose another name.");

    auto choices = profile.buildChoices;
    if (!profile.file.empty()) {
        const auto previous = readProfileYaml(profile.file);
        const auto previousMod = normalizedDirectory(fs::u8path(previous["mod_directory"].as<std::string>()));
        choices = previousMod == modDirectory ? decodeBuildChoices(previous["build_choices"]) : decltype(choices){};
    }
    YAML::Emitter yaml;
    yaml << YAML::BeginMap << YAML::Key << "name" << YAML::Value << YAML::DoubleQuoted << profile.name
         << YAML::Key << "mod_directory" << YAML::Value << YAML::DoubleQuoted << modDirectory.u8string()
         << YAML::Key << "brightness" << YAML::Value << profile.brightness
         << YAML::Key << "navigation" << YAML::Value << encodeNavigation(profile.navigation);
    if (!choices.empty()) yaml << YAML::Key << "build_choices" << YAML::Value << encodeBuildChoices(choices);
    yaml << YAML::EndMap;
    writeProfileYaml(staging, yaml, destination);
    if (!sameFile && !profile.file.empty()) {
        fs::remove(profile.file, ec);
        if (ec) {
            fs::remove(destination, ec);
            throw std::runtime_error("Could not rename the original profile.");
        }
    }
    profile.file = destination;
    profile.modDirectory = modDirectory;
    profile.buildChoices = std::move(choices);
}

void saveProfileBrightness(const Profile& profile) {
    ProfileSave staging(profile.file.parent_path());
    auto yaml = readProfileYaml(profile.file);
    yaml["brightness"] = profile.brightness;
    YAML::Emitter output;
    output << yaml;
    writeProfileYaml(staging, output, profile.file);
}

void saveProfileBuildChoice(Profile& profile, const std::string& bsp, std::uint64_t fingerprint, int entity, bool included) {
    ProfileSave staging(profile.file.parent_path());
    auto yaml = readProfileYaml(profile.file);
    const auto mod = normalizedDirectory(fs::u8path(yaml["mod_directory"].as<std::string>()));
    if (mod != profile.modDirectory) throw std::runtime_error("The profile's mod directory changed.");
    auto choices = decodeBuildChoices(yaml["build_choices"]);
    auto& map = choices[bsp];
    if (map.fingerprint != fingerprint) map = {fingerprint, {}};
    map.entities[entity] = included;
    yaml["build_choices"] = encodeBuildChoices(choices);
    YAML::Emitter output;
    output << yaml;
    writeProfileYaml(staging, output, profile.file);
    profile.buildChoices = std::move(choices);
}
}
