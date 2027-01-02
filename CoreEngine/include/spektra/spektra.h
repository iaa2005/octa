/* Octa render engine, public C interface.
 *
 * The engine is a shared library with a plain C boundary. Host plugins may therefore be
 * built with other compiler settings (the Cinema 4D SDK disables C++ exceptions), and a
 * backend can be replaced without rebuilding them.
 *
 * Conventions: Y is up; front faces satisfy dot(cross(p1 - p0, p2 - p0), view) > 0 in the
 * host's own coordinate system; transforms are 3x4 row-major; colours are linear sRGB.
 * Calls on one engine are serialised internally. spkCancel may be called at any time.
 */
#ifndef SPEKTRA_H
#define SPEKTRA_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#if defined(SPEKTRA_BUILD)
#define SPK_API __declspec(dllexport)
#else
#define SPK_API __declspec(dllimport)
#endif
#else
#define SPK_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define SPK_API_VERSION 6u
#define SPK_NONE 0xffffffffu

typedef struct spkEngineT* spkEngine;

typedef enum spkResult
{
	SPK_OK = 0,
	SPK_CANCELLED = 1,
	SPK_ERROR_INVALID_ARGUMENT = -1,
	SPK_ERROR_NO_DEVICE = -2,
	SPK_ERROR_OUT_OF_MEMORY = -3,
	SPK_ERROR_DEVICE_LOST = -4,
	SPK_ERROR_INTERNAL = -5
} spkResult;

typedef void (*spkLogCallback)(int isError, const char* message, void* user);

typedef struct spkDeviceInfo
{
	char name[256];
	char driver[256];
	char unsupportedReason[256];    /* empty when the device can render */
	uint64_t memoryBytes;
	uint32_t supported;
	uint32_t integrated;
} spkDeviceInfo;

typedef struct spkEngineDesc
{
	uint32_t apiVersion;            /* SPK_API_VERSION */
	const uint32_t* devices;        /* indices from spkEnumerateDevices; null picks the best */
	uint32_t deviceCount;           /* an index may repeat: each entry is a separate device */
	uint64_t deviceMemoryLimit;     /* bytes per device before spilling to RAM; 0: automatic */
	uint32_t validation;            /* enable the Vulkan validation layer when installed */
	const char* pipelineCacheFile;  /* UTF-8, optional */
	spkLogCallback log;
	void* logUser;
	uint32_t keepMeshes;            /* keep normals, texture coordinates and slots in memory for spkGetMesh */
	uint32_t background;            /* let the desktop and other programs use the GPU first */
} spkEngineDesc;

typedef struct spkMeshDesc
{
	const float* positions;         /* xyz per vertex */
	uint32_t vertexCount;
	const uint32_t* indices;        /* 3 per triangle */
	uint32_t triangleCount;
	const float* normals;           /* optional, xyz per triangle corner */
	const float* uvs;               /* optional, uv per triangle corner */
	const uint32_t* materialSlots;  /* optional, per triangle */
	uint32_t deformable;            /* keep the BVH refittable for spkUpdatePositions */
} spkMeshDesc;

typedef struct spkCurvesDesc
{
	const float* points;            /* xyz + radius per control point */
	uint32_t pointCount;
	const uint32_t* segments;       /* first control point; a segment uses degree + 1 points */
	uint32_t segmentCount;
	uint32_t degree;                /* 1 linear, 2 quadratic, 3 cubic uniform B-spline */
	uint32_t segmentsPerStrand;     /* for the W coordinate; 0 treats segments separately */
	uint32_t deformable;
} spkCurvesDesc;

typedef struct spkVolumeDesc
{
	const float* density;           /* sizeX * sizeY * sizeZ values, X varies fastest */
	const float* temperature;       /* optional, kelvin, same layout */
	uint32_t sizeX, sizeY, sizeZ;   /* the grid fills the unit cube of its object space */
} spkVolumeDesc;

/* Solids described by distances. The nodes are a program for a stack: primitives push a solid and
 * operators replace the top ones by their result. Primitives stand around the origin with y as their axis. */
typedef enum spkSdfOp
{
	SPK_SDF_BOX = 0,                /* a: half extents x, y, z, radius of the edges */
	SPK_SDF_SPHERE = 1,             /* a: radius */
	SPK_SDF_CAPSULE = 2,            /* a: radius, half height of the straight part */
	SPK_SDF_CYLINDER = 3,           /* a: radius, half height, 0, radius of the edges */
	SPK_SDF_TUBE = 4,               /* a: outer radius, half height, inner radius, radius of the edges */
	SPK_SDF_PRISM = 5,              /* a: radius of the corners, half height, number of sides, radius of the edges */
	SPK_SDF_TORUS = 6,              /* a: radius of the ring, of the pipe */
	SPK_SDF_UNION = 7,              /* of the two top solids; a: radius of the blend */
	SPK_SDF_INTERSECT = 8,          /* the same */
	SPK_SDF_SUBTRACT = 9,           /* the top solid from the one below; a: radius */
	SPK_SDF_INK = 10,               /* the top solid gives its material to the one below; a: extra distance */
	SPK_SDF_OFFSET = 11,            /* grows the top solid; a: distance, negative shrinks */
	SPK_SDF_SHELL = 12,             /* hollows the top solid; a: thickness */
	SPK_SDF_CLIP = 13,              /* removes what lies above y = 0 of the node */
	SPK_SDF_DISPLACE = 14,          /* fractal noise; a: height, offset, frequency, octaves */
	SPK_SDF_DOMAIN = 15,            /* until the matching END: moves the space; mode mirrors at x 1, y 2, z 4;
	                                   a: distance of copies along x, y, z (0: none), copies to each side */
	SPK_SDF_DOMAIN_END = 16,
	SPK_SDF_SCRIPT = 17,            /* a solid given by OSL code with an output of type _sdf; P is the place in the
	                                   space of the node. a: share of the distance that is safe to step, 0: 0.8 */
	SPK_SDF_RELIEF = 18             /* picture on the top solid; a: height, height of black, repetitions around;
	                                   mode: 0 three sides, 1 sphere, 2 cylinder, 3 flat; the node's space is one tile */
} spkSdfOp;

