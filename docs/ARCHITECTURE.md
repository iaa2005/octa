# Architecture

```
Cinema 4D ── C4DPlugin
               SceneSync ─ MaterialSync ─ NodeSpace       what changed in the document
               RenderVideopost   LiveViewer   Preview     who renders
                 │  spektra.h, spektra_octane.h: plain C ABI
             spektra_engine.dll
                 Renderer             scene checks, light tables, sample distribution, merging the film
                 ShaderGraphCompiler  material graph → Slang → SPIR-V in memory
                 octane/              XML, ORBX container, OBJ, EXR, scene translation in both directions
                 RenderBackend        interface of one GPU
                 └─ VulkanBackend     now;  CUDA/OptiX is the next implementation of the same interface
                      PostProcessor   SVGF, bloom, glow, glare, imager, film
```

## Files

```
cmake/            SlangShaders, EmbedSpirv, EmbedText, Cinema4DSDK (Maxon frameworks from sdk.zip)
CoreEngine/
  include/spektra/                spektra.h, spektra_octane.h
  shaders/
    SharedTypes.h                 structures shared by C++ and Slang
    Spectrum.slang                hero wavelength sampling, RGB ↔ spectrum, Cauchy, black body
    Bsdf.slang                    universal BSDF: sheen, coating, thin film, metal, dielectric, diffuse
    Material.slang, Nodes.slang   context and node library
    Scene.slang, HitPrograms.slang  triangles, curves, volumes, any-hit opacity
    PathTracer.slang              camera, NEE + MIS, SSS, delta/ratio tracking, AOV, cryptomatte; photons, Metropolis,
                                  info channels, adaptive sampling
    Hair.slang, Sdf.slang         scattering in hair; Vectron solids
    PostProcess.slang
  src/            render, material, scene (sky, IES), post (OIDN), octane, vulkan
C4DPlugin/
  source/
    scene_sync                    walks the hierarchy: meshes, instances, curves, hair, volumes, lights, camera, motion
    material_sync                 standard materials, textures, shader baking
    node_space, node_materials, node_preview   node space, reading and writing graphs, thumbnails
    live_viewer, render_videopost, tags, render_options, octane_import, octane_export
  res/nodes/                      node descriptions, created by Tools/generate_nodes.py
Tests/            engine tests; c4d/ holds tests that run inside Cinema 4D
```

## Main decisions

