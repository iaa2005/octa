// Keeps the engine in step with a Cinema 4D document.
//
// Every Sync() walks the evaluated hierarchy, which is cheap, but reads geometry only where
// dirty counters moved, and sends only what differs from the last call. The same class serves
// the final renderer, which syncs once, and the Live Viewer, which syncs on every change.
#pragma once

#include <map>

#include "relief_worker.h"
#include "material_sync.h"
#include "octane_document.h"
#include "tags.h"

#include "maxon/volume.h"

namespace spektra
{

enum class EnvironmentMode : Int32
{
	COLOR = 0,
	DAYLIGHT = 1
};

struct SyncOptions
{
	EnvironmentMode environment = EnvironmentMode::COLOR;
	Vector environmentColor = Vector(1.0);
	Float environmentPower = 0.5;
	Float turbidity = 1.0;
	Vector sunDirection = Vector(0.4, 0.7, -0.5);      // used unless the scene has an infinite light
	Float sunPower = 1.0;
	Float lightPower = 10.0;
	Bool look = false;
	Float lookEV = 0.0, lookContrast = 1.0;
	Vector lookTint = Vector(1.0);
	Int32 cameraLayer = 0;          // 0: all render layers are visible
	Float shutter = 0.0;            // in frames; 0 disables motion blur
	Int32 motionKeys = 3;
	Float hairDetail = 1.0;         // share of the hairs to generate
	// Displacement is subdivided down to these pixels; 0: down to the detail of the height map.
	Int32 pictureWidth = 0, pictureHeight = 0;
	Bool finalPicture = false;      // exact for this camera; otherwise kept while the camera stays about as far away
	Bool background = false;        // relief is built while Cinema 4D goes on; see HasRelief()
	// Keep what the engine already has, for editing without updates.
	Bool holdCamera = false;
	Bool holdMaterials = false;
	Bool holdLights = false;        // and the environment
	Bool holdGeometry = false;      // the shapes; objects can still move
};

// What was last sent as the environment.
struct EnvironmentState
{
	Bool isDaylight = false;
	spkDaylight daylight = {};
	float color[3] = {};
	float rotation = 0.0f;
	Filename picture;
	Bool linear = false;
};

struct SyncStats
{
	Bool changed = false;           // the picture has to restart
	Int32 geometryRead = 0;         // meshes and curves that had to be extracted
	Int32 geometrySent = 0;         // of these, created or updated in the engine
	Int32 geometryRefitted = 0;     // of these, deformed in place
	Int32 instances = 0;
	Float milliseconds = 0.0;
	Float meshMilliseconds = 0.0;   // of these, for reading and sending shapes
	Bool camera = false, materials = false, lights = false, scene = false;     // what was sent
};

class SceneSync
{
public:
	explicit SceneSync(spkEngine engine) : _engine(engine), _materials(engine) { }

	// Caches of doc must be up to date. thread may be null.
	maxon::Result<SyncStats> Sync(BaseDocument* doc, BaseDraw* view, const SyncOptions& options, BaseThread* thread);

	// Relief that was built in the background waits for the next Sync().
	Bool HasRelief() { return _relief.hasResults(); }
	Int32 GetPendingRelief() { return Int32(_relief.pending()); }