typedef struct spkSdfNode
{
	spkSdfOp op;
	uint32_t materialSlot;          /* primitives */
	uint32_t mode;
	float a[4];
	float transform[12];            /* from the node to its parent: rotation, translation and equal scale */
	const char* code;               /* SPK_SDF_SCRIPT, UTF-8 */
	float inputs[8][4];             /* of its parameters, in order; a first value that is NaN: the default */
	uint32_t texture;               /* SPK_SDF_RELIEF */
} spkSdfNode;

typedef struct spkSdfDesc
{
	const spkSdfNode* nodes;
	uint32_t nodeCount;
	float boundsMin[3], boundsMax[3];   /* nothing outside is shown */
} spkSdfDesc;

typedef enum spkTextureFormat
{
	SPK_TEXTURE_RGBA8_SRGB = 0,     /* colour pictures */
	SPK_TEXTURE_RGBA8_LINEAR = 1,   /* data: roughness, normals, masks */
	SPK_TEXTURE_RGBA32F = 2,        /* linear HDR */
	SPK_TEXTURE_R32F = 3            /* heights, only for spkDisplacement */
} spkTextureFormat;

typedef enum spkWrapMode
{
	SPK_WRAP_REPEAT = 0,
	SPK_WRAP_MIRROR = 1,
	SPK_WRAP_CLAMP = 2,
	SPK_WRAP_BLACK = 3
} spkWrapMode;

typedef struct spkTextureDesc
{
	const void* pixels;
	uint32_t width, height;
	spkTextureFormat format;
	spkWrapMode wrap;
	uint32_t noMipmaps;             /* by default a full mip chain is generated */
} spkTextureDesc;

/* ---- Node graphs ----------------------------------------------------------------------- */

/* Inputs are listed as in0, in1, ...; unlinked inputs use their value. Results are RGBA,
 * scalars are repeated in every channel. */
typedef enum spkNodeType
{
	SPK_NODE_CONSTANT = 0,          /* in0 */
	SPK_NODE_IMAGE = 1,             /* in0 multiplier, in1 uv scale xy + offset zw, in2 rotation; flag INVERT */
	SPK_NODE_NOISE = 2,             /* in0 scale xyz, in1 octaves, in2 lacunarity, in3 gain, in4 offset;
	                                   variant: 0 Perlin, 1 FBM, 2 turbulence, 3 ridged, 4 cellular, 5 marble
	                                   with in5 the strength of its veins;
	                                   space: 0 object, 1 world, 2 uv */
	SPK_NODE_FALLOFF = 3,           /* in0 facing, in1 grazing, in2 skew, in3 direction; variant: angle to
	                                   0 the eye ray, 1 direction over 180 degrees, 2 over 90 degrees */
	SPK_NODE_DIRT = 4,              /* in0 radius, in1 strength, in2 spread; flag INVERT finds edges */
	SPK_NODE_TRIPLANAR = 5,         /* in0 multiplier, in1 scale, in2 blend sharpness */
	SPK_NODE_COLOR_CORRECTION = 6,  /* in0 input, in1 brightness, in2 gamma, in3 contrast, in4 hue (turns),
	                                   in5 saturation, in6 gain; flag INVERT */
	SPK_NODE_GRADIENT = 7,          /* in0 position; stops; variant: 0 linear, 1 smooth, 2 constant */
	SPK_NODE_MIX = 8,               /* in0 amount, in1, in2 */
	SPK_NODE_MULTIPLY = 9,          /* in0, in1 */
	SPK_NODE_ADD = 10,              /* in0, in1 */
	SPK_NODE_SUBTRACT = 11,         /* in0, in1 */
	SPK_NODE_CLAMP = 12,            /* in0 input, in1 minimum, in2 maximum */
	SPK_NODE_INVERT = 13,           /* in0 */
	SPK_NODE_RANDOM_COLOR = 14,     /* in0 seed; one colour per object id */
	SPK_NODE_INSTANCE_COLOR = 15,
	SPK_NODE_INSTANCE_RANGE = 16,   /* in0 maximum id */
	SPK_NODE_INSTANCE_WEIGHT = 17,
	SPK_NODE_W_COORDINATE = 18,     /* root to tip, in0 translation, in1 scale, in2 border, INVERT */
	SPK_NODE_POLYGON_SIDE = 19,     /* in0 front, in1 back */
	SPK_NODE_CHECKS = 20,           /* colours, scale xy + offset zw, angle, projection, origin */
	SPK_NODE_UV = 21,
	SPK_NODE_OSL = 22,
	SPK_NODE_IMAGE_TILES = 23,       /* image inputs plus in5 columns, rows, first number, digits and in6 empty colour */
	SPK_NODE_INSTANCE_HIGHLIGHT = 24,  /* variant: instance ID, in0 match, in1 other, INVERT swaps */
	SPK_NODE_VORONOI = 25,  /* 0 distance, 1 cell colour, 2 contours. Scale, time, glossy, offset, projection, origin */
	SPK_NODE_C4D_NOISE = 26,  /* scale, (octaves,lacunarity,gain,time), (seed,absolute,4D,radius), offset/angle, power, projection, origin */
	SPK_NODE_COSINE_MIX = 27,  /* amount, first, second */
	SPK_NODE_RAY_SWITCH = 28,  /* camera, shadow, diffuse, reflection, refraction, AO, photon */
	SPK_NODE_CHANNEL_PICK = 29,  /* input, (channel, conversion) */
	SPK_NODE_CHANNEL_MERGE = 30,  /* red, green, blue, conversion */
	SPK_NODE_CHANNEL_INVERT = 31,  /* input, RGB mask */
	SPK_NODE_CURVATURE = 32,  /* radius map, (radius, strength, spread, mode), (tolerance, offset, invert) */
	SPK_NODE_SINE_WAVE = 33,  /* phase, scale/offset, (circular, waveform, angle), projection, origin */
	SPK_NODE_IMAGE_ADJUSTMENT = 34,  /* source, tint, hue centre, (strength,bypass,limit hue,width),
	                                    (brightness,contrast,lift,pivot), (gamma,hue,saturation,tint),
	                                    (map R,G,B,softness), (low,high,inverse gamma,invert).
	                                    Flags 1 mapping, 2 levels, 4 colour, 8 clamp. */
	SPK_NODE_RIDGED_FRACTAL = 35,  /* power, ridge offset, lacunarity, scale/offset, octaves/gain/angle, projection, origin */
	SPK_NODE_OUTPUT_TINT = 36,  /* source, shadows, midtones, highlights, midtone level, strength */
	SPK_NODE_TYPE_COUNT = 37
} spkNodeType;

