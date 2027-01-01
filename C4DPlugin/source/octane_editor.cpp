#include "octane_editor.h"

#include "c4d_symbols.h"
#include "octane_document.h"

#include "customgui_filename.h"
#include "customgui_gradient.h"
#include "xbitmap.h"

namespace spektra
{

namespace
{

enum class Kind : UChar
{
	HEAD,           // a title; id: the switch of the group, or 0
	NUMBER,
	INTEGER,
	SWITCH,
	COLOR,
	CHOICE,         // the choices: "value:name|value:name"
	TEXTURE,
	FILE,
	GRADIENT
};

struct Row
{
	Int32 id;
	const Char* label;
	Kind kind;
	Float low = 0.0, high = 1.0, step = 0.01;
	const Char* choices = nullptr;
	UInt32 types = ~0u;             // of materials, one bit for each
};

// Octane's numbers of the types, in the order of the bits.
constexpr Int32 kTypes[] = { 2510, 2511, 2513, 2514, 2515, 2516 };
constexpr UInt32 D = 1, G = 2, S = 4, M = 8, T = 16, U = 32;
constexpr Float kMany = 1e6;

constexpr Row kMaterial[] = {
	{ 2509, "Type", Kind::CHOICE, 0, 0, 0, "2510:Diffuse|2511:Glossy|2513:Specular|2514:Metallic|2515:Toon|2516:Universal" },
	{ 2563, "Diffuse", Kind::HEAD, 0, 0, 0, nullptr, D | G | T | U },
	{ 2515, "Color", Kind::COLOR, 0, 0, 0, nullptr, D | G | T | U }, { 2518, "Float", Kind::NUMBER, 0, 1, 0.01, nullptr, D | G | T | U }, { 2517, "Texture", Kind::TEXTURE, 0, 0, 0, nullptr, D | G | T | U },
	{ 2564, "Specular", Kind::HEAD, 0, 0, 0, nullptr, G | M | T }, { 2564, "Metallic", Kind::HEAD, 0, 0, 0, nullptr, U },
	{ 2522, "Color", Kind::COLOR, 0, 0, 0, nullptr, G | M | T }, { 2523, "Float", Kind::NUMBER, 0, 1, 0.01, nullptr, G | M | T | U }, { 2524, "Texture", Kind::TEXTURE, 0, 0, 0, nullptr, G | M | T | U },
	{ 2565, "Roughness", Kind::HEAD, 0, 0, 0, nullptr, G | S | M | T | U },
	{ 2532, "Float", Kind::NUMBER, 0, 1, 0.01, nullptr, G | S | M | T | U }, { 2533, "Texture", Kind::TEXTURE, 0, 0, 0, nullptr, G | S | M | T | U },
	{ 2597, "Anisotropy", Kind::HEAD, 0, 0, 0, nullptr, G | S | M | U },
	{ 2590, "Anisotropy", Kind::NUMBER, -1, 1, 0.01, nullptr, G | S | M | U }, { 2647, "Texture", Kind::TEXTURE, 0, 0, 0, nullptr, G | S | M | U }, { 2591, "Rotation", Kind::TEXTURE, 0, 0, 0, nullptr, G | S | M | U },
	{ 2604, "Sheen Layer", Kind::HEAD, 0, 0, 0, nullptr, G | M | U },
	{ 2624, "Sheen", Kind::NUMBER, 0, 1, 0.01, nullptr, G | M | U }, { 2605, "Texture", Kind::TEXTURE, 0, 0, 0, nullptr, G | M | U }, { 2611, "Roughness", Kind::NUMBER, 0, 1, 0.01, nullptr, G | M | U },
	{ 2625, "Roughness Texture", Kind::TEXTURE, 0, 0, 0, nullptr, G | M | U },
	{ 2614, "Coating Layer", Kind::HEAD, 0, 0, 0, nullptr, U },
	{ 2620, "Coating", Kind::NUMBER, 0, 1, 0.01, nullptr, U }, { 2615, "Texture", Kind::TEXTURE, 0, 0, 0, nullptr, U }, { 2616, "Roughness", Kind::NUMBER, 0, 1, 0.01, nullptr, U },
	{ 2621, "Roughness Texture", Kind::TEXTURE, 0, 0, 0, nullptr, U }, { 2617, "IOR", Kind::NUMBER, 1, 8, 0.01, nullptr, U }, { 2622, "Bump", Kind::TEXTURE, 0, 0, 0, nullptr, U },
	{ 2623, "Normal", Kind::TEXTURE, 0, 0, 0, nullptr, U },
	{ 2567, "Film Layer", Kind::HEAD, 0, 0, 0, nullptr, G | S | M | U },
	{ 2537, "Width", Kind::NUMBER, 0, 1, 0.001, nullptr, G | S | M | U }, { 2535, "Texture", Kind::TEXTURE, 0, 0, 0, nullptr, G | S | M | U }, { 2538, "Film IOR", Kind::NUMBER, 1, 8, 0.01, nullptr, G | S | M | U },
	{ 2574, "Transmission", Kind::HEAD, 0, 0, 0, nullptr, D | S | U },
	{ 2632, "Type", Kind::CHOICE, 0, 0, 0, "0:Specular|1:Diffuse|2:Thin Wall|3:Thin Wall (Diffuse)", U },
	{ 2554, "Color", Kind::COLOR, 0, 0, 0, nullptr, D | S | U }, { 2556, "Float", Kind::NUMBER, 0, 1, 0.01, nullptr, D | S | U }, { 2555, "Texture", Kind::TEXTURE, 0, 0, 0, nullptr, D | S | U },
	{ 0, "Index", Kind::HEAD, 0, 0, 0, nullptr, G | S | M | U },
	{ 2551, "Index", Kind::NUMBER, 1, 8, 0.001, nullptr, G | S | U }, { 2552, "Dispersion", Kind::NUMBER, 0, 1, 0.001, nullptr, S | U },
	{ 2606, "Reflection Mode", Kind::CHOICE, 0, 0, 0, "0:Artistic|1:IOR + Color|2:RGB IOR", M | U },
	{ 2588, "n Red", Kind::NUMBER, 0, 20, 0.01, nullptr, M | U }, { 2589, "k Red", Kind::NUMBER, 0, 20, 0.01, nullptr, M | U }, { 2607, "n Green", Kind::NUMBER, 0, 20, 0.01, nullptr, M | U },
	{ 2608, "k Green", Kind::NUMBER, 0, 20, 0.01, nullptr, M | U }, { 2609, "n Blue", Kind::NUMBER, 0, 20, 0.01, nullptr, M | U }, { 2610, "k Blue", Kind::NUMBER, 0, 20, 0.01, nullptr, M | U },
	{ 2569, "Bump", Kind::HEAD }, { 2539, "Texture", Kind::TEXTURE },
	{ 2570, "Normal", Kind::HEAD }, { 2542, "Texture", Kind::TEXTURE },
	{ 2578, "Displacement", Kind::HEAD }, { 2580, "Texture", Kind::TEXTURE },
	{ 2571, "Opacity", Kind::HEAD }, { 2547, "Float", Kind::NUMBER }, { 2545, "Texture", Kind::TEXTURE },
	{ 2576, "Medium", Kind::HEAD, 0, 0, 0, nullptr, D | S | U }, { 2560, "Medium", Kind::TEXTURE, 0, 0, 0, nullptr, D | S | U },
	{ 2575, "Emission", Kind::HEAD }, { 2557, "Emission", Kind::TEXTURE },
	{ 2577, "Fake Shadows", Kind::HEAD, 0, 0, 0, nullptr, S }, { 2562, "Fake Shadows", Kind::SWITCH, 0, 0, 0, nullptr, S }, { 2628, "Thin Wall", Kind::SWITCH, 0, 0, 0, nullptr, S },
	{ 2630, "Material Layer", Kind::TEXTURE }
};

constexpr Row kStandardSurface[] = {
	{ 2615, "Base Layer", Kind::HEAD }, { 2515, "Weight", Kind::NUMBER }, { 2516, "Weight Texture", Kind::TEXTURE }, { 2517, "Color", Kind::COLOR }, { 2518, "Color Texture", Kind::TEXTURE },
	{ 2521, "Metalness", Kind::NUMBER }, { 2522, "Metalness Texture", Kind::TEXTURE },
	{ 2616, "Specular", Kind::HEAD }, { 2523, "Weight", Kind::NUMBER }, { 2524, "Weight Texture", Kind::TEXTURE }, { 2525, "Color", Kind::COLOR }, { 2526, "Color Texture", Kind::TEXTURE },
	{ 2527, "Roughness", Kind::NUMBER }, { 2528, "Roughness Texture", Kind::TEXTURE }, { 2529, "IOR", Kind::NUMBER, 1, 8, 0.01 }, { 2531, "Anisotropy", Kind::NUMBER, -1, 1, 0.01 }, { 2533, "Rotation", Kind::NUMBER, 0, 1, 0.01 },
	{ 2622, "Transmission", Kind::HEAD }, { 2535, "Weight", Kind::NUMBER }, { 2536, "Weight Texture", Kind::TEXTURE }, { 2537, "Color", Kind::COLOR }, { 2538, "Color Texture", Kind::TEXTURE },
	{ 2539, "Depth", Kind::NUMBER, 0, kMany, 0.01 }, { 2544, "Abbe Number", Kind::NUMBER, 0, 100, 1 },
	{ 2619, "Subsurface", Kind::HEAD }, { 2549, "Weight", Kind::NUMBER }, { 2550, "Weight Texture", Kind::TEXTURE }, { 2551, "Color", Kind::COLOR }, { 2552, "Color Texture", Kind::TEXTURE }, { 2553, "Radius", Kind::COLOR },
	{ 2555, "Scale", Kind::NUMBER, 0, 1000, 0.01 }, { 2556, "Anisotropy", Kind::NUMBER, -1, 1, 0.01 },
	{ 2617, "Coating", Kind::HEAD }, { 2557, "Weight", Kind::NUMBER }, { 2558, "Weight Texture", Kind::TEXTURE }, { 2559, "Color", Kind::COLOR }, { 2561, "Roughness", Kind::NUMBER }, { 2563, "IOR", Kind::NUMBER, 1, 8, 0.01 },
	{ 2618, "Sheen", Kind::HEAD }, { 2571, "Weight", Kind::NUMBER }, { 2572, "Weight Texture", Kind::TEXTURE }, { 2573, "Color", Kind::COLOR }, { 2575, "Roughness", Kind::NUMBER },
	{ 2623, "Emission", Kind::HEAD }, { 2577, "Weight", Kind::NUMBER }, { 2579, "Color", Kind::COLOR }, { 2661, "Emission", Kind::TEXTURE },
	{ 2620, "Thin Film", Kind::HEAD }, { 2581, "Thickness", Kind::NUMBER, 0, 2000, 1 }, { 2583, "Film IOR", Kind::NUMBER, 1, 8, 0.01 },
	{ 0, "Geometry", Kind::HEAD }, { 2584, "Thin Wall", Kind::SWITCH }, { 2591, "Opacity", Kind::NUMBER }, { 2592, "Opacity Texture", Kind::TEXTURE }, { 2585, "Bump", Kind::TEXTURE }, { 2586, "Normal", Kind::TEXTURE }, { 2587, "Displacement", Kind::TEXTURE },
	{ 2593, "Material Layer", Kind::TEXTURE }
};

constexpr Row kHair[] = {
	{ 2606, "Mode", Kind::CHOICE, 0, 0, 0, "0:Albedo|1:Melanin + Pheomelanin" }, { 2601, "Albedo", Kind::COLOR }, { 2600, "Albedo Texture", Kind::TEXTURE }, { 2603, "Melanin", Kind::NUMBER }, { 2605, "Pheomelanin", Kind::NUMBER },
	{ 2618, "Specular", Kind::COLOR }, { 2608, "Longitudinal Roughness", Kind::NUMBER }, { 2610, "Azimuthal Roughness", Kind::NUMBER }, { 2612, "Offset", Kind::NUMBER, -90, 90, 0.5 }, { 2619, "Index", Kind::NUMBER, 1, 3, 0.01 },
	{ 2627, "Opacity", Kind::NUMBER }, { 2628, "Emission", Kind::TEXTURE },
};
constexpr Row kLayer[] = {
	{ 1194, "Enabled", Kind::SWITCH },
	{ 1191, "Type", Kind::CHOICE, 0, 0, 0, "1:Diffuse|2:Group|4:Metallic|8:Sheen|16:Specular|32:Coating" },
	{ 2000, "Color", Kind::TEXTURE }, { 2003, "Roughness", Kind::TEXTURE },
	{ 2004, "Bump", Kind::TEXTURE }, { 2005, "Normal", Kind::TEXTURE }, { 2006, "Opacity", Kind::TEXTURE },
	{ 2050, "Layer 1", Kind::TEXTURE },
	{ 2051, "Layer 2", Kind::TEXTURE },
	{ 2052, "Layer 3", Kind::TEXTURE },
	{ 2053, "Layer 4", Kind::TEXTURE },
	{ 2054, "Layer 5", Kind::TEXTURE },
	{ 2055, "Layer 6", Kind::TEXTURE },
	{ 2056, "Layer 7", Kind::TEXTURE },
	{ 2057, "Layer 8", Kind::TEXTURE },
};
constexpr Row kLayered[] = {
	{ 1300, "Layer 1", Kind::TEXTURE },
	{ 1301, "Layer 2", Kind::TEXTURE },
	{ 1302, "Layer 3", Kind::TEXTURE },
	{ 1303, "Layer 4", Kind::TEXTURE },
	{ 1304, "Layer 5", Kind::TEXTURE },
	{ 1305, "Layer 6", Kind::TEXTURE },
	{ 1306, "Layer 7", Kind::TEXTURE },
	{ 1307, "Layer 8", Kind::TEXTURE },
	{ 1308, "Layer 9", Kind::TEXTURE },
	{ 1309, "Layer 10", Kind::TEXTURE },
	{ 1310, "Layer 11", Kind::TEXTURE },
	{ 1311, "Layer 12", Kind::TEXTURE },
};
constexpr Row kMix[] = { { 1277, "Amount", Kind::NUMBER }, { 1270, "Amount Texture", Kind::TEXTURE } };

constexpr Row kImage[] = { { 1100, "File", Kind::FILE }, { 1109, "Power", Kind::NUMBER, 0, kMany, 0.01 }, { 1102, "Gamma", Kind::NUMBER, 0.1, 8, 0.1 }, { 1104, "Invert", Kind::SWITCH }, { 1110, "UV Transform", Kind::TEXTURE },
	{ 1111, "Projection", Kind::TEXTURE } };
constexpr Row kColor[] = { { 1200, "Color", Kind::COLOR } };
constexpr Row kFloat[] = { { 1080, "Value", Kind::NUMBER, -kMany, kMany, 0.01 } };
constexpr Row kGradient[] = { { 1131, "Gradient", Kind::GRADIENT }, { 1130, "Texture", Kind::TEXTURE } };
constexpr Row kMultiply[] = { { 1140, "Texture 1", Kind::TEXTURE }, { 1141, "Texture 2", Kind::TEXTURE } };
constexpr Row kFalloff[] = { { 1163, "Mode", Kind::CHOICE, 0, 0, 0, "0:Normal vs. Eye Ray|1:Normal vs. Vector 90 deg|2:Normal vs. Vector 180 deg" }, { 1160, "Minimum", Kind::NUMBER }, { 1161, "Maximum", Kind::NUMBER },
	{ 1162, "Falloff Skew", Kind::NUMBER, 0.1, 15, 0.1 } };
constexpr Row kCorrection[] = { { 1050, "Texture", Kind::TEXTURE }, { 1051, "Invert", Kind::SWITCH }, { 1057, "Brightness", Kind::NUMBER, 0, kMany, 0.01 }, { 1053, "Brightness Scale", Kind::NUMBER, 0, kMany, 0.01 },
	{ 1055, "Gamma", Kind::NUMBER, 0.01, 10, 0.01 }, { 1058, "Hue", Kind::NUMBER, -1, 1, 0.01 }, { 1059, "Saturation", Kind::NUMBER, 0, 100, 0.01 }, { 1060, "Contrast", Kind::NUMBER, 0, 1000, 0.01 } };
constexpr Row kTransform[] = { { 1268, "Rotation", Kind::NUMBER, -360, 360, 1 }, { 1275, "Lock Aspect Ratio", Kind::SWITCH }, { 1269, "Scale X", Kind::NUMBER, 0, kMany, 0.01 }, { 1270, "Scale Y", Kind::NUMBER, 0, kMany, 0.01 },
	{ 1271, "Scale Z", Kind::NUMBER, 0, kMany, 0.01 }, { 1272, "Move X", Kind::NUMBER, -kMany, kMany, 0.01 }, { 1273, "Move Y", Kind::NUMBER, -kMany, kMany, 0.01 }, { 1274, "Move Z", Kind::NUMBER, -kMany, kMany, 0.01 } };
constexpr Row kNoise[] = { { 1226, "Type", Kind::CHOICE, 0, 0, 0, "0:Perlin|1:Turbulence|2:Circular|3:Chips|4:Voronoi" }, { 1225, "Octaves", Kind::INTEGER, 1, 16, 1 }, { 1230, "Omega", Kind::NUMBER }, { 1228, "Power", Kind::NUMBER, 0, kMany, 0.01 },
	{ 1231, "Gamma", Kind::NUMBER, 0.01, 100, 0.01 }, { 1232, "Contrast", Kind::NUMBER, 0, 1000, 0.01 }, { 1227, "Invert", Kind::SWITCH }, { 1223, "UVW Transform", Kind::TEXTURE }, { 1224, "Projection", Kind::TEXTURE } };
constexpr Row kTurbulence[] = { { 1222, "Octaves", Kind::INTEGER, 1, 16, 1 }, { 1234, "Omega", Kind::NUMBER }, { 1232, "Power", Kind::NUMBER, 0, kMany, 0.01 }, { 1239, "Gamma", Kind::NUMBER, 0.01, 100, 0.01 }, { 1238, "Invert", Kind::SWITCH },
	{ 1228, "UVW Transform", Kind::TEXTURE }, { 1231, "Projection", Kind::TEXTURE } };
constexpr Row kMarble[] = { { 1131, "Power", Kind::NUMBER, 0, kMany, 0.01 }, { 1132, "Offset", Kind::NUMBER, -kMany, kMany, 0.01 }, { 1123, "Octaves", Kind::INTEGER, 1, 16, 1 }, { 1133, "Omega", Kind::NUMBER }, { 1134, "Variance", Kind::NUMBER, 0, 5, 0.01 },
	{ 1130, "UVW Transform", Kind::TEXTURE }, { 1135, "Projection", Kind::TEXTURE } };
constexpr Row kDirt[] = { { 1240, "Strength", Kind::NUMBER, 0, 10, 0.01 }, { 1241, "Details", Kind::NUMBER, 0, 100, 0.1 }, { 1242, "Radius", Kind::NUMBER, 0, kMany, 0.01 }, { 1243, "Invert Normal", Kind::SWITCH } };
constexpr Row kDisplacement[] = { { 2050, "Texture", Kind::TEXTURE }, { 2052, "Height", Kind::NUMBER, -kMany, kMany, 0.1 }, { 2054, "Mid Level", Kind::NUMBER },
	{ 2051, "Level of Detail", Kind::CHOICE, 0, 0, 0, "8:256 x 256|9:512 x 512|10:1024 x 1024|11:2048 x 2048|12:4096 x 4096|13:8192 x 8192" } };
constexpr Row kBlackBody[] = { { 2021, "Power", Kind::NUMBER, 0, kMany, 1 }, { 2020, "Temperature", Kind::NUMBER, 500, 12000, 50 }, { 2024, "Texture", Kind::TEXTURE }, { 2023, "Distribution", Kind::TEXTURE }, { 2027, "Surface Brightness", Kind::SWITCH },
	{ 2028, "Visible on Diffuse", Kind::SWITCH }, { 2032, "Visible on Specular", Kind::SWITCH } };
constexpr Row kTextureEmission[] = { { 2171, "Power", Kind::NUMBER, 0, kMany, 1 }, { 2170, "Texture", Kind::TEXTURE }, { 2172, "Distribution", Kind::TEXTURE }, { 2175, "Surface Brightness", Kind::SWITCH }, { 2177, "Visible on Diffuse", Kind::SWITCH },
	{ 2178, "Visible on Specular", Kind::SWITCH } };
constexpr Row kScattering[] = { { 2024, "Density", Kind::NUMBER, 0, kMany, 0.1 }, { 2020, "Absorption", Kind::TEXTURE }, { 2026, "Invert Absorption", Kind::SWITCH }, { 2021, "Scattering", Kind::TEXTURE }, { 2022, "Phase", Kind::NUMBER, -1, 1, 0.01 },
	{ 2023, "Emission", Kind::TEXTURE } };
constexpr Row kAbsorption[] = { { 2001, "Density", Kind::NUMBER, 0, kMany, 0.1 }, { 2000, "Absorption", Kind::TEXTURE }, { 2003, "Invert Absorption", Kind::SWITCH } };
constexpr Row kVolumeMedium[] = { { 2322, "Density", Kind::NUMBER, 0, kMany, 0.1 }, { 2320, "Absorption", Kind::TEXTURE }, { 2323, "Invert Absorption", Kind::SWITCH }, { 2324, "Scattering", Kind::TEXTURE }, { 2326, "Phase", Kind::NUMBER, -1, 1, 0.01 },
	{ 2327, "Emission", Kind::TEXTURE } };
constexpr Row kTiles[] = { { 1100, "File", Kind::FILE }, { 1114, "Grid X", Kind::INTEGER, 1, 4096, 1 }, { 1115, "Grid Y", Kind::INTEGER, 1, 4096, 1 }, { 1117, "Start", Kind::INTEGER, 0, 1e6, 1 }, { 1118, "Digits", Kind::INTEGER, 1, 12, 1 },
	{ 1109, "Power", Kind::NUMBER, 0, kMany, 0.01 }, { 1102, "Gamma", Kind::NUMBER, 0.1, 8, 0.1 }, { 1104, "Invert", Kind::SWITCH }, { 1122, "Empty Tiles", Kind::COLOR }, { 1110, "UV Transform", Kind::TEXTURE }, { 1111, "Projection", Kind::TEXTURE } };
constexpr Row kHighlight[] = { { 1204, "Instance ID", Kind::INTEGER, 0, 1e9, 1 }, { 1200, "Highlight Color", Kind::COLOR }, { 1201, "Highlight Texture", Kind::TEXTURE }, { 1202, "Regular Color", Kind::COLOR }, { 1203, "Regular Texture", Kind::TEXTURE },
	{ 1205, "Swap Colors", Kind::SWITCH } };
constexpr Row kCinemaNoise[] = { { 2000, "Power", Kind::NUMBER, 0, kMany, 0.01 }, { 2003, "Octaves", Kind::NUMBER, 1, 20, 0.1 }, { 2004, "Lacunarity", Kind::NUMBER, 0, 10, 0.01 }, { 2005, "Gain", Kind::NUMBER, 0, 1, 0.01 }, { 2006, "Global Scale", Kind::NUMBER, 0, kMany, 0.01 },
	{ 2010, "Time", Kind::NUMBER, -kMany, kMany, 0.01 }, { 2014, "Seed", Kind::INTEGER, 0, 1e6, 1 }, { 2011, "Absolute", Kind::SWITCH }, { 2012, "Use 4D Noise", Kind::SWITCH }, { 2008, "Transform", Kind::TEXTURE }, { 2009, "Projection", Kind::TEXTURE } };
constexpr Row kBitmap[] = { { BITMAPSHADER_FILENAME, "File", Kind::FILE } };

constexpr Row kLight[] = { { 1161, "Enable", Kind::SWITCH }, { 1159, "Type", Kind::CHOICE, 0, 0, 0, "0:Black Body|1:Texture" }, { 1151, "Power", Kind::NUMBER, 0, kMany, 1 }, { 1152, "Temperature", Kind::NUMBER, 500, 12000, 50 }, { 1155, "Texture", Kind::TEXTURE },
	{ 1154, "Distribution", Kind::TEXTURE }, { 1166, "Surface Brightness", Kind::SWITCH }, { 1172, "Double Sided", Kind::SWITCH }, { 1158, "Opacity", Kind::NUMBER }, { 1163, "Camera Visibility", Kind::SWITCH }, { 1167, "Visible on Diffuse", Kind::SWITCH },
	{ 1170, "Visible on Specular", Kind::SWITCH } };
constexpr Row kSky[] = { { 1150, "Texture", Kind::TEXTURE }, { 1151, "Power", Kind::NUMBER, 0, kMany, 0.01 }, { 1154, "Rotation X", Kind::NUMBER, -1, 1, 0.001 }, { 1155, "Rotation Y", Kind::NUMBER, -1, 1, 0.001 },
	{ 1162, "Type", Kind::CHOICE, 0, 0, 0, "0:Primary Environment|1:Visible Environment" }, { 1159, "Backplate", Kind::SWITCH }, { 1160, "Reflections", Kind::SWITCH }, { 1161, "Refractions", Kind::SWITCH } };
constexpr Row kDaylight[] = { { 1231, "Power", Kind::NUMBER, 0, kMany, 0.01 }, { 1230, "Sky Turbidity", Kind::NUMBER, 2, 15, 0.1 }, { 1232, "North Offset", Kind::NUMBER, -1, 1, 0.001 }, { 1236, "Sun Size", Kind::NUMBER, 0.1, 30, 0.1 },
	{ 1234, "Sky Color", Kind::COLOR }, { 1235, "Sunset Color", Kind::COLOR }, { 1246, "Ground Color", Kind::COLOR }, { 1237, "Mix Sky Texture", Kind::SWITCH }, { 1240, "Medium", Kind::TEXTURE }, { 1241, "Medium Radius", Kind::NUMBER, 0, kMany, 1 } };
constexpr Row kCamera[] = { { 0, "Lens", Kind::HEAD }, { 1412, "Aperture", Kind::NUMBER, 0, kMany, 0.01 }, { 1459, "Aperture Aspect Ratio", Kind::NUMBER, 0.1, 10, 0.01 }, { 1419, "Auto Focus", Kind::SWITCH },
	{ 1423, "Camera Imager", Kind::HEAD }, { 1424, "Exposure", Kind::NUMBER, 0, 4096, 0.01 }, { 1427, "Gamma", Kind::NUMBER, 0.1, 32, 0.01 }, { 1454, "Highlight Compression", Kind::NUMBER }, { 1429, "Vignetting", Kind::NUMBER },
	{ 1430, "Saturation", Kind::NUMBER, 0, 4, 0.01 }, { 1435, "Saturate to White", Kind::NUMBER }, { 1436, "White Point", Kind::COLOR }, { 1471, "Gamma before Response", Kind::SWITCH },
	{ 1520, "Post Processing", Kind::HEAD }, { 1521, "Bloom Power", Kind::NUMBER, 0, kMany, 0.1 }, { 1522, "Glare Power", Kind::NUMBER, 0, kMany, 0.01 } };
constexpr Row kFog[] = { { 10003, "VDB File", Kind::FILE }, { 10011, "Import Unit", Kind::CHOICE, 0, 0, 0, "1:Millimeters|2:Centimeters|3:Decimeters|4:Meters|5:Decameters|6:Hectometers|7:Kilometers|8:Inches|9:Feet|10:Yards|11:Furlongs|12:Miles" },
	{ 10024, "Medium", Kind::TEXTURE }, { 10020, "Absorption Scale", Kind::NUMBER, 0, kMany, 0.01 }, { 10021, "Scatter Scale", Kind::NUMBER, 0, kMany, 0.01 }, { 10022, "Emission Scale", Kind::NUMBER, 0, kMany, 0.1 },
	{ 10012, "Offset", Kind::INTEGER, -1e6, 1e6, 1 }, { 10013, "First Frame", Kind::INTEGER, 0, 1e6, 1 }, { 10014, "Last Frame", Kind::INTEGER, 0, 1e6, 1 }, { 10032, "Loop", Kind::SWITCH } };

struct Page
{
	Int32 type;
	const Char* name;
	const Row* rows;
	Int count;
};
template <Int N> constexpr Page page(Int32 type, const Char* name, const Row (&rows)[N]) { return { type, name, rows, N }; }

constexpr Page kPages[] = {
	page(1052932, "Material Layer", kLayer), page(1052933, "Layered Material", kLayered),
	page(1029501, "Octane Material", kMaterial), page(1058763, "Standard Surface", kStandardSurface), page(1054119, "Hair Material", kHair), page(1029622, "Mix Material", kMix),
	page(1029508, "Image Texture", kImage), page(1029504, "RGB Spectrum", kColor), page(1029506, "Float", kFloat), page(1029513, "Gradient", kGradient), page(1029516, "Multiply", kMultiply), page(1029503, "Falloff Map", kFalloff),
	page(1029512, "Color Correction", kCorrection), page(1030961, "Transform", kTransform), page(1033698, "Noise", kNoise), page(1029522, "Turbulence", kTurbulence), page(1029523, "Marble", kMarble), page(1029975, "Dirt", kDirt),
	page(1031901, "Displacement", kDisplacement), page(1029641, "Blackbody Emission", kBlackBody), page(1029642, "Texture Emission", kTextureEmission), page(1029509, "Scattering Medium", kScattering),
	page(1029510, "Absorption Medium", kAbsorption), page(1036940, "Volume Medium", kVolumeMedium), page(Xbitmap, "Bitmap", kBitmap),
	page(1051204, "Image Tiles", kTiles), page(1060155, "Instance Highlight", kHighlight), page(1058853, "Cinema 4D Noise", kCinemaNoise),
	page(1029526, "Octane Light", kLight), page(1029643, "Octane Sky", kSky), page(1029754, "Octane Daylight", kDaylight), page(1029524, "Octane Camera", kCamera), page(1035792, "Octane Fog", kFog),
};

const Page* FindPage(const BaseList2D* node)
{
	for (const Page& p : kPages)
		if (node && node->GetType() == p.type)
			return &p;
	return nullptr;
}

// What the user has picked: the material last clicked, a tag, or an object that is or carries something of Octane.
BaseList2D* FindSelected(BaseDocument* doc)
{
	if (!doc)
		return nullptr;
	if (BaseTag* tag = doc->GetActiveTag())
		if (FindPage(tag))
			return tag;
	if (BaseObject* op = doc->GetActiveObject())
	{
		if (FindPage(op))
			return op;
		for (BaseTag* tag = op->GetFirstTag(); tag; tag = tag->GetNext())
			if (FindPage(tag))
				return tag;
	}
	BaseMaterial* material = doc->GetActiveMaterial();
	return FindPage(material) ? material : nullptr;
}

enum : Int32
{
	ID_BACK = 1000, ID_TITLE, ID_SCROLL, ID_ROWS, ID_SELECT_MATERIAL,
	ID_FIRST = 2000,                // three for every row: the value, a second button and the label
	ID_STRIDE = 3
};

class OctaneEditor : public SubDialog
{
public:
	virtual Bool CreateLayout() override
	{
		GroupBegin(0, BFH_SCALEFIT | BFV_TOP, 2, 0, ""_s, 0);
		GroupBorderSpace(6, 6, 6, 2);
		AddButton(ID_BACK, BFH_LEFT, 0, 0, GeLoadString(IDS_OE_BACK));
		AddStaticText(ID_TITLE, BFH_SCALEFIT, 0, 0, ""_s, BORDER_NONE);
		GroupEnd();
		ScrollGroupBegin(ID_SCROLL, BFH_SCALEFIT | BFV_SCALEFIT, SCROLLGROUP_VERT);
		GroupBegin(ID_ROWS, BFH_SCALEFIT | BFV_TOP, 2, 0, ""_s, 0);
		GroupEnd();
		GroupEnd();
		return true;
	}