- **C ABI.** The Cinema 4D SDK switches C++ exceptions off and the engine uses them; a C boundary keeps the two apart.
- **Path tracer variants.** `PathTracer.slang` is compiled in 16 variants: with and without volumes, SSS, nodes and layers. The seventeenth contains everything plus special materials, Direct Lighting, Caustic Blur and depths that end before Max Depth. Photon and PMC are compiled separately. A scene gets the simplest variant that fits; the log says which. Without this even an empty scene pays for the state stored on every ray, up to 2.7 times. Specialization constants helped less.
- **Material graphs.** Every graph structure is a callable of its own. Numbers and textures live in a parameter buffer, so compilation is needed only when the structure changes. Pipeline libraries avoid rebuilding the rest.
- **Size of `MaterialRecord`.** The node graph copies the whole record. 64 extra bytes cost 12 % of speed, so Hair and Toon parameters use fields those materials do not need (`SharedTypes.h`).
- **Photon Tracing.** Photons store caustics only: light that passed smooth glass or metal. The same paths are left out of camera tracing, so nothing counts twice. All paths of a sample share their wavelengths, otherwise photons would not match the camera rays. The radius shrinks after Knaus and Zwicker. Textured and moving lights stay with ordinary tracing.
- **PMC.** Metropolis chains in the space of random numbers (Kelemen). Ordinary paths estimate the mean brightness and draw everything that is not unusually bright; the chains take the rest. Only mutations of chains that have found light count in the normalisation. Light passes are written.
- **AI Light.** A grid of cells learns which groups of lights contribute there and picks them more often.
- **Adaptive sampling.** A finished pixel is no longer traced, it adds its own mean to the sums. Everything that divides by the sample count keeps working.
- **Layered and Composite** are chains of Mix: a ray chooses the layer or what lies below it. Specular and Sheen cover as much as they reflect at that angle; in the opposite direction the model is not symmetric.
- **Vectron.** The object tree becomes a program for a stack machine, and the shader marches along the ray by distance. Scaling is uniform only. Without a Domain Transform the bounds are computed automatically.
- **OSL.** `osl/OslCompiler` translates a subset of OSL to Slang, which joins the generated program of the material. Loops end after 4096 turns, because an endless one would hang the graphics card. Scripts of Vectron shapes are compiled into a second version of the hit programs (`SdfHits.slang`).
- **Light linking.** Every light has an id from 0 to 31, every instance a mask of the ids that do not reach it. Ids 0 to 7 come from the tags, 30 and 31 are sun and environment; lights with include or exclude lists get the ones in between, so there can be 22 of them.
- **Installation.** `Installer/Setup.cs` holds the plugin as a resource. A folder `user` next to the plugin makes it keep its files there instead of in the preferences.
- **GPU load and temperature** come from the `GPU Engine` counters and `D3DKMTQueryAdapterInfo`, for cards of any vendor.
- **Multi-GPU.** Devices take sample numbers from a common counter. Random numbers depend on that number only, so the picture does not depend on the set of GPUs.
- **Out-of-core.** Shaders reach resources through address tables. A migration changes `revision()` and the tables are rewritten. Textures are evicted first, then normals and UVs, then geometry.
- **Synchronisation.** `SceneSync` walks the whole hierarchy on every event, but reads geometry only where the dirty counters moved and sends only the differences. Moving the camera or objects does not touch meshes; repeated deformation uses a refit.
- **Node Editor.** `EditorGraph` reads the material graph into a flat list and changes it in transactions, one undo step per action. The port table `node_table.cpp` comes from the same generator as the node descriptions. Node positions are stored in the material's container, because the SDK has no public attribute for them. They are written past the parameters, so the render does not restart.
- **Windows and ids.** Cinema 4D restores a window through the command with the same id. Two windows sharing an id come back empty, so each window has its own command (`plugin_ids.h`).
- **Undo.** Creating a graph and `SetActiveMaterial()` write their own steps. Keep them inside `StartUndo()`/`EndUndo()`. Library thumbnails are built in a hidden document.
- **Disabled updates.** `SyncOptions::hold*` keep the previous camera, lights, materials or mesh shapes in the engine. The old marks are not refreshed meanwhile, so `Sync()` finds every change once updates are on again. Mix materials are not cached and always update.
- **Navigation in the Live Viewer.** The window timer does not fire during a drag, so `Navigate()` calls `Timer()` itself. The camera orbits the point under the pointer, found by `spkPickPixel`.
- **Live Viewer.** Only the main thread reads the document, and only when the render thread has released the engine. The interface never waits for a sample. Background threads of Cinema 4D are stopped before reading (`StopAllThreads`): the viewport evaluates the scene in parallel, and reading without stopping it corrupts memory.
- **Denoiser.** SVGF runs on the GPU and uses the previous frame in real time. OIDN is loaded dynamically (in Cinema 4D from its own denoiser module); without the library SVGF is used. The status line shows which one ran.

## Response to edits

- **Draft by speed.** `RenderThread` in `live_viewer.cpp` starts with a picture small enough to appear in about 30 ms, and after 140 ms of silence raises the size in steps. Subsample 2x2 and 4x4 set the size by hand.
- **Cancelling is a pause.** `spkCancel()` interrupts a sample between portions, the next `spkRender()` continues it.
- **Few submissions.** In large scenes every submission to the GPU costs milliseconds. `Device::upload()` collects copies until the next submission, unchanged tables are not sent again, and with one card the film is developed without reading the frame back.
- **Graphs in the background.** `spkSetInteractive()` compiles new structures next to the render, only the missing ones. Until they are ready, a material shows its previous graph or constant values.
- **Priority.** The viewer's engine (`spkEngineDesc.background`) works in a low priority queue in portions of 12 ms, OIDN takes half of the threads.
- **Materials** are translated again only if they changed. The Start button rereads a picture that changed on disk.
- Measurements: `spektra_latency` (engine), `Tests/c4d/speed.py` (Cinema 4D).

