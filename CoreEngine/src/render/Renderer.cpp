#include "render/Renderer.h"

#include "osl/OslCompiler.h"
#include "scene/Ies.h"
#include "scene/Sky.h"

#include <functional>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <thread>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace spektra
{

namespace
{

constexpr double kPi = 3.14159265358979323846;

void require(bool condition, const char* message)
{
	if (!condition)
		throw Error(SPK_ERROR_INVALID_ARGUMENT, message);
}

void requireFinite(const float* values, size_t count, const char* message)
{
	for (size_t i = 0; i < count; ++i)
		if (!std::isfinite(values[i]))
			throw Error(SPK_ERROR_INVALID_ARGUMENT, message);
}

double luminance(const float* rgb)
{
	return 0.2126390 * rgb[0] + 0.7151687 * rgb[1] + 0.0721923 * rgb[2];
}

gpu::float3 toFloat3(const float* v) { return { v[0], v[1], v[2] }; }

// Vose's alias method: after it, entry i is kept with probability[i], else alias[i] is used.
void buildAliasTable(const std::vector<double>& weights, double total, std::vector<float>& probability, std::vector<uint32_t>& alias)
{
	const size_t n = weights.size();
	probability.assign(n, 1.0f);
	alias.resize(n);
	std::vector<double> scaled(n);
	std::vector<uint32_t> small, large;
	for (size_t i = 0; i < n; ++i)
	{
		alias[i] = uint32_t(i);
		scaled[i] = weights[i] * double(n) / total;
		(scaled[i] < 1.0 ? small : large).push_back(uint32_t(i));
	}
	while (!small.empty() && !large.empty())
	{
		const uint32_t s = small.back(), l = large.back();
		small.pop_back();
		probability[s] = float(scaled[s]);
		alias[s] = l;
		scaled[l] -= 1.0 - scaled[s];
		if (scaled[l] < 1.0)
		{
			large.pop_back();
			small.push_back(l);
		}
	}
}

gpu::float3 positive(const float* v) { return { std::max(v[0], 0.0f), std::max(v[1], 0.0f), std::max(v[2], 0.0f) }; }

bool isMix(const spkMaterial& m) { return m.kind == SPK_KIND_UNIVERSAL && m.mixFirst != SPK_NONE && m.mixSecond != SPK_NONE; }

// Only clear glass: inside a scattering body light does not go straight.
bool fakeShadows(const spkMaterial& m)
{
	return (m.flags & SPK_MATERIAL_FAKE_SHADOWS) && !(m.flags & SPK_MATERIAL_SCATTER) && m.kind == SPK_KIND_UNIVERSAL && m.transmission > 0.0f;
}

gpu::MaterialRecord toRecord(const spkMaterial& m)
{
	auto unit = [](float v) { return std::clamp(v, 0.0f, 1.0f); };
	gpu::MaterialRecord r{};
	r.baseColor = toFloat3(m.baseColor);
	r.metallic = unit(m.metallic);
	r.emission = positive(m.emission);
	r.roughness = unit(m.roughness);
	r.transmissionColor = toFloat3(m.transmissionColor);
	r.transmission = unit(m.transmission);
	r.ior = std::max(m.ior, 1.0001f);
	r.dispersion = std::max(m.dispersion, 0.0f);
	r.transmissionDepth = std::max(m.transmissionDepth, 0.0f);
	r.opacity = unit(m.opacity);
	r.coat = unit(m.coat);
	r.coatRoughness = unit(m.coatRoughness);
	r.coatIor = std::max(m.coatIor, 1.0001f);
	r.normalScale = m.normalScale;
	r.specularColor = toFloat3(m.specular);
	r.anisotropy = std::clamp(m.anisotropy, -1.0f, 1.0f);
	r.sheenColor = toFloat3(m.sheen);
	r.sheenRoughness = unit(m.sheenRoughness);
	r.mediumAlbedo = toFloat3(m.mediumAlbedo);
	r.mediumAnisotropy = m.mediumAnisotropy;
	r.mediumRadius = positive(m.mediumRadius);
	r.rotation = m.rotation;
	r.diffuseTransmissionColor = toFloat3(m.diffuseTransmissionColor);
	r.diffuseTransmission = unit(m.diffuseTransmission);
	r.filmThickness = std::max(m.filmThickness, 0.0f);
	r.filmIor = std::max(m.filmIor, 1.0001f);
	r.coatNormalScale = m.coatNormalScale;
	r.flags = m.flags & (gpu::kMaterialThinWall | gpu::kMaterialEmitFront | gpu::kMaterialScatter | gpu::kMaterialTint);
	if (m.flags & SPK_MATERIAL_CLEAR_GRAZING)
		r.flags |= gpu::kMaterialClearGrazing;
	if (fakeShadows(m))
		r.flags |= gpu::kMaterialFakeShadow;
	if (m.flags & SPK_MATERIAL_EMIT_SEEN_ONLY)
		r.flags |= gpu::kMaterialSeenOnly | gpu::kMaterialNotSampled;
	r.baseColorTexture = m.baseColorTexture;
	r.roughnessTexture = m.roughnessTexture;
	r.normalTexture = m.normalTexture;
	r.opacityTexture = m.opacityTexture;
	r.emissionTexture = m.emissionTexture;
	r.coatNormalTexture = m.coatNormalTexture;
	r.graph = gpu::kInvalidIndex;
	r.mixFirst = m.mixFirst;
	r.mixSecond = m.mixSecond;
	r.mixAmount = unit(m.mixAmount);
	r.kindAndPriority = uint32_t(m.kind) | uint32_t(std::clamp(m.priority, -1000, 1000)) << 8;
	r.coatColor = toFloat3(m.coatColor);
	if (m.kind == SPK_KIND_HAIR)
	{
		r.sheenRoughness = m.melanin;
		r.coat = m.pheomelanin;
		r.coatRoughness = unit(m.azimuthalRoughness);
		r.rotation = std::clamp(m.cuticleTilt, -0.5f, 0.5f);
	}
	else if (m.kind == SPK_KIND_TOON)
	{
		r.sheenColor = positive(m.outlineColor);
		r.sheenRoughness = unit(m.outlineThickness);
		r.mixFirst = m.diffuseRamp;
		r.mixSecond = m.specularRamp;
		r.mixLayer = m.toonLights != 0;
	}
	if (isMix(m))
	{
		r.mixLayer = uint32_t(m.mixLayer);
		r.flags = gpu::kMaterialMix;
		r.emission = {};
		r.opacity = 1.0f;
	}
	return r;
}

float focusDepth(const gpu::CameraRecord& camera, const gpu::PickResult& hit)
{
	return (hit.position.x - camera.position.x) * camera.forward.x + (hit.position.y - camera.position.y) * camera.forward.y
		+ (hit.position.z - camera.position.z) * camera.forward.z;
}

gpu::CameraRecord toRecord(const spkCamera& c)
{
	requireFinite(c.position, 12, "the camera is not finite");
	require(c.projection == SPK_SPHERICAL || c.horizontalFov > 0.0f, "the camera field of view must be positive");
	require(c.lensRadius <= 0.0f || c.focusDistance > 0.0f, "the focus distance must be positive");
	gpu::CameraRecord r{};
	r.position = toFloat3(c.position);
	r.right = toFloat3(c.right);
	r.up = toFloat3(c.up);
	r.forward = toFloat3(c.forward);
	r.projection = uint32_t(c.projection);
	// Keep the raw field of view; prepare() derives the height from the final aspect.
	r.tanHalfFovX = c.projection == SPK_PERSPECTIVE ? std::tan(0.5f * c.horizontalFov) : 0.5f * c.horizontalFov;
	r.lensRadius = std::max(c.lensRadius, 0.0f);
	r.focusDistance = c.focusDistance > 0.0f ? c.focusDistance : 1.0f;
	r.bladeCount = c.bladeCount;
	r.bladeRotation = c.bladeRotation;
	r.apertureAspect = c.apertureAspect > 0.0f ? c.apertureAspect : 1.0f;
	r.shiftX = c.shift[0];
	r.shiftY = c.shift[1];
	r.apertureTexture = c.apertureTexture;
	r.distortion = c.distortion;
	return r;
}

// Appends a box filtered mip chain. sRGB pictures are averaged as linear light.
void generateMipmaps(TextureData& texture)
{
	static const std::vector<float> decode = [] {
		std::vector<float> table(256);
		for (int i = 0; i < 256; ++i)
		{
			const float v = float(i) / 255.0f;
			table[size_t(i)] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
		}
		return table;
	}();
	const bool hdr = texture.format == SPK_TEXTURE_RGBA32F;
	const bool srgb = texture.format == SPK_TEXTURE_RGBA8_SRGB;
	const size_t texel = hdr ? 16 : 4;
	uint32_t levels = 1;
	size_t total = 0;
	for (uint32_t w = texture.width, h = texture.height;; w = std::max(w / 2, 1u), h = std::max(h / 2, 1u), ++levels)
	{
		total += size_t(w) * h * texel;
		if (w == 1 && h == 1)
			break;
	}
	texture.levels = levels;
	texture.pixels.resize(total);
	size_t sourceOffset = 0;
	uint32_t sw = texture.width, sh = texture.height;
	for (uint32_t level = 1; level < levels; ++level)
	{
		const uint32_t w = std::max(sw / 2, 1u), h = std::max(sh / 2, 1u);
		const uint8_t* source = texture.pixels.data() + sourceOffset;
		uint8_t* target = texture.pixels.data() + sourceOffset + size_t(sw) * sh * texel;
		for (uint32_t y = 0; y < h; ++y)
			for (uint32_t x = 0; x < w; ++x)
			{
				const uint32_t x0 = std::min(x * 2, sw - 1), x1 = std::min(x * 2 + 1, sw - 1);
				const uint32_t y0 = std::min(y * 2, sh - 1), y1 = std::min(y * 2 + 1, sh - 1);
				const size_t corners[4] = { size_t(y0) * sw + x0, size_t(y0) * sw + x1, size_t(y1) * sw + x0, size_t(y1) * sw + x1 };
				for (size_t c = 0; c < 4; ++c)
				{
					float sum = 0.0f;
					if (hdr)
					{
						for (size_t corner : corners)
							sum += reinterpret_cast<const float*>(source)[corner * 4 + c];
						reinterpret_cast<float*>(target)[(size_t(y) * w + x) * 4 + c] = sum * 0.25f;
						continue;
					}
					const bool curve = srgb && c < 3;
					for (size_t corner : corners)
						sum += curve ? decode[source[corner * 4 + c]] : float(source[corner * 4 + c]) / 255.0f;
					sum *= 0.25f;
					if (curve)
						sum = sum <= 0.0031308f ? 12.92f * sum : 1.055f * std::pow(sum, 1.0f / 2.4f) - 0.055f;
					target[(size_t(y) * w + x) * 4 + c] = uint8_t(std::clamp(sum, 0.0f, 1.0f) * 255.0f + 0.5f);
				}
			}
		sourceOffset += size_t(sw) * sh * texel;
		sw = w;
		sh = h;
	}
}

// Rows of the inverse of a 3x4 affine transform.
void invert(const float* m, gpu::float4 rows[3])
{
	const double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
	const double determinant = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
	require(std::abs(determinant) > 1e-30, "a transform is singular");
	const double s = 1.0 / determinant;
	const double inverse[9] = { (e * i - f * h) * s, (c * h - b * i) * s, (b * f - c * e) * s,
		(f * g - d * i) * s, (a * i - c * g) * s, (c * d - a * f) * s,
		(d * h - e * g) * s, (b * g - a * h) * s, (a * e - b * d) * s };
	for (int row = 0; row < 3; ++row)
	{
		const double* r = inverse + row * 3;
		rows[row] = { float(r[0]), float(r[1]), float(r[2]), float(-(r[0] * m[3] + r[1] * m[7] + r[2] * m[11])) };
	}
}

} // namespace

void Renderer::Bounds::add(const Bounds& other)
{
	if (!other.valid())
		return;
	for (int k = 0; k < 3; ++k)
	{
		lo[k] = std::min(lo[k], other.lo[k]);
		hi[k] = std::max(hi[k], other.hi[k]);
	}
}

Renderer::Bounds Renderer::Bounds::transformed(const float* m) const
{
	Bounds result;
	if (!valid())
		return result;
	for (int k = 0; k < 3; ++k)
	{
		result.lo[k] = result.hi[k] = m[k * 4 + 3];
		for (int i = 0; i < 3; ++i)
		{
			const float a = m[k * 4 + i] * lo[i], b = m[k * 4 + i] * hi[i];
			result.lo[k] += std::min(a, b);
			result.hi[k] += std::max(a, b);
		}
	}
	return result;
}

static Renderer::Bounds boundsOf(const GeometryData& data)
{
	Renderer::Bounds b;
	if (data.kind == gpu::kGeometryVolume)
	{
		for (int k = 0; k < 3; ++k)
		{
			b.lo[k] = 0.0f;
			b.hi[k] = 1.0f;
		}
		return b;
	}
	if (data.kind == gpu::kGeometrySdf)
	{
		std::copy_n(data.positions.begin(), 3, b.lo);
		std::copy_n(data.positions.begin() + 4, 3, b.hi);
		return b;
	}
	const size_t stride = data.kind == gpu::kGeometryCurves ? 4 : 3;
	for (size_t i = 0; i + stride <= data.positions.size(); i += stride)
		for (int k = 0; k < 3; ++k)
		{
			const float radius = stride == 4 ? data.positions[i + 3] : 0.0f;
			b.lo[k] = std::min(b.lo[k], data.positions[i + size_t(k)] - radius);
			b.hi[k] = std::max(b.hi[k], data.positions[i + size_t(k)] + radius);
		}
	return b;
}

Renderer::Renderer(std::vector<std::unique_ptr<RenderBackend>> backends, LogFunction log)
	: backends_(std::move(backends)), log_(std::move(log))
{
	frame_.width = 640;
	frame_.height = 360;
	frame_.maxDepth = 8;
	frame_.rouletteDepth = 3;
	frame_.regionWidth = 640;
	frame_.regionHeight = 360;
	std::fill(std::begin(frame_.aovLayer), std::end(frame_.aovLayer), gpu::kInvalidIndex);
	frame_.backplate = gpu::kInvalidIndex;
}

// Rendering and the programs of the user come first.
static void lowerThreadPriority()
{
#if defined(_WIN32)
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
}

// Runs work on every device concurrently and rethrows the first failure.
void Renderer::forEachBackend(const std::function<void(RenderBackend&)>& work)
{
	if (backends_.size() == 1)
	{
		work(*backends_[0]);
		return;
	}
	std::vector<std::exception_ptr> errors(backends_.size());
	{
		std::vector<std::jthread> threads;
		for (size_t i = 0; i < backends_.size(); ++i)
			threads.emplace_back([&, i] {
				try
				{
					work(*backends_[i]);
				}
				catch (...)
				{
					errors[i] = std::current_exception();
				}
			});
	}
	for (const std::exception_ptr& error : errors)
		if (error)
			std::rethrow_exception(error);
}

Renderer::StoredGeometry& Renderer::geometry(uint32_t id)
{
	auto it = geometries_.find(id);
	require(it != geometries_.end(), "unknown geometry");
	return it->second;
}

uint32_t Renderer::addGeometry(StoredGeometry stored)
{
	// Reuse the lowest free id so that the device-side table stays dense.
	uint32_t id = 0;
	for (const auto& [used, g] : geometries_)
	{
		if (used != id)
			break;
		++id;
	}
	stored.bounds = boundsOf(stored.data);
	try
	{
		forEachBackend([&](RenderBackend& backend) { backend.setGeometry(id, stored.data); });
	}
	catch (...)
	{
		for (auto& backend : backends_)
			backend->removeGeometry(id);
		throw;
	}
	// The host copy only serves light sampling and position updates.
	if (!keepMeshes)
		stored.data.uvs = {};
	stored.data.density = {};
	stored.data.temperature = {};
	geometries_.emplace(id, std::move(stored));
	tablesDirty_ = restart_ = true;
	return id;
}

uint32_t Renderer::createMesh(const spkMeshDesc& desc)
{
	require(desc.positions && desc.indices && desc.vertexCount > 0 && desc.triangleCount > 0, "a mesh needs vertices and triangles");
	requireFinite(desc.positions, size_t(desc.vertexCount) * 3, "a mesh has non-finite positions");
	const size_t corners = size_t(desc.triangleCount) * 3;
	for (size_t i = 0; i < corners; ++i)
		require(desc.indices[i] < desc.vertexCount, "a mesh index is out of range");

	std::lock_guard lock(mutex_);
	StoredGeometry g;
	g.data.kind = gpu::kGeometryTriangles;
	g.data.primitiveCount = desc.triangleCount;
	g.data.deformable = desc.deformable != 0;
	g.data.positions.assign(desc.positions, desc.positions + size_t(desc.vertexCount) * 3);
	g.data.indices.assign(desc.indices, desc.indices + corners);
	if (desc.normals)
		g.data.normals.assign(desc.normals, desc.normals + corners * 3);
	if (desc.uvs)
		g.data.uvs.assign(desc.uvs, desc.uvs + corners * 2);
	if (desc.materialSlots)
	{
		g.data.materialSlots.assign(desc.materialSlots, desc.materialSlots + desc.triangleCount);
		const uint32_t last = *std::max_element(g.data.materialSlots.begin(), g.data.materialSlots.end());
		require(last < 0xffffu, "a material slot is out of range");
		g.slotCount = last + 1;
	}
	return addGeometry(std::move(g));
}

spkMeshDesc Renderer::getMesh(uint32_t id)
{
	std::lock_guard lock(mutex_);
	const GeometryData& data = geometry(id).data;
	require(keepMeshes, "the engine was created without keepMeshes");
	require(data.kind == gpu::kGeometryTriangles, "the geometry is not a mesh");
	auto optional = [](const auto& values) { return values.empty() ? nullptr : values.data(); };
	spkMeshDesc mesh{};
	mesh.positions = data.positions.data();
	mesh.vertexCount = uint32_t(data.positions.size() / 3);
	mesh.indices = data.indices.data();
	mesh.triangleCount = data.primitiveCount;
	mesh.normals = optional(data.normals);
	mesh.uvs = optional(data.uvs);
	mesh.materialSlots = optional(data.materialSlots);
	mesh.deformable = data.deformable;
	return mesh;
}

uint32_t Renderer::createCurves(const spkCurvesDesc& desc)
{
	require(desc.points && desc.segments && desc.pointCount > 0 && desc.segmentCount > 0, "curves need points and segments");
	require(desc.degree >= 1 && desc.degree <= 3, "curve degree must be 1, 2 or 3");
	requireFinite(desc.points, size_t(desc.pointCount) * 4, "curves have non-finite points");
	for (uint32_t i = 0; i < desc.segmentCount; ++i)
		require(uint64_t(desc.segments[i]) + desc.degree < desc.pointCount, "a curve segment is out of range");

	std::lock_guard lock(mutex_);
	StoredGeometry g;
	g.data.kind = gpu::kGeometryCurves;
	g.data.curveDegree = desc.degree;
	g.data.segmentsPerStrand = desc.segmentsPerStrand;
	g.data.primitiveCount = desc.segmentCount;
	g.data.deformable = desc.deformable != 0;
	g.data.positions.assign(desc.points, desc.points + size_t(desc.pointCount) * 4);
	g.data.indices.assign(desc.segments, desc.segments + desc.segmentCount);
	return addGeometry(std::move(g));
}

uint32_t Renderer::createVolume(const spkVolumeDesc& desc)
{
	require(desc.density && desc.sizeX && desc.sizeY && desc.sizeZ, "a volume needs a density grid");
	require(desc.sizeX <= 4096 && desc.sizeY <= 4096 && desc.sizeZ <= 4096, "a volume grid is too large");
	const size_t count = size_t(desc.sizeX) * desc.sizeY * desc.sizeZ;
	requireFinite(desc.density, count, "a volume has non-finite densities");
	if (desc.temperature)
		requireFinite(desc.temperature, count, "a volume has non-finite temperatures");

	std::lock_guard lock(mutex_);
	StoredGeometry g;
	g.data.kind = gpu::kGeometryVolume;
	g.data.primitiveCount = 1;
	g.data.grid[0] = desc.sizeX;
	g.data.grid[1] = desc.sizeY;
	g.data.grid[2] = desc.sizeZ;
	g.data.density.assign(desc.density, desc.density + count);
	if (desc.temperature)
		g.data.temperature.assign(desc.temperature, desc.temperature + count);
	for (float& value : g.data.density)
	{
		value = std::max(value, 0.0f);
		g.maxDensity = std::max(g.maxDensity, value);
	}
	return addGeometry(std::move(g));
}

uint32_t Renderer::createSdf(const spkSdfDesc& desc)
{
	require(desc.nodes && desc.nodeCount > 0 && desc.nodeCount <= 1024, "a distance field needs 1 to 1024 nodes");
	requireFinite(desc.boundsMin, 6, "the bounds of a distance field are not finite");
	StoredGeometry g;
	g.data.kind = gpu::kGeometrySdf;
	g.data.primitiveCount = 1;
	g.data.grid[0] = desc.nodeCount;
	g.data.positions.assign(size_t(desc.nodeCount + 1) * gpu::kSdfNodeFloats, 0.0f);
	float diagonal = 0.0f;
	for (int k = 0; k < 3; ++k)
	{
		require(desc.boundsMax[k] > desc.boundsMin[k], "the bounds of a distance field are empty");
		g.data.positions[size_t(k)] = desc.boundsMin[k];
		g.data.positions[size_t(k) + 4] = desc.boundsMax[k];
		diagonal += (desc.boundsMax[k] - desc.boundsMin[k]) * (desc.boundsMax[k] - desc.boundsMin[k]);
	}
	g.data.positions[3] = 1e-4f * std::sqrt(diagonal);
	// Runs the program once without numbers.
	uint32_t depth = 0, domains = 0;
	std::vector<uint32_t> outer;
	std::vector<std::pair<uint32_t, std::string>> scripts;      // node and code
	for (uint32_t i = 0; i < desc.nodeCount; ++i)
	{
		const spkSdfNode& node = desc.nodes[i];
		require(node.op >= SPK_SDF_BOX && node.op <= SPK_SDF_RELIEF, "unknown operation in a distance field");
		requireFinite(node.a, 16, "a node of a distance field is not finite");
		if (node.op < SPK_SDF_UNION || node.op == SPK_SDF_SCRIPT)
			++depth;
		else if (node.op == SPK_SDF_DOMAIN)
		{
			++domains;
			outer.push_back(depth);
		}
		else if (node.op == SPK_SDF_DOMAIN_END)
		{
			require(domains > 0, "a domain ends that never began");
			--domains;
			outer.pop_back();
		}
		else
		{
			require(depth >= (node.op <= SPK_SDF_INK ? 2u : 1u) + (outer.empty() ? 0u : outer.back()), "an operation of a distance field has too few solids");
			depth -= node.op <= SPK_SDF_INK ? 1u : 0u;
		}
		require(depth <= gpu::kSdfStack && domains <= gpu::kSdfDomains, "a distance field is nested too deeply");
		require(node.materialSlot < 0xffffu, "a material slot is out of range");
		g.slotCount = std::max(g.slotCount, node.materialSlot + 1);
		float* target = g.data.positions.data() + size_t(i + 1) * gpu::kSdfNodeFloats;
		const float* m = node.transform;
		const float scale = std::sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]);
		const uint32_t head[3] = { uint32_t(node.op), node.materialSlot, node.mode };
		std::memcpy(target, head, sizeof(head));
		target[3] = scale;
		std::memcpy(target + 4, node.a, sizeof(node.a));
		gpu::float4 rows[3];
		invert(m, rows);
		std::memcpy(target + 8, rows, sizeof(rows));
		if (node.op == SPK_SDF_SCRIPT)
		{
			require(node.code, "the code of a shape is missing");
			const osl::Shader shader = osl::compile(node.code, "shape_");
			require(shader.entry == "shape_distance", "the code of a shape needs an output of type _sdf");
			scripts.push_back({ i, node.code });
			// The values of its parameters follow the program.
			const uint32_t row = uint32_t(g.data.positions.size() / 4);
			g.data.positions.resize(g.data.positions.size() + 32, 0.0f);
			uint32_t slot = 0;
			for (const osl::Parameter& p : shader.parameters)
			{
				if (p.output || p.type == osl::Type::String)
					continue;
				float* values = g.data.positions.data() + size_t(row + slot) * 4;
				if (std::isnan(node.inputs[slot][0]))
					std::copy(p.values.begin(), p.values.end(), values);
				else
				{
					requireFinite(node.inputs[slot], 4, "a parameter of a shape is not finite");
					std::copy_n(node.inputs[slot], 4, values);
				}
				++slot;
			}
			float* a = g.data.positions.data() + size_t(i + 1) * gpu::kSdfNodeFloats + 4;
			std::memcpy(a + 1, &row, sizeof(row));
			a[2] = node.a[0] > 0.0f ? std::min(node.a[0], 1.0f) : 0.8f;
		}
		if (node.op == SPK_SDF_RELIEF)
		{
			require(node.mode <= 3, "unknown projection of a relief");
			g.pictures.push_back(node.texture);
			std::memcpy(target + 6, &node.texture, sizeof(node.texture));
			target[7] = node.a[2] > 0.0f ? node.a[2] : 1.0f;
		}
	}
	require(depth == 1 && domains == 0, "a distance field has to end with one solid");
	std::lock_guard lock(mutex_);
	for (uint32_t texture : g.pictures)
		require(textures_.count(texture) != 0, "a relief uses an unknown texture");
	for (const auto& [node, code] : scripts)
	{
		const uint32_t script = scripts_.emplace(code, uint32_t(scripts_.size())).first->second;
		std::memcpy(g.data.positions.data() + size_t(node + 1) * gpu::kSdfNodeFloats + 4, &script, sizeof(script));
	}
	return addGeometry(std::move(g));
}