	virtual Bool InitValues() override
	{
		Follow(true);
		return true;
	}

	virtual Bool CoreMessage(Int32 id, const BaseContainer& msg) override
	{
		if (id == EVMSG_CHANGE || id == EVMSG_DOCUMENTRECALCULATED)
			Follow(false);
		return SubDialog::CoreMessage(id, msg);
	}

	virtual Bool Command(Int32 id, const BaseContainer& msg) override
	{
		BaseDocument* doc = GetActiveDocument();
		if (id == ID_BACK)
		{
			if (_path.GetCount() > 1)
				_path.Pop();
			Build();
			return true;
		}
		BaseList2D* node = Shown(doc);
		const Page* found = FindPage(node);
		const Int32 index = (id - ID_FIRST) / ID_STRIDE;
		if (id < ID_FIRST || !found || index >= found->count)
			return true;
		const Row& row = found->rows[index];
		if (row.kind == Kind::TEXTURE)
		{
			BaseList2D* linked = node->GetDataInstanceRef().GetLink(row.id, doc, Xbase);
			if ((id - ID_FIRST) % ID_STRIDE == 1)
				Exchange(doc, node, row, linked);
			else if (linked)
			{
				Open(linked);
				Build();
			}
			else
				Exchange(doc, node, row, nullptr);
			return true;
		}
		// Dragging a slider is one step to undo.
		const Bool dragging = msg.GetBool(BFM_ACTION_INDRAG);
		if (!_dragging)
		{
			StopAllThreads();
			doc->StartUndo();
			doc->AddUndo(UNDOTYPE::CHANGE, Owner(node));
			doc->EndUndo();
		}
		_dragging = dragging;
		StopAllThreads();
		if (Store(node->GetDataInstanceRef(), row, id))
			Changed(doc, node);
		// Other types of material show other rows.
		if (row.id == 2509 && node->GetType() == 1029501)
			Build();
		return true;
	}

private:
	// The material or the object that holds a texture.
	static BaseList2D* Owner(BaseList2D* node)
	{
		BaseList2D* main = node->GetMain() ? static_cast<BaseList2D*>(node->GetMain()) : nullptr;
		return main && !main->IsInstanceOf(Tbasedocument) ? main : node;
	}

