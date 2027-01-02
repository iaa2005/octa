// Data layout shared by the host (C++) and every device program (Slang).
//
// Rules that keep the layout identical under C++, SPIR-V physical storage buffers and,
// later, CUDA: 16-byte rows, 3-component vectors always completed by a scalar, and 64-bit
// addresses stored in 8-byte aligned pairs.
#pragma once

#ifdef __cplusplus
#include <cstdint>
namespace spektra::gpu
{
struct float2 { float x, y; };
struct float3 { float x, y, z; };
struct alignas(16) float4 { float x, y, z, w; };
using uint = uint32_t;
#define SPK_PTR(T) uint64_t
#define SPK_CONST static constexpr uint
#else
#define SPK_PTR(T) T*
#define SPK_CONST static const uint
#endif

SPK_CONST kInvalidIndex = 0xffffffffu;

// Instance visibility masks.
SPK_CONST kMaskSurface = 0x01u;       // seen by indirect rays
SPK_CONST kMaskShadow = 0x02u;        // blocks light
SPK_CONST kMaskVolume = 0x04u;        // participating media bounds
SPK_CONST kMaskCamera = 0x08u;        // seen by primary rays

// Shader binding table layout. Hit records are [geometry kind * ray type count + ray type].
SPK_CONST kRayRadiance = 0u;
SPK_CONST kRayShadow = 1u;
SPK_CONST kRayTypeCount = 2u;
SPK_CONST kGeometryTriangles = 0u;
SPK_CONST kGeometryCurves = 1u;
SPK_CONST kGeometryVolume = 2u;
SPK_CONST kGeometrySdf = 3u;
SPK_CONST kGeometryKindCount = 4u;

// Programs of distance fields, order matches spkSdfOp.
SPK_CONST kSdfBox = 0u;
SPK_CONST kSdfSphere = 1u;
SPK_CONST kSdfCapsule = 2u;
SPK_CONST kSdfCylinder = 3u;
SPK_CONST kSdfTube = 4u;
SPK_CONST kSdfPrism = 5u;
SPK_CONST kSdfTorus = 6u;
SPK_CONST kSdfUnion = 7u;
SPK_CONST kSdfIntersect = 8u;
SPK_CONST kSdfSubtract = 9u;
SPK_CONST kSdfInk = 10u;
SPK_CONST kSdfOffset = 11u;
SPK_CONST kSdfShell = 12u;
SPK_CONST kSdfClip = 13u;
SPK_CONST kSdfDisplace = 14u;
SPK_CONST kSdfDomain = 15u;
SPK_CONST kSdfDomainEnd = 16u;
SPK_CONST kSdfScript = 17u;
SPK_CONST kSdfRelief = 18u;
SPK_CONST kSdfStack = 12u;
SPK_CONST kSdfDomains = 6u;
SPK_CONST kSdfNodeFloats = 20u;
SPK_CONST kRaygenPathTrace = 0u;
SPK_CONST kRaygenPick = 1u;
SPK_CONST kRaygenInfo = 2u;
SPK_CONST kRaygenAdapt = 3u;
SPK_CONST kRaygenPmcPlain = 4u;       // ordinary paths of the Metropolis kernel
SPK_CONST kRaygenPhotons = 5u;
SPK_CONST kRaygenPmc = 6u;
SPK_CONST kRaygenPmcSum = 7u;
SPK_CONST kRaygenPmcResolve = 8u;
// 9 is the path tracer that gathers photons.
SPK_CONST kRaygenLearnLights = 10u;

SPK_CONST kMaxVolumeOverlap = 4u;

// What the path tracer is specialised for. Unused parts slow every ray down, because their
// state has to survive each trace call.
SPK_CONST kFeatureVolumes = 1u;
SPK_CONST kFeatureMedia = 2u;         // random walks inside objects
SPK_CONST kFeatureGraphs = 4u;        // node graphs
SPK_CONST kFeatureLayers = 8u;        // coat, sheen, thin film, diffuse transmission
SPK_CONST kFeatureSpecial = 16u;      // hair, toon, clipping, shadow catchers, portals, direct lighting, depths per kind of event;
                                      // always built with all the others
SPK_CONST kFeatureAll = 31u;
SPK_CONST kFeatureStage = 32u;        // shadow catchers, softened caustics and shadows through glass alone, part of the special ones: drivers take
                                      // minutes to compile everything

SPK_CONST kMaterialThinWall = 1u;
SPK_CONST kMaterialEmitFront = 2u;
SPK_CONST kMaterialScatter = 4u;      // the interior scatters light (random walk)
SPK_CONST kMaterialGraphOpacity = 8u; // opacity comes from the node graph
SPK_CONST kMaterialTint = 32u;        // every refraction multiplies by the base colour
SPK_CONST kMaterialInvisibleLight = 64u; // fully transparent emitter that still illuminates
SPK_CONST kMaterialMix = 128u;        // every hit picks one of two materials
SPK_CONST kMaxMixDepth = 16u;
// Reflection models, order matches spkMaterialKind.
SPK_CONST kKindUniversal = 0u;
SPK_CONST kKindHair = 1u;
SPK_CONST kKindToon = 2u;
SPK_CONST kKindShadowCatcher = 3u;
SPK_CONST kKindClipping = 4u;
SPK_CONST kKindPortal = 5u;

// How the amount of a mix depends on the view, order matches spkLayer.
SPK_CONST kLayerNone = 0u;
SPK_CONST kLayerOpaque = 1u;
SPK_CONST kLayerSpecular = 2u;        // share of light a dielectric reflects
SPK_CONST kLayerSheen = 3u;

SPK_CONST kMaterialRoundEdges = 256u; // the row before graphParameters holds radius, samples, mode
SPK_CONST kMaterialSeenOnly = 2048u; // emission that ends at the first matte surface
SPK_CONST kMaterialClearGrazing = 1024u; // reflections keep the Fresnel term of the smooth surface
SPK_CONST kMaterialFakeShadow = 4096u; // direct light goes straight through, tinted
SPK_CONST kMaterialNotSampled = 16u;  // emission varies, so it is absent from the light list

// The emitter is absent from the light list, so hits on it count fully.
SPK_CONST kInstanceNotSampled = 1u;
SPK_CONST kInstanceLightIdShift = 8u; // flags: id of the light this instance is

// AI light: every cell of a grid learns which groups of lights matter there.
SPK_CONST kLightGroups = 64u;
SPK_CONST kLightCells = 65536u;       // a power of two
SPK_CONST kGroupTriangles = 0u;
SPK_CONST kGroupPunctual = 1u;
SPK_CONST kGroupEnvironment = 2u;

SPK_CONST kCameraPerspective = 0u;
SPK_CONST kCameraOrthographic = 1u;
SPK_CONST kCameraSpherical = 2u;

SPK_CONST kLightDistant = 0u;
SPK_CONST kLightPoint = 1u;
SPK_CONST kLightSpot = 2u;
SPK_CONST kLightToonDistant = 3u;     // seen by toon materials only
SPK_CONST kLightToonPoint = 4u;

SPK_CONST kFrameClayWhite = 1u;
SPK_CONST kFrameClayColored = 2u;
SPK_CONST kFrameHideEnvironment = 4u;
SPK_CONST kFrameIrradiance = 8u;      // the first surface is white and matte
SPK_CONST kFrameClipping = 16u;       // some object cuts others away
SPK_CONST kFrameInfoBump = 32u;       // information channels show bump and normal maps
SPK_CONST kFrameSeparateGlass = 64u;  // refraction never knows of the glass around

SPK_CONST kLightIdSun = 30u;
SPK_CONST kLightIdEnvironment = 31u;

// Order matches spkKernel.
SPK_CONST kKernelPathTracing = 0u;
SPK_CONST kKernelDirectLighting = 1u;
SPK_CONST kKernelInfo = 2u;
SPK_CONST kKernelPhotons = 3u;
SPK_CONST kKernelPmc = 4u;

SPK_CONST kGiNone = 0u;
SPK_CONST kGiAmbientOcclusion = 1u;
SPK_CONST kGiDiffuse = 2u;

SPK_CONST kAdaptiveConverged = 0x80000000u;

SPK_CONST kEnergyTableSize = 32u;
SPK_CONST kInterfaceIorCount = 16u;   // nodes of (ior - 1) / (ior + 1) over [0, 0.5]
SPK_CONST kSpectralNodeCount = 81u;

// Optional film layers; order matches spkAov.
SPK_CONST kAovDiffuseDirect = 0u;
SPK_CONST kAovDiffuseIndirect = 1u;
SPK_CONST kAovReflectionDirect = 2u;
SPK_CONST kAovReflectionIndirect = 3u;
SPK_CONST kAovRefraction = 4u;
SPK_CONST kAovSubsurface = 5u;
SPK_CONST kAovVolume = 6u;
SPK_CONST kAovEmission = 7u;
SPK_CONST kAovEnvironment = 8u;
SPK_CONST kAovLightCount = 9u;        // the layers above hold XYZ light and sum to beauty
SPK_CONST kAovUv = 9u;
SPK_CONST kAovPosition = 10u;
SPK_CONST kAovGeometricNormal = 11u;
SPK_CONST kAovCount = 12u;

SPK_CONST kCryptoSlots = 6u;

struct SpectralNode
{
	float4 cmfAndIlluminant;    // x, y, z colour matching, D65
	float4 basis;               // red, green, blue reflectance bases
};

struct GeometryRecord
{
	SPK_PTR(float) positions;       // xyz per vertex; xyz + radius per curve control point
	SPK_PTR(uint) indices;          // 3 per triangle; first control point per curve segment
	SPK_PTR(float) normals;         // xyz per triangle corner, optional
	SPK_PTR(float) uvs;             // uv per triangle corner, optional
	SPK_PTR(uint) materialSlots;    // per primitive, optional
	SPK_PTR(float) density;         // volumes: x-major dense grid
	SPK_PTR(float) temperature;     // volumes: kelvin, same grid, optional
	uint primitiveCount;
	uint curveDegree;               // 1, 2 or 3
	uint gridX, gridY;
	uint gridZ;
	uint hasNormals;
	uint hasUvs;
	uint hasMaterialSlots;
	uint hasTemperature;
	uint segmentsPerStrand;         // curves: v = (segment + t) / segmentsPerStrand
};

struct InstanceRecord
{
	uint geometry;
	uint materialOffset;            // material = materialTable[materialOffset + slot]
	uint objectId;
	uint volume;                    // index into VolumeRecord, or kInvalidIndex
	float3 color;
	float weight;
	uint index;                     // user index for the instance range node
	uint flags;
	uint lightExclude;              // ids of the lights that do not reach this instance
	uint lightGroup;                // of its triangles in the light list, or kInvalidIndex
};

struct VolumeRecord
{
	float4 worldToGrid0;            // world space -> unit cube of the grid
	float4 worldToGrid1;
	float4 worldToGrid2;
	float3 albedo;
	float majorant;                 // densityScale * maximum grid value, in 1 / world unit
	float densityScale;
	float anisotropy;
	uint geometry;
	float emissionScale;            // black body radiance multiplier; 0 disables
};

struct MaterialRecord
{
	float3 baseColor;
	float metallic;
	float3 emission;
	float roughness;
	float3 transmissionColor;       // colour after travelling transmissionDepth
	float transmission;
	float ior;                      // at the Fraunhofer d line, 587.6 nm
	float dispersion;               // Cauchy B in square micrometres
	float transmissionDepth;
	float opacity;
	float coat;
	float coatRoughness;
	float coatIor;
	float normalScale;
	float3 specularColor;
	float anisotropy;
	float3 sheenColor;
	float sheenRoughness;
	float3 mediumAlbedo;            // single scattering albedo of the interior
	float mediumAnisotropy;
	float3 mediumRadius;            // mean free path per colour, world units
	float rotation;                 // of the anisotropy, radians
	float3 diffuseTransmissionColor;
	float diffuseTransmission;
	float filmThickness;            // nanometres; 0 disables
	float filmIor;
	float coatNormalScale;
	uint flags;
	uint baseColorTexture;
	uint roughnessTexture;
	uint normalTexture;
	uint opacityTexture;
	uint emissionTexture;
	uint coatNormalTexture;
	uint graph;                     // callable program, or kInvalidIndex
	uint graphParameters;           // first float4 of this material's node parameters
	float mixAmount;                // share of mixFirst
	uint mixFirst, mixSecond;       // materials of a mix
	uint mixLayer;                  // kLayer...
	float3 coatColor;               // filters the light that passes the coat
	uint kindAndPriority;           // kKind... in the low 8 bits, above them the signed priority