## Not in Maxon's documentation

- Besides `PLUGINFLAG_VIDEOPOST_ISRENDERER` a renderer needs `VolumeData::SkipRenderProcess()`, otherwise the built-in tiles overwrite the buffer.
- `Render::IccConvert(…, false)` converts from linear to output space, not the other way round.
- The matrix of a `VolumeObject` already contains the grid matrix, and `GetWorldBoundingBox()` returns voxel indices.
- `C4D_PATH_RESOURCE` points to `resource/modules/c4d_base`.
- Colours in node ports are linear, in standard material parameters they are sRGB (with basic colour management).
- Node thumbnails are delivered bottom up.
- `BrowseFiles` does not show links to folders, and `GeFExist()` does not accept them as folders. Iterating with `maxon::Url` sees them.
- `C4D_PATH_PREFS` points to the `prefs` subfolder.
- In 2024.2, `SetActiveDocument()`, `KillDocument()`, the Close command and creating a Pyro tag from Python sometimes block the program forever, even without this plugin. So the tests do not cover Pyro simulation (its grids are checked through OpenVDB). `closing.py` checks closing scenes with an open Live Viewer: it opens scenes with `LoadFile()`, which does not block.

## The Octane format

Reconstructed from `benchmark.orbx` of OctaneBench 2025.2.1. Type numbers and input names missing there come from OTOY's public [OctaneBlender](https://github.com/OTOY-NZ/OctaneBlender) sources (`OctaneBase.h`, node descriptions); none of that code is used. `.orbx` is not a ZIP but a container of its own: a header, parts of up to 1 MiB, a directory at the end. The graph is in `project.ocs`: XML with numeric node types.

- The directory is written twice at the end of the container, each time followed by its length (4 bytes) and the mark `04 11 5a 9f`. **Opening our files in Octane itself has not been tested.**
- Reading was checked against OTOY's "Universal Material Starter Set" (78 materials, version 11.00.04): all of them open, and their look was compared with OTOY's pictures by eye.
- The watt scale of Octane lights is not documented. We take W/(m²·sr) without conversion: the OctaneBench scenes look correctly exposed that way.
- Export writes Diffuse, Glossy, Specular and Mix Material as long as they can hold everything, otherwise Universal Material.
- The colour of metal is `albedo`; `specular` affects the dielectric only, and the engine does the same. In RGB IOR mode the colour is computed from n and k. IOR + color mode takes the colour only, Edge Tint is not supported.
- Diffuse reflection and transmission add up in Octane, while the engine divides light between them: `setBody()` converts one into the other.
- Import replaces these with a constant colour: Tile Patterns, Baking Texture, Gaussian Spectrum, UVW Transform. Cinema 4D noise and Voronoi use independent procedural approximations. Displacement understands pictures only.
- Object layers carry visibility for camera and shadows. Scatter is read only with embedded matrices, not from a file.
- Without a counterpart in the file, and therefore grey: Triplanar, Checks, UV, Polygon Side, Instance Color, Range and Weight, W Coordinate.
- Point lights are exported as small glowing spheres, spots and IES lose their direction. Curves and volumes are skipped. The console reports every loss.

## KOMPAS-3D

`KompasPlugin` builds `octa.rtw`, a library that KOMPAS-3D loads into its own process. Configure with `-DOCTA_KOMPAS_SDK=<SDK folder of KOMPAS>`.