	void Changed(BaseDocument* doc, BaseList2D* node)
	{
		node->SetDirty(DIRTYFLAGS::DATA);
		node->Message(MSG_CHANGE);
		BaseList2D* owner = Owner(node);
		if (owner != node)
		{
			owner->SetDirty(DIRTYFLAGS::DATA);
			owner->Message(MSG_CHANGE);
		}
		_stamp = Stamp(node);
		EventAdd();
	}

	static UInt32 Stamp(const BaseList2D* node) { return node ? node->GetDirty(DIRTYFLAGS::DATA) : 0; }

	BaseList2D* Shown(BaseDocument* doc) const
	{
		return _path.IsEmpty() ? nullptr : static_cast<BaseList2D*>((**_path.GetLast())->GetLinkAtom(doc));
	}

	void Open(BaseList2D* node)
	{
		iferr_scope_handler { return; };
		maxon::UniqueRef<AutoAlloc<BaseLink>> link = NewObj(AutoAlloc<BaseLink>) iferr_return;
		if (!*link)
			return;
		(*link)->SetLink(node);
		_path.Append(std::move(link)) iferr_return;
	}

	// Shows what is selected now. An opened texture stays as long as its owner does.
	void Follow(Bool force)
	{
		BaseDocument* doc = GetActiveDocument();
		BaseList2D* selected = FindSelected(doc);
		BaseList2D* node = Shown(doc);
		BaseList2D* root = _path.IsEmpty() ? nullptr : static_cast<BaseList2D*>((**_path.GetFirst())->GetLinkAtom(doc));
		if (force || (selected && selected != root) || (!node && !_path.IsEmpty()))
		{
			_path.Flush();
			if (selected)
				Open(selected);
			Build();
		}
		else if (node && Stamp(node) != _stamp)
			Fill();
	}