void Renderer::updatePositions(uint32_t id, const float* positions, const float* normals)
{
	require(positions, "positions are missing");
	std::lock_guard lock(mutex_);
	StoredGeometry& g = geometry(id);
	require(g.data.deformable, "the geometry was not created as deformable");
	requireFinite(positions, g.data.positions.size(), "updated positions are not finite");
	std::memcpy(g.data.positions.data(), positions, g.data.positions.size() * sizeof(float));
	if (normals && g.data.kind == gpu::kGeometryTriangles)
		g.data.normals.assign(normals, normals + g.data.indices.size() * 3);
	g.bounds = boundsOf(g.data);
	forEachBackend([&](RenderBackend& backend) { backend.updatePositions(id, g.data); });
	g.moving = false;
	tablesDirty_ = restart_ = true;
}

void Renderer::setGeometryMotion(uint32_t id, const float* positions, const float* normals, uint32_t keyCount)
{
	std::lock_guard lock(mutex_);
	StoredGeometry& g = geometry(id);
	require(g.data.kind == gpu::kGeometryTriangles || g.data.kind == gpu::kGeometryCurves, "only meshes and curves can deform");
	keyCount = std::max(keyCount, 1u);
	require(keyCount <= 64, "too many motion keys");
	if (keyCount == 1 && !g.moving)
		return;
	require(keyCount == 1 || positions, "motion positions are missing");
	const size_t count = g.data.positions.size() * (keyCount - 1);
	std::vector<float> keys, normalKeys;
	if (count)
	{
		requireFinite(positions, count, "motion positions are not finite");
		keys.assign(positions, positions + count);
		if (normals && !g.data.normals.empty())
			normalKeys.assign(normals, normals + g.data.normals.size() * (keyCount - 1));
	}
	forEachBackend([&](RenderBackend& backend) { backend.setGeometryMotion(id, g.data, keys, normalKeys, keyCount); });
	g.moving = keyCount > 1;
	tablesDirty_ = restart_ = true;
}