#define SPK_NODE_INVERT_FLAG 1u
#define SPK_NODE_INPUTS 8

typedef struct spkNodeInput
{
	uint32_t node;                  /* index inside the graph, or SPK_NONE */
	float value[4];
} spkNodeInput;

typedef struct spkNode
{
	spkNodeType type;
	uint32_t variant;
	uint32_t space;
	uint32_t flags;
	uint32_t texture;
	spkNodeInput inputs[SPK_NODE_INPUTS];
	const float* stops;             /* gradient: position, r, g, b per stop, ascending */
	uint32_t stopCount;
	const char* code; /* SPK_NODE_OSL: source, UTF-8 */
	/* Contiguous SPK_NODE_IMAGE entries sorted by variant (zero-based row-major tile index).
	   Only populated tiles need entries. */
	uint32_t firstTile, tileCount;
} spkNode;

typedef enum spkPin
{
	SPK_PIN_BASE_COLOR = 0,
	SPK_PIN_METALLIC,
	SPK_PIN_SPECULAR,
	SPK_PIN_ROUGHNESS,
	SPK_PIN_ANISOTROPY,
	SPK_PIN_ROTATION,               /* turns */
	SPK_PIN_IOR,
	SPK_PIN_TRANSMISSION,
	SPK_PIN_TRANSMISSION_COLOR,
	SPK_PIN_DIFFUSE_TRANSMISSION,
	SPK_PIN_DIFFUSE_TRANSMISSION_COLOR,
	SPK_PIN_COAT,
	SPK_PIN_COAT_ROUGHNESS,
	SPK_PIN_COAT_IOR,
	SPK_PIN_COAT_NORMAL,
	SPK_PIN_COAT_BUMP,
	SPK_PIN_SHEEN,
	SPK_PIN_SHEEN_ROUGHNESS,
	SPK_PIN_FILM_THICKNESS,
	SPK_PIN_FILM_IOR,
	SPK_PIN_EMISSION,               /* multiplied by spkMaterial.emission */
	SPK_PIN_OPACITY,
	SPK_PIN_NORMAL,                 /* tangent space, 0..1 encoded */
	SPK_PIN_BUMP,                   /* height, multiplied by spkMaterial.normalScale, world units */
	SPK_PIN_MEDIUM_ALBEDO,
	SPK_PIN_MEDIUM_RADIUS,          /* multiplied by spkMaterial.mediumRadius */
	SPK_PIN_MIX_AMOUNT,
	SPK_PIN_COAT_COLOR,
	SPK_PIN_OUTLINE_COLOR,
	SPK_PIN_OUTLINE_THICKNESS,
	SPK_PIN_MELANIN,
	SPK_PIN_PHEOMELANIN,
	SPK_PIN_AZIMUTHAL_ROUGHNESS,
	SPK_PIN_CUTICLE_TILT,           /* radians */
	SPK_PIN_COUNT
} spkPin;

typedef struct spkPinLink
{
	spkPin pin;
	uint32_t node;
} spkPinLink;

typedef struct spkGraph
{
	const spkNode* nodes;
	uint32_t nodeCount;
	const spkPinLink* links;
	uint32_t linkCount;
} spkGraph;

/* ---- Materials ------------------------------------------------------------------------- */

#define SPK_MATERIAL_THIN_WALL 1u
#define SPK_MATERIAL_EMIT_FRONT 2u  /* emission leaves the front side only */
#define SPK_MATERIAL_SCATTER 4u     /* random walk subsurface scattering inside the object */
#define SPK_MATERIAL_EMIT_TRANSPARENT 64u /* illuminates even with an opacity of zero, without being visible */
#define SPK_MATERIAL_EMIT_SEEN_ONLY 256u /* the emission shows to the camera, in mirrors and through glass, but lights nothing */
#define SPK_MATERIAL_FAKE_SHADOWS 512u /* light goes straight through glass to matte surfaces, tinted by the base
                                        colour but not bent, so the shadow is light and has no caustics */
#define SPK_MATERIAL_CLEAR_GRAZING 128u /* rough surfaces reflect nearly as much as smooth ones, which is
                                        brighter at grazing angles than microfacets, as in OctaneRender */
#define SPK_MATERIAL_TINT 32u       /* refraction is multiplied by the base colour at every surface */

typedef enum spkMaterialKind
{
	SPK_KIND_UNIVERSAL = 0,
	SPK_KIND_HAIR = 1,              /* fibre scattering (Chiang et al. 2016): roughness runs along the hair,
	                                   azimuthalRoughness around it, specular tints the first reflection */
	SPK_KIND_TOON = 2,              /* baseColor and specular through ramps, with an outline; no other light */
	SPK_KIND_SHADOW_CATCHER = 3,    /* seen by the camera only where it is in shadow, which fills the alpha channel */
	SPK_KIND_CLIPPING = 4,          /* cuts away what lies inside; mixFirst (optional) covers the cut */
	SPK_KIND_PORTAL = 5             /* invisible; leads samples of the environment through openings */
} spkMaterialKind;