	Bool Visible(const BaseList2D* node, const Row& row) const
	{
		if (row.types == ~0u)
			return true;
		const Int32 type = node->GetDataInstanceRef().GetInt32(2509, 2510);
		for (Int32 i = 0; i < Int32(SIZEOF(kTypes) / SIZEOF(Int32)); ++i)
			if (kTypes[i] == type)
				return (row.types & (1u << i)) != 0;
		return true;
	}

	void Build()
	{
		BaseDocument* doc = GetActiveDocument();
		BaseList2D* node = Shown(doc);
		const Page* found = FindPage(node);
		LayoutFlushGroup(ID_ROWS);
		if (found)
			for (Int i = 0; i < found->count; ++i)
			{
				const Row& row = found->rows[i];
				if (!Visible(node, row))
					continue;
				const Int32 id = ID_FIRST + Int32(i) * ID_STRIDE;
				const maxon::String label(row.label);
				if (row.kind == Kind::HEAD)
				{
					AddSeparatorH(0, BFH_SCALEFIT);
					AddSeparatorH(0, BFH_SCALEFIT);
					if (row.id)
						AddCheckbox(id, BFH_LEFT, 0, 0, label);
					else
						AddStaticText(0, BFH_LEFT, 0, 0, label, BORDER_NONE);
					AddStaticText(0, BFH_SCALEFIT, 0, 0, ""_s, BORDER_NONE);
					continue;
				}
				AddStaticText(0, BFH_LEFT, 0, 0, label, BORDER_NONE);
				switch (row.kind)
				{
					case Kind::NUMBER:
					case Kind::INTEGER: AddEditSlider(id, BFH_SCALEFIT, 80, 0); break;
					case Kind::SWITCH: AddCheckbox(id, BFH_LEFT, 0, 0, ""_s); break;
					case Kind::COLOR: AddColorField(id, BFH_SCALEFIT, 80, 14); break;
					case Kind::CHOICE:
						AddComboBox(id, BFH_SCALEFIT, 120);
						ForChoices(row, [&](Int32 value, const maxon::String& name) { AddChild(id, value, name); });
						break;
					case Kind::TEXTURE:
						GroupBegin(0, BFH_SCALEFIT, 2, 0, ""_s, 0);
						AddButton(id, BFH_SCALEFIT, 120, 0, ""_s);
						AddButton(id + 1, BFH_RIGHT, 0, 0, "..."_s);
						GroupEnd();
						break;
					case Kind::FILE:
					{
						BaseContainer settings;
						AddCustomGui(id, CUSTOMGUI_FILENAME, ""_s, BFH_SCALEFIT, 160, 0, settings);
						break;
					}
					case Kind::GRADIENT:
					{
						BaseContainer settings;
						AddCustomGui(id, CUSTOMGUI_GRADIENT, ""_s, BFH_SCALEFIT, 160, 60, settings);
						break;
					}
					default: break;
				}
			}
		LayoutChanged(ID_ROWS);
		Enable(ID_BACK, _path.GetCount() > 1);
		SetString(ID_TITLE, found ? FormatString("@  (@)", node->GetName(), maxon::String(found->name)) : node ? FormatString("@: no settings are shown for this node", node->GetName()) : GeLoadString(IDS_OE_NOTHING));
		Fill();
	}

