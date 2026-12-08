#include "renderer.hpp"
#include "profiles.hpp"
#include "profile_editor.hpp"
#include "navmesh.hpp"
#include "navtools.hpp"
#include <nfd.h>
#include <raymath.h>
#include <rlgl.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
constexpr int sidebar = 260;
constexpr Color panel{29, 35, 42, 255}, background{17, 22, 27, 255}, surface{43, 51, 61, 255};
constexpr Color text{230, 236, 240, 255}, muted{157, 172, 184, 255}, line{61, 73, 84, 255};
constexpr Color accent{108, 216, 188, 255}, warning{245, 186, 121, 255};

Font uiFont;
float letterSpacing(int size) {
    return uiFont.texture.id == GetFontDefault().texture.id ? std::max(1.f, size / 10.f) : 0.4f;
}
void label(const std::string& s, int x, int y, int size, Color color) {
    DrawTextEx(uiFont, s.c_str(), {float(x), float(y)}, float(size), letterSpacing(size), color);
}
void centered(const std::string& s, int x, int y, int size, Color color) {
    int width = int(MeasureTextEx(uiFont, s.c_str(), float(size), letterSpacing(size)).x);
    label(s, x - width / 2, y, size, color);
}
void clipped(const std::string& s, int x, int y, int width, int size, Color color) {
    BeginScissorMode(x, y, width, size + 4);
    label(s, x, y, size, color);
    EndScissorMode();
}
bool hover(Rectangle rect) { return CheckCollisionPointRec(GetMousePosition(), rect); }

void button(Rectangle rect, const std::string& title, bool enabled = true) {
    DrawRectangleRec(rect, enabled && hover(rect) ? line : surface);
    clipped(title, int(rect.x) + 10, int(rect.y) + 8, int(rect.width) - 20, 16, enabled ? text : muted);
}

void radio(Rectangle rect, const std::string& title, bool selected, bool enabled = true) {
    if (enabled && hover(rect)) DrawRectangleRec(rect, surface);
    const int x = int(rect.x) + 9, y = int(rect.y + rect.height / 2);
    DrawCircleLines(x, y, 6, enabled ? accent : muted);
    if (selected) DrawCircle(x, y, 3, enabled ? accent : muted);
    clipped(title, x + 16, y - 9, int(rect.width) - 28, 16, enabled ? text : muted);
}

void surfacePalette(Rectangle bounds, const evo::NavigationProfile& profile, int& marker, int& scroll, bool click) {
    constexpr int rowHeight = 28;
    label("Surface area", int(bounds.x), int(bounds.y), 15, muted);
    const auto disabled = std::find_if(profile.areas.begin(), profile.areas.end(), [](const auto& area) {
        return area.id == evo::unwalkableAreaId;
    });
    const auto disabledColor = disabled == profile.areas.end() ? evo::ProfileColor{10, 10, 10} : disabled->color;
    struct Choice { int area; std::string name; evo::ProfileColor color; };
    std::vector<Choice> choices{{0, "Clear", {148, 148, 148}}, {evo::unwalkableAreaId, "Disabled", disabledColor}};
    for (const auto& area : profile.areas) {
        if (area.id == evo::unwalkableAreaId) continue;
        choices.push_back({area.id, area.name, area.color});
    }
    bounds.y += 23;
    bounds.height -= 23;
    const int visible = std::min(int(choices.size()), std::max(0, int(bounds.height) / rowHeight));
    if (!visible) return;
    if (hover(bounds)) scroll -= int(std::round(GetMouseWheelMove()));
    scroll = std::clamp(scroll, 0, int(choices.size()) - visible);
    for (int i = 0; i < visible; ++i) {
        const auto& choice = choices[scroll + i];
        const Rectangle r{bounds.x, bounds.y + i * rowHeight, bounds.width - 6, rowHeight};
        if (click && hover(r)) marker = choice.area;
        radio({r.x, r.y, r.width - 23, r.height}, choice.name, marker == choice.area);
        const Rectangle swatch{r.x + r.width - 19, r.y + 6, 16, 16};
        DrawRectangleRec(swatch, {choice.color[0], choice.color[1], choice.color[2], 255});
        DrawRectangleLinesEx(swatch, 1, muted);
    }
    if (visible < int(choices.size())) {
        const float scale = (visible * rowHeight) / float(choices.size());
        DrawRectangle(int(bounds.x + bounds.width) - 3, int(bounds.y + scroll * scale), 3, int(visible * scale), accent);
    }
}

std::vector<std::string> wrapText(const std::string& message, int width, int size) {
    std::vector<std::string> lines;
    std::string lineText, word;
    std::istringstream words(message);
    while (words >> word) {
        auto next = lineText.empty() ? word : lineText + " " + word;
        if (!lineText.empty() && MeasureTextEx(uiFont, next.c_str(), float(size), letterSpacing(size)).x > width) {
            lines.push_back(std::move(lineText));
            lineText = std::move(word);
        } else lineText = std::move(next);
    }
    if (!lineText.empty()) lines.push_back(std::move(lineText));
    return lines;
}

