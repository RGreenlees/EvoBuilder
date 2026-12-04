#include "renderer.hpp"
#include <raymath.h>
#include <rlgl.h>
#include <algorithm>
#include <cmath>
#include <memory>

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

struct FolderPicker {
    bool open = false;
    bool replacePath = false;
    fs::path current;
    std::vector<fs::path> folders;
    std::string input, error;
    int first = 0;
    static constexpr int rows = 7, rowHeight = 30;

    void navigate(const fs::path& path) {
        std::error_code ec;
        fs::directory_iterator it(path, ec), end;
        if (ec) {
            error = "Could not open this folder.";
            return;
        }
        current = path.lexically_normal();
        input = current.u8string();
        replacePath = false;
        error.clear();
        folders.clear();
        for (; it != end; it.increment(ec))
            if (it->is_directory(ec)) folders.push_back(it->path());
        std::sort(folders.begin(), folders.end());
        first = 0;
    }

    Rectangle bounds() const {
        return {float(GetScreenWidth() - 600) / 2, float(GetScreenHeight() - 400) / 2, 600, 400};
    }

    std::optional<fs::path> update(bool click) {
        if (IsKeyPressed(KEY_ESCAPE)) { open = false; return {}; }
        auto box = bounds();
        const Rectangle list{box.x + 20, box.y + 110, 560, rows * rowHeight};
        const Rectangle pathField{box.x + 20, box.y + 54, 488, 34};
        if (click && hover(pathField)) replacePath = true;
        const bool control = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
        if (control && IsKeyPressed(KEY_A)) replacePath = true;
        if (control && IsKeyPressed(KEY_V)) {
            if (const char* clipboard = GetClipboardText()) {
                input = clipboard;
                replacePath = false;
            }
        }
        for (int key = GetCharPressed(); key > 0; key = GetCharPressed()) {
            if (replacePath) input.clear();
            replacePath = false;
            int length = 0;
            const char* bytes = CodepointToUTF8(key, &length);
            input.append(bytes, length);
        }
        if (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) {
            if (replacePath) input.clear();
            else if (!input.empty()) {
                std::size_t tail = input.size() - 1;
                while (tail && (static_cast<unsigned char>(input[tail]) & 0xc0) == 0x80) --tail;
                input.resize(tail);
            }
            replacePath = false;
        }
        if (hover(list)) {
            first = std::clamp(first - int(GetMouseWheelMove()), 0,
                               std::max(0, int(folders.size()) + 1 - rows));
            if (click) {
                int index = first + int((GetMouseY() - list.y) / rowHeight);
                if (index == 0 && current.has_parent_path()) navigate(current.parent_path());
                if (index > 0 && index <= int(folders.size())) navigate(folders[index - 1]);
            }
        }
        if (click && hover({box.x + 344, box.y + 348, 96, 34})) open = false;
        const bool go = IsKeyPressed(KEY_ENTER) || (click && hover({box.x + 518, box.y + 54, 62, 34}));
        const bool use = click && hover({box.x + 450, box.y + 348, 130, 34});
        if (!go && !use) return {};
        try {
            auto value = input;
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
                value = value.substr(1, value.size() - 2);
            auto path = fs::u8path(value);
            if (path.is_relative()) path = current / path;
            if (go) navigate(path);
            else {
                std::error_code ec;
                fs::directory_iterator maps(path / "maps", ec);
                if (!ec) {
                    open = false;
                    path = path.lexically_normal();
                    if (path.has_relative_path() && !path.has_filename()) path = path.parent_path();
                    return path;
                }
                error = "Choose a mod folder containing a readable maps subfolder.";
            }
        } catch (const fs::filesystem_error&) {
            error = "Invalid folder path.";
        }
        return {};
    }

