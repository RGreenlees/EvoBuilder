#include "profile_editor.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iomanip>
#include <sstream>

namespace evo {
namespace {
constexpr Color background{17, 22, 27, 255}, panel{29, 35, 42, 255}, surface{43, 51, 61, 255};
constexpr Color border{61, 73, 84, 255}, text{230, 236, 240, 255}, muted{157, 172, 184, 255};
constexpr Color accent{108, 216, 188, 255}, warning{245, 186, 121, 255};
enum class Tab { File, Flags, Areas, Connections, Meshes, Agents, Hints };
constexpr const char* tabs[] = {"File", "Flags", "Areas", "Off-Mesh Connections", "Meshes", "Agent Profiles", "Hints"};

const NavigationProfile& builtInNavigation() {
    static const auto defaults = defaultNavigationProfile();
    return defaults;
}

bool builtIn(const NavigationProfile& profile, Tab tab, int index) {
    const auto& defaults = builtInNavigation();
    if (tab == Tab::Flags)
        return std::any_of(defaults.flags.begin(), defaults.flags.end(),
                           [&](const auto& flag) { return flag.mask == profile.flags[index].mask; });
    if (tab == Tab::Areas)
        return std::any_of(defaults.areas.begin(), defaults.areas.end(),
                           [&](const auto& area) { return area.id == profile.areas[index].id; });
    if (tab == Tab::Connections)
        return std::any_of(defaults.connections.begin(), defaults.connections.end(),
                           [&](const auto& connection) { return connection.id == profile.connections[index].id; });
    return false;
}

void label(Font font, Rectangle r, const std::string& value, Color color, int size = 16) {
    BeginScissorMode(int(r.x), int(r.y), int(r.width), int(r.height));
    DrawTextEx(font, value.c_str(), {r.x + 7, r.y + (r.height - size) / 2}, float(size), 0.5f, color);
    EndScissorMode();
}
bool over(Rectangle r) { return CheckCollisionPointRec(GetMousePosition(), r); }
bool button(Font font, Rectangle r, const std::string& title, bool click, bool selected = false, bool enabled = true,
            int size = 16) {
    DrawRectangleRec(r, enabled && over(r) ? border : surface);
    if (selected) DrawRectangleLinesEx(r, 1, accent);
    label(font, r, title, enabled ? text : muted, size);
    return enabled && click && over(r);
}

std::string number(float value) {
    std::ostringstream out;
    out << std::setprecision(8) << value;
    return out.str();
}
std::string number(int value) { return std::to_string(value); }
template<class T> bool parseNumber(const std::string& value, T& target) {
    std::istringstream stream(value);
    T parsed;
    if (!(stream >> parsed) || !stream.eof() || !std::isfinite(double(parsed))) return false;
    target = parsed;
    return true;
}

struct Input {
    std::string title, value, error;
    std::function<bool(const std::string&)> store;
    bool replace = true;
};

struct ColorPicker {
    enum class Drag { none, shade, hue };
    ProfileColor* target = nullptr;
    Vector3 hsv{};
    Color current{};
    Drag drag = Drag::none;

    void open(ProfileColor& color) {
        target = &color;
        current = {color[0], color[1], color[2], 255};
        hsv = ColorToHSV(current);
        drag = Drag::none;
    }