void editName(std::string& name, bool& replace) {
    const bool control = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    if (control && IsKeyPressed(KEY_A)) replace = true;
    if (control && IsKeyPressed(KEY_V)) {
        if (const char* clipboard = GetClipboardText(); clipboard && *clipboard) {
            if (replace) name.clear();
            for (; *clipboard; ++clipboard)
                if (static_cast<unsigned char>(*clipboard) >= 32 && *clipboard != 127) name += *clipboard;
            replace = false;
        }
    }
    for (int key = GetCharPressed(); key > 0; key = GetCharPressed()) {
        if (key < 32 || key == 127) continue;
        if (replace) name.clear();
        replace = false;
        int length = 0;
        const char* bytes = CodepointToUTF8(key, &length);
        name.append(bytes, length);
    }
    if (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) {
        if (replace) name.clear();
        else if (!name.empty()) {
            auto tail = name.size() - 1;
            while (tail && (static_cast<unsigned char>(name[tail]) & 0xc0) == 0x80) --tail;
            name.resize(tail);
        }
        replace = false;
    }
}

void browseModFolder(fs::path& directory, std::string& error) {
    if (NFD_Init() != NFD_OKAY) {
        error = "Could not open the system folder picker.";
        TraceLog(LOG_WARNING, "Folder picker: %s", NFD_GetError());
        return;
    }

    const auto initial = directory.u8string();
    nfdpickfolderu8args_t args{};
    args.defaultPath = initial.empty() ? nullptr : initial.c_str();
#ifdef _WIN32
    args.parentWindow = {NFD_WINDOW_HANDLE_TYPE_WINDOWS, GetWindowHandle()};
#endif
    nfdu8char_t* path = nullptr;
    const auto result = NFD_PickFolderU8_With(&path, &args);
    std::unique_ptr<nfdu8char_t, decltype(&NFD_FreePathU8)> chosen(path, NFD_FreePathU8);
    if (result == NFD_ERROR) {
        error = "Could not open the system folder picker.";
        TraceLog(LOG_WARNING, "Folder picker: %s", NFD_GetError());
    }
    if (result == NFD_OKAY) {
        directory = fs::u8path(chosen.get());
        error.clear();
    }
    chosen.reset();
    NFD_Quit();
}

std::optional<evo::Profile> chooseProfile(const fs::path& directory, const fs::path& previous) {
    const auto profiles = evo::loadProfiles(directory);
    int selected = profiles.empty() ? -1 : 0;
    for (int i = 0; i < int(profiles.size()); ++i)
        if (profiles[i].file == previous) selected = i;

    constexpr int visibleRows = 8, rowHeight = 37;
    const int maxFirst = std::max(0, int(profiles.size()) - visibleRows);
    int first = std::clamp(selected - visibleRows + 1, 0, maxFirst);
    std::optional<evo::Profile> draft;
    bool nameFocused = false, replaceName = false;
    std::string error;

    while (!WindowShouldClose()) {
        const int x = (GetScreenWidth() - 680) / 2, y = (GetScreenHeight() - 454) / 2;
        const Rectangle card{float(x), float(y), 680, 454};
        const Rectangle list{card.x + 20, card.y + 99, 230, visibleRows * rowHeight};
        const Rectangle create{list.x, card.y + 401, list.width, 34};
        const Rectangle nameField{card.x + 274, card.y + 143, 386, 34};
        const Rectangle browse{card.x + 274, card.y + 267, 158, 34};
        const Rectangle navigation{card.x + 274, card.y + 312, 234, 34};
        const Rectangle secondary{card.x + 416, card.y + 401, 80, 34};
        const Rectangle primary{card.x + 506, card.y + 401, 154, 34};
        const auto row = [&](int i) {
            return Rectangle{list.x, list.y + i * rowHeight, list.width, static_cast<float>(rowHeight - 3)};
        };
        const bool click = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);

        if (hover(list))
            first = std::clamp(first - int(std::round(GetMouseWheelMove())), 0, maxFirst);
        if (draft && (IsKeyPressed(KEY_ESCAPE) || (click && hover(secondary)))) {
            draft.reset();
            error.clear();
        } else if (click && hover(create)) {
            if (!draft) {
                draft = evo::Profile{};
                nameFocused = true;
                replaceName = false;
                error.clear();
            }
        } else if (draft) {
            if (click) nameFocused = hover(nameField);
            if (nameFocused) editName(draft->name, replaceName);
            if (click && hover(browse)) browseModFolder(draft->modDirectory, error);
            if (click && hover(navigation)) evo::editNavigationProfile(*draft, uiFont);
            const bool submit = (click && hover(primary)) || (nameFocused && IsKeyPressed(KEY_ENTER));
            if (submit && !draft->modDirectory.empty()) {
                try {
                    evo::saveProfile(directory, *draft);
                    return draft;
                } catch (const std::exception& e) {
                    error = e.what();
                }
            }
        } else {
            if (click && hover(list)) {
                const int index = int((GetMouseY() - list.y) / rowHeight);
                if (first + index < int(profiles.size()) && hover(row(index))) {
                    selected = first + index;
                    error.clear();
                }
            }
            if (selected >= 0 && click && hover(secondary)) {
                draft = profiles[selected];
                nameFocused = true;
                replaceName = false;
                error.clear();
            }
            if (selected >= 0 && ((click && hover(primary)) || IsKeyPressed(KEY_ENTER))) {
                error = evo::profileProblem(profiles[selected]);
                if (error.empty()) return profiles[selected];
            }
        }

        BeginDrawing();
        ClearBackground(background);
        DrawRectangleRec(card, panel);
        DrawRectangleLinesEx(card, 1, line);
        label("Profile Management", x + 20, y + 17, 27, text);
        DrawLine(x + 20, y + 58, x + 660, y + 58, line);
        DrawLine(x + 262, y + 72, x + 262, y + 435, line);
        label("Saved profiles", x + 20, y + 73, 17, muted);
        if (profiles.empty()) label("No saved profiles", x + 20, y + 107, 16, muted);
        for (int i = 0; i < visibleRows && first + i < int(profiles.size()); ++i) {
            const auto rect = row(i);
            button(rect, profiles[first + i].name, !draft);
            if (first + i == selected) DrawRectangleLinesEx(rect, 1, accent);
        }
        if (maxFirst) {
            const auto track = list.height / float(profiles.size());
            DrawRectangle(int(list.x + list.width) + 4, int(list.y + first * track), 3,
                          std::max(4, int(visibleRows * track)), accent);
        }
        button(create, "New Profile", !draft);

        const evo::Profile* profile = draft ? &*draft : selected < 0 ? nullptr : &profiles[selected];
        if (profile) {
            clipped(draft ? (draft->file.empty() ? "New profile" : "Edit profile") : profile->name,
                    x + 274, y + 75, 386, 23, text);
            if (draft) {
                label("Profile name", x + 274, y + 120, 16, muted);
                DrawRectangleRec(nameField, surface);
                DrawRectangleLinesEx(nameField, 1, nameFocused ? accent : line);
                const auto width = MeasureTextEx(uiFont, draft->name.c_str(), 16, letterSpacing(16)).x;
                BeginScissorMode(x + 284, y + 150, 366, 23);
                const int nameX = x + 284 - std::max(0, int(width) - 362);
                if (nameFocused && replaceName) DrawRectangle(x + 284, y + 150, 366, 21, line);
                label(draft->name, nameX, y + 151, 16, text);
                if (nameFocused && !replaceName && int(GetTime() * 2) % 2 == 0)
                    DrawRectangle(nameX + int(width) + 2, y + 152, 1, 17, accent);
                EndScissorMode();
            }
            label("Mod directory", x + 274, y + 199, 16, muted);
            if (profile->modDirectory.empty()) {
                label("No folder selected", x + 274, y + 226, 16, muted);
            } else {
                const auto path = profile->modDirectory.u8string();
                const auto width = int(std::ceil(MeasureTextEx(uiFont, path.c_str(), 16, letterSpacing(16)).x));
                if (width > 386) {
                    label("...", x + 274, y + 226, 16, muted);
                    BeginScissorMode(x + 294, y + 226, 366, 20);
                    label(path, x + 660 - width, y + 226, 16, text);
                    EndScissorMode();
                } else label(path, x + 274, y + 226, 16, text);
            }
            if (draft) {
                button(browse, "Browse...");
                button(navigation, "Navigation settings");
            }
            button(secondary, draft ? "Cancel" : "Edit");
            button(primary, draft ? "Save & Use" : "Use Profile", !profile->modDirectory.empty());
            clipped(error, x + 274, y + 365, 386, 15, warning);
        } else {
            label("Create a profile to choose your mod folder.", x + 274, y + 103, 16, muted);
        }
        EndDrawing();
    }
    return {};
}