- **Inside, not beside.** `kompas_model.cpp` reads parts, meshes, colours and the view through the automation interfaces. In the process of KOMPAS an assembly of 278 parts takes 1.5 s; the same calls from another program took minutes.
- **Yes is 1.** Inside the process logical results come as 1, from outside as -1. Never compare with `VARIANT_TRUE`.
- **Fineness.** `SetFacetSag` and `SetFacetAngle` control the meshes. `SetFacetSize(1)` cuts every face into millimetres and fills the memory.
- **Threads.** KOMPAS answers in its main thread only, where the window lives. Reading goes on in portions of a timer, rendering in a thread of its own.
- **Units.** KOMPAS has millimetres and z up, the scene centimetres and y up. The camera follows from three pick rays.
- **Materials** come from the model: the name of the material of a part and its colour decide the look. A metal is shown bare only when its colour is a middle grey, because KOMPAS gives a default steel to every part, painted or not.
- **Tree.** Subassemblies and parts are listed as KOMPAS nests them, equal neighbours on one line. A change to a subassembly goes to every kind of part in it. Surfaces that KOMPAS hides, such as helpers under the skin of a part, are left out.
- **Perspective.** With perspective the pick rays begin somewhere between the eye and the model; the eye is where they meet.
- **Settings** of parts, light, camera and picture lie next to the model as `Model.a3d.octa`, written once something was changed. Unsaved documents and folders without the right to write fall back to `%LOCALAPPDATA%\Octa\KOMPAS`. The files of KOMPAS are never changed.
- **Mouse** as in KOMPAS: the right button turns, the pressed wheel moves, the turned wheel zooms; a left click picks a part. Turning goes about the axis of the model that points up in the picture.
- **Faults stay inside.** `guard.cpp` catches faults of the graphics driver in the render thread and while the window opens. The window then shows the code, `%LOCALAPPDATA%\Octa\kompas.log` names the module and the place, and `kompas-crash.dmp` holds the threads.
- **Own runtime.** The engine and `octa.rtw` link the C++ runtime statically, since an older shared one breaks `std::mutex` of newer compilers. Only `slang-compiler.dll` still needs the shared one; without it materials lose their nodes and rendering goes on.
- **Registration.** KOMPAS lists its libraries in `%APPDATA%\ASCON\KOMPAS-3D\<version>\<program>.kit.config` and writes the list again when it closes. `Installer/Targets.cs` adds Octa there while KOMPAS is not running and keeps a copy of the first list as `.before-octa`. `octa.xml` next to the library describes the button for the ribbon.

## Drivers

Tested on AMD Radeon 780M and Intel Arc (Core Ultra 7 155H, driver 101.8826). What Intel's driver needed:

- No pointer moved to the slots of one pixel (`frame.deep + offset`): its compiler crashes. Indices work.
- No any-hit program that notes something and then rejects the hit: the notes are lost. Volumes are collected with a ray query.
- No division by zero where infinity is meant: rays exactly along an axis missed the bounds of volumes, see `inverseDirection()`.
- Patience: it compiles the full path tracer for three to four minutes, once per version. The result is kept in the pipeline cache. Scenes that only need shadow catchers, softened caustics and shadows through glass, as in KOMPAS-3D, take a lighter one that is ready in 73 seconds.

### A card that is reset

Windows resets a graphics card that works on one submission for about two seconds, and everything on it is lost (`VK_ERROR_DEVICE_LOST`).

- Samples are traced in pieces of a given time. A changed scene starts with a small piece, because the speed of the last scene says nothing about it, and the slowest place of the last sample limits all pieces of the next.
- Structures are built and compacted in groups.
- Submissions longer than 0.3 seconds are written to the log with their place in the source.
- If it happens anyway, the Live Viewers of Cinema 4D and KOMPAS-3D start a new engine up to three times, a final render and a thumbnail once, with smaller pieces. `SPEKTRA_TEST_DEVICE_LOST=45` lets the 45th submission fail to try that.

### Render regions

Only the region is traced, but bloom, glow, glare and veil need the whole picture. The post processor keeps the last whole picture before the imager and puts the region into it.

## Octane data in .c4d files

