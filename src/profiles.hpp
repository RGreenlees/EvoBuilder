#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace evo {
inline constexpr int defaultBrightness = 50;
inline constexpr std::uint32_t disabledMovementFlag = 1u << 31;
inline constexpr int unwalkableAreaId = 60;

using ProfileColor = std::array<unsigned char, 3>;

struct FlagDefinition {
    std::uint32_t mask;
    std::string name, technicalName;
    ProfileColor color;
    bool teleport = false;
};
struct AreaDefinition {
    int id;
    std::string name, technicalName;
    std::uint32_t flags;
    ProfileColor color;
};
struct ConnectionDefinition {
    int id;
    std::string name;
    int area;
    std::uint32_t flags;
    bool allowBidirectional = true;
};
struct MeshType {
    std::string name = "Nav Mesh", technicalName = "NAV_MESH_NEW";
    float radius = 16, standingHeight = 72, crouchingHeight = 32, maxStep = 18, maxSlope = 50;
};
struct AgentDefinition {
    std::string name = "Base Player", technicalName = "NAV_PROFILE_PLAYER";
    int mesh = 0;
    std::uint32_t flags = 127;
    std::array<float, 64> costs;
    AgentDefinition() { costs.fill(1); }
};
struct HintDefinition {
    std::uint32_t mask;
    std::string name, technicalName;
};
struct NavigationProfile {
    std::string magic = "TSET";
    int version = 1;
    std::vector<FlagDefinition> flags;
    std::vector<AreaDefinition> areas;
    std::vector<ConnectionDefinition> connections;
    std::vector<MeshType> meshes;
    std::vector<AgentDefinition> agents;
    std::vector<HintDefinition> hints;
};

NavigationProfile defaultNavigationProfile();
std::string navigationProblem(const NavigationProfile& navigation);

struct MapBuildChoices {
    std::uint64_t fingerprint = 0;
    std::map<int, bool> entities;
};

struct Profile {
    std::string name;
    std::filesystem::path modDirectory;
    std::filesystem::path file;
    int brightness = defaultBrightness;
    NavigationProfile navigation = defaultNavigationProfile();
    std::map<std::string, MapBuildChoices> buildChoices;
    const std::map<int, bool>& choicesFor(const std::string& bsp, std::uint64_t fingerprint) const;
};

std::filesystem::path profileDirectory(const char* applicationDirectory);
std::vector<Profile> loadProfiles(const std::filesystem::path& directory);
std::string profileProblem(const Profile& profile);
void saveProfile(const std::filesystem::path& directory, Profile& profile);
void saveProfileBrightness(const Profile& profile);
void saveProfileBuildChoice(Profile& profile, const std::string& bsp, std::uint64_t fingerprint, int entity, bool included);
}