	const ColorSpace& GetColors() const { return _colors; }
	const CameraOptions& GetCameraOptions() const { return _cameraOptions; }
	const maxon::BaseArray<float>& GetLut() const { return _lut; }
	UInt32 GetLutSize() const { return _lutSize; }
	// Names of the document objects, and for every engine object id the index of its name.
	const maxon::BaseArray<maxon::String>& GetObjectNames() const { return _objectNames; }
	const maxon::BaseArray<UInt32>& GetInstanceNames() const { return _instanceNames; }
	// Document object behind an engine object id. Only valid until the document changes.
	BaseObject* GetObject(UInt32 objectId) const
	{
		return Int(objectId) < _instanceNames.GetCount() ? const_cast<BaseObject*>(_namedObjects[_instanceNames[objectId]]) : nullptr;
	}
	Int GetMaterialCount() const { return _materials.GetCount(); }
	const MaterialSync& GetMaterials() const { return _materials; }
	MaterialSync& GetMaterials() { return _materials; }
	const maxon::BaseArray<spkInstance>& GetInstances() const { return _instances; }
	const maxon::BaseArray<UInt32>& GetMaterialTable() const { return _materialTable; }
	const maxon::BaseArray<spkLight>& GetLights() const { return _lights; }
	const spkCamera& GetCamera() const { return _camera; }
	const EnvironmentState& GetEnvironment() const { return _environment; }

private:
	// Material tags inherited down the hierarchy. Tags restricted to a polygon selection
	// follow the unrestricted one.
	struct Binding
	{
		const TextureTag* base = nullptr;
		maxon::BaseArray<const TextureTag*> restricted;
		UInt32 material = SPK_NONE;     // overrides all tags, for emitters shaped by an object
	};
	struct Context
	{
		Matrix transform;
		const Binding* binding = nullptr;
		ObjectOptions options;
		Bool visible = true;
		Bool cached = false;            // inside the cache of a generator
		UInt64 key = 0;                 // identity that survives cache rebuilds
		UInt64 stamp = 0;               // changes whenever the geometry may have changed
		Bool hasColor = false;
		Vector color = Vector(1.0);
		UInt32 index = 0;
		Int32 depth = 0;
		UInt32 name = 0;
		UInt32 lightId = SPK_NONE;      // of the light the geometry belongs to
		UInt32 listed = 0;              // linked lights whose list names the object
		UInt32 listedBelow = 0;         // of these, for the children as well
	};
	// A light with an include or exclude list of its own.
	struct LinkedLight
	{
		const BaseObject* light;
		Bool include;
		Int32 userId;                   // from its tag
	};
	struct Listing
	{
		UInt32 own = 0, below = 0;
	};
	struct Geometry
	{
		UInt32 id = SPK_NONE;
		UInt64 stamp = 0;
		UInt64 topology = 0;
		UInt64 shape = 0;
		Bool deformable = false;
		Bool used = false;
		Bool moving = false;
		Bool displaced = false;
		Matrix cube;                    // volumes: from the unit cube to the grid or its object
		Bool burns = false;             // and whether they have a temperature
		UInt64 sourceStamp = 0;         // of everything but the view
		std::shared_ptr<const ReliefSource> source;     // kept for other views of relief built in the background
		Int floats = 0;                 // of all positions
		maxon::BaseArray<float> basePositions;      // kept only for motion blur
		maxon::BaseArray<float> motionPositions;    // keys after the first
	};
	struct Pose
	{
		UInt64 key;
		UInt64 stamp;
	};

	maxon::Result<void> WalkDocument();
	maxon::Result<void> AddFog();
	maxon::Result<void> ReadLightLists(BaseObject* first, Int32 lightId);
	UInt32 GetLightId(const BaseObject* light, const Context& context) const;
	UInt32 GetExcludedLights(const Context& context) const;
	maxon::Result<void> Walk(BaseObject* first, const Context& parent, Bool siblings);
	maxon::Result<void> AddScatter(BaseObject* op, const Context& context);
	maxon::Result<void> AddInstances(BaseObject* op, const Context& context);
	maxon::Result<void> AddPolygons(PolygonObject* op, const Context& context);
	struct PolygonData
	{
		maxon::BaseArray<float> positions, normals, uvs;
		maxon::BaseArray<UInt32> indices, slots;
	};
	// How the texture tag of a slot lays pictures on the surface.
	struct Projection
	{
		Int32 kind = NOTOK;             // one of TEXTURETAG_PROJECTION_...; NOTOK: the UVs of the object
		Matrix toTexture;               // from the object to the box of the tag
	};
	// Triangles of an object, displaced when one of its materials asks for it.
	maxon::Result<void> ReadPolygons(PolygonObject* op, const maxon::BaseArray<const BaseSelect*>& selections,
		const maxon::BaseArray<const spkDisplacement*>& displacements, const maxon::BaseArray<Projection>& projections, const spkDisplacementView* view, PolygonData& data);
	// Gives the engine another mesh for an object.
	maxon::Result<void> SendMesh(UInt64 key, Geometry& geometry, const spkMeshDesc& mesh, Bool deformable);
	// How the camera sees an object of this matrix; false when that does not matter.
	Bool GetDisplacementView(UInt64 key, PolygonObject* op, const Matrix& world, spkDisplacementView& view, UInt64& stamp);
	maxon::Result<void> AddPrimitiveSphere(const Matrix& transform, const Context& context, UInt32 material);
	maxon::Result<void> AddCurves(const maxon::BaseArray<float>& points, const maxon::BaseArray<UInt32>& segments, UInt32 degree,
		UInt32 segmentsPerStrand, const Context& context, UInt32 material);
	maxon::Result<void> AddVectron(BaseObject* op, const Context& context);
	maxon::Result<void> AddSpline(SplineObject* op, const Context& context);
	maxon::Result<void> AddHair(BaseObject* op, const Context& context);
	maxon::Result<void> AddVolumes(BaseObject* first, const Context& context);
	maxon::Result<void> AddParticles(BaseObject* op, const OctaneParticles& particles, const Context& context);
	maxon::Result<void> AddOctaneVolume(BaseObject* op, const Context& context);
	// temperatureScale: below zero the hottest voxel becomes its opposite, such as 2000 kelvin for -2000.
	maxon::Result<void> SendVolume(UInt64 key, Geometry& geometry, const maxon::VolumeInterface& density, const maxon::VolumeInterface* temperature, Float temperatureScale);
	maxon::Result<void> AddLight(BaseObject* op, const Context& context);
	maxon::Result<void> AddInstance(UInt32 geometry, const Matrix& m, UInt32 materialOffset, const Context& context, UInt32 visibility);
	maxon::Result<UInt32> AddMaterialSlot(UInt32 material);
	maxon::Result<void> ReadSky(BaseObject* op, const Context& context);
	maxon::Result<void> SendEnvironment();
	maxon::Result<void> SendCamera();
	maxon::Result<spkCamera> ReadCamera(BaseObject* camera);
	maxon::Result<void> ReadMotion(Bool& changed);
	maxon::Result<UInt32> GetObjectName(const BaseObject* op);