    void draw(Font font, int width, int height, bool click) {
        const Rectangle box{(width - 454) / 2.f, (height - 439) / 2.f, 454, 439};
        const Rectangle shade{box.x + 18, box.y + 72, 278, 230};
        const Rectangle hue{shade.x + shade.width + 11, shade.y, 22, shade.height};
        const Rectangle previous{hue.x + hue.width + 17, shade.y + 31, 90, 44};
        const Rectangle preview{previous.x, shade.y + 114, previous.width, previous.height};
        constexpr Color presets[]{ {240, 82, 82, 255}, {255, 151, 55, 255}, {248, 214, 64, 255},
                                   {85, 201, 110, 255}, {64, 206, 206, 255}, {77, 147, 248, 255},
                                   {166, 109, 244, 255}, {242, 118, 175, 255} };

        if (click || !IsMouseButtonDown(MOUSE_BUTTON_LEFT)) drag = Drag::none;
        if (click && over(shade)) drag = Drag::shade;
        if (click && over(hue)) drag = Drag::hue;
        const auto mouse = GetMousePosition();
        if (drag == Drag::shade) {
            hsv.y = std::clamp((mouse.x - shade.x) / shade.width, 0.f, 1.f);
            hsv.z = 1.f - std::clamp((mouse.y - shade.y) / shade.height, 0.f, 1.f);
        } else if (drag == Drag::hue) {
            hsv.x = 360.f * std::clamp((mouse.y - hue.y) / hue.height, 0.f, 1.f);
        }
        if (drag != Drag::none) current = ColorFromHSV(hsv.x, hsv.y, hsv.z);

        DrawRectangle(0, 0, width, height, {0, 0, 0, 168});
        DrawRectangleRec(box, panel);
        DrawRectangleLinesEx(box, 1, border);
        label(font, {box.x + 10, box.y + 8, 420, 34}, "Choose colour", text, 22);
        label(font, {shade.x - 7, shade.y - 26, shade.width, 24}, "Saturation and brightness", muted, 14);
        label(font, {hue.x - 7, hue.y - 26, 52, 24}, "Hue", muted, 14);
        label(font, {shade.x - 7, shade.y + shade.height + 6, shade.width, 23}, "Preset colours", muted, 14);
        for (int i = 0; i < int(std::size(presets)); ++i) {
            Rectangle swatch{shade.x + i * 38, shade.y + shade.height + 32, 30, 27};
            if (click && over(swatch)) {
                current = presets[i];
                hsv = ColorToHSV(current);
            }
            DrawRectangleRec(swatch, presets[i]);
            DrawRectangleLinesEx(swatch, 1, over(swatch) ? WHITE : border);
        }

        const Color hueColor = ColorFromHSV(hsv.x, 1, 1);
        DrawRectangleGradientEx(shade, WHITE, WHITE, hueColor, hueColor);
        DrawRectangleGradientEx(shade, BLANK, BLACK, BLANK, BLACK);
        DrawRectangleLinesEx(shade, 1, border);
        const int sx = int(shade.x + hsv.y * shade.width), sy = int(shade.y + (1.f - hsv.z) * shade.height);
        DrawCircleLines(sx, sy, 6, BLACK);
        DrawCircleLines(sx, sy, 5, WHITE);
        for (int i = 0; i < 6; ++i) {
            const float top = hue.y + i * hue.height / 6;
            const float bottom = hue.y + (i + 1) * hue.height / 6;
            const auto from = ColorFromHSV(i * 60.f, 1, 1), to = ColorFromHSV((i + 1) * 60.f, 1, 1);
            DrawRectangleGradientEx({hue.x, top, hue.width, bottom - top}, from, to, from, to);
        }
        const float hy = hue.y + hsv.x * hue.height / 360.f;
        DrawRectangleLinesEx({hue.x - 2, hy - 3, hue.width + 4, 6}, 1, BLACK);
        DrawRectangleLinesEx({hue.x - 3, hy - 4, hue.width + 6, 8}, 1, WHITE);

        const Color original{(*target)[0], (*target)[1], (*target)[2], 255};
        label(font, {previous.x - 7, previous.y - 25, 97, 23}, "Current", muted, 14);
        label(font, {preview.x - 7, preview.y - 25, 97, 23}, "Preview", muted, 14);
        DrawRectangleRec(previous, original);
        DrawRectangleRec(preview, current);
        DrawRectangleLinesEx(previous, 1, border);
        DrawRectangleLinesEx(preview, 1, border);

        const bool cancel = button(font, {box.x + 229, box.y + 385, 96, 34}, "Cancel", click);
        const bool apply = button(font, {box.x + 335, box.y + 385, 101, 34}, "Apply", click);
        if (cancel || IsKeyPressed(KEY_ESCAPE)) target = nullptr;
        else if (apply || IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)) {
            *target = {current.r, current.g, current.b};
            target = nullptr;
        }
    }
};

struct Dropdown {
    Rectangle anchor{};
    std::vector<std::string> options;
    std::function<void(int)> select;
    int selected = 0, scroll = 0;