	template <typename F> static void ForChoices(const Row& row, F&& f)
	{
		// "value:name|value:name"
		for (const Char* c = row.choices; c && *c;)
		{
			Int32 value = 0;
			for (; *c >= '0' && *c <= '9'; ++c)
				value = value * 10 + (*c - '0');
			++c;
			Char name[64] = {};
			for (Int32 i = 0; *c && *c != '|'; ++c)
				if (i < 63)
					name[i++] = *c;
			f(value, maxon::String(name));
			if (*c)
				++c;
		}
	}

	void Fill()
	{
		BaseDocument* doc = GetActiveDocument();
		BaseList2D* node = Shown(doc);
		const Page* found = FindPage(node);
		_stamp = Stamp(node);
		if (!found)
			return;
		const BaseContainer& data = node->GetDataInstanceRef();
		for (Int i = 0; i < found->count; ++i)
		{
			const Row& row = found->rows[i];
			if (!Visible(node, row))
				continue;
			const Int32 id = ID_FIRST + Int32(i) * ID_STRIDE;
			switch (row.kind)
			{
				case Kind::HEAD:
					if (row.id)
						SetBool(id, data.GetBool(row.id, true));
					break;
				case Kind::SWITCH: SetBool(id, data.GetBool(row.id)); break;
				case Kind::NUMBER:
				{
					// Sliders of values without an end grow with the value.
					const Float value = data.GetFloat(row.id);
					const Float high = row.high >= kMany ? maxon::Max(maxon::Max(10.0 * row.step, 2.0 * Abs(value)), 1.0) : row.high;
					SetFloat(id, value, row.low, row.high, row.step, FORMAT_FLOAT, row.low <= -kMany ? -high : row.low, high);
					break;
				}
				case Kind::INTEGER: SetInt32(id, data.GetInt32(row.id), Int32(row.low), Int32(row.high), 1); break;
				case Kind::CHOICE: SetInt32(id, data.GetInt32(row.id)); break;
				case Kind::COLOR: SetColorField(id, data.GetVector(row.id), 1.0, 1.0, DR_COLORFIELD_NO_BRIGHTNESS); break;
				case Kind::TEXTURE:
				{
					const BaseList2D* linked = data.GetLink(row.id, doc, Xbase);
					const Page* kind = FindPage(linked);
					SetString(id, !linked ? GeLoadString(IDS_OE_NONE) : kind ? FormatString("@  (@)", linked->GetName(), maxon::String(kind->name)) : maxon::String(linked->GetName()));
					break;
				}
				case Kind::FILE:
				{
					Filename name = data.GetFilename(row.id);
					if (!name.IsPopulated())
						name = Filename(data.GetString(row.id));
					SetFilename(id, name);
					break;
				}
				case Kind::GRADIENT:
					if (GradientCustomGui* gui = static_cast<GradientCustomGui*>(FindCustomGui(id, CUSTOMGUI_GRADIENT)))
						gui->SetData(TriState<GeData>(data.GetData(row.id)));
					break;
			}
		}
	}