    void draw() const {
        auto box = bounds();
        const int x = int(box.x), y = int(box.y);
        DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Fade(BLACK, 0.65f));
        DrawRectangleRec(box, panel);
        DrawRectangleLinesEx(box, 1, line);
        label("Choose a mod folder", x + 20, y + 16, 23, text);
        button({box.x + 20, box.y + 54, 488, 34}, input);
        DrawRectangleLinesEx({box.x + 20, box.y + 54, 488, 34}, 1, replacePath ? accent : line);
        button({box.x + 518, box.y + 54, 62, 34}, "Go");
        for (int row = 0; row < rows && first + row <= int(folders.size()); ++row) {
            const int index = first + row;
            button({box.x + 20, box.y + 110 + row * rowHeight, 560, rowHeight},
                   index == 0 ? "..  Parent folder" : folders[index - 1].filename().u8string());
        }
        clipped(error, x + 20, y + 323, 560, 15, warning);
        button({box.x + 344, box.y + 348, 96, 34}, "Cancel");
        button({box.x + 450, box.y + 348, 130, 34}, "Use Folder");
    }
};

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
    const fs::path directory = fs::path(GetApplicationDirectory());
    auto maps = evo::listMaps(directory);
    int selected = -1, firstRow = 0;
    bool open = false, baked = true, flying = false;
    bool modOpen = false;
    bool hullOpen = false;
    int hull = 0;
    const std::array<std::string, 4> hullNames{"None", "Hull 1", "Hull 2", "Hull 3"};
    std::string hullStatus;
    std::optional<fs::path> modDirectory;
    std::vector<fs::path> recentMods;
    FolderPicker picker;
    int brightness = 50;
    bool draggingBrightness = false;
    Camera camera, home;
    std::unique_ptr<evo::Scene> scene;
    std::string error, failedFile;
    std::size_t faces = 0, missingTextures = 0;
    std::vector<std::string> missingWads;
    RenderTexture2D target{};

    auto setMod = [&](std::optional<fs::path> path) {
        if (path) {
            recentMods.erase(std::remove(recentMods.begin(), recentMods.end(), *path), recentMods.end());
            recentMods.insert(recentMods.begin(), *path);
            if (recentMods.size() > 5) recentMods.pop_back();
        }
        modDirectory = std::move(path);
        maps = evo::listMaps(modDirectory ? *modDirectory / "maps" : directory);
        selected = -1;
        firstRow = 0;
        error.clear();
        hullStatus.clear();
        scene.reset();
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
            auto map = modDirectory
                ? evo::loadMap(maps[index], *modDirectory, modDirectory->parent_path() / "valve")
                : evo::loadMap(maps[index], fs::current_path());
            auto next = std::make_unique<evo::Scene>();
            next->upload(map);
            home.setHome(map);
            camera = home;
            faces = map.faces;
            missingTextures = map.missingTextures;
            missingWads = std::move(map.missingWads);
            scene = std::move(next);
            selected = index;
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
        int viewWidth = std::max(1, w - sidebar);
        const Rectangle modSelector{16, 94, sidebar - 32, 36}, selector{16, 158, sidebar - 32, 36};
        const Rectangle bakedButton{16, 254, 110, 36}, brightButton{130, 254, 114, 36};
        constexpr int trackStart = 22, trackEnd = sidebar - 22, trackY = 338;
        const Rectangle slider{16, trackY - 12, sidebar - 32, 24};
        const Rectangle hullSelector{16, 379, sidebar - 32, 36};
        constexpr int modListY = 132, listY = 196, rowH = 32;
        const Rectangle hullList{16, 417, sidebar - 32, float(hullNames.size() * rowH)};
        const Rectangle modList{16, modListY, sidebar - 32, float((recentMods.size() + 2) * rowH)};
        int rows = std::min(int(maps.size()), std::max(1, (h - listY - 16) / rowH));
        firstRow = std::clamp(firstRow, 0, int(maps.size()) - rows);
        Rectangle list{16, listY, sidebar - 32, float(rows * rowH)};
        bool click = IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
        if (picker.open) {
            if (auto path = picker.update(click)) setMod(std::move(path));
        } else if (modOpen) {
            if (IsKeyPressed(KEY_ESCAPE) || click) modOpen = false;
            if (click && hover(modList)) {
                int index = (GetMouseY() - modListY) / rowH;
                if (index == 0) {
                    picker.open = true;
                    picker.navigate(modDirectory ? *modDirectory : directory);
                } else if (index == 1) setMod(std::nullopt);
                else if (index - 2 < int(recentMods.size())) setMod(recentMods[index - 2]);
            }
        } else if (hullOpen) {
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
            if (click && hover(modSelector)) modOpen = true;
            if (click && hover(hullSelector)) hullOpen = true;
            if (click && hover(selector) && !maps.empty()) {
                open = true;
                firstRow = std::clamp(selected, 0, int(maps.size()) - rows);
            }
            if (click && hover(bakedButton)) baked = true;
            if (click && hover(brightButton)) baked = false;
            if (click && hover(slider)) draggingBrightness = true;
            if (draggingBrightness) {
                brightness = std::clamp(int(std::lround(100.f * (GetMouseX() - trackStart) /
                                                      (trackEnd - trackStart))), 0, 100);
                draggingBrightness = IsMouseButtonDown(MOUSE_BUTTON_LEFT) && IsWindowFocused();
            }
            if (!draggingBrightness && scene && GetMouseX() >= sidebar && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)) {
                DisableCursor();
                flying = true;
            }
        }
        if (flying) {
            if (!IsMouseButtonDown(MOUSE_BUTTON_RIGHT) || !IsWindowFocused() || IsKeyPressed(KEY_ESCAPE)) {
                EnableCursor();
                flying = false;
            } else camera.move();
        }
        if (scene && !picker.open && IsKeyPressed(KEY_R)) camera = home;

        if (scene && w > sidebar && h > 0) {
            if (target.texture.width != viewWidth || target.texture.height != h) {
                if (target.id) UnloadRenderTexture(target);
                target = LoadRenderTexture(viewWidth, h);
            }
            BeginTextureMode(target);
            ClearBackground(background);
            const auto view = camera.view();
            BeginMode3D(view);
            scene->draw(baked, brightness / 100.f, view);
            scene->drawHull();
            EndMode3D();
            EndTextureMode();
        }
        BeginDrawing();
        ClearBackground(background);
        int cx = sidebar + viewWidth / 2;
        if (scene && target.id) {
            DrawTextureRec(target.texture, {0, 0, float(viewWidth), -float(h)}, {float(sidebar), 0}, WHITE);
        } else {
            centered(maps.empty() ? "No BSP files found" : "Select a map", cx, h / 2 - 30, 28, text);
            centered(!maps.empty() ? "Choose a BSP from the map list." :
                     modDirectory ? "This mod's maps folder has no BSP files." :
                                    "Choose a GoldSrc mod folder to list its maps.",
                     cx, h / 2 + 12, 16, muted);
        }
        if (!error.empty()) {
            DrawRectangle(sidebar, 0, viewWidth, 64, surface);
            clipped("Could not open " + failedFile, sidebar + 16, 9, viewWidth - 32, 17, warning);
            clipped(error, sidebar + 16, 34, viewWidth - 32, 16, text);
        }
        DrawRectangle(0, 0, sidebar, h, panel);
        DrawLine(sidebar - 1, 0, sidebar - 1, h, line);
        label("EvoBuilder", 16, 16, 27, text);
        DrawLine(16, 56, 244, 56, line);
        auto dropdown = [&](Rectangle rect, const std::string& title, bool active) {
            DrawRectangleRec(rect, active && hover(rect) ? line : surface);
            int y = int(rect.y);
            clipped(title, 26, y + 7, 185, 17, active ? text : muted);
            DrawLine(222, y + 16, 227, y + 21, accent);
            DrawLine(227, y + 21, 232, y + 16, accent);
        };
        label("Mod Directory", 16, 70, 16, muted);
        dropdown(modSelector, modDirectory ? modDirectory->filename().u8string() : "Local files", true);
        label("Map", 16, 134, 16, muted);
        dropdown(selector, selected < 0 ? "Choose a BSP" : maps[selected].filename().u8string(), !maps.empty());
        label("Lighting", 16, 229, 16, muted);
        DrawRectangleRec(bakedButton, baked ? accent : surface);
        DrawRectangleRec(brightButton, baked ? surface : accent);
        centered("Baked", 71, 262, 16, baked ? panel : text);
        centered("Full-bright", 187, 262, 16, baked ? text : panel);
        label("Brightness", 16, 304, 16, muted);
        centered(std::to_string(brightness) + "%", 221, 304, 16, text);
        int thumb = trackStart + int(std::lround((trackEnd - trackStart) * brightness / 100.f));
        DrawRectangle(trackStart, trackY - 2, trackEnd - trackStart, 4, line);
        DrawRectangle(trackStart, trackY - 2, thumb - trackStart, 4, accent);
        DrawCircle(thumb, trackY, 6, draggingBrightness || hover(slider) ? text : accent);
        label("Collision Hull", 16, 355, 16, muted);
        dropdown(hullSelector, hullNames[hull], true);
        if (scene) {
            DrawLine(16, 429, 244, 429, line);
            label(hullStatus.empty() ? std::to_string(faces) + " faces" : hullStatus,
                  16, 441, 16, hullStatus.empty() ? muted : warning);
            if (missingTextures) label(std::to_string(missingTextures) + " missing textures", 16, 465, 16, warning);
            if (!missingWads.empty()) {
                label("Unavailable WADs", 16, 491, 16, warning);
                int y = 512;
                for (const auto& name : missingWads) {
                    if (y + 20 >= h - 138) break;
                    clipped(name, 16, y, 228, 15, muted);
                    y += 22;
                }
            }
        }
        DrawLine(16, h - 126, 244, h - 126, line);
        label("Hold right mouse to fly", 16, h - 110, 16, text);
        label("WASD move     Q / E down / up", 16, h - 83, 14, muted);
        label("Shift fast          R reset view", 16, h - 59, 14, muted);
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
        if (modOpen) {
            button({modList.x, modList.y, modList.width, rowH}, "Browse...");
            button({modList.x, modList.y + rowH, modList.width, rowH}, "Local files");
            for (std::size_t i = 0; i < recentMods.size(); ++i)
                button({modList.x, modList.y + (i + 2) * rowH, modList.width, rowH}, recentMods[i].u8string());
        }
        if (hullOpen) {
            for (std::size_t i = 0; i < hullNames.size(); ++i)
                button({hullList.x, hullList.y + i * rowH, hullList.width, rowH}, hullNames[i]);
        }
        if (picker.open) picker.draw();
        EndDrawing();
    }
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