/* Turns a mix into a stack: mixFirst is a layer on top of mixSecond and mixAmount its opacity. */
typedef enum spkLayer
{
	SPK_LAYER_NONE = 0,             /* a plain mix */
	SPK_LAYER_OPAQUE = 1,
	SPK_LAYER_SPECULAR = 2,         /* covers as much as a surface with the index and roughness of mixFirst reflects */
	SPK_LAYER_SHEEN = 3
} spkLayer;

typedef struct spkMaterial
{
	float baseColor[3];
	float metallic;
	float specular[3];              /* tint of the dielectric reflection; metals reflect baseColor */
	float roughness;
	float anisotropy;               /* -1..1 */
	float rotation;                 /* radians */
	float emission[3];              /* radiance; (1,1,1) is D65 with luminance 1 */
	float transmission;             /* specular */
	float transmissionColor[3];     /* tint reached after transmissionDepth */
	float transmissionDepth;        /* 0 disables absorption */
	float diffuseTransmission;
	float diffuseTransmissionColor[3];
	float ior;                      /* at 587.6 nm */
	float dispersion;               /* Cauchy B, square micrometres; see spkDispersionFromAbbe */
	float coat;
	float coatRoughness;
	float coatIor;
	float sheen[3];
	float sheenRoughness;
	float filmThickness;            /* nanometres, 0 disables */
	float filmIor;
	float opacity;
	float normalScale;
	float coatNormalScale;
	float mediumAlbedo[3];          /* scattering colour of the interior */
	float mediumRadius[3];          /* mean free path per colour, world units */
	float mediumAnisotropy;
	float mixAmount;                /* mix: share of mixFirst */
	float coatColor[3];             /* filters the light that passes the coat */
	float outlineColor[3];          /* toon */
	float outlineThickness;         /* toon, 0..1 */
	float melanin, pheomelanin;     /* hair, 0..1 as in Octane; negative: baseColor is the colour of the hair */
	float azimuthalRoughness;       /* hair */
	float cuticleTilt;              /* hair, radians */
	uint32_t baseColorTexture;      /* SPK_NONE when unused */
	uint32_t roughnessTexture;
	uint32_t normalTexture;
	uint32_t opacityTexture;
	uint32_t emissionTexture;
	uint32_t coatNormalTexture;
	uint32_t mixFirst, mixSecond;   /* two materials make this one a mix of them; otherwise SPK_NONE.
	                                   Only mixAmount and its pin are used besides. */
	uint32_t flags;
	spkMaterialKind kind;
	spkLayer mixLayer;
	uint32_t diffuseRamp, specularRamp; /* toon: textures of one row from dark to bright, or SPK_NONE */
	uint32_t toonLights;            /* toon: 1 is lit by toon lights, 0 by a light at the camera */
	float roundRadius;              /* bends normals near edges as if they were rounded, world units; 0: off */
	uint32_t roundSamples;          /* 0: 4 */
	uint32_t roundMode;             /* 0 edges and corners, 1 edges only, 2 corners only */
	int32_t priority;               /* clipping: cuts materials of lower priority; default 0, clipping 100 */
	float volumeDensity;            /* volumes: extinction per density unit; albedo = baseColor */
	float volumeAnisotropy;         /* volumes: Henyey-Greenstein g */
	float volumeEmission;           /* volumes: black body multiplier, 1 is 6500 K daylight white */
	const spkGraph* graph;          /* optional; linked pins override the constants above */
} spkMaterial;

#define SPK_VISIBLE_CAMERA 1u
#define SPK_VISIBLE_INDIRECT 2u     /* also required for an emitter to light the scene */
#define SPK_VISIBLE_SHADOW 4u
#define SPK_VISIBLE_ALL 7u

typedef struct spkInstance
{
	float transform[12];
	uint32_t geometry;
	uint32_t materialOffset;        /* first entry of this instance in the material table */
	uint32_t objectId;
	uint32_t visibility;
	float color[3];                 /* for the instance colour node */
	float weight;
	uint32_t index;                 /* for the instance range node */
	uint32_t lightExclude;          /* light linking: bit (1 << id) for every light that does not reach it */
	uint32_t lightId;               /* of the light it is, 0..29 */
} spkInstance;

/* Ids of light that has no other way to get one. */
#define SPK_LIGHT_ID_SUN 30         /* of spkSetDaylight */
#define SPK_LIGHT_ID_ENVIRONMENT 31

typedef enum spkLightType
{
	SPK_LIGHT_DISTANT = 0,
	SPK_LIGHT_POINT = 1,
	SPK_LIGHT_SPOT = 2,
	SPK_LIGHT_TOON_DISTANT = 3,     /* toon lights reach toon materials only and do not fade with distance */
	SPK_LIGHT_TOON_POINT = 4
} spkLightType;

typedef struct spkLight
{
	spkLightType type;
	float position[3];
	float direction[3];             /* of the emitted light */
	float tangent[3];               /* IES reference azimuth, perpendicular to direction */
	float intensity[3];             /* point, spot: radiance * area; distant: irradiance */
	float angularRadius;            /* distant, radians */
	float coneInner, coneOuter;     /* spot half angles, radians */
	uint32_t iesTexture;            /* from spkCreateIesTexture, or SPK_NONE */
	uint32_t id;                    /* 0..29, for light linking */
} spkLight;

