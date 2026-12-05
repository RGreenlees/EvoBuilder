#include "profiles.hpp"
#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <fstream>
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
    return {};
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

    YAML::Emitter yaml;
    yaml << YAML::BeginMap << YAML::Key << "name" << YAML::Value << YAML::DoubleQuoted << profile.name
         << YAML::Key << "mod_directory" << YAML::Value << YAML::DoubleQuoted << modDirectory.u8string()
         << YAML::Key << "brightness" << YAML::Value << profile.brightness
         << YAML::EndMap;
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
}

void saveProfileBrightness(const Profile& profile) {
    ProfileSave staging(profile.file.parent_path());
    if (!fs::is_regular_file(fs::symlink_status(profile.file)))
        throw std::runtime_error("The active profile file is missing.");

    YAML::Node yaml;
    {
        std::ifstream input(profile.file, std::ios::binary);
        if (!input) throw std::runtime_error("Could not read the active profile.");
        yaml = YAML::Load(input);
    }
    if (!yaml.IsMap() || !yaml["name"].IsScalar() || !yaml["mod_directory"].IsScalar())
        throw std::runtime_error("The active profile file is invalid.");
    yaml["brightness"] = profile.brightness;
    YAML::Emitter output;
    output << yaml;
    writeProfileYaml(staging, output, profile.file);
}
}