	// Rare kinds keep their parameters in fields they have no use for. Every byte counts here:
	// node graphs copy the whole record.
	//   hair: sheenRoughness melanin, coat pheomelanin (both negative: baseColor is the colour of the
	//         hair), coatRoughness azimuthal roughness, rotation tilt of the scales in radians
	//   toon: sheenColor and sheenRoughness outline, mixFirst and mixSecond diffuse and specular ramp,
	//         mixLayer 1 for toon lights, 0 for a light at the camera
};

struct LightTriangle                // with AI light the alias entries stay inside the group
{
	float3 v0;
	float aliasProbability;
	float3 e1;
	uint aliasIndex;
	float3 e2;
	uint material;                  // id of the light in the high 8 bits
};

struct PunctualLight
{
	float3 position;
	float cosInner;                 // spot cone; distant: cosine of the angular radius
	float3 direction;               // of the emitted light
	float cosOuter;
	float3 intensity;               // point, spot: radiant intensity; distant: radiance
	uint type;
	float3 tangent;                 // reference azimuth for the IES profile
	uint iesTexture;
	float selection;                // probability among the punctual lights
	float aliasProbability;
	uint aliasIndex;                // with AI light inside the group
	uint idAndGroup;                // id in the low 8 bits
};

struct LightGroup
{
	uint first, count;              // in the light or punctual list
	float prior;                    // probability without learning
	uint kind;                      // kGroup...
};

struct EnvironmentTexel
{
	float3 radiance;
	float pdf;                      // probability of the texel times the texel count
	float aliasProbability;
	uint aliasIndex;
	uint pad0, pad1;
};

struct CameraRecord
{
	float3 position;
	float tanHalfFovX;              // orthographic: half width in world units
	float3 right;
	float tanHalfFovY;
	float3 up;
	float lensRadius;
	float3 forward;
	float focusDistance;
	uint projection;
	uint bladeCount;                // fewer than 3: circular aperture
	float bladeRotation;
	float apertureAspect;
	float shiftX, shiftY;
	uint apertureTexture;
	float distortion;               // radial: r' = r (1 + distortion r^2)
};

// Deep image: light of a pixel at one depth.
struct DeepSlot
{
	float4 light;                   // XYZ sum, number of samples
	float front, back;
	uint pad0, pad1;
};

struct CryptoSlot
{
	uint id;
	float weight;
};

struct PickResult
{
	float3 position;
	float distance;                 // negative when nothing was hit
	uint objectId;
	uint material;
	uint primitive;
	uint pad0;
};

// A caustic photon: light that met glass or metal before a surface that shows it.
struct PhotonRecord
{
	float3 position;
	uint next;                      // in the same bucket of the grid, or kInvalidIndex
	float3 direction;               // of travel
	uint single;                    // only the hero wavelength is left
	float4 flux;
	int cellX, cellY, cellZ;
	uint lightId;
};

// Metropolis sampling: a chain keeps its random numbers, then its brightness, pixel, state and light
// by render layer.
SPK_CONST kPmcNumbers = 56u;
SPK_CONST kPmcStride = 96u;
SPK_CONST kPmcSums = 1024u;
SPK_CONST kPmcWarmup = 0x80000000u;   // in rowOffset: chains settle, nothing is drawn
SPK_CONST kPmcMeasure = 0x40000000u;  // in rowOffset: only the brightness of ordinary paths is measured

struct FrameRecord
{
	CameraRecord camera;