    void draw(Font font, int height, bool click) {
        constexpr int rowHeight = 28;
        const int count = std::min(8, int(options.size()));
        const float popupHeight = float(count * rowHeight);
        const float below = anchor.y + anchor.height;
        const float top = below + popupHeight <= height - 10 ? below : anchor.y - popupHeight;
        Rectangle popup{anchor.x, top, anchor.width, popupHeight};
        if (IsKeyPressed(KEY_ESCAPE) || (click && !over(popup))) { *this = {}; return; }
        if (over(popup))
            scroll = std::clamp(scroll - int(std::round(GetMouseWheelMove())), 0, int(options.size()) - count);
        DrawRectangleLinesEx({popup.x - 1, popup.y - 1, popup.width + 2, popup.height + 2}, 1, accent);
        for (int i = 0; i < count; ++i) {
            Rectangle choice{popup.x, popup.y + i * rowHeight, popup.width, rowHeight};
            if (button(font, choice, options[scroll + i], click, selected == scroll + i)) {
                select(scroll + i);
                *this = {};
                return;
            }
        }
    }
};

void drawInput(Font font, Input& input, int width, int height, bool click) {
    DrawRectangle(0, 0, width, height, {0, 0, 0, 160});
    const Rectangle box{float(width / 2 - 265), float(height / 2 - 97), 530, 194};
    DrawRectangleRec(box, panel);
    DrawRectangleLinesEx(box, 1, border);
    label(font, {box.x + 10, box.y + 8, 500, 35}, input.title, text, 20);
    const Rectangle entry{box.x + 16, box.y + 54, 498, 36};
    DrawRectangleRec(entry, input.replace ? border : surface);
    DrawRectangleLinesEx(entry, 1, accent);
    const float textWidth = MeasureTextEx(font, input.value.c_str(), 16, 0.5f).x;
    BeginScissorMode(int(entry.x + 6), int(entry.y), int(entry.width - 12), int(entry.height));
    DrawTextEx(font, input.value.c_str(), {entry.x + 7 - std::max(0.f, textWidth - entry.width + 18), entry.y + 10}, 16, 0.5f, text);
    EndScissorMode();
    label(font, {box.x + 10, box.y + 93, 504, 30}, input.error, warning);
    const bool cancel = button(font, {box.x + 316, box.y + 142, 94, 34}, "Cancel", click);
    const bool apply = button(font, {box.x + 420, box.y + 142, 94, 34}, "Set", click);
    if (cancel || IsKeyPressed(KEY_ESCAPE)) { input = {}; return; }
    const bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    if (ctrl && IsKeyPressed(KEY_A)) input.replace = true;
    auto append = [&](std::string_view s) {
        if (input.replace) input.value.clear();
        input.replace = false;
        input.value.append(s);
        input.error.clear();
    };
    if (ctrl && IsKeyPressed(KEY_V)) {
        if (const char* paste = GetClipboardText()) {
            std::string clean;
            for (; *paste; ++paste) if (static_cast<unsigned char>(*paste) >= 32 && *paste != 127) clean += *paste;
            append(clean);
        }
    }
    for (int c = GetCharPressed(); c; c = GetCharPressed()) {
        if (c < 32 || c == 127) continue;
        int count;
        const char* bytes = CodepointToUTF8(c, &count);
        append({bytes, size_t(count)});
    }
    if (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) {
        if (input.replace) input.value.clear();
        else if (!input.value.empty()) {
            auto i = input.value.size() - 1;
            while (i && (static_cast<unsigned char>(input.value[i]) & 0xc0) == 0x80) --i;
            input.value.resize(i);
        }
        input.replace = false;
    }
    if (apply || IsKeyPressed(KEY_ENTER) || IsKeyPressed(KEY_KP_ENTER)) {
        if (input.store(input.value)) input = {};
        else input.error = "Enter a valid value.";
    }
}

struct Fields {
    Font font;
    Rectangle bounds;
    int scroll, rows = 0;
    bool click;
    Input& input;
    Dropdown& dropdown;
    ColorPicker& picker;
    float*& draggingCost;
    bool locked = false;