Cinema 4D keeps the parameters of plugins it does not have. `octane_document.cpp` reads them by number: the materials (1029501 and the separate mix, composite, portal, clipping and shadow catcher types), their textures, and the tags of lights (1029526), sky (1029643), daylight (1029754) and camera (1029524). OTOY does not document the numbers. They come from comparing scenes and from the open [renderEngine](https://github.com/DunHouGo/renderEngine) wrapper.

How the values are meant was measured: eight scenes of several artists were rendered next to the pictures their authors made with Octane, and light levels were compared region by region.

| What | Rule |
| --- | --- |
| Colours | stored linear, whatever the document does |
| Picture gamma | the exponent that turns the values of the file into light |
| Channels of a material | each has a switch; one that is off counts as black, the transmission of glass as clear |
| Film width | micrometres in the document, nanometres in the spectral BSDF |
| Normal maps | read as directions; gamma does not matter, power is the strength; the slopes of a bump map are added |
| Bump maps | a white picture stands for a centimetre, procedural patterns for a tenth of that |
| Noise | bounded S-curve around one half (approximate), then gamma. For bump the contrast scales slopes without clipping |
| Turbulence as relief | without a projection, 16 waves across the mesh and about 8 cm high (fitted to one scene) |
| White of old documents | a flat spectrum: lamps given by temperature turn bluish, (0.80, 1.05, 1.10) at 6500 K |
| Nishita sky | textbook numbers: haze of 21e-6 per metre at turbidity 2.2, no ozone, sun and sky in their natural proportion |
| Nested dielectrics | since version 2020; without the setting every transparent surface borders on air |
| Fake Shadows | light samples and paths from matte surfaces go straight through, tinted by the transmission at every surface |
| Direct lighting | lights found through glass after a matte surface do not count, so glass without Fake Shadows casts dark shadows |
| Dirt | the radius is in metres |
| Colour correction | the gamma is an exponent; brightness and its scale multiply |
| Displacement | black stays in place; an inverted picture pushes inwards |
| Projection of the texture tag | box, flat, cylinder and sphere as Cinema 4D projects them, also from a tag on a parent |
| Distribution of emission | a constant colour multiplies the light; pictures and photometric files are not read |
| Rough reflections | as strong as those of a smooth surface (`SPK_MATERIAL_CLEAR_GRAZING`); on coatings a round lobe cos^n around the mirror direction, n = 1/roughness² − 1, which does not stretch at grazing angles |
| Lamps with a light tag | power / π, per square metre (surface brightness) or for the whole lamp; invisible lamps show in reflections with the sky behind them |
| Black bodies on materials | 4.5 % of the power unless a texture says otherwise, per square metre or for the whole surface; the colours are those of a black body |
| Emission that is not visible on diffuse | seen by the camera, in mirrors and through glass, lights nothing |
| Sky picture | turned and moved vertically; with a daylight it replaces the sky and keeps the sun |
| Visible environment | seen by the camera, and in reflections or refractions when the tag says so; without another sky the scene is lit by white surroundings |
| Daylight | its own sky colours at 3.2 times the brightness of the physical sky |
| Film response | the measured curves of `FilmCurves.inl`, by the names of the films; the gamma acts before the film unless the camera says otherwise |
| Linear response | the gamma alone turns light into what the screen shows, without the curve of sRGB |
| Autofocus | on what the centre of the picture shows; the stored distance counts when nothing is there |
| Highlight compression | `x / sqrt(1 + a x²)` with `a = 2h / (1 + h)` for the strength `h` |
| Bloom and glare | bloom shares out `1 - exp(-power / 80)` of all light evenly over all distances; glare adds, in proportion to bloom power × glare power, a glow around bright spots and an even veil over the picture |
| Kernel | taken from the settings Octane saved in the document (1029499) as long as *Use Octane Settings of the Document* is on: type, GI mode, depths, GI clamp, caustic blur, filter |

| Standard Surface | as Autodesk describes it; the subsurface colour is what comes back, the albedo follows from it (Kulla and Conty 2017); radii in metres times the scale; film in nanometres |
| Anisotropy | takes the microfacet lobe instead of the round one |
| Fog with OpenVDB files | the strongest colour of absorption plus scattering gives the density, per metre; the hottest voxel gets the temperature of the emission. How bright Octane draws fire has not been measured |
| Object tag | visibility, splines as hair (thickness is a diameter), particles and matrix objects as balls or as the listed objects |

`octane_editor.cpp` shows and changes these parameters in place. Cinema 4D writes them back unchanged when a document is saved without Octane (`Tests/c4d/octane_editing.py` compares every one).

A view that the scene was not made for can be black: film, gamma and bloom belong to the camera. On ship 2 the picture of Octane was taken apart into the light of every lamp, the sky and the glow; the strengths agree, and what lifts its dark parts is the bloom of the bright sky. The viewer therefore has an automatic exposure of its own.

Also read: the filter, the shift and the averaging of displacement maps, light masks, the focal depth, the cutoff of the bloom, and an index of one in glossy materials, which makes a mirror. Shaders of Cinema 4D that give the density of a fog box are raised to the power 2.2: Octane gets them as pictures with a gamma, and the haze in finished pictures agrees with that.

Known gaps: pictures and gradients on lamps (they count as white), the alpha type of pictures, the direction of displacement, rotations about X and Y in transforms, lens flares, light beams and the fog of the camera, frames of movie files, the tint of films that are not neutral. Post work that authors did in Photoshop is of course not in the scene.

## Mix Material and relief

- A ray chooses one of the two materials at random, with the probability Amount. Up to eight levels can be nested.
- Displacement subdivides the mesh before rendering and moves points along the normals, up to 8 million triangles per object. Edges are split until they are as short as a texel or as a pixel of the picture, and out of the picture eight pixels. The Live Viewer does it again when the camera comes or goes by about a half, in a thread of its own (`relief_worker.cpp`): Cinema 4D stays free, the surface shows plain or with its last relief meanwhile, and edges may be 1.5 pixels long, up to 2 million triangles per object. Final renders wait for the full detail. With motion blur only texels count. It needs UVs. Cinema 4D shader height maps are sampled over unit UVs at the specified detail, between 512 and 4096 per side. Relief of materials inside a Mix is ignored, the relief of the Mix itself is used.
- Falloff Map follows Octane's formula: the angle 0–90° becomes 0–1 and is raised to the power Skew.
- Rough glass and metal lose some energy: scattering between microfacets is not modelled.

## Several computers

`spkSetNetwork` gives an engine the folder of Octa Network. From then on every call that changes the scene also goes into a `SceneLog`: the scene as parts (a mesh, a picture, the materials ..), each a file named by the SHA-256 of its content, and a list of them. Numbers of meshes and pictures are those of the engine; the reader translates them. Corner normals and UVs are stored once per vertex where they agree.

- `Cluster` (in the engine) tells the Octa Network of the same computer about a new list, over loopback and with a word from `service.txt`. While something is being edited it waits for a short rest. It adds the films that come back and tells when nobody asks for samples any more.
- `Network/Service.cs` offers the list to the paired computers. They ask for the files they do not have. Files are split into blocks, each packed with the filter that suits it best (bytes of equal significance together, differences to an earlier number). Small messages overtake files.
- `octa_worker.exe` loads the scene with `spkReadScene`, renders with a seed of its own and writes the sum of its samples as half floats (`Film.cpp`): at first often, later less often. Each film replaces the one before, so a lost one does no harm.
- `Renderer::setRemoteFilm` holds the sum of all films. Every output divides by the samples of all.

Trust: each computer has a certificate of its own. Connections are TLS 1.2 with both certificates; whom they belong to is known from pairing. For that one side shows a code of eight characters, valid for ten minutes, five attempts and one computer. Both prove that they know it with an HMAC over both certificates, so nobody can sit in between. Before that, a stranger can only send a few words. Whoever is paired can have scenes rendered, and can read only the files of scenes that are offered to them. Everything read from a file of another computer is checked for its bounds and its hash.

## Moving to CUDA/OptiX

The `PathTracer.slang` of stage 2 was translated by `slangc -target cuda`; this has not been repeated after stages 3–5. `ReportHit` is in the way in `HitPrograms.slang`: Slang 2026.1 does not support it for CUDA, so the curve and volume intersection programs need a wrapper around `optixReportIntersection`.

## Not implemented yet

| Area | What is left |
|---|---|
| Kernels | Nested Dielectrics; kernels from `.orbx` are imported as path tracing |
| Materials | vertex displacement, metals by index of refraction; OSL without time, recursion and arrays as inputs |
| Network | Cryptomatte, deep images and adaptive sampling use the samples of the own computer only; Cloud is an OTOY service |
| Nodes | colour filter of images |
| Volumes | sparse grids (dense now) |
| Cinema 4D | Team Render, macOS, frames of movie files as textures |
| Cryptomatte | EXR metadata: the layers are there, the manifest has to be given by hand |
| GPU | pooling memory of several cards (NVLink); several cards were tested only as two logical devices on one |
