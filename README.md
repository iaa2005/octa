# Octa

An unbiased spectral GPU path tracer on Vulkan ray tracing, and a renderer plugin for Cinema 4D 2024 and 2025. It also runs inside KOMPAS-3D v24. It is modelled on Octane Render: parameter names, nodes, the Live Viewer layout, and `.orbx`/`.ocs` compatibility.

Website: [iaa2005.github.io/octa](https://iaa2005.github.io/octa/). Design and limitations: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

> The project was called Spektra. Some file names, build options and identifiers still use that name.

## Installing

Download [OctaSetup.exe](https://github.com/iaa2005/octa/releases/latest/download/OctaSetup.exe) and run it. It needs Windows 10 or newer, Cinema 4D 2024 or 2025 or KOMPAS-3D v24, and a GPU driver with Vulkan ray tracing, but no administrator rights.

From version 0.3.0 the setup lists every Cinema 4D and KOMPAS-3D it finds, and you tick the ones that should get Octa.

Everything goes into one folder: the plugin, your material library (`user/library`), baked textures, cache and log. Cinema 4D finds it through a link in its preferences. The same program, also listed in the Windows settings under Apps, updates, reinstalls or removes Octa. Updating keeps the `user` folder, and uninstalling asks about it.

## Building (Windows)

You need Visual Studio 2022 (MSVC, Windows SDK), CMake 3.25+ and Vulkan SDK 1.3+ with `slangc`.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 "-DSPEKTRA_C4D_SDK=C:/Program Files/Maxon Cinema 4D 2024/sdk.zip"
cmake --build build --config Release --parallel 4
```

`SPEKTRA_C4D_SDK` points to the `sdk.zip` in the Cinema 4D folder. Each version of Cinema 4D needs a build of its own; the setup expects the one for 2025 in `build2025`. Without it only the engine and its tests are built.

For KOMPAS-3D add `"-DOCTA_KOMPAS_SDK=<SDK folder of KOMPAS>"`; the library is `build/bin/Release/octa.rtw`.

`Installer/build.ps1` packs what was built into `build/OctaSetup.exe`.

## Running in Cinema 4D

Without the setup: the finished plugin folder is `build/plugin/Release/spektra`. You do not have to copy it, you can pass the path on start:

```powershell
& "C:\Program Files\Maxon Cinema 4D 2024\Cinema 4D.exe" "g_additionalModulePath=$PWD\build\plugin\Release"
```

- **Rendering:** choose the renderer in Render Settings → Renderer.
- **Live Viewer:** in the renderer's menu. The window can be docked. The layout follows Octane:
  - buttons from left to right: start, restart, pause, reset, settings, resolution lock, clay, Render Region, Film Region, focus picker, material picker. Then colour space, `Chn`, resolution scale, zoom and four update switches;
  - mouse: Alt + left/middle/right button moves the camera, the wheel zooms, the middle button pans the picture, Shift + click selects an object, Ctrl + middle button sets the focus, the right button opens a menu;
  - keys: P shows the colour under the pointer, J freezes updates, C, M, L and G switch off camera, materials, lights and geometry;
  - the Main and DeMain tabs at the bottom right switch between the raw and the denoised picture;
  - `Chn` switches kernels (PT, DL, Photon, PMC), 20 info channels and passes. The kernel changes in the render settings, the channel only in the window;
  - the Vectron menu creates distance field solids, Help opens the manual and the log, GUI hides buttons and menus;
  - Compare → Store Render Buffer and Enable A/B Comparison compare two pictures.
- **Node Editor:** in the renderer's menu. Nodes with a filter by kind on the left, the graph of the active material in the middle, parameters of the selected node on the right:
  - add a node by dragging it from the list, with a double click, a right click on the canvas or Shift + C; a node dropped on a wire is inserted into it;
  - drag from port to port to connect, double-click a wire to cut it; a wire dropped on empty canvas offers suitable nodes;
  - the wheel zooms, the middle button pans, a frame selects, H shows everything, S shows the selection, Ctrl + D duplicates, Delete removes;
  - right click on a node: Detach, Auto Arrange, Change Material Type, Apply to Objects.
- **Material library:** Live Viewer → Materials → Open Library. 798 procedural materials are included. A double click adds a material to the scene. Put your own recipes into the folder from the File menu; `C4DPlugin/source/library.h` describes the format.
- **Photo textures for the library:** `python Tools/build_library.py ambientcg FOLDER` downloads CC0 materials from ambientcg.com, about 3.5 MB each at 1K. `Tools/link_library.ps1` links them to Cinema 4D without a copy, `Tools/check_library.py` checks the files.
- **Materials:** materials of Cinema 4D and of Octane render as they are, nothing is converted. New Material creates a Universal Material.
- **OSL:** the OSL Texture node. Edit Code opens a window for the code; its parameters become the ports of the node, up to eight.
- **Round Edges:** in the Geometric properties of every surface material.
- **Lights:** the include and exclude lists of Cinema 4D lights work. The Object tag gives a light an ID from 1 to 8 and chooses which IDs, sunlight and environment reach an object. AI Light in the kernel settings learns which lights matter where.
- **Deep Image:** in the render settings under Output; writes one deep EXR file per frame.
- **Vectron:** shapes, operators, displacement by noise or a texture, and scripts: OSL code with an output of type `_sdf`.
- **Special materials:** Standard Surface, Hair, Toon, Composite, Layered, Clipping, Null, Portal, Shadow Catcher. The Objects menu creates light sources for Toon.
- **Octane:** File → Open reads `.orbx` and `.ocs`. If a file has several render targets, the plugin asks which one to take. Textures of a package are unpacked next to it. File → Export → Octane Package writes the scene to `.orbx`; the console lists whatever could not be carried over.
- **Scenes made with OctaneRender for Cinema 4D:** open the `.c4d` file as usual. Octane materials, lights, sky, daylight and the camera with its film response, bloom and glare render directly, even if Octane is not installed. The page Octane of the settings window changes them where Octane keeps them. [How close it gets](docs/ARCHITECTURE.md#octane-data-in-c4d-files) was measured against pictures made with Octane.
- **Tags:** an Object tag (visibility, layers, curves, volumes) and a Camera tag (bokeh, imager, 50 measured film responses, LUT, bloom, glow, glare).

## Rendering with several computers

Octa Network lets any number of computers render one picture. Tick it in the setup on each of them; a computer without Cinema 4D and KOMPAS-3D can help as well.

1. Start Octa Network on both computers. If Windows asks whether it may use the network, allow it.
2. On one of them press Show a code. On the other one choose the computer from the list and type the code. Computers in the same network and in your Tailscale network appear by themselves, for others type an address.
3. Render as usual. The final render and the Live Viewer in Cinema 4D and the window in KOMPAS-3D get the samples of all computers; the Live Viewer shows them as Network.

Each computer decides for itself when it helps: always, only when nobody uses it, between certain hours, and with how much of its graphics card. It stops when it renders a picture of its own. Scenes travel with everything they need, packed and encrypted, and only between computers that were connected with a code. What the other one already has is not sent again. The first two numbers of the version of Octa have to be the same on all computers, and 0.6.0 works only with itself. The port is 47377 (TCP, and UDP for finding each other).

Passes of Cryptomatte, deep images and adaptive sampling use the samples of the own computer only.

## Tests

| Command | What it checks |
|---|---|
| `build/bin/Release/spektra_tests.exe [filter]` | the engine against analytic solutions and references |
| `Tests/c4d/run.ps1 -Tests basics,scene,passes,nodes` | final rendering inside Cinema 4D |
| `Tests/c4d/run.ps1 -Tests viewer` | Live Viewer and incremental synchronisation |
| `Tests/c4d/run.ps1 -Tests octane_layers,octane_volumes,octane_objects` | layers, fog, hair and particles of Octane documents; need scenes in `Library/octane_scenes` |
| `Tests/c4d/run.ps1 -Tests octane_editing,collecting` | editing Octane data in place, files next to the scene |
| `Tests/c4d/run.ps1 -Tests network` | a second computer, played by the same one, helps with a render and with the Live Viewer |
| `Tests/c4d/run.ps1 -Tests responsive` | Cinema 4D stays free while relief is built for the Live Viewer |
| `Tests/c4d/run.ps1 -Tests controls` | Live Viewer menus, tools and navigation |
| `Tests/c4d/run.ps1 -Tests editor,library` | node editor and material library |
| `Tests/c4d/run.ps1 -Tests octane_parts` | kernels, special materials and Vectron in the final render |
| `Tests/c4d/run.ps1 -Tests kernels` | kernel switch, GPU statistics, Vectron and GUI menus |
| `Tests/c4d/run.ps1 -Tests linking,osl` | light linking, AI Light, Round Edges, deep images, OSL nodes and Vectron scripts |
| `Tests/c4d/run.ps1 -Tests photos` | downloaded photo materials in the library and in renders |
| `Tests/c4d/run.ps1 -Tests gestures` | gestures with the real mouse; keep your hands off the computer for a minute |
| `Tests/c4d/run.ps1 -Tests lifetime` | conversion and release of documents while the Live Viewer runs |
| `Tests/c4d/run.ps1 -Tests closing -Seconds 200` | opening and closing scenes while the Live Viewer runs |
| `Tests/c4d/run.ps1 -Tests octane,exchange` | opening and exporting `.orbx`; `octane.py` describes the preparation |
| `Tests/c4d/run.ps1 -Tests starter` | materials of OTOY's starter set; `starter.py` describes the preparation |
| `build/bin/Release/spektra_demo.exe out.png 96 1120 630` | demo scene and speed |
| `build/bin/Release/spektra_octane.exe scene.orbx 12 out.png 64 960` | contents of an Octane scene and its render |

Environment variables: `SPEKTRA_OIDN` is the path to `OpenImageDenoise.dll`, `SPEKTRA_OCTANE_BENCH` the path to `benchmark.orbx` from OctaneBench, `SPEKTRA_DUMP` a folder for the pictures of the tests. Without the first two, the tests that need them are skipped.

After changing the node table: `python Tools/generate_nodes.py C4DPlugin/res/nodes C4DPlugin/source/node_table.cpp`.

## Before distributing

All ids in `C4DPlugin/source/plugin_ids.h` are Maxon's test ids. Get unique ones at developers.maxon.net.

## License

MIT, see [LICENSE](LICENSE). The film responses come from the [Database of Response Functions](http://www.cs.columbia.edu/CAVE/software/softlib/dorf.php), Copyright © 2003-2011 Shree K. Nayar / Columbia University, in the form LuxCoreRender publishes them under the Apache License 2.0. Octa is not affiliated with OTOY or Maxon. Octane, OctaneRender and Vectron are trademarks of OTOY; Redshift and Cinema 4D are trademarks of Maxon.