/* Single scattering sky (Nishita) with Rayleigh, Mie and ozone, plus a matching sun. */
typedef struct spkDaylight
{
	float sunDirection[3];          /* towards the sun */
	float turbidity;                /* 1 clear .. 10 hazy; scales aerosols */
	float ozone;                    /* 1 earth */
	float altitude;                 /* metres */
	float power;                    /* multiplies sky and sun */
	float sunIntensity;             /* extra multiplier of the sun */
	float sunSize;                  /* angular radius multiplier; 1 is 0.2665 degrees */
	float skyIntensity;             /* extra multiplier of the sky */
	float groundColor[3];
	float skyColor[3];              /* colour of scattered light and of its last rays, at the brightness of */
	float sunsetColor[3];           /* the physical sky; black sky colour: physical colours */
} spkDaylight;

typedef enum spkProjection
{
	SPK_PERSPECTIVE = 0,
	SPK_ORTHOGRAPHIC = 1,
	SPK_SPHERICAL = 2
} spkProjection;

typedef struct spkCamera
{
	float position[3];
	float right[3], up[3], forward[3]; /* orthonormal */
	spkProjection projection;
	float horizontalFov;            /* radians; orthographic: width in world units */
	float focusDistance;
	float lensRadius;               /* 0 disables depth of field */
	uint32_t bladeCount;            /* fewer than 3: round aperture */
	float bladeRotation;
	float apertureAspect;
	float shift[2];                 /* film offset in half frames */
	uint32_t apertureTexture;       /* bokeh picture, or SPK_NONE */
	float distortion;               /* radial lens distortion */
	uint32_t autoFocus;             /* focus on the centre of the frame, using focusDistance on a miss */
} spkCamera;

typedef struct spkEnvironment
{
	const float* pixels;            /* rgb latitude-longitude map, or null for a constant */
	uint32_t width, height;
	float color[3];                 /* multiplies the map */
	float rotation;                 /* radians about +Y */
	float offset;                   /* moves the map up by this share of its height; it repeats */
	const spkDaylight* daylight;    /* its sun is added, its sky is not; or null */
} spkEnvironment;

/* A picture the camera sees instead of the environment. It gives no light to matte surfaces. */
typedef struct spkBackplate
{
	uint32_t texture;               /* latitude-longitude, or SPK_NONE */
	float color[3];
	float rotation, offset;         /* as in spkEnvironment */
	uint32_t inReflections;         /* also seen in mirrors and gloss, */
	uint32_t inRefractions;         /* and through glass */
} spkBackplate;

typedef enum spkAov
{
	SPK_AOV_DIFFUSE_DIRECT = 0,     /* the layers up to ENVIRONMENT add up to the beauty */
	SPK_AOV_DIFFUSE_INDIRECT = 1,
	SPK_AOV_REFLECTION_DIRECT = 2,
	SPK_AOV_REFLECTION_INDIRECT = 3,
	SPK_AOV_REFRACTION = 4,
	SPK_AOV_SUBSURFACE = 5,
	SPK_AOV_VOLUME = 6,
	SPK_AOV_EMISSION = 7,
	SPK_AOV_ENVIRONMENT = 8,
	SPK_AOV_UV = 9,
	SPK_AOV_POSITION = 10,
	SPK_AOV_GEOMETRIC_NORMAL = 11,
	SPK_AOV_COUNT = 12
} spkAov;

typedef enum spkClayMode
{
	SPK_CLAY_OFF = 0,
	SPK_CLAY_WHITE = 1,
	SPK_CLAY_COLORED = 2
} spkClayMode;

typedef enum spkKernel
{
	SPK_KERNEL_PATH_TRACING = 0,
	SPK_KERNEL_DIRECT_LIGHTING = 1, /* stops after the first diffuse surfaces, see spkGiMode */
	SPK_KERNEL_INFO = 2,            /* shows data instead of light, see spkInfoChannel */
	SPK_KERNEL_PHOTON_TRACING = 3,  /* path tracing with photons for caustics behind smooth glass and metal */
	SPK_KERNEL_PMC = 4              /* Metropolis sampling: ordinary paths, and chains for the light that is hard to reach */
} spkKernel;

typedef enum spkGiMode
{
	SPK_GI_NONE = 0,
	SPK_GI_AMBIENT_OCCLUSION = 1,   /* what is farther away than aoDistance lets the environment through */
	SPK_GI_DIFFUSE = 2              /* diffuseDepth bounces */
} spkGiMode;

/* In Octane's order. */
typedef enum spkInfoChannel
{
	SPK_INFO_GEOMETRIC_NORMAL = 0,
	SPK_INFO_SHADING_NORMAL,
	SPK_INFO_POSITION,
	SPK_INFO_Z_DEPTH,
	SPK_INFO_MATERIAL_ID,
	SPK_INFO_TEXTURE_COORDINATE,
	SPK_INFO_TEXTURE_TANGENT,
	SPK_INFO_WIREFRAME,
	SPK_INFO_SMOOTH_NORMAL,
	SPK_INFO_OBJECT_ID,
	SPK_INFO_AMBIENT_OCCLUSION,
	SPK_INFO_TANGENT_NORMAL,
	SPK_INFO_OPACITY,
	SPK_INFO_ROUGHNESS,
	SPK_INFO_IOR,
	SPK_INFO_DIFFUSE_FILTER,
	SPK_INFO_REFLECTION_FILTER,
	SPK_INFO_REFRACTION_FILTER,
	SPK_INFO_TRANSMISSION_FILTER,
	SPK_INFO_OBJECT_COLOR,
	SPK_INFO_COUNT
} spkInfoChannel;

#define SPK_RENDER_HIDE_ENVIRONMENT 4u  /* the environment lights the scene but is not in the picture */
#define SPK_RENDER_IRRADIANCE 8u        /* light arriving at the first surface */
#define SPK_RENDER_INFO_BUMP 32u        /* information channels include bump and normal maps */
#define SPK_RENDER_SEPARATE_GLASS 64u   /* every transparent surface borders on air, even inside another one */