	Bool Store(BaseContainer& data, const Row& row, Int32 id)
	{
		switch (row.kind)
		{
			case Kind::HEAD:
			case Kind::SWITCH:
			{
				Bool value = false;
				GetBool(id, value);
				data.SetBool(row.id, value);
				return true;
			}
			case Kind::NUMBER:
			{
				Float value = 0.0;
				GetFloat(id, value);
				data.SetFloat(row.id, value);
				return true;
			}
			case Kind::INTEGER:
			case Kind::CHOICE:
			{
				Int32 value = 0;
				GetInt32(id, value);
				data.SetInt32(row.id, value);
				return true;
			}
			case Kind::COLOR:
			{
				Vector color;
				Float brightness = 1.0;
				GetColorField(id, color, brightness);
				data.SetVector(row.id, color * brightness);
				return true;
			}
			case Kind::FILE:
			{
				Filename name;
				GetFilename(id, name);
				// Octane keeps some names as text.
				if (data.GetType(row.id) == DA_STRING)
					data.SetString(row.id, name.GetString());
				else
					data.SetFilename(row.id, name);
				return true;
			}
			case Kind::GRADIENT:
				if (GradientCustomGui* gui = static_cast<GradientCustomGui*>(FindCustomGui(id, CUSTOMGUI_GRADIENT)))
				{
					data.SetData(row.id, gui->GetData().GetValue());
					return true;
				}
				return false;
			default: return false;
		}
	}