	Pose GetPose(const BaseObject* op) const;
	// Finds or creates the record of a geometry; true when it has to be extracted.
	maxon::Result<Geometry*> Touch(UInt64 key, UInt64 stamp, Bool& extract);
	Bool IsMotionPass() const { return _motionKey > 0; }

	spkEngine _engine;
	MaterialSync _materials;
	ColorSpace _colors;
	SyncOptions _options;
	SyncStats _stats;
	CameraOptions _cameraOptions;
	BaseDocument* _doc = nullptr;
	BaseDraw* _view = nullptr;
	BaseThread* _thread = nullptr;

	maxon::HashMap<UInt64, maxon::UniqueRef<Geometry>> _geometries;
	ReliefWorker _relief;
	// From where the relief of an object was last wanted: direction and distance, and the size of a pixel there.
	struct ReliefView { Vector way; Float detail = 0.0; };
	std::map<UInt64, ReliefView> _reliefViews;
	UInt32 _unitSphere = SPK_NONE;
	maxon::BaseArray<spkInstance> _instances;
	maxon::BaseArray<UInt32> _materialTable;
	maxon::BaseArray<spkLight> _lights;
	maxon::BaseArray<LinkedLight> _linkedLights;
	maxon::HashMap<const BaseList2D*, Listing> _listings;
	Bool _tooManyLinks = false;
	maxon::BaseArray<maxon::String> _objectNames;
	maxon::BaseArray<const BaseObject*> _namedObjects;
	maxon::BaseArray<UInt32> _instanceNames;
	maxon::HashMap<const BaseObject*, UInt32> _nameIds;
	maxon::BaseArray<float> _lut;
	UInt32 _lutSize = 0;
	Filename _lutName;

	Int32 _motionKey = 0;
	Int _motionCursor = 0;
	maxon::BaseArray<float> _motionTransforms;
	maxon::BaseArray<spkCamera> _motionCameras;
	Bool _motionValid = true;

	Vector _sunDirection;
	Bool _hasSun = false;
	Bool _hasDaylight = false;
	Bool _hasOctaneDaylight = false;
	OctaneDaylight _octaneDaylight;
	Bool _skyIsBackground = false, _skyInReflections = false, _skyInRefractions = false;
	Float _skyOffset = 0.0;
	UInt64 _sentBackplate = 0;
	Filename _skyPicture;
	Vector _skyColor;
	Bool _hasSky = false;
	Float _skyRotation = 0.0;

	spkCamera _camera = {};
	EnvironmentState _environment;
	UInt64 _sentScene = 0;
	UInt64 _sentLights = 0;
	UInt64 _sentCamera = 0;
	UInt64 _sentEnvironment = 0;
	UInt64 _sentMotion = 0;
};

} // namespace spektra
