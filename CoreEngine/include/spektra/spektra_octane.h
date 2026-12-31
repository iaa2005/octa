/* Reading and writing of Octane scenes: .ocs (XML) and .orbx (package).
 *
 * The layout of both formats was recovered from OTOY's own OctaneBench scene. The numbers and pin
 * names of node types it does not contain follow OTOY's public OctaneBlender sources and were
 * compared with OTOY's Universal Material Starter Set. */
#ifndef SPEKTRA_OCTANE_H
#define SPEKTRA_OCTANE_H

#include "spektra.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct spkOctaneSceneT* spkOctaneScene;

typedef struct spkOctaneInfo
{
	uint32_t version;               /* of the file, for example 14010002 */
	uint32_t targetCount;           /* render targets */
	uint32_t materialCount;
	uint32_t meshCount;
	uint32_t instanceCount;
	uint32_t imageCount;
	uint32_t warningCount;          /* parts that were skipped or approximated */
} spkOctaneInfo;

typedef struct spkOctaneInstance
{
	float transform[12];
	uint32_t mesh;
	uint32_t materialOffset;        /* into the material table */
	uint32_t hidden;                /* SPK_VISIBLE_CAMERA and SPK_VISIBLE_SHADOW when the object layer turns them off */
} spkOctaneInstance;

typedef struct spkOctaneImage
{
	const char* name;               /* path inside the package */
	const void* bytes;              /* encoded file */
	size_t size;
	uint32_t linear;                /* data without a transfer curve */
	uint32_t wrap;                  /* spkWrapMode */
} spkOctaneImage;

/* Texture displacement of a material. */
typedef struct spkOctaneDisplacement
{
	uint32_t image;                 /* SPK_NONE: the material has none */
	float scale[2], offset[2];      /* placement as in image nodes */
	float rotation;
	uint32_t invert;
	float height;                   /* metres between black and white */
	float midLevel;
	uint32_t levelOfDetail;         /* 256 to 8192 */
} spkOctaneDisplacement;

typedef enum spkOctaneKernel
{
	SPK_OCTANE_KERNEL_OTHER = 0,
	SPK_OCTANE_KERNEL_DIRECT = 1,
	SPK_OCTANE_KERNEL_PATH_TRACING = 2,
	SPK_OCTANE_KERNEL_INFO = 3
} spkOctaneKernel;

typedef struct spkOctaneView
{
	spkOctaneKernel kernel;         /* informative: everything is path traced */
	uint32_t hasCamera;
	spkCamera camera;
	uint32_t hasDaylight;
	spkDaylight daylight;
	float environmentColor[3];
	uint32_t environmentImage;      /* image index, or SPK_NONE */
	float environmentRotation;
	uint32_t width, height;
	uint32_t samples;
	uint32_t maxDepth;
	spkPostSettings post;
} spkOctaneView;

SPK_API spkResult spkOctaneOpen(const char* path, spkOctaneScene* scene);   /* UTF-8 */
SPK_API void spkOctaneClose(spkOctaneScene scene);
SPK_API spkResult spkOctaneGetInfo(spkOctaneScene scene, spkOctaneInfo* info);
SPK_API const char* spkOctaneGetTargetName(spkOctaneScene scene, uint32_t target);
SPK_API const char* spkOctaneGetWarning(spkOctaneScene scene, uint32_t index);
/* Chooses what the functions below describe; target 0 is selected on opening. */
SPK_API spkResult spkOctaneSelectTarget(spkOctaneScene scene, uint32_t target);

/* Texture references in materials are image indices. Pointers stay valid until the scene is
 * closed or another target is selected. */
SPK_API spkResult spkOctaneGetMaterial(spkOctaneScene scene, uint32_t index, spkMaterial* material, const char** name);
SPK_API spkResult spkOctaneGetDisplacement(spkOctaneScene scene, uint32_t material, spkOctaneDisplacement* displacement);
SPK_API spkResult spkOctaneGetMesh(spkOctaneScene scene, uint32_t index, spkMeshDesc* mesh, const char** name);
SPK_API spkResult spkOctaneGetInstances(spkOctaneScene scene, const spkOctaneInstance** instances,
	const uint32_t** materialTable, uint32_t* materialTableCount);
SPK_API spkResult spkOctaneGetImage(spkOctaneScene scene, uint32_t index, spkOctaneImage* image);
SPK_API spkResult spkOctaneGetView(spkOctaneScene scene, spkOctaneView* view);

/* Sends the selected target to an engine. PNG, JPEG, BMP, TIFF, Radiance HDR and OpenEXR
 * pictures are decoded; other formats are reported as warnings and replaced by grey. */
SPK_API spkResult spkOctaneLoad(spkOctaneScene scene, spkEngine engine);

typedef struct spkOctaneExport
{
	const spkMaterial* materials;   /* texture references index images */
	const char* const* materialNames;
	uint32_t materialCount;
	const spkMeshDesc* meshes;
	const char* const* meshNames;
	uint32_t meshCount;
	const spkOctaneInstance* instances;
	uint32_t instanceCount;
	const uint32_t* materialTable;
	uint32_t materialTableCount;
	const spkOctaneImage* images;
	uint32_t imageCount;
	const spkOctaneView* view;
	const spkOctaneDisplacement* displacements; /* one per material, or null */
} spkOctaneExport;

/* .orbx writes one package; .ocs writes the graph and an "assets" folder next to it. Meshes
 * become Wavefront OBJ files. */
SPK_API spkResult spkOctaneSave(const char* path, const spkOctaneExport* contents);

/* Decodes a picture file held in memory. pixels receives a block to be freed with
 * spkFreePixels. */
SPK_API spkResult spkDecodeImage(const void* bytes, size_t size, spkTextureDesc* desc);
SPK_API void spkFreePixels(const void* pixels);

#ifdef __cplusplus
}
#endif
#endif