	// Another texture for a slot. Nodes of Octane cannot be made without Octane, but those of the document can be copied.
	void Exchange(BaseDocument* doc, BaseList2D* node, const Row& row, BaseList2D* linked)
	{
		iferr_scope_handler { return; };
		constexpr Int32 kRemove = FIRST_POPUP_ID, kPicture = FIRST_POPUP_ID + 1, kCopy = FIRST_POPUP_ID + 2;
		BaseContainer menu;
		if (linked)
			menu.SetString(kRemove, GeLoadString(IDS_OE_REMOVE));
		menu.SetString(kPicture, GeLoadString(IDS_OE_PICTURE));
		maxon::BaseArray<BaseShader*> models;
		for (BaseMaterial* m = doc->GetFirstMaterial(); m; m = m->GetNext())
		{
			Collect(m->GetFirstShader(), models) iferr_return;
		}
		for (Int i = 0; i < models.GetCount(); ++i)
			menu.SetString(kCopy + Int32(i), FormatString("@: @", GeLoadString(IDS_OE_NEW), maxon::String(FindPage(models[i])->name)));
		const Int32 chosen = ShowPopupMenu(nullptr, MOUSEPOS, MOUSEPOS, menu);
		if (chosen == 0)
			return;
		BaseShader* created = nullptr;
		if (chosen == kPicture)
		{
			Filename name;
			if (!name.FileSelect(FILESELECTTYPE::IMAGES, FILESELECT::LOAD, GeLoadString(IDS_OE_PICTURE)))
				return;
			for (BaseShader* model : models)
				if (model->GetType() == 1029508)
					created = Copy(model);
			if (created)
			{
				BaseContainer& data = created->GetDataInstanceRef();
				if (data.GetType(1100) == DA_STRING)
					data.SetString(1100, name.GetString());
				else
					data.SetFilename(1100, name);
			}
			else if ((created = BaseShader::Alloc(Xbitmap)) != nullptr)
				created->SetParameter(CreateDescID(DescLevel(BITMAPSHADER_FILENAME)), GeData(name), DESCFLAGS_SET::NONE);
		}
		else if (chosen >= kCopy && chosen - kCopy < models.GetCount())
			created = Copy(models[chosen - kCopy]);
		if (!created && chosen != kRemove)
			return;
		StopAllThreads();
		doc->StartUndo();
		doc->AddUndo(UNDOTYPE::CHANGE, Owner(node));
		if (created)
			node->InsertShader(created);
		// The old one stays in the document: something else may use it, and Octane cleans up by itself.
		node->GetDataInstanceRef().SetLink(row.id, created);
		doc->EndUndo();
		Changed(doc, node);
		Fill();
	}