	SPK_PTR(GeometryRecord) geometries;
	SPK_PTR(InstanceRecord) instances;
	SPK_PTR(uint) materialTable;
	SPK_PTR(MaterialRecord) materials;
	SPK_PTR(VolumeRecord) volumes;
	SPK_PTR(LightTriangle) lights;
	SPK_PTR(PunctualLight) punctual;
	SPK_PTR(EnvironmentTexel) environment;
	SPK_PTR(SpectralNode) spectrum;
	SPK_PTR(float) energyTable;     // GGX directional albedo [roughness][cosine]
	SPK_PTR(float) sheenTable;      // same for sheen, followed by its average [roughness]
	SPK_PTR(float4) graphParameters;
	SPK_PTR(float4) film;           // XYZ sum, coverage sum
	SPK_PTR(float4) albedoAov;      // linear sRGB sum, sum of squared luminance
	SPK_PTR(float4) normalAov;      // world normal sum, depth sum
	SPK_PTR(float4) aovs;           // enabled layers one after another
	SPK_PTR(CryptoSlot) cryptoObject;
	SPK_PTR(CryptoSlot) cryptoMaterial;
	SPK_PTR(PickResult) pick;
	SPK_PTR(uint) adaptive;         // samples of each pixel and kAdaptiveConverged
	SPK_PTR(PhotonRecord) photons;
	SPK_PTR(uint) photonHeads;      // first photon of each bucket
	// Metropolis kernel, one picture after another: light of ordinary paths, light of the chains in
	// units of their mean brightness, then the same two for every enabled light layer.
	SPK_PTR(float4) splats;
	SPK_PTR(float) chains;
	SPK_PTR(float) chainSums;       // mean brightness, threshold, brightness and number of independent paths, then the number of mutations that drew
	SPK_PTR(float) interfaceTable;  // rough dielectric reflection [ior][roughness][cosine], then
	                                // its average [ior][roughness]

