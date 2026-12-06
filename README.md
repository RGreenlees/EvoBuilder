# EvoBuilder

EvoBuilder is a desktop viewer for GoldSrc BSP version 30 maps and WAD3 textures. It renders world geometry and brush models with either the map's baked RGB lightmaps or full-bright textures.

## Open a map

1. On the **Profile Management** screen, select a saved profile and click **Use Profile**. To create one, click **New Profile**, enter a name, and use **Browse…** to choose the mod root, such as `Half-Life/ns`, in your system's folder picker. Click **Save & Use**.
2. Choose a BSP from the **Map** dropdown. The viewer lists BSPs directly inside the selected mod's `maps` subdirectory and searches the mod folder and its subdirectories for WADs. If a named WAD is missing there, it also checks the sibling `valve` folder for shared Half-Life textures.
3. Select **Baked** or **Full-bright** to change the lighting immediately.
4. In **Baked** mode, drag **Brightness** to lift shadows or darken the view. **50%** displays the original baked lighting and is the default for profiles without a saved value. EvoBuilder saves the setting to the active profile when you release the slider. **Full-bright** uses a fixed baseline.
5. Choose **Hull 1**, **Hull 2**, or **Hull 3** under **Collision Hull**. A translucent grey grid marks the nearest visible collision boundaries so you can see where the selected hull limits movement. **None** shows the regular map view.

Use **Edit** on the Profile Management screen to change a saved profile's name or directory. **Switch Profile** in the viewer's right panel returns to that screen. Profiles are stored in YAML files beside the executable, and the app directory must be writable to save them.

Left-click a collision-relevant entity or its blue marker to select it. Lights, player starts, location labels, and other non-blocking entities have no selection markers. The bottom panel shows the selected entity's type, name, and targetname. Click it again or click world geometry to clear the selection. **Include in Build** and **Exclude in Build** switch between normal and transparent rendering. `func_plat`, `func_train`, `func_door`, and `func_button` start excluded. A `func_illusionary` starts included when more than half its volume overlaps solid space in world hull 3. EvoBuilder uses the brush bounds when the BSP does not provide a usable brush interior. Build choices last until you close EvoBuilder. The BSP is opened read-only.

Disconnected sections of a `func_illusionary` keep the entity's name and targetname. Each section has its own selection, build toggle, and hull-3 default. Faces that share an edge belong to the same section.

The viewer reads embedded textures directly from the BSP. For external textures it takes WAD filenames from the worldspawn entity, ignoring original drive letters and directory names. Matching is case-insensitive on both platforms. Unresolved textures appear as a grey checkerboard. The sidebar lists unavailable WADs.

Map surfaces are visible from the front. Water, slime, and lava are visible from both sides and use animated surface ripples and transparency. Liquid brushes with a texture render amount use the map's authored opacity.

Hold the right mouse button in the viewport to look around and fly. Use **WASD** to move, **Q/E** to descend or ascend, and **Shift** to fly faster. Press **R** to return to the starting view. Maps with a recognized player spawn open at eye level. Other maps open in an overview.

## Build

Install CMake 3.22 or later, Ninja, and a C/C++17 toolchain. The first configure downloads pinned raylib 5.5, yaml-cpp, and Native File Dialog Extended source archives and verifies their SHA-256 checksums. Running the viewer requires OpenGL 3.3.

| Platform | Debug preset | Release preset | Executable |
| --- | --- | --- | --- |
| Windows | `windows-debug` | `windows-release` | `evobuilder.exe` |
| Linux | `linux-debug` | `linux-release` | `evobuilder` |

On Windows, run these commands in an x64 Visual Studio Developer PowerShell with the C++ build tools installed, or a shell with MinGW-w64 on the path.

```powershell
cmake --preset windows-release
cmake --build --preset windows-release
.\out\build\windows-release\evobuilder.exe
```

On Debian or Ubuntu, install the build dependencies with `sudo apt install build-essential cmake ninja-build pkg-config xorg-dev libgl1-mesa-dev libdbus-1-dev`. The folder picker requires `xdg-desktop-portal` 1.7.1 or later and a FileChooser backend for your desktop environment. [Native File Dialog Extended Linux setup](https://github.com/btzy/nativefiledialog-extended/tree/v1.3.0#using-xdg-desktop-portal-on-linux)

```sh
cmake --preset linux-release
cmake --build --preset linux-release
./out/build/linux-release/evobuilder
```

Use the corresponding debug preset in both commands for a debug build. For an offline configure, point `FETCHCONTENT_SOURCE_DIR_RAYLIB`, `FETCHCONTENT_SOURCE_DIR_YAML-CPP`, and `FETCHCONTENT_SOURCE_DIR_NATIVEFILEDIALOG` at local source trees using CMake's `-D` options.