	// One node of every type that the page knows.
	static maxon::Result<void> Collect(BaseShader* first, maxon::BaseArray<BaseShader*>& models)
	{
		iferr_scope;
		for (BaseShader* s = first; s; s = s->GetNext())
		{
			Bool known = s->GetType() == Xbitmap || !FindPage(s);
			for (const BaseShader* m : models)
				known |= m->GetType() == s->GetType();
			if (!known)
			{
				models.Append(s) iferr_return;
			}
			Collect(s->GetDown(), models) iferr_return;
		}
		return maxon::OK;
	}

	// A node without the textures of its model.
	static BaseShader* Copy(BaseShader* model)
	{
		BaseShader* copy = static_cast<BaseShader*>(model->GetClone(COPYFLAGS::NO_HIERARCHY, nullptr));
		if (!copy)
			return nullptr;
		if (const Page* p = FindPage(copy))
			for (Int i = 0; i < p->count; ++i)
				if (p->rows[i].kind == Kind::TEXTURE)
					copy->GetDataInstanceRef().SetLink(p->rows[i].id, nullptr);
		return copy;
	}

	maxon::BaseArray<maxon::UniqueRef<AutoAlloc<BaseLink>>> _path;  // the selected node, then the opened textures
	UInt32 _stamp = 0;
	Bool _dragging = false;
};

} // namespace

SubDialog* CreateOctaneEditor() { return NewObjClear(OctaneEditor); }

Bool HasOctaneSelection(BaseDocument* doc) { return FindSelected(doc) != nullptr; }

} // namespace spektra