/* Zero gives the plain path tracer for everything after the region. */
typedef struct spkRenderSettings
{
	uint32_t width, height;
	uint32_t maxDepth;
	uint32_t rouletteDepth;
	uint32_t seed;
	float sampleClamp;              /* limits indirect light; 0 keeps the estimator unbiased */
	uint32_t aovMask;               /* bit (1 << spkAov) */
	uint32_t cryptomatte;           /* record object and material coverage */
	spkClayMode clay;
	uint32_t regionX, regionY;      /* only this rectangle is rendered; zero size: everything */
	uint32_t regionWidth, regionHeight;
	spkKernel kernel;
	spkGiMode giMode;
	spkInfoChannel infoChannel;
	uint32_t flags;                 /* SPK_RENDER_... */
	uint32_t diffuseDepth;          /* events of one kind on a path, besides maxDepth; 0: no limit of its own */
	uint32_t specularDepth;
	uint32_t scatterDepth;
	float aoDistance;               /* 0: 3 units */
	float infoScale;                /* depth or texture coordinate shown as white; 0: 1 */
	float filterSize;               /* radius of the pixel filter; 0: 1 pixel */
	float causticBlur;              /* least roughness after a diffuse event, 0..1 */
	float noiseThreshold;           /* adaptive sampling: relative noise at which a pixel stops; 0: off */
	uint32_t minSamples;            /* before the noise is looked at; 0: 64 */
	uint32_t adaptiveGroup;         /* 1, 2 or 4: pixels per edge that stop together */
	float expectedExposure;         /* of the finished picture, for the noise; 0: 1 */
	float toonAmbient[3];           /* light in the shadow of toon lights */
	float photonRadius;             /* photon tracing: gathering radius of the first sample, scene units; 0: 1 % of the casters */
	uint32_t photonCount;           /* per sample; 0: 262144 */
	uint32_t photonDepth;           /* glass and metal surfaces a photon passes; 0: 8 */
	float aiLight;                  /* 0..1: how much the choice of lights follows what was found at a place; 0: off.
	                                   Not with photon tracing. */
	uint32_t deepSamples;           /* deep image: depths per pixel, 32 bytes each; 0: off. Not with PMC. */
	float deepTolerance;            /* relative distance below which depths become one; 0: 0.01 */
	uint32_t disabledLights;        /* bit (1 << id) for every light that is off */
	float exploration;              /* PMC: share of independent paths, 0..1; 0: 0.3 */
} spkRenderSettings;

typedef enum spkImage
{
	SPK_IMAGE_BEAUTY = 0,           /* linear sRGB + alpha */
	SPK_IMAGE_BEAUTY_ACESCG = 1,    /* ACEScg + alpha */
	SPK_IMAGE_ALBEDO = 2,
	SPK_IMAGE_NORMAL_DEPTH = 3,     /* world normal + distance */
	SPK_IMAGE_AOV = 16              /* SPK_IMAGE_AOV + spkAov, when enabled in the settings */
} spkImage;

#define SPK_CRYPTOMATTE_RANKS 6

typedef struct spkPick
{
	uint32_t hit;
	float position[3];
	float distance;                 /* along the pixel's ray */
	float focusDistance;            /* along the view axis */
	uint32_t objectId;
	uint32_t material;              /* index into spkSetMaterials */
	uint32_t primitive;
} spkPick;

typedef enum spkDenoiser
{
	SPK_DENOISER_NONE = 0,
	SPK_DENOISER_SVGF = 1,          /* variance guided filter on the GPU */
	SPK_DENOISER_OIDN = 2           /* Intel Open Image Denoise when available, otherwise SVGF */
} spkDenoiser;

/* Everything after the film: denoising, lens effects and the camera imager. */
#define SPK_FILM_COUNT 57               /* 0 is no film, the others are measured responses; see spkGetFilmName */

typedef struct spkPostSettings
{
	spkDenoiser denoiser;
	const char* oidnLibrary;        /* UTF-8 path of OpenImageDenoise.dll; null: search path */
	uint32_t temporal;              /* reuse the previous frame after camera moves (SVGF) */
	float exposure;                 /* linear multiplier, 1 is neutral */
	float highlightCompression;     /* 0..1 */
	float whiteBalance[3];          /* colour that becomes white; 1,1,1 is neutral */
	float saturation;               /* 1 is neutral */
	float contrast;                 /* 1 is neutral, around mid grey */
	float gamma;                    /* 1 keeps linear output */
	float vignetting;               /* 0..1 */
	float bloom;                    /* 0..1 share of light that is spread */
	float glare;                    /* 0..1 share of light in streaks */
	uint32_t glareRays;
	float glareAngle;               /* radians */
	const float* lut;               /* rgb, size^3 entries, red varies fastest, or null */
	uint32_t lutSize;
	float lutStrength;
	uint32_t film;                  /* 0..SPK_FILM_COUNT - 1. The output stays linear: the curve holds for an sRGB view */
	float filmExposure;             /* exposure of the film relative to that of the picture */
	float filmGamma;                /* of the film curve, 1 is neutral */
	uint32_t filmGammaFirst;        /* the gamma acts on the light that reaches the film instead of on its picture */
	float saturateToWhite;          /* 0..1: strong light loses its colour */
	float veil;                     /* 0..1: share of the light of the whole picture that lies over every part of it */
	float glow;                     /* 0..1: light brighter than white by far adds this much of itself at every scale */
	uint32_t linearResponse;        /* with no film, filmGamma alone defines the values shown on an sRGB screen */
	float bloomCutoff;              /* only light about this bright, after the exposure, is spread; 0: all of it */
} spkPostSettings;