    Rectangle next() {
        const float y = bounds.y + (rows++ - scroll) * 34;
        if (y < bounds.y || y + 31 > bounds.y + bounds.height) return {};
        return {bounds.x, y, bounds.width, 31};
    }
    Rectangle field(const std::string& title) {
        const auto row = next();
        if (!row.width) return {};
        const float split = std::min(215.f, bounds.width * 0.48f);
        label(font, {row.x, row.y, split - 4, row.height}, title, muted, 14);
        return {row.x + split, row.y, row.width - split, row.height};
    }
    bool row(const std::string& title, const std::string& value, bool editable = true) {
        const auto cell = field(title);
        if (!cell.width) return false;
        bool pressed = false;
        if (editable && !locked) pressed = button(font, cell, value, click);
        else label(font, cell, value, text);
        return pressed;
    }
    bool toggle(const std::string& title, bool value) {
        const auto cell = field(title);
        if (!cell.width) return value;
        const Rectangle control{cell.x, cell.y, cell.height, cell.height};
        if (!locked && over(control)) {
            DrawRectangleRec(control, surface);
            if (click) value = !value;
        }
        const int x = int(control.x + control.width / 2), y = int(control.y + control.height / 2);
        DrawCircleLines(x, y, 6, locked ? muted : accent);
        if (value) DrawCircle(x, y, 3, locked ? muted : accent);
        return value;
    }
    template<class T, class Key>
    void pick(const char* title, const std::vector<T>& entries, Key T::* key, Key& value) {
        auto cell = field(title);
        if (!cell.width) return;
        auto match = std::find_if(entries.begin(), entries.end(), [&](const auto& e) { return e.*key == value; });
        const bool available = !entries.empty();
        const auto caption = match == entries.end() ? "Choose..." : match->name;
        if (locked) {
            label(font, cell, caption, text);
            return;
        }
        if (button(font, cell, caption, click, false, available)) {
            dropdown = {};
            dropdown.anchor = cell;
            dropdown.selected = match == entries.end() ? -1 : int(match - entries.begin());
            for (const auto& entry : entries) dropdown.options.push_back(entry.name);
            dropdown.scroll = std::max(0, dropdown.selected - 7);
            dropdown.select = [&entries, key, &value](int index) { value = entries[index].*key; };
        }
        if (available) label(font, {cell.x + cell.width - 24, cell.y, 24, cell.height}, "v", muted, 14);
    }
    void heading(const char* title) {
        auto r = next();
        if (!r.width) return;
        DrawRectangle(int(r.x), int(r.y), int(r.width), 1, border);
        label(font, r, title, text);
    }
    void costSlider(const std::string& title, float& cost) {
        auto cell = field(title);
        if (!cell.width) return;
        const float start = cell.x + 8, end = cell.x + cell.width - 43;
        const int y = int(cell.y + cell.height / 2);
        if (click && over(cell)) draggingCost = &cost;
        if (draggingCost == &cost) {
            const auto position = std::clamp((GetMousePosition().x - start) / (end - start), 0.f, 1.f);
            cost = (1 + std::round(position * 199)) / 10;
        } else if (!input.store && !dropdown.select && over(cell)) {
            const int step = int(IsKeyPressed(KEY_RIGHT) || IsKeyPressedRepeat(KEY_RIGHT)) -
                             int(IsKeyPressed(KEY_LEFT) || IsKeyPressedRepeat(KEY_LEFT));
            if (step) cost = std::clamp(int(std::lround(cost * 10)) + step, 1, 200) / 10.f;
        }
        DrawRectangle(int(start), y - 2, int(end - start), 4, border);
        const auto x = start + (cost - 0.1f) / 19.9f * (end - start);
        DrawCircle(int(x), y, 5, accent);
        char value[16];
        std::snprintf(value, sizeof(value), "%.1f", double(cost));
        label(font, {end + 2, cell.y, 44, cell.height}, value, text, 14);
    }
    void stringField(const std::string& title, std::string& value) {
        if (row(title, value))
            input = {title, value, {}, [&value](const auto& s) { value = s; return true; }};
    }
    template<class T> void numericField(const std::string& title, T& value) {
        const auto formatted = number(value);
        if (row(title, formatted))
            input = {title, formatted, {}, [&value](const auto& s) { return parseNumber(s, value); }};
    }
    void colorField(ProfileColor& color) {
        const auto cell = field("Colour");
        if (!cell.width) return;
        if (!locked && button(font, cell, "Choose colour...", click)) picker.open(color);
        const Rectangle swatch{locked ? cell.x + 7 : cell.x + cell.width - 49, cell.y + 6, 36, 19};
        DrawRectangleRec(swatch, {color[0], color[1], color[2], 255});
        DrawRectangleLinesEx(swatch, 1, border);
    }
    template<class T> void names(T& entry) {
        stringField("Name", entry.name);
        stringField("Technical name", entry.technicalName);
    }
};

void properties(Fields& fields, NavigationProfile& p, Tab tab, int index) {
    fields.locked = builtIn(p, tab, index);
    switch (tab) {
    case Tab::File:
        fields.stringField("File magic", p.magic);
        fields.numericField("File version", p.version);
        break;
    case Tab::Flags: {
        auto& f = p.flags[index];
        fields.names(f);
        fields.row("Flag mask", std::to_string(f.mask), false);
        fields.colorField(f.color);
        f.teleport = fields.toggle("Is Teleport Movement?", f.teleport);
        break;
    }
    case Tab::Areas: {
        auto& a = p.areas[index];
        fields.names(a);
        fields.row("Area ID", std::to_string(a.id), false);
        fields.colorField(a.color);
        fields.pick("Movement flag", p.flags, &FlagDefinition::mask, a.flags);
        break;
    }
    case Tab::Connections: {
        auto& c = p.connections[index];
        fields.stringField("Name", c.name);
        fields.row("Connection ID", std::to_string(c.id), false);
        fields.pick("Area", p.areas, &AreaDefinition::id, c.area);
        fields.pick("Movement flag", p.flags, &FlagDefinition::mask, c.flags);
        c.allowBidirectional = fields.toggle("Allow Bidirectional Links", c.allowBidirectional);
        break;
    }
    case Tab::Meshes: {
        auto& m = p.meshes[index];
        fields.names(m);
        fields.numericField("Radius", m.radius);
        fields.numericField("Standing height", m.standingHeight);
        fields.numericField("Crouching height", m.crouchingHeight);
        fields.numericField("Maximum step", m.maxStep);
        fields.numericField("Maximum slope (deg)", m.maxSlope);
        break;
    }
    case Tab::Agents: {
        auto& a = p.agents[index];
        fields.names(a);
        if (fields.row("Mesh type", p.meshes[a.mesh].name + "  >")) a.mesh = (a.mesh + 1) % int(p.meshes.size());
        fields.heading("Movement capabilities");
        for (const auto& flag : p.flags) {
            if (flag.mask == disabledMovementFlag) continue;
            if (fields.toggle(flag.name, (a.flags & flag.mask) != 0)) a.flags |= flag.mask;
            else a.flags &= ~flag.mask;
        }
        fields.heading("Area costs");
        for (const auto& area : p.areas)
            if (area.id != unwalkableAreaId) fields.costSlider(area.name, a.costs[area.id]);
        break;
    }
    case Tab::Hints: {
        auto& h = p.hints[index];
        fields.names(h);
        fields.row("Hint mask", std::to_string(h.mask), false);
        break;
    }
    }
}

template<class T> void collectNames(std::vector<std::string>& out, const std::vector<T>& entries) {
    for (const auto& x : entries) out.push_back(x.name);
}
std::vector<std::string> entryNames(const NavigationProfile& p, Tab tab) {
    std::vector<std::string> names;
    switch (tab) {
    case Tab::File: names.emplace_back("Navmesh header"); break;
    case Tab::Flags: collectNames(names, p.flags); break;
    case Tab::Areas: collectNames(names, p.areas); break;
    case Tab::Connections: collectNames(names, p.connections); break;
    case Tab::Meshes: collectNames(names, p.meshes); break;
    case Tab::Agents: collectNames(names, p.agents); break;
    case Tab::Hints: collectNames(names, p.hints); break;
    }
    return names;
}
template<class T> uint32_t nextMask(const std::vector<T>& list, uint32_t used = 0) {
    for (const auto& x : list) used |= x.mask;
    return ~used & (used + 1);
}
template<class T> int nextId(const std::vector<T>& list, int id, const std::vector<T>& reserved = {}) {
    const auto contains = [&](const auto& entries) {
        return std::any_of(entries.begin(), entries.end(), [&](const auto& x) { return x.id == id; });
    };
    while (contains(list) || contains(reserved)) ++id;
    return id;
}
template<class T> std::string newTechnicalName(const std::vector<T>& entries, const char* prefix) {
    for (int i = 1; ; ++i) {
        auto name = prefix + std::to_string(i);
        if (std::none_of(entries.begin(), entries.end(), [&](const auto& x) { return x.technicalName == name; })) return name;
    }
}
std::string addEntry(NavigationProfile& p, Tab tab) {
    const auto walk = std::find_if(p.areas.begin(), p.areas.end(), [](const auto& a) { return a.id == 1; });
    switch (tab) {
    case Tab::File: break;
    case Tab::Flags: {
        uint32_t reserved = 0;
        for (const auto& flag : builtInNavigation().flags) reserved |= flag.mask;
        auto mask = nextMask(p.flags, reserved);
        if (!mask) return "All 32 movement flag bits are in use.";
        p.flags.push_back({mask, "New flag", newTechnicalName(p.flags, "NAV_FLAG_"), {180, 180, 180}});
        break;
    }
    case Tab::Areas: {
        const auto id = nextId(p.areas, 1, builtInNavigation().areas);
        if (id > 60) return "All area IDs are in use.";
        p.areas.push_back({id, "New area", newTechnicalName(p.areas, "NAV_AREA_"), walk->flags, {180, 180, 180}});
        break;
    }
    case Tab::Connections: {
        const auto flag = std::find_if(p.flags.begin(), p.flags.end(), [](const auto& f) { return f.mask == 1; });
        if (p.flags.empty()) return "Add a movement flag first.";
        p.connections.push_back({nextId(p.connections, 0, builtInNavigation().connections), "New connection", 1,
                                 flag == p.flags.end() ? p.flags.front().mask : flag->mask});
        break;
    }
    case Tab::Meshes: {
        if (p.meshes.size() == 8) return "All eight mesh types are in use.";
        MeshType m;
        m.name = "New mesh";
        m.technicalName = newTechnicalName(p.meshes, "NAV_MESH_");
        p.meshes.push_back(m);
        break;
    }
    case Tab::Agents: {
        AgentDefinition a;
        a.name = "New agent";
        a.technicalName = newTechnicalName(p.agents, "NAV_PROFILE_");
        a.flags = p.agents.front().flags;
        p.agents.push_back(a);
        break;
    }
    case Tab::Hints: {
        auto mask = nextMask(p.hints);
        if (!mask) return "All 32 hint bits are in use.";
        p.hints.push_back({mask, "New hint", newTechnicalName(p.hints, "NAV_HINT_")});
        break;
    }
    }
    return {};
}

// Reject removals that would silently change another definition's meaning.
std::string removeEntry(NavigationProfile& p, Tab tab, int index) {
    if (builtIn(p, tab, index)) return "Built-in navigation definitions are read-only.";
    switch (tab) {
    case Tab::File: break;
    case Tab::Flags: {
        const auto mask = p.flags[index].mask;
        auto uses = [mask](const auto& x) { return (x.flags & mask) != 0; };
        if (std::any_of(p.areas.begin(), p.areas.end(), uses) || std::any_of(p.agents.begin(), p.agents.end(), uses) ||
            std::any_of(p.connections.begin(), p.connections.end(), uses))
            return "Remove this flag from areas, agents and links first.";
        p.flags.erase(p.flags.begin() + index);
        break;
    }
    case Tab::Areas: {
        const int id = p.areas[index].id;
        if (std::any_of(p.connections.begin(), p.connections.end(), [id](const auto& c) { return c.area == id; }))
            return "Change the links that use this area first.";
        p.areas.erase(p.areas.begin() + index);
        for (auto& agent : p.agents) agent.costs[id] = 1;
        break;
    }
    case Tab::Connections: p.connections.erase(p.connections.begin() + index); break;
    case Tab::Meshes:
        if (p.meshes.size() == 1) return "Keep at least one mesh type.";
        for (const auto& a : p.agents) if (a.mesh == index) return "Assign another mesh to the agents that use this type first.";
        p.meshes.erase(p.meshes.begin() + index);
        for (auto& a : p.agents) if (a.mesh > index) --a.mesh;
        break;
    case Tab::Agents:
        if (p.agents.size() == 1) return "Keep at least one agent profile.";
        p.agents.erase(p.agents.begin() + index);
        break;
    case Tab::Hints: p.hints.erase(p.hints.begin() + index); break;
    }
    return {};
}
}