	uint width, height;
	uint maxDepth;
	uint rouletteDepth;

	uint lightCount;
	float lightPowerInverse;        // 1 / sum of area * luminance
	uint volumeCount;
	uint seed;

	uint environmentWidth, environmentHeight;
	float environmentRotation;      // radians about +Y
	float sampleClamp;              // 0 disables; otherwise biased firefly clamp

	float selectTriangles;          // light type probabilities, summing to one
	float selectEnvironment;
	float selectPunctual;
	uint punctualCount;

	uint distantCount;              // distant lights come first in the punctual list
	uint cryptomatte;
	uint flags;
	uint regionX;

	uint regionY;
	uint regionWidth, regionHeight;
	uint pickPixel;                 // x | y << 16

	uint aovLayer[12];              // layer index inside aovs, or kInvalidIndex

	uint kernel;
	uint giMode;
	uint infoChannel;
	uint toonCount;                 // toon lights follow the others in the punctual list

	uint diffuseDepth, specularDepth, scatterDepth;     // limits per kind of event
	uint portalCount;               // portal triangles follow the lights in their list

	float aoDistance;
	float infoScale;                // value shown as white
	float filterRadius;             // pixels
	float causticBlur;              // least roughness after a diffuse event

	float noiseThreshold;           // 0 turns adaptive sampling off
	uint minSamples;
	uint adaptiveGroup;             // edge of the pixel groups that stop together
	float portalAreaInverse;