typedef struct spkStats
{
	uint32_t deviceCount;
	uint32_t samples;
	double megaSamplesPerSecond;    /* of the last spkRender call */
	uint64_t deviceBytesUsed;       /* summed over devices */
	uint64_t deviceBytesLimit;
	uint64_t hostBytesUsed;         /* resources that were spilled to system memory */
	uint64_t accelerationBytes;
	uint64_t uniquePrimitives;
	uint64_t instances;
	uint32_t spilledResources;
	uint32_t blasBuilds;
	uint32_t blasRefits;
	uint32_t validationErrors;
	uint32_t graphPrograms;         /* distinct node graph structures */
	uint32_t graphCompilations;     /* compilations since the engine was created */
	double graphCompileSeconds;     /* last compilation, including the pipeline rebuild */
	uint64_t triangles;             /* visible through all instances */
	uint32_t denoiserUsed;          /* spkDenoiser of the last spkProcessImage */
	double convergedShare;          /* adaptive sampling: 0..1 of the picture has stopped */
	uint32_t graphsPending;         /* interactive: 1 while node graphs are compiled, 2 when the next spkRender
	                                   starts again with them */
	uint32_t remoteSamples;         /* of samples: what other computers rendered */
} spkStats;

/* ---- Rendering on several computers ---- */

typedef struct spkNetworkNode
{
	char name[64];                  /* UTF-8 */
	uint32_t state;                 /* 0 waiting, 1 receiving the scene, 2 rendering, 3 cannot render it */
	uint32_t samples;               /* of the picture as it is now */
} spkNetworkNode;

/* Returns the number of devices; fills up to capacity entries. */
SPK_API uint32_t spkEnumerateDevices(spkDeviceInfo* devices, uint32_t capacity);

SPK_API spkResult spkCreateEngine(const spkEngineDesc* desc, spkEngine* engine);
SPK_API void spkDestroyEngine(spkEngine engine);
/* Message of the last failure on the calling thread. */
SPK_API const char* spkGetLastError(void);

SPK_API spkResult spkCreateMesh(spkEngine engine, const spkMeshDesc* desc, uint32_t* geometry);
SPK_API spkResult spkCreateCurves(spkEngine engine, const spkCurvesDesc* desc, uint32_t* geometry);
SPK_API spkResult spkCreateVolume(spkEngine engine, const spkVolumeDesc* desc, uint32_t* geometry);
SPK_API spkResult spkCreateSdf(spkEngine engine, const spkSdfDesc* desc, uint32_t* geometry);
/* Same topology, new vertices (3 floats) or control points (4 floats). normals: meshes only. */
SPK_API spkResult spkUpdatePositions(spkEngine engine, uint32_t geometry, const float* positions, const float* normals);
SPK_API spkResult spkDestroyGeometry(spkEngine engine, uint32_t geometry);

SPK_API spkResult spkCreateTexture(spkEngine engine, const spkTextureDesc* desc, uint32_t* texture);
/* Profile of an .ies file, normalised to 1; peakCandela receives the scale. */
SPK_API spkResult spkCreateIesTexture(spkEngine engine, const char* text, size_t length, uint32_t* texture, float* peakCandela);
SPK_API spkResult spkDestroyTexture(spkEngine engine, uint32_t texture);

SPK_API void spkInitMaterial(spkMaterial* material);
SPK_API void spkInitNode(spkNode* node, spkNodeType type);
/* Cauchy B from an Abbe number V_d. */
SPK_API float spkDispersionFromAbbe(float ior, float abbe);
SPK_API void spkInitSdfNode(spkSdfNode* node, spkSdfOp op);
SPK_API spkResult spkSetMaterials(spkEngine engine, const spkMaterial* materials, uint32_t count);
SPK_API spkResult spkSetInstances(spkEngine engine, const spkInstance* instances, uint32_t instanceCount,
	const uint32_t* materialTable, uint32_t materialTableCount);
/* Motion blur. Keys are spread evenly over the shutter; the values given with the instance,
 * mesh or camera are the first one, these are the following keyCount - 1. keyCount 0 or 1
 * removes the motion. Transforms: [key][instance][12]; positions: [key][vertex]. */
SPK_API spkResult spkSetInstanceMotion(spkEngine engine, const float* transforms, uint32_t keyCount);
SPK_API spkResult spkSetGeometryMotion(spkEngine engine, uint32_t geometry, const float* positions, const float* normals, uint32_t keyCount);
SPK_API spkResult spkSetCameraMotion(spkEngine engine, const spkCamera* cameras, uint32_t keyCount);

SPK_API spkResult spkSetLights(spkEngine engine, const spkLight* lights, uint32_t count);
SPK_API spkResult spkSetCamera(spkEngine engine, const spkCamera* camera);
SPK_API spkResult spkSetEnvironment(spkEngine engine, const spkEnvironment* environment);
SPK_API spkResult spkSetBackplate(spkEngine engine, const spkBackplate* backplate);
/* Replaces the environment by a sky and adds its sun until the next spkSetEnvironment. */
SPK_API spkResult spkSetDaylight(spkEngine engine, const spkDaylight* daylight);
SPK_API void spkInitDaylight(spkDaylight* daylight);
SPK_API spkResult spkSetRenderSettings(spkEngine engine, const spkRenderSettings* settings);

/* Adds samples per pixel to the accumulated image. Any scene change restarts it. */
/* For editing: work goes to the GPU in pieces of about pieceSeconds (0: the default), and node
 * structures that are new get compiled next to rendering. Until they are ready, materials keep their
 * previous look, or their constant values. See spkStats.graphsPending. */
SPK_API spkResult spkSetInteractive(spkEngine engine, uint32_t interactive, double pieceSeconds);
SPK_API spkResult spkRender(spkEngine engine, uint32_t samples);
/* From any thread: a running spkRender soon returns SPK_CANCELLED. Nothing is lost; the next spkRender
 * finishes the sample. The picture can only be read once it did. */
