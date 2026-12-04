# EvoBuilder

EvoBuilder is a desktop viewer for GoldSrc BSP version 30 maps and WAD3 textures. It renders world geometry and brush models with either the map's baked RGB lightmaps or full-bright textures.

## Open a map

1. Open **Mod Directory → Browse…**. Navigate to the mod root, such as `Half-Life/ns`, or paste its path. Select **Use Folder**.
2. Choose a BSP from the **Map** dropdown. The viewer lists BSPs directly inside the selected mod's `maps` subdirectory and searches the mod folder and its subdirectories for WADs. If a named WAD is missing there, it also checks the sibling `valve` folder for shared Half-Life textures.
3. Select **Baked** or **Full-bright** to change the lighting immediately.
4. Drag **Brightness** to adjust the view. The default **50%** displays the original lighting. Move right to lift shadows on dark maps. The setting carries across maps and lighting modes for the session.
5. Choose **Hull 1**, **Hull 2**, or **Hull 3** under **Collision Hull**. A translucent grey grid marks the nearest visible collision boundaries so you can see where the selected hull limits movement. **None** shows the regular map view.

The **Mod Directory** dropdown remembers recently selected folders for the current session. **Local files** lists BSPs beside the executable and looks for WADs under the working directory.

The viewer reads embedded textures directly from the BSP. For external textures it takes WAD filenames from the worldspawn entity, ignoring original drive letters and directory names. Matching is case-insensitive on both platforms. Unresolved textures appear as a grey checkerboard. The sidebar lists unavailable WADs.

Map surfaces are visible from the front. Water, slime, and lava are visible from both sides and use animated surface ripples and transparency. Liquid brushes with a texture render amount use the map's authored opacity.

Hold the right mouse button in the viewport to look around and fly. Use **WASD** to move, **Q/E** to descend or ascend, and **Shift** to fly faster. Press **R** to return to the starting view. Maps with a recognized player spawn open at eye level. Other maps open in an overview.

## Build

Install CMake 3.22 or later, Ninja, and a C/C++17 toolchain. The first configure downloads the pinned raylib 5.5 source archive and verifies its SHA-256 checksum. Running the viewer requires OpenGL 3.3.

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

On Debian or Ubuntu, install the compiler, Ninja, CMake and the X11/OpenGL development headers with `sudo apt install build-essential cmake ninja-build xorg-dev libgl1-mesa-dev`.

```sh
cmake --preset linux-release
cmake --build --preset linux-release
./out/build/linux-release/evobuilder
```

Use the corresponding debug preset in both commands for a debug build. For an offline configure, add `-DFETCHCONTENT_SOURCE_DIR_RAYLIB=/absolute/path/to/raylib-5.5` to the first command.