struct Camera {
    Vector3 eye{};
    float yaw = 0, pitch = 0;
    Vector3 forward() const {
        return {std::cos(pitch) * std::cos(yaw), std::sin(pitch), -std::cos(pitch) * std::sin(yaw)};
    }
    Camera3D view() const {
        return {eye, Vector3Add(eye, forward()), {0, 1, 0}, 70, CAMERA_PERSPECTIVE};
    }
    void setHome(const evo::Map& map) {
        if (map.spawn) {
            eye = evo::renderPoint(map.spawn->position);
            yaw = map.spawn->yaw * DEG2RAD;
            pitch = 0;
        } else {
            const auto a = evo::renderPoint(map.mins), b = evo::renderPoint(map.maxs);
            auto center = Vector3Scale(Vector3Add(a, b), 0.5f);
            float span = std::max(2.f, Vector3Distance(a, b));
            yaw = 45 * DEG2RAD;
            pitch = -30 * DEG2RAD;
            eye = Vector3Subtract(center, Vector3Scale(forward(), span));
        }
    }
    void move() {
        auto mouse = GetMouseDelta();
        yaw -= mouse.x * 0.0025f;
        pitch = std::clamp(pitch - mouse.y * 0.0025f, -1.55f, 1.55f);
        auto direction = forward();
        auto right = Vector3Normalize(Vector3CrossProduct(direction, {0, 1, 0}));
        auto step = Vector3Add(Vector3Scale(direction, float(IsKeyDown(KEY_W) - IsKeyDown(KEY_S))),
                               Vector3Scale(right, float(IsKeyDown(KEY_D) - IsKeyDown(KEY_A))));
        step.y += float(IsKeyDown(KEY_E) - IsKeyDown(KEY_Q));
        auto speed = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT) ? 18.f : 4.5f;
        eye = Vector3Add(eye, Vector3Scale(Vector3Normalize(step), speed * std::min(GetFrameTime(), 0.1f)));
    }
};

Font loadFont() {
    for (const char* path : {"C:/Windows/Fonts/segoeui.ttf",
                             "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                             "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                             "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf"}) {
        if (FileExists(path)) {
            auto font = LoadFontEx(path, 38, nullptr, 0);
            if (IsFontValid(font)) {
                SetTextureFilter(font.texture, TEXTURE_FILTER_BILINEAR);
                return font;
            }
        }
    }
    return GetFontDefault();
}