	float3 casterCenter;            // sphere around everything that makes caustics
	float casterRadius;
	float sceneReach;               // from its centre to the farthest point of the scene
	float photonRadius;
	uint photonCount;               // per sample
	uint photonMask;                // buckets - 1

	uint photonDepth;
	uint chainCount;
	float exploration;              // share of independent paths among the mutations
	float splatScale;

	SPK_PTR(LightGroup) lightGroups;
	SPK_PTR(uint) lightWeights;     // floats: light found by group in every cell
	SPK_PTR(float) lightOdds;       // probability by group in every cell over the prior; 0: nothing learned
	SPK_PTR(DeepSlot) deep;

	float aiStrength;               // 0 turns learning off
	uint lightGroupCount;
	float lightCellSize;
	uint disabledLights;            // ids

	uint deepSlots;                 // per pixel; 0: no deep image
	float deepTolerance;            // relative distance below which depths become one
	uint pad0;
	uint backplate;                 // texture shown where the camera sees nothing, or kInvalidIndex

	float3 backplateColor;
	float backplateRotation;        // radians about +Y
	float backplateOffset;          // share of the height of the picture
	uint backplateUse;              // 1: seen in reflections, 2: through refractions
	uint pad2, pad3;

	float3 toonAmbient;             // light in the shadow of toon lights
	float adaptiveExposure;
};

struct DispatchConstants
{
	SPK_PTR(FrameRecord) frame;
	uint rowOffset;
	uint sampleIndex;
};

// ---- Image post processing -----------------------------------------------------------------

SPK_CONST kPostPrepare = 0u;          // film sums -> demodulated light and its variance
SPK_CONST kPostTemporal = 1u;
SPK_CONST kPostAtrous = 2u;
SPK_CONST kPostRemodulate = 3u;
SPK_CONST kPostResolve = 4u;          // film sums -> linear sRGB without denoising
SPK_CONST kPostDown = 5u;
SPK_CONST kPostUp = 6u;
SPK_CONST kPostStreak = 7u;
SPK_CONST kPostImager = 8u;
SPK_CONST kPostNormals = 9u;          // film sums -> normal as long as the sample count, distance
SPK_CONST kPostSurround = 10u;        // puts the last whole picture around the render region

struct PostConstants
{
	CameraRecord camera;
	CameraRecord previousCamera;
	SPK_PTR(float4) source;
	SPK_PTR(float4) target;
	SPK_PTR(float4) film;           // XYZ sum, coverage sum
	SPK_PTR(float4) albedo;         // sums, w squared luminance
	SPK_PTR(float4) normal;         // sums, w depth
	SPK_PTR(float4) history;        // light and variance of the previous view
	SPK_PTR(float4) historyNormal;  // normal scaled by the accumulated sample count, depth
	SPK_PTR(float4) bloom;
	SPK_PTR(float4) glare;
	SPK_PTR(float4) glow;
	SPK_PTR(float4) lut;
	SPK_PTR(float4) veil;           // the coarsest level, sourceWidth x sourceHeight
	uint width, height;             // of the target
	uint sourceWidth, sourceHeight;
	uint mode;
	uint step;
	float samples;
	uint lutSize;
	float4 whiteBalance;            // rgb gain, exposure
	float highlightCompression;
	float saturation;
	float contrast;
	float gamma;
	float vignetting;
	float lutStrength;
	float bloomStrength;
	float glareStrength;
	float directionX, directionY;
	uint filmStock;                 // 0: none
	float filmGamma;
	float saturateToWhite;
	float glowCutoff;               // down, up and imager: darker light is not spread; 0: all is
	float glowStrength;
	float share;                    // up: of the finer level; negative: the levels are added
	float filmExposure;
	float veilStrength;
	uint filmGammaFirst;
	uint linearResponse;
	uint regionX, regionY;          // the rendered rectangle
	uint regionWidth, regionHeight;
	float4 filmCurve[6];            // brightness at (i / 20)^2, i = 0..20
};

struct PostDispatch
{
	SPK_PTR(PostConstants) constants;
};

#ifdef __cplusplus
static_assert(sizeof(SpectralNode) == 32);
static_assert(sizeof(GeometryRecord) == 96);
static_assert(sizeof(InstanceRecord) == 48);
static_assert(sizeof(VolumeRecord) == 80);
static_assert(sizeof(MaterialRecord) == 240);
static_assert(sizeof(LightTriangle) == 48);
static_assert(sizeof(PunctualLight) == 80);
static_assert(sizeof(EnvironmentTexel) == 32);
static_assert(sizeof(CameraRecord) == 96);
static_assert(sizeof(PickResult) == 32);
static_assert(sizeof(PhotonRecord) == 64);
static_assert(sizeof(LightGroup) == 16);
static_assert(sizeof(DeepSlot) == 32);
static_assert(sizeof(FrameRecord) == 672);
static_assert(sizeof(DispatchConstants) == 16);
static_assert(sizeof(PostConstants) == 528);
}
#endif