void editNavigationProfile(Profile& draft, Font font) {
    auto p = draft.navigation;
    Tab tab = Tab::File;
    int index = 0, listScroll = 0, fieldScroll = 0, fieldCount = 0;
    Input input;
    Dropdown dropdown;
    ColorPicker picker;
    float* draggingCost = nullptr;
    std::string error;
    while (!WindowShouldClose()) {
        const int w = GetScreenWidth(), h = GetScreenHeight();
        const float width = float(std::min(w - 32, 990)), height = float(std::min(h - 32, 740));
        const float x = (w - width) / 2, y = (h - height) / 2;
        const float col = std::min(236.f, width * .29f);
        const Rectangle list{x + 15, y + 124, col, height - 255};
        const Rectangle details{x + 31 + col, list.y, width - col - 48, height - 206};
        const bool editingText = bool(input.store), choosing = bool(dropdown.select);
        const bool pickingColor = picker.target != nullptr;
        const bool modal = editingText || choosing || pickingColor;
        const bool pressed = IsMouseButtonPressed(MOUSE_BUTTON_LEFT), click = pressed && !modal;
        if (modal || pressed || !IsMouseButtonDown(MOUSE_BUTTON_LEFT)) draggingCost = nullptr;
        if (!modal && IsKeyPressed(KEY_ESCAPE)) return;
        bool done = false;
        BeginDrawing();
        ClearBackground(background);
        DrawRectangle(int(x), int(y), int(width), int(height), panel);
        label(font, {x + 10, y + 9, width - 30, 42}, "Navigation profile", text, 26);
        float tabWidths[7], totalTabWidth = 0;
        for (int i = 0; i < 7; ++i) {
            tabWidths[i] = MeasureTextEx(font, tabs[i], 14, 0.5f).x + 24;
            totalTabWidth += tabWidths[i];
        }
        const float extraWidth = (width - 30 - totalTabWidth) / 7;
        float tabX = x + 15;
        for (int i = 0; i < 7; ++i) {
            const float tabWidth = tabWidths[i] + extraWidth;
            if (button(font, {tabX, y + 64, tabWidth - 3, 34}, tabs[i], click, tab == Tab(i), true, 14)) {
                tab = Tab(i);
                index = listScroll = fieldScroll = fieldCount = 0;
                error.clear();
            }
            tabX += tabWidth;
        }
        auto names = entryNames(p, tab);
        const int visible = std::max(1, int(list.height / 34));
        const int visibleFields = std::max(1, int(details.height / 34));
        const int wheel = modal ? 0 : int(std::round(GetMouseWheelMove()));
        if (over(list)) listScroll -= wheel;
        listScroll = std::clamp(listScroll, 0, std::max(0, int(names.size()) - visible));
        if (over(details)) fieldScroll -= wheel;
        fieldScroll = std::clamp(fieldScroll, 0, std::max(0, fieldCount - visibleFields));
        for (int i = listScroll; i < int(names.size()) && i < listScroll + visible; ++i)
            if (button(font, {list.x, list.y + 34 * (i - listScroll), list.width, 31}, names[i], click, i == index)) {
                index = i;
                fieldScroll = 0;
                error.clear();
            }
        if (names.empty()) label(font, {list.x, list.y, col, 31}, "No definitions", muted);
        if (tab != Tab::File) {
            const float buttonsY = list.y + list.height + 12, half = (col - 5) / 2;
            if (button(font, {list.x, buttonsY, half, 32}, "Add", click)) {
                error = addEntry(p, tab);
                if (error.empty()) {
                    names = entryNames(p, tab);
                    index = int(names.size()) - 1;
                    listScroll = std::max(0, index - visible + 1);
                    fieldScroll = 0;
                }
            }
            if (button(font, {list.x + half + 5, buttonsY, half, 32}, "Remove", click, false,
                       !names.empty() && !builtIn(p, tab, index))) {
                error = removeEntry(p, tab, index);
                if (error.empty()) {
                    names = entryNames(p, tab);
                    index = std::max(0, std::min(index, int(names.size()) - 1));
                    fieldScroll = 0;
                }
            }
        }
        Fields fields{font, details, fieldScroll, 0, click, input, dropdown, picker, draggingCost};
        if (!names.empty()) properties(fields, p, tab, index);
        fieldCount = fields.rows;
        if (fieldCount > visibleFields) {
            const float scale = details.height / fieldCount;
            DrawRectangle(int(details.x + details.width + 4), int(details.y + fieldScroll * scale), 3,
                          std::max(4, int(visibleFields * scale)), accent);
        }
        label(font, {x + 10, y + height - 78, width - 20, 28}, error, warning, 14);
        if (button(font, {x + width - 224, y + height - 45, 98, 32}, "Cancel", click)) done = true;
        if (button(font, {x + width - 118, y + height - 45, 102, 32}, "Apply", click)) {
            error = navigationProblem(p);
            if (error.empty()) { draft.navigation = std::move(p); done = true; }
        }
        if (editingText) drawInput(font, input, w, h, pressed);
        if (dropdown.select) dropdown.draw(font, h, pressed && choosing);
        if (picker.target) picker.draw(font, w, h, pressed && pickingColor);
        EndDrawing();
        if (done) return;
    }
}
}