void viewer() {
    const auto directory = evo::profileDirectory(GetApplicationDirectory());
    auto profile = chooseProfile(directory, {});
    if (!profile) return;
    auto maps = evo::listMaps(profile->modDirectory / "maps");
    int selected = -1, firstRow = 0;
    bool open = false, baked = true, flying = false;
    bool hullOpen = false;
    int hull = 0;
    const std::array<std::string, 4> hullNames{"None", "Hull 1", "Hull 2", "Hull 3"};
    std::string hullStatus;
    int savedBrightness = profile->brightness;
    bool draggingBrightness = false;
    bool brightnessSaveFailed = false;
    Camera camera, home;
    std::unique_ptr<evo::Scene> scene;
    evo::BuildGeometry geometry;
    evo::Navigation nav;
    evo::NavTools tools;
    const std::array toolModes{evo::NavTool::View, evo::NavTool::Paint, evo::NavTool::Test, evo::NavTool::Links,
                               evo::NavTool::Volumes, evo::NavTool::Hints};
    const std::array<std::string, 6> toolNames{"View Navmesh", "Mark Surfaces", "Test Navmesh", "Create Off-Mesh Links",
                                               "Modify Nav Mesh", "Place Nav Hints"};
    auto activeTool = evo::NavTool::View;
    int meshIndex = 0, firstMesh = 0;
    std::vector<int> builtSurfaces;
    std::vector<int> bspSurfaces;
    std::vector<bool> bspIncluded;
    fs::path navFile;
    std::string navStatus;
    bool navFailed = false;
    int selectedEntity = evo::noEntity;
    std::uint64_t bspFingerprint = 0;
    int paintArea = 0, paintScroll = 0;
    std::string error, failedFile;
    std::size_t faces = 0, missingTextures = 0;
    std::vector<std::string> missingWads;
    RenderTexture2D target{};

    auto resetTools = [&] {
        meshIndex = firstMesh = 0;
        tools.reset();
        tools.select(activeTool);
    };
    auto generateMesh = [&] {
        const auto input = geometry.selected(scene->mapEntities(), &profile->navigation);
        auto surfaces = geometry.exportSurfaces(builtSurfaces);
        nav.build(input, profile->navigation);
        builtSurfaces = std::move(surfaces);
        resetTools();
        navStatus = "Generated from " + std::to_string(input.size()) + " triangles.";
    };
    auto loadMesh = [&] {
        auto surfaces = bspSurfaces;
        std::optional<evo::NavBuildSettings> settings;
        evo::Navigation loaded;
        loaded.load(navFile, surfaces, profile->navigation, geometry.firstAmbiguousSurface, &settings);
        if (settings) {
            if (settings->bspFingerprint != bspFingerprint || settings->entities.size() != bspIncluded.size())
                throw std::runtime_error("Saved editing settings belong to a different BSP revision.");
            for (const auto& [triangle, area] : settings->surfaceMarks) {
                if (triangle >= geometry.triangles.size())
                    throw std::runtime_error("Navigation file contains a surface mark outside this BSP.");
                if (area != evo::unwalkableAreaId &&
                    std::none_of(profile->navigation.areas.begin(), profile->navigation.areas.end(),
                                 [marked = area](const auto& definition) { return definition.id == marked; }))
                    throw std::runtime_error("Saved surface marks use area ID " + std::to_string(area) +
                                             ", which is missing from the active profile.");
            }
        }
        auto restoredSurfaces = bspSurfaces;
        std::vector<int> included(bspIncluded.size(), -1);
        nav = std::move(loaded);
        builtSurfaces = std::move(surfaces);
        geometry.surfaceTypes = std::move(restoredSurfaces);
        const auto count = geometry.applySurfaces(builtSurfaces);
        // Some textures are always illusionary. Use the other faces to
        // recover brush inclusion from the legacy per-triangle surface table.
        for (const auto& tri : geometry.triangles) {
            if (tri.entity == evo::noEntity || tri.surfaceIndex < 0 || std::size_t(tri.surfaceIndex) >= count ||
                tri.defaultSurface == 62) continue;
            included[tri.entity] = std::max(included[tri.entity], int(geometry.surfaceTypes[tri.surfaceIndex] != 62));
        }
        bool selectionDiffers = false;
        for (int id = 0; id < int(included.size()); ++id) {
            const bool fromFile = included[id] < 0 ? bspIncluded[id] : included[id] != 0;
            const bool keep = settings ? settings->entities[id] != 0 : fromFile;
            selectionDiffers |= keep != fromFile;
            included[id] = keep == fromFile ? -1 : int(keep);
            scene->setIncluded(id, keep);
        }
        for (auto& tri : geometry.triangles) {
            tri.markedArea = 0;
            if (tri.surfaceIndex >= 0 && tri.entity != evo::noEntity && included[tri.entity] >= 0)
                geometry.surfaceTypes[tri.surfaceIndex] = included[tri.entity] ? tri.defaultSurface : 62;
        }
        if (settings)
            for (const auto& [triangle, area] : settings->surfaceMarks) geometry.triangles[triangle].markedArea = area;
        resetTools();
        navStatus = "Loaded " + navFile.filename().u8string();
        if (selectionDiffers) navStatus += ". Regenerate to apply saved entity choices.";
    };
    auto saveMesh = [&] {
        evo::NavBuildSettings settings;
        settings.bspFingerprint = bspFingerprint;
        settings.entities.reserve(scene->mapEntities().size());
        for (const auto& entity : scene->mapEntities()) settings.entities.push_back(entity.included);
        for (std::size_t i = 0; i < geometry.triangles.size(); ++i)
            if (geometry.triangles[i].markedArea) settings.surfaceMarks.emplace(i, geometry.triangles[i].markedArea);
        fs::create_directories(navFile.parent_path());
        nav.save(navFile, builtSurfaces, &settings);
        navStatus = "Saved " + navFile.filename().u8string();
    };

    auto persistBrightness = [&] {
        if (profile->brightness == savedBrightness) return;
        try {
            evo::saveProfileBrightness(*profile);
            savedBrightness = profile->brightness;
            brightnessSaveFailed = false;
        } catch (const std::exception& e) {
            profile->brightness = savedBrightness;
            brightnessSaveFailed = true;
            TraceLog(LOG_WARNING, "Brightness: %s", e.what());
        }
    };

    auto updateHull = [&] {
        hullStatus.clear();
        if (!scene) return;
        try {
            auto triangles = hull ? evo::loadCollisionHull(maps[selected], hull) : std::vector<evo::Vec3>{};
            scene->setHull(triangles);
            if (hull && triangles.empty()) hullStatus = "No collision surfaces";
        } catch (const std::exception& e) {
            scene->setHull({});
            hullStatus = "Could not display hull";
            TraceLog(LOG_WARNING, "Collision hull %d: %s", hull, e.what());
        }
    };

    auto select = [&](int index) {
        open = false;
        try {
            const auto& modDirectory = profile->modDirectory;
            auto map = evo::loadMap(maps[index], modDirectory, modDirectory.parent_path() / "valve");
            auto freshSurfaces = map.build.surfaceTypes;
            std::vector<bool> freshInclusion;
            freshInclusion.reserve(map.entities.size());
            for (const auto& entity : map.entities) freshInclusion.push_back(entity.included);
            auto next = std::make_unique<evo::Scene>();
            next->upload(map);
            home.setHome(map);
            camera = home;
            faces = map.faces;
            missingTextures = map.missingTextures;
            missingWads = std::move(map.missingWads);
            scene = std::move(next);
            geometry = std::move(map.build);
            bspSurfaces = std::move(freshSurfaces);
            bspIncluded = std::move(freshInclusion);
            bspFingerprint = map.bspFingerprint;
            nav.clear();
            builtSurfaces.clear();
            activeTool = evo::NavTool::View;
            resetTools();
            navStatus.clear();
            navFile = modDirectory / "navmeshes" / maps[index].filename().replace_extension(".nav");
            selected = index;
            selectedEntity = evo::noEntity;
            error.clear();
            updateHull();
        } catch (const std::exception& e) {
            error = e.what();
            failedFile = maps[index].filename().u8string();
            TraceLog(LOG_WARNING, "%s: %s", failedFile.c_str(), error.c_str());
        }
    };

    while (!WindowShouldClose()) {
        int w = GetScreenWidth(), h = GetScreenHeight();
        int viewWidth = std::max(1, w - 2 * sidebar);
        constexpr int selectionHeight = 125;
        const Rectangle viewport{float(sidebar), 0, float(viewWidth), float(h)};
        const Rectangle selectionPanel{viewport.x, float(h - selectionHeight), viewport.width, selectionHeight};
        const Rectangle buildToggle{selectionPanel.x + 14, selectionPanel.y + 80, 156, 34};
        const Rectangle selector{16, 116, sidebar - 32, 32};
        const Rectangle switchProfile{float(w - sidebar + 16), 16, sidebar - 32, 36};
        const Rectangle bakedButton{16, 182, 110, 32}, brightButton{130, 182, 114, 32};
        constexpr int trackStart = 22, trackEnd = sidebar - 22, trackY = 252;
        const Rectangle slider{16, trackY - 12, sidebar - 32, 24};
        const Rectangle hullSelector{16, 293, sidebar - 32, 32};
        constexpr int listY = 148, rowH = 32;
        const Rectangle hullList{16, 325, sidebar - 32, float(hullNames.size() * rowH)};
        const Rectangle generate{16, 347, sidebar - 32, 34}, save{16, 387, 110, 34}, load{134, 387, 110, 34};
        const auto canLoad = [&] {
            std::error_code ec;
            return scene && fs::is_regular_file(navFile, ec);
        };
        const int meshRows = std::min(nav.meshCount(), std::max(1, (h - 590) / 25));
        firstMesh = std::clamp(firstMesh, 0, nav.meshCount() - meshRows);
        const Rectangle meshList{16, 452, sidebar - 32, float(meshRows * 25)};
        const auto meshRow = [&](int i) { return Rectangle{16, meshList.y + i * 25, meshList.width, 25}; };
        const auto toolRow = [&](int i) { return Rectangle{switchProfile.x, 58.f + i * 28, switchProfile.width, 28}; };
        const auto toolEnabled = [&](evo::NavTool mode) {
            return mode == evo::NavTool::View ||
                (scene && (nav.meshCount() || mode == evo::NavTool::Volumes || mode == evo::NavTool::Hints ||
                           mode == evo::NavTool::Paint));
        };
        const Rectangle options{switchProfile.x, 238, switchProfile.width, float(h - 252)};
        int rows = std::min(int(maps.size()), std::max(1, (h - listY - 16) / rowH));
        firstRow = std::clamp(firstRow, 0, int(maps.size()) - rows);
        Rectangle list{16, listY, sidebar - 32, float(rows * rowH)};
        bool click = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
        const bool dropdownWasOpen = open || hullOpen;
        if (!flying && click && hover(switchProfile)) {
            persistBrightness();
            const auto previous = profile->file;
            scene.reset();
            nav.clear();
            activeTool = evo::NavTool::View;
            resetTools();
            geometry = {};
            navStatus.clear();
            navFile.clear();
            selectedEntity = evo::noEntity;
            if (target.id) UnloadRenderTexture(target);
            target = {};
            profile = chooseProfile(directory, previous);
            if (!profile) break;
            savedBrightness = profile->brightness;
            brightnessSaveFailed = false;
            maps = evo::listMaps(profile->modDirectory / "maps");
            selected = -1;
            firstRow = 0;
            paintArea = paintScroll = 0;
            open = hullOpen = draggingBrightness = false;
            error.clear();
            hullStatus.clear();
            continue;
        }
        if (hullOpen) {
            if (IsKeyPressed(KEY_ESCAPE) || click) hullOpen = false;
            if (click && hover(hullList)) {
                const int choice = std::min(int(hullNames.size()) - 1, (GetMouseY() - int(hullList.y)) / rowH);
                if (choice != hull) {
                    hull = choice;
                    updateHull();
                }
            }
        } else if (open) {
            if (hover(list)) {
                int wheel = int(std::round(GetMouseWheelMove()));
                firstRow = std::clamp(firstRow - wheel, 0, int(maps.size()) - rows);
            }
            if (IsKeyPressed(KEY_ESCAPE)) open = false;
            if (click) {
                if (hover(list)) select(std::min(int(maps.size()) - 1, firstRow + (GetMouseY() - listY) / rowH));
                else open = false;
            }
        } else if (!flying) {
            if (activeTool == evo::NavTool::Paint && IsKeyPressed(KEY_ESCAPE)) {
                activeTool = evo::NavTool::View;
                tools.select(activeTool);
            }
            if (click && ((scene && hover(generate)) || (nav.meshCount() && hover(save)) || (hover(load) && canLoad()))) {
                try {
                    navFailed = false;
                    if (hover(generate)) generateMesh();
                    else if (hover(load)) loadMesh();
                    else saveMesh();
                    error.clear();
                } catch (const std::exception& e) {
                    navFailed = true;
                    navStatus = e.what();
                    TraceLog(LOG_WARNING, "Navmesh: %s", e.what());
                }
            }
            if (nav.meshCount() && activeTool != evo::NavTool::Paint) {
                if (hover(meshList)) {
                    firstMesh = std::clamp(firstMesh - int(std::round(GetMouseWheelMove())), 0, nav.meshCount() - meshRows);
                    if (click) {
                        meshIndex = firstMesh + std::clamp((GetMouseY() - int(meshList.y)) / 25, 0, meshRows - 1);
                        selectedEntity = evo::noEntity;
                    }
                }
            }
            for (int i = 0; click && i < int(toolModes.size()); ++i) {
                if (toolEnabled(toolModes[i]) && hover(toolRow(i))) {
                    activeTool = toolModes[i];
                    tools.select(activeTool);
                    selectedEntity = evo::noEntity;
                }
            }
            if (click && hover(hullSelector)) hullOpen = true;
            if (click && hover(selector) && !maps.empty()) {
                open = true;
                firstRow = std::clamp(selected, 0, int(maps.size()) - rows);
            }
            if (click && hover(bakedButton)) baked = true;
            if (click && hover(brightButton)) baked = false;
            if (baked && click && hover(slider)) {
                draggingBrightness = true;
                brightnessSaveFailed = false;
            }
            if (!draggingBrightness && scene && GetMouseX() >= sidebar && GetMouseX() < w - sidebar &&
                IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)) {
                DisableCursor();
                flying = true;
            }
        }
        if (draggingBrightness) {
            if (baked && IsMouseButtonDown(MOUSE_BUTTON_LEFT) && IsWindowFocused()) {
                profile->brightness = std::clamp(int(std::lround(100.f * (GetMouseX() - trackStart) /
                                                               (trackEnd - trackStart))), 0, 100);
            } else {
                draggingBrightness = false;
                persistBrightness();
            }
        }
        if (flying) {
            if (!IsMouseButtonDown(MOUSE_BUTTON_RIGHT) || !IsWindowFocused() || IsKeyPressed(KEY_ESCAPE)) {
                EnableCursor();
                flying = false;
            } else camera.move();
        }
        if (click && !flying && scene && hover(viewport) &&
            (activeTool != evo::NavTool::Paint || !dropdownWasOpen)) {
            if (selectedEntity != evo::noEntity && hover(selectionPanel)) {
                if (hover(buildToggle)) {
                    const bool include = !scene->entity(selectedEntity).included;
                    scene->setIncluded(selectedEntity, include);
                    geometry.setIncluded(selectedEntity, include);
                    navStatus = nav.meshCount() ? "Build selection changed. Regenerate to apply. Save .nav to keep the edit."
                                                : "Build selection changed. Generate and save .nav to keep the edit.";
                    navFailed = false;
                }
            } else {
                auto mouse = GetMousePosition();
                mouse.x -= viewport.x;
                const auto ray = GetScreenToWorldRayEx(mouse, camera.view(), viewWidth, h);
                if (activeTool == evo::NavTool::Paint) {
                    if (const auto hit = scene->pickBuildTriangle(ray, geometry)) {
                        auto& triangle = geometry.triangles[hit->triangle];
                        if (triangle.markedArea != paintArea) {
                            triangle.markedArea = paintArea;
                            navStatus = nav.meshCount() ? "Surface mark changed. Regenerate to apply. Save .nav to keep the edit."
                                                        : "Surface mark changed. Generate and save .nav to keep the edit.";
                            navFailed = false;
                        }
                    }
                } else if (activeTool != evo::NavTool::View && !IsKeyDown(KEY_LEFT_ALT) && !IsKeyDown(KEY_RIGHT_ALT)) {
                    selectedEntity = evo::noEntity;
                    const bool shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
                    auto hit = activeTool == evo::NavTool::Links
                        ? evo::pickNavmeshSurface(ray, nav.mesh(meshIndex))
                        : scene->pickBuildSurface(ray, geometry);
                    // Older links can have detached endpoints. Allow deleting them from the BSP surface.
                    if (!hit && shift && activeTool == evo::NavTool::Links) hit = scene->pickBuildSurface(ray, geometry);
                    if (hit) {
                        try {
                            tools.click(*hit, shift, nav, profile->navigation, meshIndex);
                        } catch (const std::exception& e) {
                            navFailed = true;
                            navStatus = e.what();
                        }
                    }
                } else {
                    const int picked = scene->pick(ray);
                    selectedEntity = picked == selectedEntity ? evo::noEntity : picked;
                }
            }
        }
        if (scene && IsKeyPressed(KEY_R)) camera = home;

        const bool painting = activeTool == evo::NavTool::Paint;
        if (scene && w > 2 * sidebar && h > 0) {
            if (target.texture.width != viewWidth || target.texture.height != h) {
                if (target.id) UnloadRenderTexture(target);
                target = LoadRenderTexture(viewWidth, h);
            }
            BeginTextureMode(target);
            ClearBackground(background);
            const auto view = camera.view();
            BeginMode3D(view);
            if (painting) {
                try {
                    scene->drawMarkedSurfaces(geometry, profile->navigation);
                } catch (const std::exception& e) {
                    navStatus = "Could not draw Mark Surfaces. " + std::string(e.what());
                    navFailed = true;
                    activeTool = evo::NavTool::View;
                    tools.select(activeTool);
                }
            } else {
                scene->draw(baked, profile->brightness / 100.f, view);
                scene->drawHull();
                tools.draw3D(nav, profile->navigation, meshIndex);
                if (selectedEntity != evo::noEntity) scene->drawSelection(selectedEntity);
            }
            EndMode3D();
            EndTextureMode();
        }
        BeginDrawing();
        ClearBackground(background);
        int cx = sidebar + viewWidth / 2;
        if (scene && target.id) {
            DrawTextureRec(target.texture, {0, 0, float(viewWidth), -float(h)}, {float(sidebar), 0}, WHITE);
            if (!painting && activeTool != evo::NavTool::View)
                tools.drawLabels(camera.view(), viewport, uiFont, nav, profile->navigation, meshIndex);
        } else {
            BeginScissorMode(sidebar, 0, viewWidth, h);
            centered(maps.empty() ? "No BSP files found" : "Select a map", cx, h / 2 - 30,
                     viewWidth < 250 ? 23 : 28, text);
            centered(maps.empty() ? "Check the mod's maps folder." : "Choose a BSP from the map list.",
                     cx, h / 2 + 12, viewWidth < 250 ? 14 : 16, muted);
            EndScissorMode();
        }
        if (!error.empty()) {
            DrawRectangle(sidebar, 0, viewWidth, 64, surface);
            clipped("Could not open " + failedFile, sidebar + 16, 9, viewWidth - 32, 17, warning);
            clipped(error, sidebar + 16, 34, viewWidth - 32, 16, text);
        }
        if (selectedEntity != evo::noEntity) {
            const auto& entity = scene->entity(selectedEntity);
            const int x = int(selectionPanel.x) + 14, y = int(selectionPanel.y);
            DrawRectangleRec(selectionPanel, panel);
            DrawLine(int(selectionPanel.x), y, int(selectionPanel.x + selectionPanel.width), y, line);
            clipped("Type: " + (entity.type.empty() ? "None" : entity.type), x, y + 10, viewWidth - 28, 17, text);
            clipped("Name: " + (entity.name.empty() ? "None" : entity.name), x, y + 34, viewWidth - 28, 16, text);
            clipped("Targetname: " + (entity.targetName.empty() ? "none" : entity.targetName),
                    x, y + 55, viewWidth - 28, 16, text);
            button(buildToggle, entity.included ? "Exclude in Build" : "Include in Build");
        }
        DrawRectangle(0, 0, sidebar, h, panel);
        DrawLine(sidebar - 1, 0, sidebar - 1, h, line);
        DrawRectangle(w - sidebar, 0, sidebar, h, panel);
        DrawLine(w - sidebar, 0, w - sidebar, h, line);
        button(switchProfile, "Switch Profile");
        for (int i = 0; i < int(toolModes.size()); ++i)
            radio(toolRow(i), toolNames[i], activeTool == toolModes[i], toolEnabled(toolModes[i]));
        if (scene && activeTool != evo::NavTool::View) {
            DrawLine(int(options.x), 231, w - 16, 231, line);
            if (painting) surfacePalette(options, profile->navigation, paintArea, paintScroll,
                                         click && !flying && !dropdownWasOpen);
            else tools.panel(options, uiFont, nav, profile->navigation, meshIndex);
        }
        label("EvoBuilder", 16, 16, 27, text);
        DrawLine(16, 52, 244, 52, line);
        auto dropdown = [&](Rectangle rect, const std::string& title, bool active) {
            DrawRectangleRec(rect, active && hover(rect) ? line : surface);
            int y = int(rect.y);
            clipped(title, 26, y + 7, 185, 17, active ? text : muted);
            DrawLine(222, y + 16, 227, y + 21, accent);
            DrawLine(227, y + 21, 232, y + 16, accent);
        };
        label("Profile", 16, 62, 16, muted);
        clipped(profile->name, 74, 62, sidebar - 90, 16, text);
        label("Map", 16, 93, 16, muted);
        dropdown(selector, selected < 0 ? "Choose a BSP" : maps[selected].filename().u8string(), !maps.empty());
        label("Lighting", 16, 160, 16, muted);
        DrawRectangleRec(bakedButton, baked ? accent : surface);
        DrawRectangleRec(brightButton, baked ? surface : accent);
        centered("Baked", 71, 190, 16, baked ? panel : text);
        centered("Full-bright", 187, 190, 16, baked ? text : panel);
        label(brightnessSaveFailed ? "Brightness save failed" : "Brightness", 16, 224, 16, brightnessSaveFailed ? warning : muted);
        const int brightness = baked ? profile->brightness : evo::defaultBrightness;
        centered(std::to_string(brightness) + "%", 221, 224, 16, baked ? text : muted);
        int thumb = trackStart + int(std::lround((trackEnd - trackStart) * brightness / 100.f));
        DrawRectangle(trackStart, trackY - 2, trackEnd - trackStart, 4, line);
        if (baked) DrawRectangle(trackStart, trackY - 2, thumb - trackStart, 4, accent);
        DrawCircle(thumb, trackY, 6, baked ? (draggingBrightness || hover(slider) ? text : accent) : muted);
        label("Collision Hull", 16, 272, 16, muted);
        dropdown(hullSelector, hullNames[hull], true);
        DrawLine(16, 336, 244, 336, line);
        button(generate, nav.meshCount() ? "Regenerate Navmesh" : "Generate Navmesh", bool(scene));
        button(save, "Save .nav", nav.meshCount() > 0);
        button(load, "Load .nav", canLoad());
        int infoY = 435;
        if (nav.meshCount() && !painting) {
            label("Display mesh", 16, 431, 15, muted);
            for (int i = 0; i < meshRows; ++i)
                radio(meshRow(i), profile->navigation.meshes[firstMesh + i].name, meshIndex == firstMesh + i);
            if (meshRows < nav.meshCount())
                DrawRectangle(241, int(meshList.y + firstMesh * meshList.height / nav.meshCount()), 3,
                              int(meshRows * meshList.height / nav.meshCount()), accent);
            infoY = int(meshList.y + meshList.height) + 8;
        }
        if (scene) {
            label(hullStatus.empty() ? std::to_string(faces) + " faces" : hullStatus,
                  16, infoY, 16, hullStatus.empty() ? muted : warning);
            if (missingTextures) label(std::to_string(missingTextures) + " missing textures", 16, infoY + 22, 16, warning);
            if (!missingWads.empty()) {
                label("Unavailable WADs", 16, infoY + 44, 16, warning);
                int y = infoY + 65;
                for (const auto& name : missingWads) {
                    if (y + 20 >= h - 104) break;
                    clipped(name, 16, y, 228, 15, muted);
                    y += 22;
                }
            }
        }
        DrawLine(16, h - 100, 244, h - 100, line);
        label("Hold right mouse to fly", 16, h - 91, 16, text);
        label("WASD move     Q / E down / up", 16, h - 68, 14, muted);
        label("Shift fast          R reset view", 16, h - 47, 14, muted);
        if (scene && activeTool != evo::NavTool::View && !painting)
            label("Alt-click to select an entity", 16, h - 26, 14, muted);
        if (scene && (!navStatus.empty() || activeTool != evo::NavTool::View)) {
            const auto status = wrapText(navStatus, viewWidth - 20, 15);
            const auto help = wrapText(painting ? "Choose an area, then click a triangle. Clear removes its mark. Esc exits." : tools.help(),
                                       viewWidth - 20, 15);
            const int bottom = selectedEntity == evo::noEntity ? h : h - selectionHeight;
            const int barHeight = 10 + 20 * int(status.size() + help.size());
            int y = bottom - barHeight + 5;
            DrawRectangle(sidebar, bottom - barHeight, viewWidth, barHeight, Fade(panel, 0.94f));
            for (const auto& row : status) {
                clipped(row, sidebar + 10, y, viewWidth - 20, 15, navFailed ? warning : text);
                y += 20;
            }
            for (const auto& row : help) {
                clipped(row, sidebar + 10, y, viewWidth - 20, 15, muted);
                y += 20;
            }
        }
        if (open) {
            DrawRectangleRec(list, surface);
            for (int i = 0; i < rows; ++i) {
                Rectangle row{list.x, float(listY + i * rowH), list.width, rowH};
                if (hover(row)) DrawRectangleRec(row, line);
                clipped(maps[firstRow+i].filename().u8string(), 26, int(row.y) + 7, 204, 16,
                        firstRow+i == selected ? accent : text);
            }
            if (rows < int(maps.size())) {
                auto track = list.height / float(maps.size());
                DrawRectangle(240, int(list.y + firstRow * track), 3, std::max(4, int(rows * track)), accent);
            }
        }
        if (hullOpen) {
            for (std::size_t i = 0; i < hullNames.size(); ++i)
                button({hullList.x, hullList.y + i * rowH, hullList.width, rowH}, hullNames[i]);
        }
        EndDrawing();
    }
    if (profile) persistBrightness();
    if (flying) EnableCursor();
    if (target.id) UnloadRenderTexture(target);
}
}

int main() {
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_VSYNC_HINT);
    InitWindow(1200, 760, "EvoBuilder");
    if (!IsWindowReady()) return 1;
    SetWindowMinSize(740, 680);
    SetExitKey(KEY_NULL);
    SetTargetFPS(60);
    uiFont = loadFont();
    viewer();
    if (uiFont.texture.id != GetFontDefault().texture.id) UnloadFont(uiFont);
    CloseWindow();
}