void Renderer::destroyGeometry(uint32_t id)
{
	std::lock_guard lock(mutex_);
	geometry(id);
	for (const spkInstance& instance : instances_)
		require(instance.geometry != id, "the geometry is still instanced");
	for (auto& backend : backends_)
		backend->removeGeometry(id);
	geometries_.erase(id);
}

uint32_t Renderer::createTexture(const spkTextureDesc& desc)
{
	require(desc.pixels && desc.width && desc.height && desc.width <= 32768 && desc.height <= 32768, "a texture needs pixels");
	require(desc.format >= SPK_TEXTURE_RGBA8_SRGB && desc.format <= SPK_TEXTURE_RGBA32F, "unknown texture format");
	require(desc.wrap >= SPK_WRAP_REPEAT && desc.wrap <= SPK_WRAP_BLACK, "unknown texture wrap mode");
	TextureData data;
	data.width = desc.width;
	data.height = desc.height;
	data.format = desc.format;
	data.wrap = desc.wrap;
	const auto* bytes = static_cast<const uint8_t*>(desc.pixels);
	data.pixels.assign(bytes, bytes + size_t(desc.width) * desc.height * (desc.format == SPK_TEXTURE_RGBA32F ? 16 : 4));
	if (!desc.noMipmaps)
		generateMipmaps(data);
	std::lock_guard lock(mutex_);
	return addTexture(std::move(data));
}

uint32_t Renderer::createIesTexture(const char* text, size_t length, float* peakCandela)
{
	const IesProfile profile = parseIes(text, length);
	if (peakCandela)
		*peakCandela = profile.peakCandela;
	TextureData data;
	data.width = profile.width;
	data.height = profile.height;
	data.format = SPK_TEXTURE_RGBA32F;
	data.wrap = SPK_WRAP_CLAMP;
	const auto* bytes = reinterpret_cast<const uint8_t*>(profile.texels.data());
	data.pixels.assign(bytes, bytes + profile.texels.size() * sizeof(float));
	std::lock_guard lock(mutex_);
	return addTexture(std::move(data));
}

uint32_t Renderer::addTexture(TextureData data)
{
	uint32_t id = 0;
	for (const auto& [used, present] : textures_)
	{
		if (used != id)
			break;
		++id;
	}
	forEachBackend([&](RenderBackend& backend) { backend.setTexture(id, data); });
	textures_[id] = true;
	return id;
}

void Renderer::destroyTexture(uint32_t id)
{
	std::lock_guard lock(mutex_);
	require(textures_.count(id) != 0, "unknown texture");
	for (StoredMaterial& stored : materials_)
	{
		const spkMaterial& m = stored.values;
		// An older graph that is only shown for the moment does not keep its textures.
		if (stored.active && stored.active != stored.graph)
			for (const spkNode& node : stored.active->nodes)
				if ((node.type == SPK_NODE_IMAGE || node.type == SPK_NODE_TRIPLANAR || node.type == SPK_NODE_OSL) && node.texture == id)
				{
					stored.active = nullptr;
					tablesDirty_ = restart_ = true;
					break;
				}
		bool used = m.baseColorTexture == id || m.roughnessTexture == id || m.normalTexture == id || m.opacityTexture == id
			|| m.emissionTexture == id || m.coatNormalTexture == id || m.diffuseRamp == id || m.specularRamp == id;
		if (stored.graph)
			for (const spkNode& node : stored.graph->nodes)
				used |= (node.type == SPK_NODE_IMAGE || node.type == SPK_NODE_TRIPLANAR || node.type == SPK_NODE_OSL) && node.texture == id;
		require(!used, "the texture is still used by a material");
	}
	for (const auto& [geometry, g] : geometries_)
		require(std::find(g.pictures.begin(), g.pictures.end(), id) == g.pictures.end(), "the texture is still used by a distance field");
	require(frame_.backplate != id, "the texture is still used by the background");
	for (const spkLight& light : lights_)
		require(light.iesTexture != id, "the texture is still used by a light");
	require(frame_.camera.apertureTexture != id || !hasCamera_, "the texture is still used by the camera");
	for (auto& backend : backends_)
		backend->removeTexture(id);
	textures_.erase(id);
}

void Renderer::setMaterials(const spkMaterial* materials, uint32_t count)
{
	require(materials || count == 0, "materials are missing");
	std::lock_guard lock(mutex_);
	std::vector<StoredMaterial> next;
	auto known = [&](uint32_t texture) { return texture == SPK_NONE || textures_.count(texture) != 0; };
	for (uint32_t i = 0; i < count; ++i)
	{
		const spkMaterial& m = materials[i];
		// The struct starts with floats up to the texture references.
		requireFinite(m.baseColor, offsetof(spkMaterial, baseColorTexture) / sizeof(float), "a material has a non-finite parameter");
		const float volume[] = { m.volumeDensity, m.volumeAnisotropy, m.volumeEmission };
		requireFinite(volume, 3, "a material has a non-finite parameter");
		for (uint32_t texture : { m.baseColorTexture, m.roughnessTexture, m.normalTexture, m.opacityTexture, m.emissionTexture, m.coatNormalTexture, m.diffuseRamp, m.specularRamp })
			require(known(texture), "a material uses an unknown texture");
		require(m.kind >= SPK_KIND_UNIVERSAL && m.kind <= SPK_KIND_PORTAL, "unknown kind of material");
		require(m.mixLayer >= SPK_LAYER_NONE && m.mixLayer <= SPK_LAYER_SHEEN, "unknown kind of layer");
		require(m.kind != SPK_KIND_CLIPPING || m.mixFirst == SPK_NONE || m.mixFirst < count, "a clipping material refers to an unknown material");
		StoredMaterial& stored = next.emplace_back();
		stored.values = m;
		stored.values.graph = nullptr;
		if (m.graph)
		{
			GraphData graph = copyGraph(*m.graph);
			for (const spkNode& node : graph.nodes)
				require((node.type != SPK_NODE_IMAGE && node.type != SPK_NODE_TRIPLANAR && node.type != SPK_NODE_OSL) || known(node.texture), "a node uses an unknown texture");
			stored.graph = std::make_shared<const GraphData>(std::move(graph));
		}
	}
	// Mixes may be nested, but not in themselves.
	std::function<void(uint32_t, uint32_t)> visit = [&](uint32_t i, uint32_t depth) {
		const spkMaterial& m = next[i].values;
		if (!isMix(m))
			return;
		require(m.mixFirst < count && m.mixSecond < count, "a mix refers to an unknown material");
		require(depth < gpu::kMaxMixDepth, "mixes are nested too deeply or contain themselves");
		visit(m.mixFirst, depth + 1);
		visit(m.mixSecond, depth + 1);
	};
	for (uint32_t i = 0; i < count; ++i)
		visit(i, 0);
	// While an edited graph is compiled its material goes on with the old one.
	if (next.size() == materials_.size())
		for (size_t i = 0; i < next.size(); ++i)
			next[i].active = materials_[i].active;
	materials_ = std::move(next);
	tablesDirty_ = restart_ = true;
}

void Renderer::setInteractive(bool interactive, double pieceSeconds)
{
	require(std::isfinite(pieceSeconds) && pieceSeconds >= 0.0, "the size of the pieces is out of range");
	std::lock_guard lock(mutex_);
	interactive_ = interactive;
	const double seconds = pieceSeconds > 0.0 ? std::clamp(pieceSeconds, 0.002, 1.0) : 0.06;
	forEachBackend([&](RenderBackend& backend) { backend.setWorkSize(seconds); });
}

