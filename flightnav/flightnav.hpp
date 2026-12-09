#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace flightnav {

using Vector = std::array<float, 3>;
using DynamicBrush = bool (*)(std::string_view classname);

class Navigation {
public:
    Navigation();
    ~Navigation();
    Navigation(Navigation&&) noexcept;
    Navigation& operator=(Navigation&&) noexcept;

    // Loads a GoldSrc BSP30 path. Appends .bsp when the name has no extension.
    // The optional filter recognizes additional moving brush classes for a mod.
    bool loadMap(const std::filesystem::path& mapName, std::string* error = nullptr,
                 DynamicBrush extraDynamic = nullptr);

    // Coordinates are unscaled GoldSrc world XYZ. Hulls must be in [1, 3].
    // Returns true if the last point is within maxShortfall of to, inclusive.
    // On failure both outputs are cleared. On success segmentHulls[i], if requested,
    // is the hull to use from points[i] to points[i+1].
    bool findPath(const float from[3], const float to[3], int preferredHull, int fallbackHull,
                  float maxShortfall, std::vector<Vector>& points,
                  std::vector<int>* segmentHulls = nullptr) const;

private:
    struct Data;
    std::unique_ptr<Data> data;
};
}
