#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace evo {
inline constexpr int defaultBrightness = 50;

struct Profile {
    std::string name;
    std::filesystem::path modDirectory;
    std::filesystem::path file;
    int brightness = defaultBrightness;
};

std::filesystem::path profileDirectory(const char* applicationDirectory);
std::vector<Profile> loadProfiles(const std::filesystem::path& directory);
std::string profileProblem(const Profile& profile);
void saveProfile(const std::filesystem::path& directory, Profile& profile);
void saveProfileBrightness(const Profile& profile);
}