// Runs without the lock: everything it needs is in the job.
void Renderer::runGraphJob(GraphJob& job)
{
	const auto start = std::chrono::steady_clock::now();
	auto raw = [](const auto& map) {
		std::map<uint32_t, const GraphData*> result;
		for (const auto& [index, graph] : map)
			result.emplace(index, graph.get());
		return result;
	};
	if (!job.graphs.empty())
	{
		std::vector<const GraphData*> graphs;
		for (const auto& [index, graph] : job.graphs)
			graphs.push_back(graph.get());
		const GraphProgram program = compiler_.compile(graphs);
		for (auto& backend : backends_)
			job.parts.push_back(backend->compileGraphs(program));
	}
	if (!job.hits.empty())
	{
		const GraphProgram program = compiler_.compileOpacity(raw(job.hits));
		for (auto& backend : backends_)
			job.opacity.push_back(backend->compileGraphs(program));
	}
	job.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

void Renderer::installGraphJob(GraphJob& job)
{
	std::vector<GraphTable> tables = graphTables_;
	tables.resize(backends_.size());
	for (size_t d = 0; d < backends_.size(); ++d)
	{
		uint32_t callable = 0;
		for (const auto& [index, graph] : job.graphs)
		{
			require(index == tables[d].programs.size(), "node programs are out of order");
			tables[d].programs.push_back({ job.parts[d], callable++ });
		}
		if (!job.opacity.empty())
			tables[d].opacity = job.opacity[d];
	}
	std::atomic<size_t> next{ 0 };
	for (auto& backend : backends_)
		backend->setGraphTable(tables[next++]);
	graphTables_ = std::move(tables);
	size_t k = 0;
	for (const auto& [index, graph] : job.graphs)
		programs_[job.keys[k++]] = index;
	if (!job.opacity.empty())
	{
		hitPrograms_.clear();
		for (const auto& [index, graph] : job.hits)
			hitPrograms_.insert(index);
	}
	++graphCompilations_;
	graphCompileSeconds_ = job.seconds;
	if (log_)
		log_(false, "node graphs compiled in " + std::to_string(job.seconds) + " s");
}

// Gives every material a program. Structures that are new are compiled first or, while editing,
// next to rendering; their materials keep the previous look until then.
void Renderer::updateGraphPrograms()
{
	// The compiler serves one job at a time.
	if (scripts_.size() != compiledScripts_ && !(graphJob_ && !graphJob_->finished))
	{
		std::map<uint32_t, std::string> all;
		for (const auto& [code, index] : scripts_)
			all.emplace(index, code);
		compiledScripts_ = scripts_.size();
		const GraphProgram program = compiler_.compileSolids(all);
		graphTables_.resize(backends_.size());
		for (size_t d = 0; d < backends_.size(); ++d)
		{
			graphTables_[d].solids = backends_[d]->compileGraphs(program);
			backends_[d]->setGraphTable(graphTables_[d]);
		}
	}
	if (graphJob_ && (graphJob_->finished || !interactive_))
	{
		if (graphJob_->thread.joinable())
			graphJob_->thread.join();
		const std::unique_ptr<GraphJob> job = std::move(graphJob_);
		if (job->error.empty())
			installGraphJob(*job);
		else
		{
			failedGraphs_.insert(job->keys.begin(), job->keys.end());
			for (const auto& [index, graph] : job->hits)
				failedGraphs_.insert(graphKey(*graph));
			if (log_)
				log_(true, job->error);
		}
	}

	std::vector<std::string> keys(materials_.size());
	std::map<std::string, const StoredMaterial*> needed;
	for (size_t i = 0; i < materials_.size(); ++i)
		if (materials_[i].graph)
		{
			keys[i] = graphKey(*materials_[i].graph);
			needed.emplace(keys[i], &materials_[i]);
		}
	// A long session leaves many structures behind that nothing uses. Start over at some point.
	if (!graphJob_ && programs_.size() > 2 * needed.size() + 24)
	{
		std::vector<GraphTable> tables(backends_.size());
		for (size_t d = 0; d < tables.size() && d < graphTables_.size(); ++d)
			tables[d].solids = graphTables_[d].solids;
		std::map<std::string, uint32_t> kept;
		for (const auto& [key, material] : needed)
			if (const auto known = programs_.find(key); known != programs_.end())
			{
				kept.emplace(key, uint32_t(kept.size()));
				for (size_t d = 0; d < tables.size(); ++d)
					tables[d].programs.push_back(graphTables_[d].programs[known->second]);
			}
		programs_ = std::move(kept);
		graphTables_ = std::move(tables);
		hitPrograms_.clear();
		for (size_t d = 0; d < backends_.size(); ++d)
			backends_[d]->setGraphTable(graphTables_[d]);
		for (StoredMaterial& m : materials_)
			m.active = nullptr;
	}

	auto prepareJob = [&] {
		auto job = std::make_unique<GraphJob>();
		std::map<std::string, uint32_t> all = programs_;
		for (const auto& [key, material] : needed)
			if (!all.count(key) && !failedGraphs_.count(key))
			{
				job->graphs.emplace(uint32_t(all.size()), material->graph);
				job->keys.push_back(key);
				all.emplace(key, uint32_t(all.size()));
			}
		bool complete = true;
		for (const auto& [key, material] : needed)
			if (material->graph->decidesHits() && all.count(key) && !failedGraphs_.count(key))
			{
				job->hits.emplace(all.at(key), material->graph);
				complete &= hitPrograms_.count(all.at(key)) != 0;
			}
		if (complete)
			job->hits.clear();
		return job;
	};
	if (!graphJob_)
	{
		std::unique_ptr<GraphJob> job = prepareJob();
		if (!job->graphs.empty() || !job->hits.empty())
		{
			if (!interactive_)
			{
				runGraphJob(*job);
				installGraphJob(*job);
			}
			else
			{
				graphJob_ = std::move(job);
				graphJob_->thread = std::jthread([this, job = graphJob_.get()] {
					lowerThreadPriority();
					try
					{
						runGraphJob(*job);
					}
					catch (const std::exception& error)
					{
						job->error = error.what();
					}
					job->finished = true;
				});
			}
		}
	}

	auto ready = [&](const GraphData& graph, const std::string& key) {
		const auto known = programs_.find(key);
		return known != programs_.end() && (!graph.decidesHits() || hitPrograms_.count(known->second)) ? known->second : SPK_NONE;
	};
	for (size_t i = 0; i < materials_.size(); ++i)
	{
		StoredMaterial& m = materials_[i];
		m.program = m.graph ? ready(*m.graph, keys[i]) : SPK_NONE;
		if (!m.graph)
			m.active = nullptr;
		else if (m.program != SPK_NONE)
			m.active = m.graph;
		else if (m.active)
		{
			m.program = ready(*m.active, graphKey(*m.active));
			if (m.program == SPK_NONE)
				m.active = nullptr;
		}
	}
}

void Renderer::setInstances(const spkInstance* instances, uint32_t count, const uint32_t* table, uint32_t tableCount)
{
	require((instances || count == 0) && (table || tableCount == 0), "instances are missing");
	require(count < (1u << 24), "at most 16777215 instances are supported");
	std::lock_guard lock(mutex_);
	for (uint32_t i = 0; i < count; ++i)
	{
		const StoredGeometry& g = geometry(instances[i].geometry);
		require(uint64_t(instances[i].materialOffset) + g.slotCount <= tableCount, "an instance has too few material table entries");
		requireFinite(instances[i].transform, 12, "an instance has a non-finite transform");
	}
	instances_.assign(instances, instances + count);
	motionTransforms_.clear();
	motionKeys_ = 1;
	materialTable_.assign(table, table + tableCount);
	tablesDirty_ = restart_ = true;
}

void Renderer::setInstanceMotion(const float* transforms, uint32_t keyCount)
{
	std::lock_guard lock(mutex_);
	keyCount = std::max(keyCount, 1u);
	require(keyCount <= 64, "too many motion keys");
	const size_t count = instances_.size() * 12 * (keyCount - 1);
	require(transforms || count == 0, "motion transforms are missing");
	requireFinite(transforms, count, "motion transforms are not finite");
	motionTransforms_.assign(transforms, transforms + count);
	motionKeys_ = count ? keyCount : 1;
	tablesDirty_ = restart_ = true;
}

void Renderer::setLights(const spkLight* lights, uint32_t count)
{
	require(lights || count == 0, "lights are missing");
	std::lock_guard lock(mutex_);
	for (uint32_t i = 0; i < count; ++i)
	{
		require(lights[i].type >= SPK_LIGHT_DISTANT && lights[i].type <= SPK_LIGHT_TOON_POINT, "unknown light type");
		requireFinite(lights[i].position, 15, "a light has a non-finite parameter");
		require(lights[i].iesTexture == SPK_NONE || textures_.count(lights[i].iesTexture) != 0, "a light uses an unknown profile");
	}
	lights_.assign(lights, lights + count);
	tablesDirty_ = restart_ = true;
}

void Renderer::setCamera(const spkCamera& c)
{
	const gpu::CameraRecord record = toRecord(c);
	std::lock_guard lock(mutex_);
	require(c.apertureTexture == SPK_NONE || textures_.count(c.apertureTexture) != 0, "the camera uses an unknown texture");
	frame_.camera = record;
	autoFocusFallback_ = c.autoFocus && record.lensRadius > 0.0f ? record.focusDistance : 0.0f;
	cameraKeys_.clear();
	hasCamera_ = restart_ = true;
}

void Renderer::setCameraMotion(const spkCamera* cameras, uint32_t keyCount)
{
	require(cameras || keyCount < 2, "camera keys are missing");
	std::lock_guard lock(mutex_);
	require(keyCount <= 64, "too many motion keys");
	std::vector<gpu::CameraRecord> keys;
	for (uint32_t i = 1; i < keyCount; ++i)
		keys.push_back(toRecord(cameras[i - 1]));
	cameraKeys_ = std::move(keys);
	restart_ = true;
}

// The sun of a daylight as a light of its own. The mutex is held.
void Renderer::setSun(const spkDaylight& daylight, const float (&irradiance)[3], float angularRadius)
{
	sun_.clear();
	if (irradiance[0] + irradiance[1] + irradiance[2] > 0.0f)
	{
		spkLight sun{};
		sun.type = SPK_LIGHT_DISTANT;
		for (int i = 0; i < 3; ++i)
		{
			sun.direction[i] = -daylight.sunDirection[i];
			sun.intensity[i] = irradiance[i];
		}
		sun.angularRadius = angularRadius;
		sun.iesTexture = SPK_NONE;
		sun.id = SPK_LIGHT_ID_SUN;
		sun_.push_back(sun);
	}
	tablesDirty_ = restart_ = true;
}

void Renderer::setDaylight(const spkDaylight& daylight)
{
	requireFinite(daylight.sunDirection, sizeof(spkDaylight) / sizeof(float), "the daylight has a non-finite parameter");
	const SkyModel sky = computeSky(daylight);
	std::lock_guard lock(mutex_);
	applyEnvironment({ sky.pixels.data(), sky.width, sky.height, { 1.0f, 1.0f, 1.0f } });
	setSun(daylight, sky.sunIrradiance, sky.sunAngularRadius);
}

void Renderer::setEnvironment(const spkEnvironment& e)
{
	if (!e.daylight && (e.offset == 0.0f || !e.pixels))
	{
		std::lock_guard lock(mutex_);
		applyEnvironment(e);
		if (!sun_.empty())
		{
			sun_.clear();
			tablesDirty_ = true;
		}
		return;
	}
	require(!e.pixels || (e.width && e.height), "the environment map has no size");
	const float placement[2] = { e.rotation, e.offset };
	requireFinite(placement, 2, "the placement of the environment is not finite");
	SkyModel sky;
	if (e.daylight)
	{
		requireFinite(e.daylight->sunDirection, sizeof(spkDaylight) / sizeof(float), "the daylight has a non-finite parameter");
		sky = computeSky(*e.daylight);
	}
	// The placement goes into the picture.
	spkEnvironment sum = e;
	sum.rotation = sum.offset = 0.0f;
	std::vector<float> pixels(e.pixels ? size_t(sum.width) * sum.height * 3 : 0);
	auto sample = [](const float* map, uint32_t width, uint32_t height, float u, float v, float* rgb) {
		const float x = (u - std::floor(u)) * float(width) - 0.5f, y = (v - std::floor(v)) * float(height) - 0.5f;
		const int x0 = int(std::floor(x)), y0 = int(std::floor(y)), w = int(width), h = int(height);
		for (int k = 0; k < 4; ++k)
		{
			const int xi = ((x0 + (k & 1)) % w + w) % w, yw = ((y0 + (k >> 1)) % h + h) % h;
			const float f = ((k & 1) ? x - float(x0) : 1.0f - x + float(x0)) * ((k >> 1) ? y - float(y0) : 1.0f - y + float(y0));
			for (int c = 0; c < 3; ++c)
				rgb[c] += f * map[(size_t(yw) * width + size_t(xi)) * 3 + size_t(c)];
		}
	};
	const float turn = e.rotation / 6.2831853f;
	for (uint32_t y = 0; e.pixels && y < sum.height; ++y)
		for (uint32_t x = 0; x < sum.width; ++x)
		{
			const float u = (float(x) + 0.5f) / float(sum.width), v = (float(y) + 0.5f) / float(sum.height);
			sample(e.pixels, e.width, e.height, u + turn, v + e.offset, &pixels[(size_t(y) * sum.width + x) * 3]);
		}
	sum.pixels = e.pixels ? pixels.data() : nullptr;
	std::lock_guard lock(mutex_);
	applyEnvironment(sum);
	if (e.daylight)
		setSun(*e.daylight, sky.sunIrradiance, sky.sunAngularRadius);
	else if (!sun_.empty())
	{
		sun_.clear();
		tablesDirty_ = true;
	}
}

void Renderer::setBackplate(const spkBackplate& b)
{
	requireFinite(b.color, 5, "the background is not finite");
	std::lock_guard lock(mutex_);
	require(b.texture == SPK_NONE || textures_.count(b.texture) != 0, "the background uses an unknown texture");
	frame_.backplate = b.texture;
	frame_.backplateColor = toFloat3(b.color);
	frame_.backplateRotation = b.rotation;
	frame_.backplateOffset = b.offset;
	tablesDirty_ = true;
	frame_.backplateUse = (b.inReflections ? 1u : 0u) | (b.inRefractions ? 2u : 0u);
	restart_ = true;
}

void Renderer::applyEnvironment(const spkEnvironment& e)
{
	require(!e.pixels || (e.width && e.height), "the environment map has no size");
	requireFinite(e.color, 3, "the environment colour is not finite");
	// A constant environment still gets a grid so that its density follows the solid angle.
	const uint32_t width = e.pixels ? e.width : 64;
	const uint32_t height = e.pixels ? e.height : 32;
	std::vector<gpu::EnvironmentTexel> texels(size_t(width) * height);
	std::vector<float> luma(texels.size());
	for (size_t i = 0; i < texels.size(); ++i)
	{
		float rgb[3];
		for (int c = 0; c < 3; ++c)
		{
			const float value = e.color[c] * (e.pixels ? e.pixels[i * 3 + size_t(c)] : 1.0f);
			rgb[c] = std::isfinite(value) ? std::max(value, 0.0f) : 0.0f;
		}
		texels[i].radiance = toFloat3(rgb);
		luma[i] = float(luminance(rgb));
	}
	// Radiance is filtered bilinearly while the density is constant per texel. Averaging over
	// neighbours keeps the density positive wherever the filtered radiance is.
	std::vector<double> weights(texels.size());
	double total = 0.0;
	for (uint32_t y = 0; y < height; ++y)
	{
		const double sine = std::sin((y + 0.5) / height * kPi);
		for (uint32_t x = 0; x < width; ++x)
		{
			double sum = 0.0;
			for (int dy = -1; dy <= 1; ++dy)
				for (int dx = -1; dx <= 1; ++dx)
				{
					const uint32_t sx = uint32_t(int64_t(x) + dx + width) % width;
					const uint32_t sy = uint32_t(std::clamp<int64_t>(int64_t(y) + dy, 0, int64_t(height) - 1));
					sum += luma[size_t(sy) * width + sx];
				}
			weights[size_t(y) * width + x] = sum * sine;
			total += sum * sine;
		}
	}
	if (total <= 0.0)
	{
		texels.clear();
		frame_.environmentWidth = frame_.environmentHeight = 0;
	}
	else
	{
		std::vector<float> probability;
		std::vector<uint32_t> alias;
		buildAliasTable(weights, total, probability, alias);
		for (size_t i = 0; i < texels.size(); ++i)
		{
			texels[i].pdf = float(weights[i] / total * double(texels.size()));
			texels[i].aliasProbability = probability[i];
			texels[i].aliasIndex = alias[i];
		}
		frame_.environmentWidth = width;
		frame_.environmentHeight = height;
	}
	if (aiLight_ > 0.0f)
		tablesDirty_ = true;    // the groups count the environment
	frame_.environmentRotation = e.rotation;
	forEachBackend([&](RenderBackend& backend) { backend.setEnvironment(texels); });
	restart_ = true;
}

void Renderer::setSettings(const spkRenderSettings& s)
{
	require(s.width > 0 && s.height > 0 && s.width <= 32768 && s.height <= 32768, "the image size is out of range");
	require(uint64_t(s.width) * s.height * sizeof(gpu::float4) < (2ull << 30), "the image is too large");
	std::lock_guard lock(mutex_);
	frame_.width = s.width;
	frame_.height = s.height;
	frame_.maxDepth = std::min(s.maxDepth, 1024u);
	frame_.rouletteDepth = s.rouletteDepth;
	frame_.seed = s.seed;
	frame_.sampleClamp = std::max(s.sampleClamp, 0.0f);
	frame_.cryptomatte = s.cryptomatte != 0;
	frame_.flags = s.clay == SPK_CLAY_WHITE ? gpu::kFrameClayWhite : s.clay == SPK_CLAY_COLORED ? gpu::kFrameClayColored : 0u;
	uint32_t layer = 0;
	for (uint32_t i = 0; i < gpu::kAovCount; ++i)
		frame_.aovLayer[i] = (s.aovMask & (1u << i)) ? layer++ : gpu::kInvalidIndex;
	require(uint64_t(s.width) * s.height * sizeof(gpu::float4) * layer < (2ull << 30), "too many render layers for this image size");
	require(s.kernel >= SPK_KERNEL_PATH_TRACING && s.kernel <= SPK_KERNEL_PMC, "unknown kernel");
	require(s.giMode >= SPK_GI_NONE && s.giMode <= SPK_GI_DIFFUSE, "unknown mode of indirect light");
	require(s.infoChannel >= 0 && s.infoChannel < SPK_INFO_COUNT, "unknown information channel");
	const float scalars[] = { s.aoDistance, s.infoScale, s.filterSize, s.causticBlur, s.noiseThreshold, s.expectedExposure, s.toonAmbient[0], s.toonAmbient[1], s.toonAmbient[2], s.photonRadius, s.exploration, s.aiLight };
	requireFinite(scalars, std::size(scalars), "a render setting is not finite");
	frame_.flags |= s.flags & (gpu::kFrameHideEnvironment | gpu::kFrameIrradiance | gpu::kFrameInfoBump | gpu::kFrameSeparateGlass);
	frame_.kernel = uint32_t(s.kernel);
	frame_.giMode = uint32_t(s.giMode);
	frame_.infoChannel = uint32_t(s.infoChannel);
	auto limit = [](uint32_t v) { return v ? v : SPK_NONE; };
	frame_.diffuseDepth = limit(s.diffuseDepth);
	frame_.specularDepth = limit(s.specularDepth);
	frame_.scatterDepth = limit(s.scatterDepth);
	const bool special = (s.flags & SPK_RENDER_IRRADIANCE) || s.kernel == SPK_KERNEL_DIRECT_LIGHTING
		|| frame_.diffuseDepth < frame_.maxDepth || frame_.specularDepth < frame_.maxDepth;
	if (special != specialSettings_ || (s.causticBlur > 0.0f) != (frame_.causticBlur > 0.0f))
		tablesDirty_ = true;    // needs another program
	specialSettings_ = special;
	frame_.aoDistance = s.aoDistance > 0.0f ? s.aoDistance : 3.0f;
	frame_.infoScale = s.infoScale > 0.0f ? s.infoScale : 1.0f;
	frame_.filterRadius = s.filterSize > 0.0f ? std::min(s.filterSize, 16.0f) : 1.0f;
	frame_.causticBlur = std::clamp(s.causticBlur, 0.0f, 1.0f);
	frame_.noiseThreshold = s.kernel == SPK_KERNEL_INFO || s.kernel == SPK_KERNEL_PMC ? 0.0f : std::max(s.noiseThreshold, 0.0f);
	frame_.minSamples = s.minSamples ? s.minSamples : 64;
	frame_.adaptiveGroup = std::clamp(s.adaptiveGroup, 1u, 4u);
	frame_.adaptiveExposure = s.expectedExposure > 0.0f ? s.expectedExposure : 1.0f;
	frame_.toonAmbient = positive(s.toonAmbient);
	photonRadius_ = std::max(s.photonRadius, 0.0f);
	const float learning = s.kernel == SPK_KERNEL_PHOTON_TRACING || s.kernel == SPK_KERNEL_INFO ? 0.0f : std::clamp(s.aiLight, 0.0f, 0.95f);
	if ((learning > 0.0f) != (aiLight_ > 0.0f) || (s.disabledLights != 0) != (frame_.disabledLights != 0))
		tablesDirty_ = true;
	aiLight_ = learning;
	frame_.disabledLights = s.disabledLights;
	frame_.deepSlots = s.kernel == SPK_KERNEL_PMC || s.kernel == SPK_KERNEL_INFO ? 0u : std::min(s.deepSamples, 64u);
	frame_.deepTolerance = s.deepTolerance > 0.0f ? s.deepTolerance : 0.01f;
	require(uint64_t(s.width) * s.height * sizeof(gpu::DeepSlot) * frame_.deepSlots < (4ull << 30), "too many deep samples for this image size");
	frame_.photonCount = std::clamp(s.photonCount ? s.photonCount : 262144u, 1024u, 1u << 22);
	frame_.photonDepth = s.photonDepth ? s.photonDepth : 8;
	frame_.exploration = s.exploration > 0.0f ? std::min(s.exploration, 1.0f) : 0.3f;
	const bool region = s.regionWidth > 0 && s.regionHeight > 0;
	require(!region || (uint64_t(s.regionX) + s.regionWidth <= s.width && uint64_t(s.regionY) + s.regionHeight <= s.height),
		"the render region lies outside the image");
	frame_.regionX = region ? s.regionX : 0;
	frame_.regionY = region ? s.regionY : 0;
	frame_.regionWidth = region ? s.regionWidth : s.width;
	frame_.regionHeight = region ? s.regionHeight : s.height;
	restart_ = true;
}

SceneTables Renderer::buildTables()
{
	SceneTables tables;
	auto linked = [](const StoredMaterial& m, spkPin pin) { return m.active && m.active->hasLink(pin); };
	std::function<bool(const StoredMaterial&)> cutOut = [&](const StoredMaterial& m) -> bool {
		if (isMix(m.values) && m.values.mixLayer != SPK_LAYER_NONE)
			return cutOut(materials_[m.values.mixSecond]);
		if (isMix(m.values))
			return cutOut(materials_[m.values.mixFirst]) || cutOut(materials_[m.values.mixSecond]);
		return m.values.opacity < 1.0f || m.values.opacityTexture != SPK_NONE || linked(m, SPK_PIN_OPACITY);
	};
	std::function<bool(const StoredMaterial&)> letsThrough = [&](const StoredMaterial& m) -> bool {
		if (isMix(m.values))
			return (m.values.mixLayer == SPK_LAYER_NONE && letsThrough(materials_[m.values.mixFirst])) || letsThrough(materials_[m.values.mixSecond]);
		return fakeShadows(m.values);
	};
	for (const StoredMaterial& m : materials_)
	{
		gpu::MaterialRecord record = toRecord(m.values);
		if (m.values.roundRadius > 0.0f && !isMix(m.values))
		{
			record.flags |= gpu::kMaterialRoundEdges;
			tables.graphParameters.push_back({ m.values.roundRadius, float(std::clamp(m.values.roundSamples ? m.values.roundSamples : 4u, 1u, 64u)), float(std::min(m.values.roundMode, 2u)), 0.0f });
			record.graphParameters = uint32_t(tables.graphParameters.size());
			tables.features |= gpu::kFeatureSpecial;
		}
		if (m.active)
		{
			record.graph = m.program;
			record.graphParameters = uint32_t(tables.graphParameters.size());
			appendGraphParameters(*m.active, tables.graphParameters);
			if (linked(m, SPK_PIN_OPACITY))
				record.flags |= gpu::kMaterialGraphOpacity;
		}
		// Next event estimation only knows constant emission of fully opaque surfaces.
		const bool invisible = (m.values.flags & SPK_MATERIAL_EMIT_TRANSPARENT) && m.values.opacity <= 0.0f
			&& m.values.opacityTexture == SPK_NONE && !linked(m, SPK_PIN_OPACITY);
		if (invisible)
			record.flags |= gpu::kMaterialInvisibleLight;
		if ((cutOut(m) && !invisible) || m.values.emissionTexture != SPK_NONE || linked(m, SPK_PIN_EMISSION))
			record.flags |= gpu::kMaterialNotSampled;
		tables.materials.push_back(record);
		const spkMaterial& v = m.values;
		const bool layered = v.coat > 0.0f || v.filmThickness > 0.0f || v.diffuseTransmission > 0.0f || v.sheen[0] + v.sheen[1] + v.sheen[2] > 0.0f
			|| linked(m, SPK_PIN_COAT) || linked(m, SPK_PIN_FILM_THICKNESS) || linked(m, SPK_PIN_DIFFUSE_TRANSMISSION) || linked(m, SPK_PIN_SHEEN);
		tables.features |= (m.active ? gpu::kFeatureGraphs : 0u) | (layered ? gpu::kFeatureLayers : 0u)
			| (record.flags & gpu::kMaterialScatter ? gpu::kFeatureMedia : 0u) | (record.flags & gpu::kMaterialSeenOnly ? gpu::kFeatureSpecial : 0u)
			| (v.kind == SPK_KIND_SHADOW_CATCHER || (record.flags & gpu::kMaterialFakeShadow) ? gpu::kFeatureStage : 0u)
			| ((v.kind != SPK_KIND_UNIVERSAL && v.kind != SPK_KIND_SHADOW_CATCHER) || record.mixLayer > gpu::kLayerOpaque || (v.coat > 0.0f && v.coatColor[0] * v.coatColor[1] * v.coatColor[2] < 1.0f)
				|| linked(m, SPK_PIN_COAT_COLOR) ? gpu::kFeatureSpecial : 0u);
	}
	// The light list knows a mix by the average emission of its inputs, if that is constant.
	std::function<void(uint32_t)> blendEmission = [&](uint32_t i) {
		gpu::MaterialRecord& mix = tables.materials[i];
		if (!(mix.flags & gpu::kMaterialMix))
			return;
		tables.features |= gpu::kFeatureGraphs;
		blendEmission(mix.mixFirst);
		blendEmission(mix.mixSecond);
		const gpu::MaterialRecord &a = tables.materials[mix.mixFirst], &b = tables.materials[mix.mixSecond];
		auto emits = [](const gpu::MaterialRecord& m) { return m.emission.x + m.emission.y + m.emission.z > 0.0f; };
		const uint32_t sides = gpu::kMaterialEmitFront;
		const bool sameSide = !emits(a) || !emits(b) || (a.flags & sides) == (b.flags & sides);
		mix.flags |= (emits(a) ? a.flags & sides : 0u) | (emits(b) ? b.flags & sides : 0u);
		mix.emission = { a.emission.x * mix.mixAmount + b.emission.x * (1.0f - mix.mixAmount), a.emission.y * mix.mixAmount + b.emission.y * (1.0f - mix.mixAmount),
			a.emission.z * mix.mixAmount + b.emission.z * (1.0f - mix.mixAmount) };
		if (!sameSide || mix.mixLayer > gpu::kLayerOpaque || linked(materials_[i], SPK_PIN_MIX_AMOUNT) || ((a.flags | b.flags) & (gpu::kMaterialNotSampled | gpu::kMaterialInvisibleLight)))
			mix.flags |= gpu::kMaterialNotSampled;
	};
	for (uint32_t i = 0; i < materials_.size(); ++i)
		blendEmission(i);
	visibleTriangles_ = 0;
	tables.materialTable = materialTable_;
	for (uint32_t index : materialTable_)
		require(index < materials_.size(), "the material table refers to an unknown material");

	frame_.flags &= ~gpu::kFrameClipping;
	if (frame_.backplate != gpu::kInvalidIndex && frame_.backplateUse != 0)
		tables.features |= gpu::kFeatureSpecial;    // counts diffuse events
	bool lightLinks = frame_.disabledLights != 0;
	for (const spkInstance& instance : instances_)
		lightLinks |= instance.lightExclude != 0;
	if (specialSettings_ || aiLight_ > 0.0f || lightLinks)
		tables.features |= gpu::kFeatureSpecial;
	if (frame_.causticBlur > 0.0f)
		tables.features |= gpu::kFeatureStage;
	std::vector<gpu::LightTriangle> portals;
	std::vector<double> portalAreas;
	double portalArea = 0.0;
	// Photons are aimed at a sphere around the smooth glass and metal of the scene.
	std::function<bool(const StoredMaterial&)> casts = [&](const StoredMaterial& m) -> bool {
		const spkMaterial& v = m.values;
		if (isMix(v))
			return casts(materials_[v.mixFirst]) || casts(materials_[v.mixSecond]);
		return v.kind == SPK_KIND_UNIVERSAL && !(v.flags & SPK_MATERIAL_SCATTER)
			&& (std::max(v.metallic, v.transmission) > 0.5f || linked(m, SPK_PIN_METALLIC) || linked(m, SPK_PIN_TRANSMISSION))
			&& (v.roughness < 0.5f || v.roughnessTexture != SPK_NONE || linked(m, SPK_PIN_ROUGHNESS));
	};
	Bounds casterBounds, sceneBounds;
	struct Emitter { uint32_t instance, first, count; };
	std::vector<Emitter> emitters;          // instances in the light list
	std::vector<double> weights;
	double total = 0.0;
	tables.instances.reserve(instances_.size());
	for (const spkInstance& instance : instances_)
	{
		const StoredGeometry& g = geometry(instance.geometry);
		InstanceData target{};
		std::memcpy(target.transform, instance.transform, sizeof(target.transform));
		target.record.geometry = instance.geometry;
		target.record.materialOffset = instance.materialOffset;
		target.record.objectId = instance.objectId;
		target.record.volume = gpu::kInvalidIndex;
		target.record.color = toFloat3(instance.color);
		target.record.weight = instance.weight;
		target.record.index = instance.index;
		target.record.lightExclude = instance.lightExclude;
		target.record.lightGroup = gpu::kInvalidIndex;
		target.record.flags = std::min(instance.lightId, 29u) << gpu::kInstanceLightIdShift;
		const bool moving = motionKeys_ > 1 || g.moving;
		// The light list holds triangles only.
		if (moving || g.data.kind != gpu::kGeometryTriangles)
			target.record.flags |= gpu::kInstanceNotSampled;
		target.geometryKind = g.data.kind;

		if (g.data.kind == gpu::kGeometryVolume)
		{
			const spkMaterial& m = materials_[materialTable_[instance.materialOffset]].values;
			gpu::VolumeRecord volume{};
			gpu::float4 rows[3];
			invert(instance.transform, rows);
			volume.worldToGrid0 = rows[0];
			volume.worldToGrid1 = rows[1];
			volume.worldToGrid2 = rows[2];
			volume.albedo = toFloat3(m.baseColor);
			volume.densityScale = std::max(m.volumeDensity, 0.0f);
			volume.majorant = volume.densityScale * g.maxDensity;
			volume.anisotropy = std::clamp(m.volumeAnisotropy, -0.99f, 0.99f);
			volume.geometry = instance.geometry;
			volume.emissionScale = std::max(m.volumeEmission, 0.0f);
			target.record.volume = uint32_t(tables.volumes.size());
			target.mask = volume.majorant > 0.0f && instance.visibility ? gpu::kMaskVolume : 0u;
			tables.volumes.push_back(volume);
			tables.instances.push_back(target);
			continue;
		}

		if (g.data.kind == gpu::kGeometryTriangles)
			visibleTriangles_ += g.data.primitiveCount;
		target.mask = (instance.visibility & SPK_VISIBLE_CAMERA ? gpu::kMaskCamera : 0u)
			| (instance.visibility & SPK_VISIBLE_INDIRECT ? gpu::kMaskSurface : 0u)
			| (instance.visibility & SPK_VISIBLE_SHADOW ? gpu::kMaskShadow : 0u);
		bool emissive = false, portal = false, catcher = true, caster = false;
		for (uint32_t slot = 0; slot < g.slotCount; ++slot)
		{
			const StoredMaterial& m = materials_[materialTable_[instance.materialOffset + slot]];
			target.cutOut |= cutOut(m) || letsThrough(m);
			portal |= m.values.kind == SPK_KIND_PORTAL;
			caster |= casts(m);
			catcher &= m.values.kind == SPK_KIND_SHADOW_CATCHER;
			if (m.values.kind == SPK_KIND_CLIPPING)
				frame_.flags |= gpu::kFrameClipping;
			emissive |= luminance(&tables.materials[materialTable_[instance.materialOffset + slot]].emission.x) > 0.0;
		}
		const Bounds world = g.bounds.transformed(instance.transform);
		sceneBounds.add(world);
		if (caster)
			casterBounds.add(world);
		if (catcher)
			target.mask &= gpu::kMaskCamera;
		if (portal)
			target.mask = 0;
		tables.instances.push_back(target);
		const size_t firstLight = tables.lights.size();

		// Emitters that scattered rays cannot hit would lose the energy that multiple
		// importance sampling assigns to those hits, so they do not take part at all.
		const bool sampled = emissive && !moving && (instance.visibility & SPK_VISIBLE_INDIRECT);
		if (!portal && !sampled)
			continue;
		if ( g.data.kind != gpu::kGeometryTriangles)
			continue;
		const float* t = instance.transform;
		const double determinant = double(t[0]) * (double(t[5]) * t[10] - double(t[6]) * t[9])
			- double(t[1]) * (double(t[4]) * t[10] - double(t[6]) * t[8])
			+ double(t[2]) * (double(t[4]) * t[9] - double(t[5]) * t[8]);
		auto vertex = [&](uint32_t corner) {
			const float* p = g.data.positions.data() + size_t(g.data.indices[corner]) * 3;
			return gpu::float3{ t[0] * p[0] + t[1] * p[1] + t[2] * p[2] + t[3],
				t[4] * p[0] + t[5] * p[1] + t[6] * p[2] + t[7], t[8] * p[0] + t[9] * p[1] + t[10] * p[2] + t[11] };
		};
		for (uint32_t triangle = 0; triangle < g.data.primitiveCount; ++triangle)
		{
			const uint32_t slot = g.data.materialSlots.empty() ? 0 : g.data.materialSlots[triangle];
			const uint32_t materialIndex = materialTable_[instance.materialOffset + slot];
			const double power = luminance(&tables.materials[materialIndex].emission.x);
			const bool opening = materials_[materialIndex].values.kind == SPK_KIND_PORTAL;
			if (!opening && (!sampled || power <= 0.0 || (tables.materials[materialIndex].flags & gpu::kMaterialNotSampled)))
				continue;
			const gpu::float3 a = vertex(triangle * 3);
			gpu::float3 b = vertex(triangle * 3 + 1), c = vertex(triangle * 3 + 2);
			if (determinant < 0.0)
				std::swap(b, c);        // mirroring reverses the winding but not the front side
			gpu::LightTriangle light{};
			light.v0 = a;
			light.e1 = { b.x - a.x, b.y - a.y, b.z - a.z };
			light.e2 = { c.x - a.x, c.y - a.y, c.z - a.z };
			light.material = materialIndex | std::min(instance.lightId, 29u) << 24;
			const double nx = double(light.e1.y) * light.e2.z - double(light.e1.z) * light.e2.y;
			const double ny = double(light.e1.z) * light.e2.x - double(light.e1.x) * light.e2.z;
			const double nz = double(light.e1.x) * light.e2.y - double(light.e1.y) * light.e2.x;
			const double area = 0.5 * std::sqrt(nx * nx + ny * ny + nz * nz);
			if (area <= 0.0)
				continue;
			if (opening)
			{
				portals.push_back(light);
				portalAreas.push_back(area);
				portalArea += area;
				continue;
			}
			weights.push_back(area * power);
			total += area * power;
			tables.lights.push_back(light);
		}
		if (tables.lights.size() > firstLight)
			emitters.push_back({ uint32_t(tables.instances.size() - 1), uint32_t(firstLight), uint32_t(tables.lights.size() - firstLight) });
	}

	if (!tables.lights.empty())
	{
		std::vector<float> probability;
		std::vector<uint32_t> alias;
		buildAliasTable(weights, total, probability, alias);
		for (size_t i = 0; i < tables.lights.size(); ++i)
		{
			tables.lights[i].aliasProbability = probability[i];
			tables.lights[i].aliasIndex = alias[i];
		}
	}

	frame_.casterRadius = frame_.sceneReach = 0.0f;
	if (casterBounds.valid())
	{
		float center[3], radius = 0.0f, reach = 0.0f;
		for (int k = 0; k < 3; ++k)
		{
			center[k] = 0.5f * (casterBounds.lo[k] + casterBounds.hi[k]);
			radius += (casterBounds.hi[k] - center[k]) * (casterBounds.hi[k] - center[k]);
			const float extent = std::max(sceneBounds.hi[k] - center[k], center[k] - sceneBounds.lo[k]);
			reach += extent * extent;
		}
		frame_.casterCenter = toFloat3(center);
		frame_.casterRadius = std::sqrt(radius);
		frame_.sceneReach = std::sqrt(reach);
	}
	frame_.lightCount = uint32_t(tables.lights.size());
	frame_.portalCount = uint32_t(portals.size());
	frame_.portalAreaInverse = portalArea > 0.0 ? float(1.0 / portalArea) : 0.0f;
	if (!portals.empty())
	{
		std::vector<float> probability;
		std::vector<uint32_t> alias;
		buildAliasTable(portalAreas, portalArea, probability, alias);
		for (size_t i = 0; i < portals.size(); ++i)
		{
			portals[i].aliasProbability = probability[i];
			portals[i].aliasIndex = alias[i];
		}
		tables.lights.insert(tables.lights.end(), portals.begin(), portals.end());
	}

	if (!tables.volumes.empty())
		tables.features |= gpu::kFeatureVolumes;

	// Punctual lights, distant ones first so that escaping rays can test just those.
	std::vector<spkLight> lights = sun_;
	lights.insert(lights.end(), lights_.begin(), lights_.end());
	std::stable_partition(lights.begin(), lights.end(), [](const spkLight& l) { return l.type == SPK_LIGHT_DISTANT; });
	const auto toon = std::stable_partition(lights.begin(), lights.end(), [](const spkLight& l) { return l.type < SPK_LIGHT_TOON_DISTANT; });
	const std::vector<spkLight> toonLights(toon, lights.end());
	lights.erase(toon, lights.end());
	frame_.distantCount = 0;
	std::vector<double> powers;
	double totalPower = 0.0;
	for (const spkLight& l : lights)
	{
		const double power = luminance(l.intensity);
		if (power <= 0.0)
			continue;
		gpu::PunctualLight record{};
		auto unit = [](const float* v, gpu::float3 fallback) {
			const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
			return length > 0.0f ? gpu::float3{ v[0] / length, v[1] / length, v[2] / length } : fallback;
		};
		record.type = uint32_t(l.type);
		record.position = toFloat3(l.position);
		record.direction = unit(l.direction, { 0.0f, -1.0f, 0.0f });
		record.tangent = unit(l.tangent, { 1.0f, 0.0f, 0.0f });
		record.intensity = positive(l.intensity);
		record.iesTexture = l.iesTexture;
		if (l.type == SPK_LIGHT_DISTANT)
		{
			// Too small a disc would lose all precision in 1 - cos.
			const double cosine = std::cos(std::clamp<double>(l.angularRadius, 0.0007, 1.5));
			record.cosInner = float(cosine);
			// Irradiance on a facing surface: radiance * pi sin^2.
			const float scale = float(1.0 / (kPi * (1.0 - double(record.cosInner) * record.cosInner)));
			record.intensity = { record.intensity.x * scale, record.intensity.y * scale, record.intensity.z * scale };
			++frame_.distantCount;
		}
		else
		{
			record.cosInner = std::cos(std::clamp(l.coneInner, 0.0f, 3.14159f));
			record.cosOuter = std::cos(std::clamp(std::max(l.coneOuter, l.coneInner), 0.0f, 3.14159f));
		}
		record.idAndGroup = l.id < 32 ? l.id : 29;
		tables.punctual.push_back(record);
		// Irradiance and intensity have different units; compare them as if one metre away.
		powers.push_back(power);
		totalPower += power;
	}
	if (!tables.punctual.empty())
	{
		// Half uniform, half by power: no light may become too unlikely where it dominates.
		for (double& p : powers)
			p = 0.5 * p / totalPower + 0.5 / double(powers.size());
		std::vector<float> probability;
		std::vector<uint32_t> alias;
		buildAliasTable(powers, 1.0, probability, alias);
		for (size_t i = 0; i < tables.punctual.size(); ++i)
		{
			tables.punctual[i].selection = float(powers[i]);
			tables.punctual[i].aliasProbability = probability[i];
			tables.punctual[i].aliasIndex = alias[i];
		}
	}
	frame_.punctualCount = uint32_t(tables.punctual.size());
	buildLightGroups(tables, weights, total, powers, emitters.size(), [&](size_t i) { return std::array{ emitters[i].instance, emitters[i].first, emitters[i].count }; });
	frame_.lightCellSize = sceneBounds.valid() ? std::max({ sceneBounds.hi[0] - sceneBounds.lo[0], sceneBounds.hi[1] - sceneBounds.lo[1], sceneBounds.hi[2] - sceneBounds.lo[2], 1e-6f }) / 24.0f : 1.0f;
	frame_.toonCount = uint32_t(toonLights.size());
	for (const spkLight& l : toonLights)
	{
		gpu::PunctualLight record{};
		const float length = std::sqrt(l.direction[0] * l.direction[0] + l.direction[1] * l.direction[1] + l.direction[2] * l.direction[2]);
		record.type = uint32_t(l.type);
		record.position = toFloat3(l.position);
		record.direction = length > 0.0f ? gpu::float3{ l.direction[0] / length, l.direction[1] / length, l.direction[2] / length } : gpu::float3{ 0.0f, -1.0f, 0.0f };
		record.intensity = positive(l.intensity);
		record.iesTexture = gpu::kInvalidIndex;
		tables.punctual.push_back(record);
	}
	tables.motionTransforms = motionTransforms_;
	tables.motionKeys = motionKeys_;
	frame_.lightPowerInverse = total > 0.0 ? float(1.0 / total) : 0.0f;
	frame_.volumeCount = uint32_t(tables.volumes.size());
	return tables;
}

// AI light chooses between groups: one per emitting object and light, or several of them when there are
// many, and the environment last.
void Renderer::buildLightGroups(SceneTables& tables, const std::vector<double>& trianglePowers, double totalPower, const std::vector<double>& punctual, size_t emitterCount,
	const std::function<std::array<uint32_t, 3>(size_t)>& emitter)
{
	const uint32_t triangles = frame_.lightCount, kinds = uint32_t(triangles > 0) + uint32_t(frame_.environmentWidth > 0) + uint32_t(!punctual.empty());
	tables.lightGroups.clear();
	const size_t sources = emitterCount + punctual.size() + (frame_.environmentWidth > 0);
	frame_.aiStrength = sources > 1 ? aiLight_ : 0.0f;
	frame_.lightGroupCount = 0;
	if (frame_.aiStrength <= 0.0f)
		return;
	const double share = 1.0 / kinds;
	// Without an environment the last group is some other light, which is never asked for by a miss.
	const size_t available = gpu::kLightGroups - (frame_.environmentWidth > 0);
	const size_t forPunctual = punctual.empty() ? 0 : std::clamp(available * punctual.size() / std::max<size_t>(punctual.size() + emitterCount, 1), size_t(1), std::min(punctual.size(), available - (emitterCount > 0)));
	const size_t forTriangles = std::min(emitterCount, available - forPunctual);
	std::vector<float> probability;
	std::vector<uint32_t> alias;
	auto close = [&](uint32_t kind, uint32_t first, uint32_t count, const std::vector<double>& powers, double total, auto& list) {
		std::vector<double> part(powers.begin() + first, powers.begin() + first + count);
		double sum = 0.0;
		for (const double p : part)
			sum += p;
		buildAliasTable(part, sum, probability, alias);
		for (uint32_t i = 0; i < count; ++i)
		{
			list[first + i].aliasProbability = probability[i];
			list[first + i].aliasIndex = first + alias[i];
		}
		tables.lightGroups.push_back({ first, count, float(share * sum / total), kind });
	};
	for (size_t g = 0; g < forTriangles; ++g)
	{
		const size_t begin = emitterCount * g / forTriangles, end = emitterCount * (g + 1) / forTriangles;
		const uint32_t first = emitter(begin)[1], last = emitter(end - 1)[1] + emitter(end - 1)[2];
		for (size_t i = begin; i < end; ++i)
			tables.instances[emitter(i)[0]].record.lightGroup = uint32_t(tables.lightGroups.size());
		close(gpu::kGroupTriangles, first, last - first, trianglePowers, totalPower, tables.lights);
	}
	for (size_t g = 0; g < forPunctual; ++g)
	{
		const uint32_t first = uint32_t(punctual.size() * g / forPunctual), last = uint32_t(punctual.size() * (g + 1) / forPunctual);
		for (uint32_t i = first; i < last; ++i)
			tables.punctual[i].idAndGroup |= uint32_t(tables.lightGroups.size()) << 8;
		close(gpu::kGroupPunctual, first, last - first, punctual, 1.0, tables.punctual);
	}
	if (frame_.environmentWidth > 0)
		tables.lightGroups.push_back({ 0, 0, float(share), gpu::kGroupEnvironment });
	frame_.lightGroupCount = uint32_t(tables.lightGroups.size());
}

void Renderer::prepare()
{
	require(hasCamera_, "no camera was set");
	if (tablesDirty_)
	{
		updateGraphPrograms();
		const SceneTables tables = buildTables();
		if (log_ && tables.features != features_)
		{
			std::string parts;
			for (const auto& [bit, name] : { std::pair{ gpu::kFeatureVolumes, " volumes" }, std::pair{ gpu::kFeatureMedia, " media" }, std::pair{ gpu::kFeatureGraphs, " graphs" },
					std::pair{ gpu::kFeatureLayers, " layers" }, std::pair{ gpu::kFeatureSpecial, " special" }, std::pair{ gpu::kFeatureStage, " stage" } })
				if (tables.features & bit)
					parts += name;
			log_(false, "path tracer with" + (parts.empty() ? std::string(" nothing extra") : parts));
		}
		features_ = tables.features;
		forEachBackend([&](RenderBackend& backend) { backend.setTables(tables); });
		tablesDirty_ = false;
	}
	frame_.camera.tanHalfFovY = frame_.camera.tanHalfFovX * float(frame_.height) / float(frame_.width);
	for (gpu::CameraRecord& key : cameraKeys_)
		key.tanHalfFovY = key.tanHalfFovX * float(frame_.height) / float(frame_.width);
	const float kinds = float((frame_.lightCount > 0) + (frame_.environmentWidth > 0) + (frame_.punctualCount > 0));
	frame_.selectTriangles = frame_.lightCount > 0 ? 1.0f / kinds : 0.0f;
	frame_.selectPunctual = frame_.punctualCount > 0 ? 1.0f / kinds : 0.0f;
	frame_.selectEnvironment = frame_.environmentWidth > 0 ? 1.0f / kinds : 0.0f;
	frame_.photonRadius = photonRadius_ > 0.0f ? photonRadius_ : std::max(0.01f * frame_.casterRadius, 1e-6f);
	if (autoFocusFallback_ > 0.0f)
	{
		// The centre ray needs the current acceleration structure, including object motion and displacement.
		auto& c = frame_.camera;
		backends_[0]->beginAccumulation(frame_, cameraKeys_);
		const auto hit = backends_[0]->pick(frame_.width / 2, frame_.height / 2);
		const float depth = hit.distance >= 0.0f ? focusDepth(c, hit) : 0.0f;
		c.focusDistance = depth > 0.0f ? depth : autoFocusFallback_;
		for (auto& key : cameraKeys_)
			key.focusDistance = c.focusDistance;
	}
	forEachBackend([&](RenderBackend& backend) { backend.beginAccumulation(frame_, cameraKeys_); });
	samples_ = 0;
	filmSamples_ = 0;
	remote_ = {};
	film_ = {};
	restart_ = false;
	partial_ = false;
}

bool Renderer::render(uint32_t samples)
{
	std::lock_guard lock(mutex_);
	cancel_ = false;
	if (graphJob_ && graphJob_->finished)
		tablesDirty_ = restart_ = true;
	if (restart_)
		prepare();

	// Devices draw sample indices from one counter: faster ones simply take more. The random
	// streams depend on the index only, so the image is the same for any set of devices.
	const auto start = std::chrono::steady_clock::now();
	const uint32_t end = samples_ + samples;
	std::atomic<uint32_t> next{ samples_ };
	std::atomic<bool> incomplete{ false };
	try
	{
		forEachBackend([&](RenderBackend& backend) {
			while (!incomplete)
			{
				const uint32_t index = next++;
				if (index >= end)
					return;
				if (!backend.renderSample(index, cancel_))
					incomplete = true;
			}
		});
	}
	catch (...)
	{
		restart_ = true;
		throw;
	}
	if (incomplete)
	{
		// One device continues the sample later; several do not know which ones are missing.
		if (backends_.size() == 1)
		{
			samples_ = next - 1;
			partial_ = true;
		}
		else
			restart_ = true;
		return false;
	}
	partial_ = false;
	samples_ = end;
	const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	throughput_ = elapsed > 0.0 ? double(frame_.width) * frame_.height * samples / elapsed * 1e-6 : 0.0;
	return true;
}

// Sums the films of all devices unless that was already done for the current samples.
void Renderer::collectFilm()
{
	require(samples_ > 0 && !restart_, "nothing has been rendered since the last scene change");
	require(!partial_, "a cancelled sample has to be finished first");
	if (filmSamples_ == samples_)
		return;
	const size_t pixels = size_t(frame_.width) * frame_.height;
	size_t layers = 0;
	for (uint32_t layer : frame_.aovLayer)
		layers += layer != gpu::kInvalidIndex;
	film_.color.assign(pixels, {});
	film_.albedo.assign(pixels, {});
	film_.normalDepth.assign(pixels, {});
	film_.aovs.assign(pixels * layers, {});
	// Every device found depths of its own, so each keeps its slots.
	film_.deep.clear();
	for (auto& crypto : film_.crypto)
		crypto.assign(frame_.cryptomatte ? pixels * gpu::kCryptoSlots : 0, {});
	for (auto& backend : backends_)
		backend->accumulateInto(film_);
	filmSamples_ = samples_;
	if (remote_.samples)
	{
		const auto add = [](std::vector<gpu::float4>& sum, const std::vector<gpu::float4>& more) {
			for (size_t i = 0; i < sum.size(); ++i)
			{
				sum[i].x += more[i].x;
				sum[i].y += more[i].y;
				sum[i].z += more[i].z;
				sum[i].w += more[i].w;
			}
		};
		add(film_.color, remote_.data.color);
		add(film_.albedo, remote_.data.albedo);
		add(film_.normalDepth, remote_.data.normalDepth);
		add(film_.aovs, remote_.data.aovs);
	}
}

bool Renderer::readFilm(Film& film)
{
	std::lock_guard lock(mutex_);
	if (!samples_ || restart_ || partial_)
		return false;
	// Without what came from elsewhere, which would count twice.
	const Film remote = std::exchange(remote_, {});
	filmSamples_ = 0;
	collectFilm();
	film.width = frame_.width;
	film.height = frame_.height;
	film.samples = samples_;
	film.layers = uint32_t(film_.aovs.size() / (size_t(frame_.width) * frame_.height));
	film.data.color = film_.color;
	film.data.albedo = film_.albedo;
	film.data.normalDepth = film_.normalDepth;
	film.data.aovs = film_.aovs;
	if (remote.samples)
	{
		remote_ = remote;
		filmSamples_ = 0;
	}
	return true;
}

void Renderer::setRemoteFilm(Film film)
{
	std::lock_guard lock(mutex_);
	const size_t pixels = size_t(frame_.width) * frame_.height;
	size_t layers = 0;
	for (uint32_t layer : frame_.aovLayer)
		layers += layer != gpu::kInvalidIndex;
	if (restart_ || film.width != frame_.width || film.height != frame_.height || film.data.color.size() != pixels || film.data.albedo.size() != pixels
		|| film.data.normalDepth.size() != pixels || film.data.aovs.size() != pixels * layers)
		return;
	remote_ = std::move(film);
	filmSamples_ = 0;
}

void Renderer::checkPositions(uint32_t id, size_t positions, size_t normals, size_t keys)
{
	std::lock_guard lock(mutex_);
	const GeometryData& data = geometry(id).data;
	const size_t corners = data.kind == gpu::kGeometryTriangles ? size_t(data.primitiveCount) * 9 : 0;
	require(keys > 0 && positions == data.positions.size() * keys && (normals == 0 || normals == corners * keys), "the points of a shape do not fit it");
}

void Renderer::checkInstanceMotion(size_t count, uint32_t keyCount)
{
	std::lock_guard lock(mutex_);
	require(keyCount >= 2 && keyCount <= 64 && count == instances_.size() * 12 * (keyCount - 1), "the motion does not fit the instances");
}

namespace
{

void xyzToRgb(const gpu::float4& v, float scale, float* c)
{
	const float x = v.x * scale, y = v.y * scale, z = v.z * scale;
	c[0] = 3.2409699f * x - 1.5373832f * y - 0.4986108f * z;
	c[1] = -0.9692436f * x + 1.8759675f * y + 0.0415551f * z;
	c[2] = 0.0556301f * x - 0.2039770f * y + 1.0569715f * z;
}

} // namespace

void Renderer::readImage(spkImage image, float* rgba, size_t floatCount)
{
	std::lock_guard lock(mutex_);
	const size_t pixels = size_t(frame_.width) * frame_.height;
	require(rgba && floatCount >= pixels * 4, "the image buffer is too small");
	collectFilm();

	const float scale = 1.0f / float(total());
	const gpu::float4* source = film_.color.data();
	bool light = true;
	if (image == SPK_IMAGE_ALBEDO || image == SPK_IMAGE_NORMAL_DEPTH)
	{
		source = image == SPK_IMAGE_ALBEDO ? film_.albedo.data() : film_.normalDepth.data();
		light = false;
	}
	else if (image >= SPK_IMAGE_AOV)
	{
		const uint32_t aov = uint32_t(image) - uint32_t(SPK_IMAGE_AOV);
		require(aov < gpu::kAovCount && frame_.aovLayer[aov] != gpu::kInvalidIndex, "this render layer is not enabled");
		source = film_.aovs.data() + size_t(frame_.aovLayer[aov]) * pixels;
		light = aov < gpu::kAovLightCount;
	}
	else
		require(image == SPK_IMAGE_BEAUTY || image == SPK_IMAGE_BEAUTY_ACESCG, "unknown image");

	// The ACEScg matrix includes the Bradford adaptation from D65 to the ACES white.
	static constexpr float kAcesCg[9] = { 0.6130974f, 0.3395231f, 0.0473795f, 0.0701937f, 0.9163539f, 0.0134524f,
		0.0206156f, 0.1095698f, 0.8698146f };
	for (size_t i = 0; i < pixels; ++i)
	{
		float* c = rgba + i * 4;
		if (!light)
		{
			c[0] = source[i].x * scale;
			c[1] = source[i].y * scale;
			c[2] = source[i].z * scale;
			c[3] = source[i].w * scale;
			// Emitters store their emission here for the denoiser.
			if (image == SPK_IMAGE_ALBEDO)
			{
				for (int k = 0; k < 3; ++k)
					c[k] = std::min(c[k], 1.0f);
				c[3] = 1.0f;
			}
			continue;
		}
		xyzToRgb(source[i], scale, c);
		c[3] = film_.color[i].w * scale;
		if (image == SPK_IMAGE_BEAUTY_ACESCG)
		{
			const float r = c[0], g = c[1], b = c[2];
			for (int k = 0; k < 3; ++k)
				c[k] = kAcesCg[k * 3] * r + kAcesCg[k * 3 + 1] * g + kAcesCg[k * 3 + 2] * b;
		}
	}
}

std::pair<uint32_t, uint32_t> Renderer::readDeep(std::vector<uint32_t>& counts, std::vector<spkDeepSample>& samples)
{
	std::lock_guard lock(mutex_);
	require(frame_.deepSlots > 0, "the deep image is not enabled");
	collectFilm();
	const size_t pixels = size_t(frame_.width) * frame_.height, slots = film_.deep.size() / pixels;
	counts.assign(pixels, 0);
	samples.clear();
	std::vector<gpu::DeepSlot> line;
	for (size_t p = 0; p < pixels; ++p)
	{
		line.clear();
		for (size_t i = 0; i < slots; ++i)
			if (film_.deep[p * slots + i].light.w > 0.0f)
				line.push_back(film_.deep[p * slots + i]);
		std::sort(line.begin(), line.end(), [](const auto& a, const auto& b) { return a.front < b.front; });
		// Shares of the pixel become opacities of what is seen through the samples in front.
		double open = 1.0;
		for (const gpu::DeepSlot& slot : line)
		{
			const double share = std::min(double(slot.light.w) / samples_, open);
			if (open <= 1e-6)
				break;
			float rgb[3];
			xyzToRgb(slot.light, float(1.0 / (samples_ * open)), rgb);
			samples.push_back({ slot.front, slot.back, { rgb[0], rgb[1], rgb[2], float(share / open) } });
			open -= share;
			++counts[p];
		}
	}
	return { frame_.width, frame_.height };
}

void Renderer::readCryptomatte(uint32_t which, uint32_t* ids, float* coverage, size_t entryCount)
{
	std::lock_guard lock(mutex_);
	const size_t entries = size_t(frame_.width) * frame_.height * gpu::kCryptoSlots;
	require(which < 2 && ids && coverage && entryCount >= entries, "the cryptomatte buffers are too small");
	require(frame_.cryptomatte != 0, "cryptomatte is not enabled");
	collectFilm();
	std::vector<gpu::CryptoSlot> slots(gpu::kCryptoSlots);
	const float scale = 1.0f / float(samples_);
	for (size_t base = 0; base < entries; base += gpu::kCryptoSlots)
	{
		std::copy_n(film_.crypto[which].begin() + std::ptrdiff_t(base), slots.size(), slots.begin());
		std::stable_sort(slots.begin(), slots.end(), [](const auto& a, const auto& b) { return a.weight > b.weight; });
		for (size_t i = 0; i < slots.size(); ++i)
		{
			ids[base + i] = slots[i].weight > 0.0f ? slots[i].id : SPK_NONE;
			coverage[base + i] = slots[i].weight * scale;
		}
	}
}

spkPick Renderer::pick(uint32_t x, uint32_t y)
{
	std::lock_guard lock(mutex_);
	require(x < frame_.width && y < frame_.height, "the picked pixel lies outside the image");
	if (restart_)
		prepare();
	const gpu::PickResult result = backends_[0]->pick(x, y);
	spkPick pick{};
	pick.objectId = pick.material = pick.primitive = SPK_NONE;
	if (result.distance < 0.0f)
		return pick;
	pick.hit = 1;
	pick.position[0] = result.position.x;
	pick.position[1] = result.position.y;
	pick.position[2] = result.position.z;
	pick.distance = result.distance;
	pick.focusDistance = focusDepth(frame_.camera, result);
	pick.objectId = result.objectId;
	pick.material = result.material;
	pick.primitive = result.primitive;
	return pick;
}

void Renderer::processImage(const spkPostSettings& settings, float* rgba, size_t floatCount)
{
	std::lock_guard lock(mutex_);
	const size_t pixels = size_t(frame_.width) * frame_.height;
	require(rgba && floatCount >= pixels * 4, "the image buffer is too small");
	cancel_ = false;
	require(!settings.lut || (settings.lutSize >= 2 && settings.lutSize <= 128), "the LUT size is out of range");
	require(samples_ > 0 && !restart_, "nothing has been rendered since the last scene change");
	require(!partial_, "a cancelled sample has to be finished first");
	// One device can develop its film where it is.
	const bool live = backends_.size() == 1 && !remote_.samples && settings.denoiser != SPK_DENOISER_OIDN;
	if (!live)
		collectFilm();

	PostInput input;
	input.film = live ? nullptr : &film_;
	input.samples = total();
	input.camera = frame_.camera;
	input.settings = settings;
	input.regionX = frame_.regionX;
	input.regionY = frame_.regionY;
	input.regionWidth = frame_.regionWidth;
	input.regionHeight = frame_.regionHeight;
	std::vector<gpu::float4> color;
	if (settings.denoiser == SPK_DENOISER_OIDN)
	{
		const std::string path = settings.oidnLibrary ? settings.oidnLibrary : "";
		std::string error;
		if (!oidnTried_ || path != oidnPath_)
		{
			oidn_ = OidnDenoiser::load(path, error);
			oidnTried_ = true;
			oidnPath_ = path;
		}
		if (oidn_)
		{
			const float scale = 1.0f / float(total());
			std::vector<gpu::float4> albedo(pixels), normal(pixels);
			color.resize(pixels);
			for (size_t i = 0; i < pixels; ++i)
			{
				float c[3];
				xyzToRgb(film_.color[i], scale, c);
				color[i] = { std::max(c[0], 0.0f), std::max(c[1], 0.0f), std::max(c[2], 0.0f), film_.color[i].w * scale };
				const gpu::float4 &a = film_.albedo[i], &n = film_.normalDepth[i];
				albedo[i] = { std::min(a.x * scale, 1.0f), std::min(a.y * scale, 1.0f), std::min(a.z * scale, 1.0f), 0.0f };
				normal[i] = { n.x * scale, n.y * scale, n.z * scale, 0.0f };
			}
			if (oidn_->denoise(color, albedo, normal, frame_.width, frame_.height, cancel_, error))
				input.denoised = color.data();
			else if (!cancel_)
				oidn_.reset();
		}
		if (!input.denoised)
		{
			if (!error.empty() && log_)
				log_(false, error + "; using the built-in denoiser");
			input.settings.denoiser = SPK_DENOISER_SVGF;
		}
	}
	denoiserUsed_ = input.settings.denoiser;
	backends_[0]->postProcess(input, frame_.width, frame_.height, rgba);
}

spkStats Renderer::stats()
{
	std::lock_guard lock(mutex_);
	spkStats s{};
	s.deviceCount = uint32_t(backends_.size());
	s.samples = restart_ ? 0 : total();
	s.remoteSamples = restart_ ? 0 : remote_.samples;
	s.megaSamplesPerSecond = throughput_;
	double converged = 0.0;
	for (const auto& backend : backends_)
	{
		const BackendStats b = backend->stats();
		s.deviceBytesUsed += b.deviceBytesUsed;
		s.deviceBytesLimit += b.deviceBytesLimit;
		s.hostBytesUsed += b.hostBytesUsed;
		s.accelerationBytes += b.accelerationBytes;
		s.spilledResources += b.spilledResources;
		s.blasBuilds += b.blasBuilds;
		s.blasRefits += b.blasRefits;
		s.validationErrors = std::max(s.validationErrors, b.validationErrors);
		converged += double(b.convergedPixels) / double(backends_.size());
	}
	for (const auto& [id, g] : geometries_)
		s.uniquePrimitives += g.data.primitiveCount;
	s.instances = instances_.size();
	s.triangles = visibleTriangles_;
	s.graphPrograms = uint32_t(programs_.size());
	s.graphCompilations = graphCompilations_;
	s.graphCompileSeconds = graphCompileSeconds_;
	s.graphsPending = !graphJob_ ? 0u : graphJob_->finished ? 2u : 1u;
	s.denoiserUsed = uint32_t(denoiserUsed_);
	s.convergedShare = frame_.noiseThreshold > 0.0f && !restart_ ? std::min(converged / (double(frame_.regionWidth) * frame_.regionHeight), 1.0) : 0.0;
	return s;
}

} // namespace spektra