SPK_API void spkCancel(spkEngine engine);
/* rgba holds width * height * 4 floats, first row at the top. */
SPK_API spkResult spkReadImage(spkEngine engine, spkImage image, float* rgba, size_t floatCount);
/* ranks * width * height entries each, strongest first. which: 0 object, 1 material. */
SPK_API spkResult spkReadCryptomatte(spkEngine engine, uint32_t which, uint32_t* ids, float* coverage, size_t entryCount);
typedef struct spkDeepSample
{
	float front, back;              /* along the view axis */
	float rgba[4];                  /* premultiplied linear sRGB as deep images store it: composited with
	                                   "over" from the front, the samples give the pixel */
} spkDeepSample;

/* Deep samples of all pixels in reading order, nearest first. counts holds one entry per pixel. samples may
 * be null to ask for the number only. */
SPK_API spkResult spkReadDeepImage(spkEngine engine, uint32_t* counts, spkDeepSample* samples, size_t capacity, size_t* sampleCount);
/* Writes them as a deep scan line OpenEXR file with the channels R, G, B, A, Z and ZBack. */
SPK_API spkResult spkWriteDeepImage(spkEngine engine, const char* path);
/* The triangles of a mesh as they were created or last updated. The pointers stay valid until the mesh
 * changes. Needs keepMeshes; fails for curves and volumes. */
SPK_API spkResult spkGetMesh(spkEngine engine, uint32_t geometry, spkMeshDesc* mesh);

/* ---- Displacement ---- */

typedef struct spkDisplacement
{
	const void* pixels;             /* RGBA; the average of red, green and blue is the height. Or heights alone */
	uint32_t width, height;
	spkTextureFormat format;
	spkWrapMode wrap;
	float scale[2], offset[2];      /* placement as in image nodes */
	float rotation;                 /* radians */
	uint32_t invert;
	float height3d;                 /* distance between black and white, in mesh units */
	float midLevel;                 /* value that leaves the surface in place, 0..1 */
	uint32_t levelOfDetail;         /* subdivisions per unit of texture space, such as 1024; 0 moves only the
	                                   points the mesh has */
} spkDisplacement;

/* Where a mesh is seen from, so that only what the picture can show is subdivided. */
typedef struct spkDisplacementView
{
	float toCamera[12];             /* row-major 3x4, from the mesh to the camera: x right, y up, z forward */
	float pixel;                    /* size of a pixel at distance 1; orthographic: of every pixel */
	uint32_t orthographic;
	float left, right, bottom, top; /* of the picture at distance 1 (orthographic: anywhere); outside of it the mesh gets
	                                   coarser, for it still shows in mirrors and casts shadows. All 0: no borders */
} spkDisplacementView;

/* Subdivides a mesh and moves its points along the normals. With a view, edges shorter than a pixel stay whole. slots holds one entry per material
 * slot, null for slots without displacement. Without a view the topology depends on texture coordinates only,
 * so a deformed copy of the mesh gives matching points. limited (optional) tells whether maxTriangles
 * stopped the subdivision early. cancel (optional): once it is not 0 the call soon returns SPK_CANCELLED. Needs no engine, so it
 * can run in any thread. Release the result with spkFreeMesh. */
SPK_API spkResult spkDisplaceMesh(const spkMeshDesc* mesh, const spkDisplacement* const* slots, uint32_t slotCount,
	uint32_t maxTriangles, const spkDisplacementView* view, spkMeshDesc* result, uint32_t* limited, const volatile uint32_t* cancel);
SPK_API void spkFreeMesh(spkMeshDesc* mesh);

SPK_API spkResult spkPickPixel(spkEngine engine, uint32_t x, uint32_t y, spkPick* pick);
SPK_API void spkInitPostSettings(spkPostSettings* settings);
SPK_API const char* spkGetFilmName(uint32_t film);
/* Denoised and developed picture, linear sRGB + alpha (gamma and LUT excepted). */
SPK_API spkResult spkProcessImage(spkEngine engine, const spkPostSettings* settings, float* rgba, size_t floatCount);
SPK_API spkResult spkGetStats(spkEngine engine, spkStats* stats);

/* Shares the work with other computers through the program Octa Network. Call it before the scene is built: from then on
 * everything the engine is told is also kept as files in folder (UTF-8), which that program hands on. Its pictures flow
 * into those of this engine, see spkStats.remoteSamples. Without the program nothing else happens. Cryptomatte, deep
 * images and adaptive sampling use the samples of this computer alone. */
SPK_API spkResult spkSetNetwork(spkEngine engine, const char* folder, const char* job);
SPK_API uint32_t spkGetNetworkNodes(spkEngine engine, spkNetworkNode* nodes, uint32_t capacity);

/* For the other side. spkWriteScene gives the list of files of a shared scene, spkReadScene builds the scene in another
 * engine or changes it there. Every engine needs a seed of its own. */
SPK_API spkResult spkWriteScene(spkEngine engine, const char* listFile);
SPK_API spkResult spkReadScene(spkEngine engine, const char* folder, const char* listFile, uint32_t seed);
SPK_API spkResult spkWriteFilm(spkEngine engine, const char* file);
/* Takes over the picture of another engine, in place of an earlier one. */
SPK_API spkResult spkAddFilm(spkEngine engine, const char* file);

typedef struct spkOslParameter
{
	char name[64];
	char label[64];
	uint32_t type;          /* 0 int, 1 float, 2 colour, 3 vector, 4 string */
	uint32_t output;
	float value[3];
	float low, high;        /* equal: no limits */
} spkOslParameter;

SPK_API spkResult spkCheckOsl(const char* code, char* message, size_t capacity);
SPK_API spkResult spkGetOslParameters(const char* code, spkOslParameter* parameters, uint32_t capacity, uint32_t* count);

#ifdef __cplusplus
}
#endif
#endif
