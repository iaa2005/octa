#include "vulkan/VulkanBackend.h"

#include "scene/Sky.h"
#include "vulkan/AccelerationStructures.h"
#include "vulkan/PostProcessor.h"
#include "vulkan/RayTracingPipeline.h"

#include "HitPrograms.spv.h"
#include "PathTracerMetropolis.spv.h"
#include "PathTracerPhotons.spv.h"
#include "PathTracers.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <map>
#include <thread>

namespace spektra::vk
{

namespace
{

constexpr uint32_t kMaxTextures = 16384;
constexpr uint32_t kMaxBlasRefits = 16;
// Work per submission. Long submissions freeze the desktop and trip the driver watchdog.
constexpr double kDefaultSubmitSeconds = 0.06;
constexpr VkDeviceSize kComparedTableSize = 8ull << 20;

// Directional albedo of the GGX lobe with unit reflectance, for energy compensation.
std::vector<float> computeEnergyTable()
{
	constexpr uint32_t n = gpu::kEnergyTableSize;
	constexpr uint32_t strata = 48;
	std::vector<float> table(n * n);
	for (uint32_t row = 0; row < n; ++row)
	{
		const double roughness = double(row) / (n - 1);
		const double alpha = std::max(roughness * roughness, 1e-3);
		auto lambda = [alpha](double z) {
			const double t2 = std::max(0.0, 1.0 - z * z) / std::max(z * z, 1e-12);
			return 0.5 * (std::sqrt(1.0 + alpha * alpha * t2) - 1.0);
		};
		for (uint32_t column = 0; column < n; ++column)
		{
			const double vz = std::max(double(column) / (n - 1), 1e-3);
			const double vx = std::sqrt(1.0 - vz * vz);
			const double inverse = 1.0 / std::sqrt(vx * vx * alpha * alpha + vz * vz);
			const double wx = vx * alpha * inverse, wz = vz * inverse;
			double sum = 0.0;
			for (uint32_t i = 0; i < strata * strata; ++i)
			{
				const double phi = 2.0 * 3.14159265358979323846 * (i % strata + 0.5) / strata;
				const double z = (1.0 - (i / strata + 0.5) / strata) * (1.0 + wz) - wz;
				const double s = std::sqrt(std::clamp(1.0 - z * z, 0.0, 1.0));
				double hx = (s * std::cos(phi) + wx) * alpha, hy = s * std::sin(phi) * alpha, hz = z + wz;
				const double length = std::sqrt(hx * hx + hy * hy + hz * hz);
				hx /= length;
				hz /= length;
				const double lz = 2.0 * (vx * hx + vz * hz) * hz - vz;
				if (lz > 0.0)
					sum += (1.0 + lambda(vz)) / (1.0 + lambda(vz) + lambda(lz));
			}
			table[row * n + column] = float(sum / (strata * strata));
		}
	}
	return table;
}

// Appends the cosine weighted average of every row: 2 * integral of E(c) c dc.
void appendAverages(std::vector<float>& table, uint32_t layers)
{
	constexpr uint32_t n = gpu::kEnergyTableSize;
	for (uint32_t row = 0; row < layers * n; ++row)
	{
		double sum = 0.0;
		for (uint32_t i = 0; i + 1 < n; ++i)
		{
			// Exact for the linear interpolation the shader uses.
			const double a = double(i) / (n - 1), b = double(i + 1) / (n - 1);
			const double ea = std::min(table[size_t(row) * n + i], 1.0f), eb = std::min(table[size_t(row) * n + i + 1], 1.0f);
			sum += (b - a) * (ea * (2.0 * a + b) + eb * (a + 2.0 * b)) / 3.0;
		}
		table.push_back(float(sum));
	}
}

// Directional albedo of sheenLobe() in Bsdf.slang.
std::vector<float> computeSheenTable()
{
	constexpr uint32_t n = gpu::kEnergyTableSize;
	constexpr uint32_t steps = 48;
	constexpr double pi = 3.14159265358979323846;
	std::vector<float> table(n * n);
	for (uint32_t row = 0; row < n; ++row)
	{
		const double roughness = double(row) / (n - 1);
		const double inverse = 1.0 / std::max(roughness * roughness, 0.02);
		for (uint32_t column = 0; column < n; ++column)
		{
			const double oz = std::max(double(column) / (n - 1), 1e-3), ox = std::sqrt(1.0 - oz * oz);
			double sum = 0.0;
			for (uint32_t i = 0; i < steps; ++i)
				for (uint32_t k = 0; k < steps; ++k)
				{
					const double iz = (i + 0.5) / steps, r = std::sqrt(1.0 - iz * iz), phi = pi * (k + 0.5) / steps;
					double hx = ox + r * std::cos(phi), hy = r * std::sin(phi), hz = oz + iz;
					hz /= std::sqrt(hx * hx + hy * hy + hz * hz);
					const double d = (2.0 + inverse) * std::pow(std::sqrt(std::max(0.0, 1.0 - hz * hz)), inverse) / (2.0 * pi);
					sum += d / (4.0 * std::max(oz + iz - oz * iz, 1e-4)) * iz;
				}
			table[row * n + column] = float(sum * 2.0 * pi / (steps * steps));
		}
	}
	appendAverages(table, 1);
	return table;
}

// Directional albedo of GGX reflection off a dielectric, for every tabulated index.
std::vector<float> computeInterfaceTable()
{
	constexpr uint32_t n = gpu::kEnergyTableSize;
	constexpr uint32_t strata = 24;
	std::vector<float> table(size_t(gpu::kInterfaceIorCount) * n * n);
	std::vector<std::jthread> threads;
	for (uint32_t layer = 0; layer < gpu::kInterfaceIorCount; ++layer)
		threads.emplace_back([&table, layer] {
			const double z = 0.5 * layer / (gpu::kInterfaceIorCount - 1), eta = (1.0 + z) / (1.0 - z);
			auto fresnel = [eta](double c) {
				const double t = std::sqrt(1.0 - (1.0 - c * c) / (eta * eta));
				const double p = (eta * c - t) / (eta * c + t), s = (c - eta * t) / (c + eta * t);
				return 0.5 * (p * p + s * s);
			};
			for (uint32_t row = 0; row < n; ++row)
			{
				const double roughness = double(row) / (n - 1), alpha = std::max(roughness * roughness, 1e-3);
				auto lambda = [alpha](double c) { return 0.5 * (std::sqrt(1.0 + alpha * alpha * std::max(0.0, 1.0 - c * c) / std::max(c * c, 1e-12)) - 1.0); };
				for (uint32_t column = 0; column < n; ++column)
				{
					const double vz = std::max(double(column) / (n - 1), 1e-3), vx = std::sqrt(1.0 - vz * vz);
					const double inverse = 1.0 / std::sqrt(vx * vx * alpha * alpha + vz * vz);
					const double wx = vx * alpha * inverse, wz = vz * inverse;
					double sum = 0.0;
					for (uint32_t i = 0; i < strata * strata; ++i)
					{
						const double phi = 6.28318530717958648 * (i % strata + 0.5) / strata;
						const double c = (1.0 - (i / strata + 0.5) / strata) * (1.0 + wz) - wz;
						const double s = std::sqrt(std::clamp(1.0 - c * c, 0.0, 1.0));
						double hx = (s * std::cos(phi) + wx) * alpha, hy = s * std::sin(phi) * alpha, hz = c + wz;
						const double length = std::sqrt(hx * hx + hy * hy + hz * hz);
						hx /= length;
						hz /= length;
						const double hv = std::clamp(vx * hx + vz * hz, 0.0, 1.0), lz = 2.0 * hv * hz - vz;
						if (lz > 0.0)
							sum += fresnel(hv) * (1.0 + lambda(vz)) / (1.0 + lambda(vz) + lambda(lz));
					}
					table[(size_t(layer) * n + row) * n + column] = float(sum / (strata * strata));
				}
			}
		});
	threads.clear();
	appendAverages(table, gpu::kInterfaceIorCount);
	return table;
}

// Bounds of swept curve segments through the Bezier hull, which is tighter than the
// B-spline control polygon.
std::vector<VkAabbPositionsKHR> computeCurveBounds(const GeometryData& data)
{
	std::vector<VkAabbPositionsKHR> boxes(data.primitiveCount);
	for (uint32_t s = 0; s < data.primitiveCount; ++s)
	{
		const float* p = data.positions.data() + size_t(data.indices[s]) * 4;
		float lo[3], hi[3];
		for (int axis = 0; axis < 3; ++axis)
		{
			auto hull = [&](int c, float* out) -> int {
				auto at = [&](int i) { return p[i * 4 + c]; };
				switch (data.curveDegree)
				{
					case 1:
						out[0] = at(0);
						out[1] = at(1);
						return 2;
					case 2:
						out[0] = 0.5f * (at(0) + at(1));
						out[1] = at(1);
						out[2] = 0.5f * (at(1) + at(2));
						return 3;
					default:
						out[0] = (at(0) + 4.0f * at(1) + at(2)) / 6.0f;
						out[1] = (2.0f * at(1) + at(2)) / 3.0f;
						out[2] = (at(1) + 2.0f * at(2)) / 3.0f;
						out[3] = (at(1) + 4.0f * at(2) + at(3)) / 6.0f;
						return 4;
				}
			};
			float positions[4], radii[4];
			const int count = hull(axis, positions);
			hull(3, radii);
			const float radius = *std::max_element(radii, radii + count);
			lo[axis] = *std::min_element(positions, positions + count) - radius;
			hi[axis] = *std::max_element(positions, positions + count) + radius;
		}
		boxes[s] = { lo[0], lo[1], lo[2], hi[0], hi[1], hi[2] };
	}
	return boxes;
}

template <typename T>
size_t bytesOf(const std::vector<T>& v) { return v.size() * sizeof(T); }

class VulkanBackend final : public RenderBackend
{
public:
	VulkanBackend(std::unique_ptr<Device> device, uint64_t memoryLimit, const std::string& cacheFile)
		: device_(std::move(device)), residency_(*device_, memoryLimit), builder_(*device_, residency_),
		textureCapacity_(std::min(device_->maxTextures(), kMaxTextures)), cache_(*device_, cacheFile),
		pipeline_(*device_, cache_, textureCapacity_),
		pick_(*device_, 2 * sizeof(gpu::PickResult), 0, MemoryKind::Readback),
		frame_(*device_, sizeof(gpu::FrameRecord), VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryKind::Device)
	{
		buildStaticLibraries();
		linkPipeline({}, 0);
		const std::vector<float> energy = computeEnergyTable();
		spectrum_ = residency_.createBuffer(spectralNodes(), gpu::kSpectralNodeCount * sizeof(gpu::SpectralNode), kTable, Priority::SceneTable);
		energy_ = residency_.createBuffer(energy.data(), bytesOf(energy), kTable, Priority::SceneTable);
		const std::vector<float> sheen = computeSheenTable();
		sheen_ = residency_.createBuffer(sheen.data(), bytesOf(sheen), kTable, Priority::SceneTable);
		const std::vector<float> reflection = computeInterfaceTable();
		interface_ = residency_.createBuffer(reflection.data(), bytesOf(reflection), kTable, Priority::SceneTable);
		cache_.save();
	}

	void setGeometry(uint32_t id, const GeometryData& data) override
	{
		removeGeometry(id);
		Geometry g;
		g.kind = data.kind;
		g.updatable = data.deformable;
		g.record.primitiveCount = data.primitiveCount;
		g.record.curveDegree = data.curveDegree;
		g.record.gridX = data.grid[0];
		g.record.gridY = data.grid[1];
		g.record.gridZ = data.grid[2];
		g.record.segmentsPerStrand = data.segmentsPerStrand;
		g.record.hasTemperature = !data.temperature.empty();
		g.record.hasNormals = !data.normals.empty();
		g.record.hasUvs = !data.uvs.empty();
		g.record.hasMaterialSlots = !data.materialSlots.empty();

		constexpr VkBufferUsageFlags kBuildInput = kTable | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
		auto create = [&](const auto& values, VkBufferUsageFlags usage, Priority priority) {
			return values.empty() ? ResidencyManager::kNone
				: residency_.createBuffer(values.data(), bytesOf(values), usage, priority);
		};
		Geometry& stored = geometries_[id] = std::move(g);
		stored.positions = create(data.positions, kBuildInput, Priority::Geometry);
		stored.indices = create(data.indices, kBuildInput, Priority::Geometry);
		stored.normals = create(data.normals, kTable, Priority::ShadingAttribute);
		stored.uvs = create(data.uvs, kTable, Priority::ShadingAttribute);
		stored.materialSlots = create(data.materialSlots, kTable, Priority::ShadingAttribute);
		stored.density = create(data.density, kTable, Priority::ShadingAttribute);
		stored.temperature = create(data.temperature, kTable, Priority::ShadingAttribute);
		stored.vertexCount = uint32_t(data.positions.size() / 3);
		uploadBoxes(stored, data);
	}

	void updatePositions(uint32_t id, const GeometryData& data) override
	{
		Geometry& g = geometries_.at(id);
		residency_.updateBuffer(g.positions, data.positions.data(), bytesOf(data.positions));
		if (g.normals && !data.normals.empty())
			residency_.updateBuffer(g.normals, data.normals.data(), bytesOf(data.normals));
		uploadBoxes(g, data);
		g.moved = true;
		g.motion = {};
	}

	void setGeometryMotion(uint32_t id, const GeometryData& base, std::vector<float> positions,
		std::vector<float> normals, uint32_t keyCount) override
	{
		Geometry& g = geometries_.at(id);
		residency_.updateBuffer(g.positions, base.positions.data(), bytesOf(base.positions));
		if (g.normals && !base.normals.empty())
			residency_.updateBuffer(g.normals, base.normals.data(), bytesOf(base.normals));
		uploadBoxes(g, base);
		g.moved = true;
		g.motion = {};
		if (keyCount < 2)
			return;
		if (!g.updatable)
		{
			g.updatable = true;     // rebuilt as refittable by the next beginAccumulation
			g.blas.reset();
		}
		g.motion.keyCount = keyCount;
		g.motion.pose = base;       // scratch for the interpolated shape
		g.motion.positions = base.positions;
		g.motion.positions.insert(g.motion.positions.end(), positions.begin(), positions.end());
		if (!normals.empty() && !base.normals.empty())
		{
			g.motion.normals = base.normals;
			g.motion.normals.insert(g.motion.normals.end(), normals.begin(), normals.end());
		}
	}

	std::shared_ptr<const CompiledGraphs> compileGraphs(const GraphProgram& program) override
	{
		std::vector<ShaderGroup> groups;
		if (program.opacity)
			groups = triangleGroups({ program.spirv, "graphAnyHit" }, { program.spirv, "graphShadowAnyHit" });
		if (program.solids)
		{
			const ShaderEntry sdf{ program.spirv, "sdfIntersection" };
			groups = { { ShaderGroup::Kind::Procedural, {}, { program.spirv, "sdfClosestHit" }, {}, sdf }, { ShaderGroup::Kind::Procedural, {}, {}, {}, sdf } };
		}
		for (const std::string& name : program.callables)
			groups.push_back({ ShaderGroup::Kind::Callable, { program.spirv, name.c_str() }, {}, {}, {} });
		auto compiled = std::make_shared<GraphLibrary>();
		compiled->library = pipeline_.compile(groups);
		compiled->firstCallable = program.opacity ? 2u : 0u;
		return compiled;
	}

	void setGraphTable(const GraphTable& table) override
	{
		// The new pipeline is complete before the old one goes, so a failure changes nothing.
		linkPipeline(table, features_);
		graphs_ = table;
		cache_.save();
	}

	void setWorkSize(double seconds) override { submitSeconds_ = seconds; }


	void removeGeometry(uint32_t id) override
	{
		auto it = geometries_.find(id);
		if (it == geometries_.end())
			return;
		Geometry& g = it->second;
		for (ResidencyManager::Id* buffer : { &g.positions, &g.indices, &g.normals, &g.uvs, &g.materialSlots, &g.density, &g.temperature })
			residency_.destroy(*buffer);
		geometries_.erase(it);
	}

	void setTexture(uint32_t id, const TextureData& data) override
	{
		if (id >= textureCapacity_)
			throw Error(SPK_ERROR_INVALID_ARGUMENT, "too many textures for this device");
		removeTexture(id);
		textures_[id] = { residency_.createTexture(data), data.wrap };
	}

	void removeTexture(uint32_t id) override
	{
		auto it = textures_.find(id);
		if (it == textures_.end())
			return;
		residency_.destroy(it->second.id);
		textures_.erase(it);
	}

	void setTables(const SceneTables& tables) override
	{
		forgetSpeed();
		if (tables.features != features_)
		{
			linkPipeline(graphs_, tables.features);
			cache_.save();
		}
		// Changed materials leave the structure over all instances alone.
		const bool same = instances_.size() == tables.instances.size() && motionKeys_ == tables.motionKeys && motionTransforms_ == tables.motionTransforms
			&& (instances_.empty() || std::memcmp(instances_.data(), tables.instances.data(), bytesOf(instances_)) == 0);
		instances_ = tables.instances;
		motionTransforms_ = tables.motionTransforms;
		motionKeys_ = tables.motionKeys;
		std::vector<gpu::InstanceRecord> records;
		records.reserve(instances_.size());
		for (const InstanceData& instance : instances_)
			records.push_back(instance.record);
		replaceTable(instanceTable_, records);
		replaceTable(materialTable_, tables.materialTable);
		replaceTable(materials_, tables.materials);
		replaceTable(volumes_, tables.volumes);
		replaceTable(lights_, tables.lights);
		replaceTable(punctual_, tables.punctual);
		replaceTable(lightGroups_, tables.lightGroups);
		replaceTable(graphParameters_, tables.graphParameters);
		topLevelDirty_ |= !same;
	}

	void setEnvironment(const std::vector<gpu::EnvironmentTexel>& texels) override
	{
		replaceTable(environment_, texels);
	}

	void beginAccumulation(const gpu::FrameRecord& parameters, const std::vector<gpu::CameraRecord>& cameraKeys) override
	{
		const uint32_t builds = blasBuilds_;
		buildAcceleration();
		pipeline_.bindTopLevel(builder_.topLevel());
		// What was measured with an empty scene says nothing about a large one.
		if (builds != blasBuilds_ || parameters.kernel != kernel_ || parameters.maxDepth != lastFrame_.maxDepth)
			forgetSpeed();

		uint32_t layers = 0;
		for (uint32_t layer : parameters.aovLayer)
			layers += layer != gpu::kInvalidIndex;
		const VkDeviceSize pixels = VkDeviceSize(parameters.width) * parameters.height;
		const bool photons = parameters.kernel == gpu::kKernelPhotons, metropolis = parameters.kernel == gpu::kKernelPmc;
		const bool learning = parameters.aiStrength > 0.0f;
		uint32_t buckets = 1024;
		while (buckets < parameters.photonCount)
			buckets *= 2;
		chainCount_ = std::min(parameters.regionWidth * parameters.regionHeight, 1u << 17);
		const VkDeviceSize sizes[kFilmCount] = { pixels * 16, pixels * 16, pixels * 16, pixels * 16 * layers,
			parameters.cryptomatte ? pixels * gpu::kCryptoSlots * sizeof(gpu::CryptoSlot) : 0,
			parameters.cryptomatte ? pixels * gpu::kCryptoSlots * sizeof(gpu::CryptoSlot) : 0,
			parameters.noiseThreshold > 0.0f ? pixels * 4 : 0,
			photons ? VkDeviceSize(parameters.photonCount) * sizeof(gpu::PhotonRecord) : 0, photons ? VkDeviceSize(buckets) * 4 : 0,
			metropolis ? pixels * 16 * 2 * (1 + layers) : 0, metropolis ? VkDeviceSize(chainCount_) * gpu::kPmcStride * 4 : 0, metropolis ? gpu::kPmcSums * 12 : 0,
			learning ? VkDeviceSize(gpu::kLightCells) * gpu::kLightGroups * 4 : 0, learning ? VkDeviceSize(gpu::kLightCells) * gpu::kLightGroups * 4 : 0,
			pixels * parameters.deepSlots * sizeof(gpu::DeepSlot) };
		kernel_ = parameters.kernel;
		localSamples_ = 0;
		// Programs of other kernels stay linked once they were used.
		const uint32_t kernels = kernels_ | (photons ? kPhotonPrograms : 0u) | (metropolis ? kMetropolisPrograms : 0u)
			| (kernel_ == gpu::kKernelInfo || parameters.noiseThreshold > 0.0f || learning ? kExtraPrograms : 0u);
		if (kernels != kernels_)
		{
			linkPipeline(graphs_, features_, kernels);
			cache_.save();
		}
		convergedPixels() = 0;
		for (size_t i = 0; i < kFilmCount; ++i)
			if (filmSizes_[i] != sizes[i])
			{
				films_[i].reset();
				if (sizes[i])
					films_[i] = residency_.allocatePinned(sizes[i], VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
				filmSizes_[i] = sizes[i];
			}
		width_ = parameters.width;
		height_ = parameters.height;
		regionWidth_ = parameters.regionWidth;
		regionHeight_ = parameters.regionHeight;
		residency_.promote();
		gpu::FrameRecord frame = parameters;
		frame.photonMask = buckets - 1;
		frame.chainCount = chainCount_;
		const uint64_t regionPixels = uint64_t(parameters.regionWidth) * parameters.regionHeight;
		// Half as many mutations as ordinary paths.
		mutationPasses_ = uint32_t((regionPixels / 2 + chainCount_ - 1) / chainCount_);
		warmupPasses_ = 0;
		frame.splatScale = float(regionPixels);
		writeAddresses(frame);
		cameraKeys_ = cameraKeys;
		cameraKeys_.insert(cameraKeys_.begin(), parameters.camera);

		resumeSample_ = SPK_NONE;
		const auto start = std::chrono::steady_clock::now();
		device_->submit([&](VkCommandBuffer commands) {
			for (Buffer& film : films_)
				if (film)
					vkCmdFillBuffer(commands, film.handle(), 0, VK_WHOLE_SIZE, 0);
			memoryBarrier(commands, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
		});
		submitOverhead_ = std::min(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), 0.02);
	}

	bool renderSample(uint32_t sampleIndex, const std::atomic<bool>& cancel) override
	{
		applyShutterTime(sampleIndex);
		// Pieces are as large as the allowed time, but worth the cost of handing them over.
		const double target = std::max(submitSeconds_, 3.0 * submitOverhead_);
		const bool resumed = resumeSample_ == sampleIndex;
		resumeSample_ = SPK_NONE;
		if (kernel_ == gpu::kKernelPmc)
		{
			if (!warmUpChains(sampleIndex, cancel))
			{
				resumeSample_ = sampleIndex;
				resumeRow_ = resumed ? resumeRow_ : 0;
				return false;
			}
			if (resumed && resumeRow_ >= regionHeight_)
				return renderMutations(sampleIndex, resumeRow_ - regionHeight_, cancel);
		}
		if (kernel_ == gpu::kKernelPhotons && !resumed)
			tracePhotons(sampleIndex);
		for (uint32_t row = resumed ? resumeRow_ : 0; row < regionHeight_;)
		{
			if (cancel)
			{
				resumeSample_ = sampleIndex;
				resumeRow_ = row;
				return false;
			}
			// The sky is quick and the ground below it is not, so the slowest place known limits every piece. Windows resets
			// a device that is busy for two seconds.
			double speed = raysPerSecond_;
			for (double slow : { slowest_, lastSlowest_ })
				if (slow > 0.0)
					speed = std::min(speed, slow * 4.0);
			const double fitting = (speed > 0.0 ? speed * target : 4096.0) / regionWidth_;
			uint32_t rows = std::clamp(uint32_t(std::min(fitting, 1e6)), 1u, regionHeight_ - row);
			// No tiny remainder: it would cost as much as a whole piece.
			if (regionHeight_ - row - rows < rows / 4)
				rows = regionHeight_ - row;
			const gpu::DispatchConstants constants{ frame_.address(), row, sampleIndex };
			const auto start = std::chrono::steady_clock::now();
			device_->submit([&](VkCommandBuffer commands) {
				pipeline_.trace(commands, kernel_ == gpu::kKernelInfo ? gpu::kRaygenInfo : kernel_ == gpu::kKernelPhotons ? kRaygenGather
					: kernel_ == gpu::kKernelPmc ? gpu::kRaygenPmcPlain : gpu::kRaygenPathTrace, constants, regionWidth_, rows);
				memoryBarrier(commands, VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR, VK_ACCESS_2_SHADER_WRITE_BIT,
					VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
					VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
			});
			const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
			// Slower than expected counts at once, faster only gradually.
			const double rate = double(rows) * regionWidth_ / std::max(elapsed, 1e-6);
			raysPerSecond_ = raysPerSecond_ > 0.0 ? std::min(rate, raysPerSecond_ * 2.0) : rate;
			slowest_ = slowest_ > 0.0 ? std::min(slowest_, rate) : rate;
			row += rows;
		}
		lastSlowest_ = std::exchange(slowest_, 0.0);
		learnLights(sampleIndex);
		if (kernel_ == gpu::kKernelPmc)
			return renderMutations(sampleIndex, 0, cancel);
		++localSamples_;
		if (lastFrame_.noiseThreshold > 0.0f && localSamples_ >= lastFrame_.minSamples && localSamples_ % 16 == 0)
			device_->submit([&](VkCommandBuffer commands) {
				const gpu::DispatchConstants constants{ frame_.address(), 0, sampleIndex };
				const uint32_t group = lastFrame_.adaptiveGroup;
				pipeline_.trace(commands, gpu::kRaygenAdapt, constants, (regionWidth_ + group - 1) / group, (regionHeight_ + group - 1) / group);
				memoryBarrier(commands, VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR, VK_ACCESS_2_SHADER_WRITE_BIT,
					VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_HOST_READ_BIT);
			});
		return true;
	}

	// New photons for every sample.
	void tracePhotons(uint32_t sampleIndex)
	{
		const gpu::DispatchConstants constants{ frame_.address(), 0, sampleIndex };
		device_->submit([&](VkCommandBuffer commands) {
			vkCmdFillBuffer(commands, films_[8].handle(), 0, VK_WHOLE_SIZE, gpu::kInvalidIndex);
			memoryBarrier(commands, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
			if (lastFrame_.casterRadius > 0.0f)
				pipeline_.trace(commands, gpu::kRaygenPhotons, constants, 512, lastFrame_.photonCount / 512);
			shaderBarrier(commands);
		});
	}

	// AI light: often at first, then whenever the samples have doubled.
	void learnLights(uint32_t sampleIndex)
	{
		const uint32_t done = localSamples_ + 1;
		if (lastFrame_.aiStrength <= 0.0f || (done > 4 && (done & (done - 1)) != 0))
			return;
		device_->submit([&](VkCommandBuffer commands) {
			pipeline_.trace(commands, gpu::kRaygenLearnLights, { frame_.address(), 0, sampleIndex }, 256, gpu::kLightCells / 256);
			shaderBarrier(commands);
		});
	}

	static constexpr uint32_t kChainWidth = 512, kMeasurePasses = 16, kWarmupPasses = 16;

	void mutate(uint32_t pass, uint32_t sampleIndex)
	{
		const gpu::DispatchConstants constants{ frame_.address(), pass, sampleIndex };
		device_->submit([&](VkCommandBuffer commands) {
			pipeline_.trace(commands, gpu::kRaygenPmc, constants, kChainWidth, (chainCount_ + kChainWidth - 1) / kChainWidth);
			shaderBarrier(commands);
		});
	}

	// Finds the brightness at which paths are divided, then brings the chains to where the light is.
	bool warmUpChains(uint32_t sampleIndex, const std::atomic<bool>& cancel)
	{
		for (; warmupPasses_ < kMeasurePasses + kWarmupPasses; ++warmupPasses_)
		{
			if (cancel)
				return false;
			if (warmupPasses_ >= kMeasurePasses)
			{
				mutate(warmupPasses_ | gpu::kPmcWarmup, sampleIndex);
				continue;
			}
			mutate(warmupPasses_ | gpu::kPmcMeasure, sampleIndex);
			if (warmupPasses_ + 1 == kMeasurePasses)
				device_->submit([&](VkCommandBuffer commands) {
					pipeline_.trace(commands, gpu::kRaygenPmcSum, { frame_.address(), gpu::kPmcMeasure, sampleIndex }, 1, 1);
					shaderBarrier(commands);
				});
		}
		return true;
	}

	// The second half of a sample of the Metropolis kernel, after the ordinary paths.
	bool renderMutations(uint32_t sampleIndex, uint32_t firstPass, const std::atomic<bool>& cancel)
	{
		for (uint32_t pass = firstPass; pass < mutationPasses_; ++pass)
		{
			if (cancel)
			{
				resumeSample_ = sampleIndex;
				resumeRow_ = regionHeight_ + pass;
				return false;
			}
			mutate(pass, sampleIndex);
		}
		device_->submit([&](VkCommandBuffer commands) {
			const gpu::DispatchConstants constants{ frame_.address(), 0, sampleIndex };
			pipeline_.trace(commands, gpu::kRaygenPmcSum, constants, 1, 1);
			shaderBarrier(commands);
			// The film is a sum over the samples, so it needs their number.
			pipeline_.trace(commands, gpu::kRaygenPmcResolve, { frame_.address(), localSamples_ + 1, sampleIndex }, regionWidth_, regionHeight_);
			shaderBarrier(commands);
		});
		++localSamples_;
		return true;
	}

	static void shaderBarrier(VkCommandBuffer commands)
	{
		memoryBarrier(commands, VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR, VK_ACCESS_2_SHADER_WRITE_BIT,
			VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
			VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
	}

	void accumulateInto(FilmData& film) override
	{
		std::vector<gpu::float4>* targets[] = { &film.color, &film.albedo, &film.normalDepth, &film.aovs };
		for (size_t i = 0; i < std::size(targets); ++i)
		{
			if (!films_[i])
				continue;
			const auto* source = static_cast<const gpu::float4*>(readFilm(i));
			std::vector<gpu::float4>& target = *targets[i];
			for (size_t p = 0; p < target.size(); ++p)
			{
				target[p].x += source[p].x;
				target[p].y += source[p].y;
				target[p].z += source[p].z;
				target[p].w += source[p].w;
			}
		}
		if (films_[14])
		{
			const size_t pixels = size_t(width_) * height_, slots = filmSizes_[14] / sizeof(gpu::DeepSlot) / pixels, before = film.deep.size() / pixels;
			const auto* source = static_cast<const gpu::DeepSlot*>(readFilm(14));
			std::vector<gpu::DeepSlot> joined(pixels * (before + slots));
			for (size_t p = 0; p < pixels; ++p)
			{
				std::copy_n(film.deep.begin() + std::ptrdiff_t(p * before), before, joined.begin() + std::ptrdiff_t(p * (before + slots)));
				std::copy_n(source + p * slots, slots, joined.begin() + std::ptrdiff_t(p * (before + slots) + before));
			}
			film.deep = std::move(joined);
		}
		for (size_t which = 0; which < 2; ++which)
		{
			if (!films_[4 + which])
				continue;
			const auto* source = static_cast<const gpu::CryptoSlot*>(readFilm(4 + which));
			std::vector<gpu::CryptoSlot>& target = film.crypto[which];
			for (size_t base = 0; base < target.size(); base += gpu::kCryptoSlots)
				for (size_t i = 0; i < gpu::kCryptoSlots && source[base + i].weight > 0.0f; ++i)
					for (size_t k = 0; k < gpu::kCryptoSlots; ++k)
					{
						gpu::CryptoSlot& slot = target[base + k];
						if (slot.weight != 0.0f && slot.id != source[base + i].id)
							continue;
						slot.id = source[base + i].id;
						slot.weight += source[base + i].weight;
						break;
					}
		}
	}

	gpu::PickResult pick(uint32_t x, uint32_t y) override
	{
		gpu::FrameRecord frame = lastFrame_;
		frame.pickPixel = x | (y << 16);
		device_->upload(frame_, &frame, sizeof(frame));
		const gpu::DispatchConstants constants{ frame_.address(), 0, 0 };
		device_->submit([&](VkCommandBuffer commands) {
			pipeline_.trace(commands, gpu::kRaygenPick, constants, 1, 1);
			memoryBarrier(commands, VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR, VK_ACCESS_2_SHADER_WRITE_BIT,
				VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
		});
		device_->upload(frame_, &lastFrame_, sizeof(lastFrame_));
		return *static_cast<const gpu::PickResult*>(pick_.mapped());
	}

	void postProcess(const PostInput& input, uint32_t width, uint32_t height, float* rgba) override
	{
		if (!post_)
			post_ = std::make_unique<PostProcessor>(*device_, cache_);
		// With a film of its own on the device nothing has to travel.
		const PostProcessor::LiveFilm live{ films_[0].address(), films_[1].address(), films_[2].address() };
		post_->run(input, input.film ? nullptr : &live, width, height, rgba);
	}

	BackendStats stats() const override
	{
		BackendStats s;
		s.deviceBytesUsed = device_->memory().deviceBytes();
		s.deviceBytesLimit = residency_.limit();
		s.hostBytesUsed = residency_.hostBytes();
		s.spilledResources = residency_.spilledCount();
		s.accelerationBytes = builder_.topLevelBytes();
		for (const auto& [id, g] : geometries_)
			if (g.blas)
				s.accelerationBytes += g.blas.size();
		s.blasBuilds = blasBuilds_;
		s.blasRefits = blasRefits_;
		s.validationErrors = device_->manager().validationErrors();
		s.convergedPixels = static_cast<const gpu::PickResult*>(pick_.mapped())[1].objectId;
		return s;
	}

private:
	static constexpr VkBufferUsageFlags kTable = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

	struct Geometry
	{
		uint32_t kind = 0;
		uint32_t vertexCount = 0;
		bool updatable = false;
		bool moved = false;
		uint32_t refits = 0;
		ResidencyManager::Id positions = 0, indices = 0, normals = 0, uvs = 0, materialSlots = 0, density = 0, temperature = 0;
		struct Motion
		{
			uint32_t keyCount = 1;
			std::vector<float> positions, normals;  // all keys, the first included
			GeometryData pose;
		} motion;
		Buffer boxes;
		AccelerationStructure blas;
		gpu::GeometryRecord record{};
	};

	struct Texture
	{
		ResidencyManager::Id id = ResidencyManager::kNone;
		spkWrapMode wrap = SPK_WRAP_REPEAT;
	};

	struct Table
	{
		ResidencyManager::Id id = ResidencyManager::kNone;
		VkDeviceSize capacity = 0;
		std::vector<uint8_t> content;       // of small tables, to recognise repetitions
	};

	using Library = std::shared_ptr<const RayTracingPipeline::Library>;
	struct GraphLibrary : CompiledGraphs
	{
		Library library;
		uint32_t firstCallable = 0;
	};

	static std::vector<ShaderGroup> triangleGroups(const ShaderEntry& anyHit, const ShaderEntry& shadowAnyHit)
	{
		return { { ShaderGroup::Kind::Triangles, {}, { kHitProgramsSpirv, "triangleClosestHit" }, anyHit, {} },
			{ ShaderGroup::Kind::Triangles, {}, {}, shadowAnyHit, {} } };
	}

	void buildStaticLibraries()
	{
		using Kind = ShaderGroup::Kind;
		const ShaderEntry curve{ kHitProgramsSpirv, "curveIntersection" }, sdf{ kHitProgramsSpirv, "sdfIntersection" };
		sharedLibrary_ = pipeline_.compile({
			{ Kind::Miss, { kHitProgramsSpirv, "surfaceMiss" }, {}, {}, {} },
			{ Kind::Miss, { kHitProgramsSpirv, "shadowMiss" }, {}, {}, {} },
			{ Kind::Procedural, {}, { kHitProgramsSpirv, "curveClosestHit" }, {}, curve },
			{ Kind::Procedural, {}, {}, {}, curve },
			{ Kind::Procedural, {}, { kHitProgramsSpirv, "sdfClosestHit" }, {}, sdf },
			{ Kind::Procedural, {}, {}, {}, sdf } });
		triangleLibrary_ = pipeline_.compile(triangleGroups({ kHitProgramsSpirv, "triangleAnyHit" },
			{ kHitProgramsSpirv, "triangleShadowAnyHit" }));
	}

	// Path tracer without the parts the scene does not use. Variants are kept.
	const Library& raygenLibrary(uint32_t features)
	{
		if (features & gpu::kFeatureSpecial)
			features = gpu::kFeatureAll;
		else if (features & gpu::kFeatureStage)
			features = gpu::kFeatureStage | gpu::kFeatureGraphs | gpu::kFeatureLayers | (features & 3u ? 3u : 0u);
		using Kind = ShaderGroup::Kind;
		const auto known = raygenLibraries_.find(features);
		if (known != raygenLibraries_.end())
			return known->second;
		// The order of the list in CMakeLists.txt.
		const std::span<const uint32_t> module = kPathTracerSpirv[features & gpu::kFeatureSpecial ? 16 : !(features & gpu::kFeatureStage) ? features : features & 3u ? 18 : 17];
		Library library = pipeline_.compile({ { Kind::Raygen, { module, "pathTraceRaygen" }, {}, {}, {} },
			{ Kind::Raygen, { module, "pickRaygen" }, {}, {}, {} } });
		return raygenLibraries_[features] = std::move(library);
	}

	static constexpr uint32_t kExtraPrograms = 1, kPhotonPrograms = 2, kMetropolisPrograms = 4;

	// Programs that few scenes need, built when first used.
	const RayTracingPipeline::Library* kernelLibrary(uint32_t kernel)
	{
		Library& library = kernelLibraries_[kernel];
		if (library)
			return library.get();
		const std::span<const uint32_t> module = kernel == kExtraPrograms ? kPathTracerSpirv[16]
			: kernel == kPhotonPrograms ? std::span<const uint32_t>(kPhotonTracerSpirv) : std::span<const uint32_t>(kMetropolisSpirv);
		auto raygen = [&](const char* name) { return ShaderGroup{ ShaderGroup::Kind::Raygen, { module, name }, {}, {}, {} }; };
		if (kernel == kExtraPrograms)
			library = pipeline_.compile({ raygen("infoRaygen"), raygen("adaptRaygen"), raygen("learnLightsRaygen") });
		else if (kernel == kPhotonPrograms)
			library = pipeline_.compile({ raygen("photonRaygen"), raygen("pathTraceRaygen") });
		else
			library = pipeline_.compile({ raygen("pmcRaygen"), raygen("pmcSumRaygen"), raygen("pmcResolveRaygen"), raygen("pathTraceRaygen") });
		return library.get();
	}

	uint32_t& convergedPixels() { return static_cast<gpu::PickResult*>(pick_.mapped())[1].objectId; }

	void linkPipeline(const GraphTable& graphs, uint32_t features, uint32_t kernels = 0)
	{
		auto part = [](const std::shared_ptr<const CompiledGraphs>& p) { return static_cast<const GraphLibrary*>(p.get()); };
		const RayTracingPipeline::Library* triangles = graphs.opacity ? part(graphs.opacity)->library.get() : triangleLibrary_.get();
		const RayTracingPipeline::Library* raygen = raygenLibrary(features).get();
		const RayTracingPipeline::Library* shared = sharedLibrary_.get();
		const RayTracingPipeline::Library* solids = graphs.solids ? part(graphs.solids)->library.get() : shared;
		const uint32_t firstSolid = graphs.solids ? 0u : 4u;
		RayTracingPipeline::Table table;
		table.raygen = { { raygen, 0 }, { raygen, 1 } };
		kernels |= kernels_;
		// Unused slots repeat the picker.
		auto program = [&](uint32_t kernel, uint32_t group) {
			table.raygen.push_back(kernels & kernel ? RayTracingPipeline::GroupReference{ kernelLibrary(kernel), group } : table.raygen[1]);
		};
		if (kernels)
		{
			for (uint32_t group : { 0u, 1u })
				program(kExtraPrograms, group);
			program(kMetropolisPrograms, 3);
			program(kPhotonPrograms, 0);
			for (uint32_t group : { 0u, 1u, 2u })
				program(kMetropolisPrograms, group);
			program(kPhotonPrograms, 1);
			program(kExtraPrograms, 2);
		}
		table.miss = { { shared, 0 }, { shared, 1 } };
		// Only queries look at the bounds of volumes, rays pass them by their mask; those records only keep the order.
		table.hit = { { triangles, 0 }, { triangles, 1 }, { shared, 2 }, { shared, 3 }, { shared, 3 }, { shared, 3 }, { solids, firstSolid }, { solids, firstSolid + 1 } };
		for (const GraphTable::Entry& entry : graphs.programs)
			table.callable.push_back({ part(entry.part)->library.get(), part(entry.part)->firstCallable + entry.callable });
		pipeline_.link(table);
		features_ = features;
		kernels_ = kernels;
	}


	// Copies one film buffer to mapped memory.
	const void* readFilm(size_t index)
	{
		const VkDeviceSize bytes = filmSizes_[index];
		if (!readback_ || readback_.size() < bytes)
		{
			readback_.reset();
			readback_ = Buffer(*device_, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, MemoryKind::Readback);
		}
		device_->submit([&](VkCommandBuffer commands) {
			VkBufferCopy region{ 0, 0, bytes };
			vkCmdCopyBuffer(commands, films_[index].handle(), readback_.handle(), 1, &region);
			memoryBarrier(commands, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
		});
		return readback_.mapped();
	}

	// Motion blur: every sample freezes the scene at one moment of the shutter. The moments
	// follow the van der Corput sequence of the sample index, so any number of samples covers
	// the shutter evenly and all devices agree.
	void applyShutterTime(uint32_t sampleIndex)
	{
		bool deforming = false;
		for (const auto& [id, g] : geometries_)
			deforming |= g.motion.keyCount > 1;
		if (!deforming && motionKeys_ < 2 && cameraKeys_.size() < 2)
			return;
		uint32_t bits = sampleIndex;
		bits = (bits << 16) | (bits >> 16);
		bits = ((bits & 0x00ff00ffu) << 8) | ((bits & 0xff00ff00u) >> 8);
		bits = ((bits & 0x0f0f0f0fu) << 4) | ((bits & 0xf0f0f0f0u) >> 4);
		bits = ((bits & 0x33333333u) << 2) | ((bits & 0xccccccccu) >> 2);
		bits = ((bits & 0x55555555u) << 1) | ((bits & 0xaaaaaaaau) >> 1);
		const float time = float(bits >> 8) * (1.0f / 16777216.0f);

		// Interpolates between keys stored one after another.
		auto blend = [time](const float* keys, size_t count, uint32_t keyCount, float* out) {
			const float position = time * float(keyCount - 1);
			const uint32_t key = std::min(uint32_t(position), keyCount - 2);
			const float f = position - float(key);
			const float* a = keys + size_t(key) * count;
			const float* b = a + count;
			for (size_t i = 0; i < count; ++i)
				out[i] = a[i] + (b[i] - a[i]) * f;
		};
		for (auto& [id, g] : geometries_)
		{
			if (g.motion.keyCount < 2)
				continue;
			GeometryData& pose = g.motion.pose;
			blend(g.motion.positions.data(), pose.positions.size(), g.motion.keyCount, pose.positions.data());
			residency_.updateBuffer(g.positions, pose.positions.data(), bytesOf(pose.positions));
			if (!g.motion.normals.empty())
			{
				blend(g.motion.normals.data(), pose.normals.size(), g.motion.keyCount, pose.normals.data());
				residency_.updateBuffer(g.normals, pose.normals.data(), bytesOf(pose.normals));
			}
			uploadBoxes(g, pose);
			builder_.refitBottomLevel(g.blas, [&] { return blasInput(g); });
		}
		if (motionKeys_ > 1)
		{
			const float position = time * float(motionKeys_ - 1);
			const uint32_t key = std::min(uint32_t(position), motionKeys_ - 2);
			const float f = position - float(key);
			const size_t stride = instances_.size() * 12;
			for (size_t i = 0; i < instances_.size(); ++i)
			{
				const float* a = key == 0 ? instances_[i].transform : motionTransforms_.data() + (key - 1) * stride + i * 12;
				const float* b = motionTransforms_.data() + size_t(key) * stride + i * 12;
				float* target = &topLevelInstances_[i].transform.matrix[0][0];
				for (int k = 0; k < 12; ++k)
					target[k] = a[k] + (b[k] - a[k]) * f;
			}
		}
		if (deforming || motionKeys_ > 1)
		{
			builder_.buildTopLevel(topLevelInstances_);
			pipeline_.bindTopLevel(builder_.topLevel());
		}
		if (cameraKeys_.size() > 1)
		{
			const float position = time * float(cameraKeys_.size() - 1);
			const size_t key = std::min(size_t(position), cameraKeys_.size() - 2);
			const float f = position - float(key);
			const gpu::CameraRecord& a = cameraKeys_[key];
			const gpu::CameraRecord& b = cameraKeys_[key + 1];
			auto mix = [f](gpu::float3 x, gpu::float3 y) {
				return gpu::float3{ x.x + (y.x - x.x) * f, x.y + (y.y - x.y) * f, x.z + (y.z - x.z) * f };
			};
			auto unit = [](gpu::float3 v) {
				const float l = std::max(std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z), 1e-20f);
				return gpu::float3{ v.x / l, v.y / l, v.z / l };
			};
			gpu::CameraRecord camera = a;
			camera.position = mix(a.position, b.position);
			camera.right = unit(mix(a.right, b.right));
			camera.up = unit(mix(a.up, b.up));
			camera.forward = unit(mix(a.forward, b.forward));
			camera.tanHalfFovX += (b.tanHalfFovX - a.tanHalfFovX) * f;
			camera.tanHalfFovY += (b.tanHalfFovY - a.tanHalfFovY) * f;
			camera.focusDistance += (b.focusDistance - a.focusDistance) * f;
			device_->upload(frame_, &camera, sizeof(camera), offsetof(gpu::FrameRecord, camera));
		}
	}

	static void memoryBarrier(VkCommandBuffer commands, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
		VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess)
	{
		VkMemoryBarrier2 barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, srcStage, srcAccess, dstStage, dstAccess };
		VkDependencyInfo info{ VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
		info.memoryBarrierCount = 1;
		info.pMemoryBarriers = &barrier;
		vkCmdPipelineBarrier2(commands, &info);
	}

	template <typename T>
	void replaceTable(Table& table, const std::vector<T>& values)
	{
		const VkDeviceSize size = bytesOf(values);
		if (size == 0)
		{
			residency_.destroy(table.id);
			table.capacity = 0;
			table.content.clear();
			return;
		}
		const auto* bytes = reinterpret_cast<const uint8_t*>(values.data());
		if (table.id && table.content.size() == size && std::memcmp(table.content.data(), bytes, size) == 0)
			return;
		table.content.clear();
		if (size <= kComparedTableSize)
			table.content.assign(bytes, bytes + size);
		if (table.id && size <= table.capacity)
		{
			residency_.updateBuffer(table.id, values.data(), size);
			return;
		}
		residency_.destroy(table.id);
		table.id = residency_.createBuffer(values.data(), size, kTable, Priority::SceneTable);
		table.capacity = size;
	}

	void uploadBoxes(Geometry& g, const GeometryData& data)
	{
		std::vector<VkAabbPositionsKHR> boxes;
		if (g.kind == gpu::kGeometryCurves)
			boxes = computeCurveBounds(data);
		else if (g.kind == gpu::kGeometrySdf)
		{
			const float* p = data.positions.data();
			boxes = { { p[0], p[1], p[2], p[4], p[5], p[6] } };
		}
		else if (g.kind == gpu::kGeometryVolume)
			boxes = { { 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f } };
		else
			return;
		if (!g.boxes || g.boxes.size() < bytesOf(boxes))
			g.boxes = Buffer(*device_, bytesOf(boxes), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
				MemoryKind::Host);
		device_->upload(g.boxes, boxes.data(), bytesOf(boxes));
	}

	BlasInput blasInput(const Geometry& g) const
	{
		BlasInput input;
		input.kind = g.kind;
		input.primitiveCount = g.record.primitiveCount;
		input.updatable = g.updatable;
		if (g.kind == gpu::kGeometryTriangles)
		{
			input.vertices = residency_.address(g.positions);
			input.vertexCount = g.vertexCount;
			input.indices = residency_.address(g.indices);
		}
		else
			input.boxes = g.boxes.address();
		return input;
	}

	void forgetSpeed() { raysPerSecond_ = slowest_ = lastSlowest_ = 0.0; }

	void buildAcceleration()
	{
		std::vector<Geometry*> pending;
		for (auto& [id, g] : geometries_)
		{
			if (g.blas && g.moved && g.updatable && g.refits < kMaxBlasRefits)
			{
				builder_.refitBottomLevel(g.blas, [&] { return blasInput(g); });
				++g.refits;
				++blasRefits_;
				g.moved = false;
				topLevelDirty_ = true;
			}
			else if (!g.blas || g.moved)
				pending.push_back(&g);
		}
		if (!pending.empty())
		{
			auto built = builder_.buildBottomLevel(pending.size(), [&](size_t i) { return blasInput(*pending[i]); });
			for (size_t i = 0; i < pending.size(); ++i)
			{
				Geometry& g = *pending[i];
				g.blas = std::move(built[i]);
				g.moved = false;
				g.refits = 0;
				if (!g.updatable)
					g.boxes.reset();
			}
			blasBuilds_ += uint32_t(pending.size());
			topLevelDirty_ = true;
		}
		if (!topLevelDirty_)
			return;

		std::vector<VkAccelerationStructureInstanceKHR>& records = topLevelInstances_;
		records.assign(instances_.size(), {});
		for (size_t i = 0; i < instances_.size(); ++i)
		{
			const InstanceData& source = instances_[i];
			VkAccelerationStructureInstanceKHR& target = records[i];
			std::memcpy(target.transform.matrix, source.transform, sizeof(source.transform));
			target.instanceCustomIndex = uint32_t(i);
			target.mask = source.mask;
			target.instanceShaderBindingTableRecordOffset = source.geometryKind * gpu::kRayTypeCount;
			target.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
			if (source.geometryKind == gpu::kGeometryTriangles && !source.cutOut)
				target.flags |= VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
			target.accelerationStructureReference = geometries_.at(source.record.geometry).blas.address();
		}
		builder_.buildTopLevel(records);
		topLevelDirty_ = false;
	}

	// Writes every table that contains device addresses. Creating a table may itself move
	// other resources, so repeat until a pass leaves all of them in place.
	void writeAddresses(gpu::FrameRecord frame)
	{
		uint64_t revision;
		do
		{
			revision = residency_.revision();
			std::vector<gpu::GeometryRecord> records(geometries_.empty() ? 0 : geometries_.rbegin()->first + 1);
			for (const auto& [id, g] : geometries_)
			{
				gpu::GeometryRecord& r = records[id] = g.record;
				r.positions = residency_.address(g.positions);
				r.indices = residency_.address(g.indices);
				r.normals = residency_.address(g.normals);
				r.uvs = residency_.address(g.uvs);
				r.materialSlots = residency_.address(g.materialSlots);
				r.density = residency_.address(g.density);
				r.temperature = residency_.address(g.temperature);
			}
			replaceTable(geometryTable_, records);
		} while (revision != residency_.revision());

		for (const auto& [slot, texture] : textures_)
			pipeline_.bindTexture(slot, residency_.view(texture.id), texture.wrap);

		frame.geometries = residency_.address(geometryTable_.id);
		frame.instances = residency_.address(instanceTable_.id);
		frame.materialTable = residency_.address(materialTable_.id);
		frame.materials = residency_.address(materials_.id);
		frame.volumes = residency_.address(volumes_.id);
		frame.lights = residency_.address(lights_.id);
		frame.punctual = residency_.address(punctual_.id);
		frame.graphParameters = residency_.address(graphParameters_.id);
		frame.sheenTable = residency_.address(sheen_);
		frame.interfaceTable = residency_.address(interface_);
		frame.environment = residency_.address(environment_.id);
		frame.spectrum = residency_.address(spectrum_);
		frame.energyTable = residency_.address(energy_);
		frame.film = films_[0].address();
		frame.albedoAov = films_[1].address();
		frame.normalAov = films_[2].address();
		frame.aovs = films_[3].address();
		frame.cryptoObject = films_[4].address();
		frame.cryptoMaterial = films_[5].address();
		frame.adaptive = films_[6].address();
		frame.photons = films_[7].address();
		frame.photonHeads = films_[8].address();
		frame.lightGroups = residency_.address(lightGroups_.id);
		frame.lightWeights = films_[12].address();
		frame.lightOdds = films_[13].address();
		frame.deep = films_[14].address();
		frame.splats = films_[9].address();
		frame.chains = films_[10].address();
		frame.chainSums = films_[11].address();
		frame.pick = pick_.address();
		lastFrame_ = frame;
		device_->upload(frame_, &frame, sizeof(frame));
	}

	std::unique_ptr<Device> device_;        // destroyed last
	ResidencyManager residency_;
	AccelerationBuilder builder_;
	uint32_t textureCapacity_;
	PipelineCache cache_;
	RayTracingPipeline pipeline_;
	std::map<uint32_t, Library> raygenLibraries_;     // by feature mask
	uint32_t features_ = 0;
	Library sharedLibrary_, triangleLibrary_;
	GraphTable graphs_;
	double submitSeconds_ = kDefaultSubmitSeconds;
	double submitOverhead_ = 0.0;
	double raysPerSecond_ = 0.0;                            // of the last pieces
	double slowest_ = 0.0, lastSlowest_ = 0.0;              // pieces of this sample and the one before
	uint32_t resumeSample_ = SPK_NONE, resumeRow_ = 0;     // where a cancelled sample goes on
	std::unique_ptr<PostProcessor> post_;
	Buffer pick_;
	Buffer frame_;
	Buffer readback_;
	uint32_t kernel_ = 0;
	uint32_t localSamples_ = 0;
	uint32_t chainCount_ = 0, mutationPasses_ = 0, warmupPasses_ = 0;
	static constexpr uint32_t kRaygenGather = gpu::kRaygenPmcResolve + 1;   // the path tracer that reads photons
	uint32_t kernels_ = 0;                      // programs in the pipeline: kExtraPrograms ...
	std::map<uint32_t, Library> kernelLibraries_;
	// Colour, albedo, normal, layers, cryptomatte x 2, sample counts, photons, their buckets, and the
	// picture, chains and sums of the Metropolis kernel, then light found and odds of AI light, and the deep image.
	static constexpr size_t kFilmCount = 15;
	std::array<Buffer, kFilmCount> films_;
	std::array<VkDeviceSize, kFilmCount> filmSizes_{};
	gpu::FrameRecord lastFrame_{};
	std::vector<gpu::CameraRecord> cameraKeys_;
	std::vector<VkAccelerationStructureInstanceKHR> topLevelInstances_;
	std::vector<float> motionTransforms_;
	uint32_t motionKeys_ = 1;
	std::map<uint32_t, Geometry> geometries_;
	std::map<uint32_t, Texture> textures_;
	std::vector<InstanceData> instances_;
	Table geometryTable_, instanceTable_, materialTable_, materials_, volumes_, lights_, punctual_, lightGroups_,
		graphParameters_, environment_;
	ResidencyManager::Id spectrum_ = 0;
	ResidencyManager::Id energy_ = 0;
	ResidencyManager::Id sheen_ = 0;
	ResidencyManager::Id interface_ = 0;
	bool topLevelDirty_ = true;
	uint32_t width_ = 0;
	uint32_t height_ = 0;
	uint32_t regionWidth_ = 0;
	uint32_t regionHeight_ = 0;
	uint32_t blasBuilds_ = 0;
	uint32_t blasRefits_ = 0;
};

} // namespace

std::vector<spkDeviceInfo> enumerateDevices()
{
	auto manager = std::make_shared<DeviceManager>(false, nullptr);
	std::vector<spkDeviceInfo> result;
	for (const GpuInfo& gpu : manager->gpus())
	{
		spkDeviceInfo info{};
		auto copy = [](char (&target)[256], const std::string& source) {
			std::memcpy(target, source.data(), std::min(source.size(), sizeof(target) - 1));
		};
		copy(info.name, gpu.name);
		copy(info.driver, gpu.driver);
		copy(info.unsupportedReason, gpu.unsupportedReason);
		info.memoryBytes = gpu.memoryBytes;
		info.supported = gpu.unsupportedReason.empty();
		info.integrated = gpu.integrated;
		result.push_back(info);
	}
	return result;
}

std::vector<std::unique_ptr<RenderBackend>> createBackends(const spkEngineDesc& desc, LogFunction log)
{
	auto manager = std::make_shared<DeviceManager>(desc.validation != 0, std::move(log));
	std::vector<uint32_t> indices(desc.devices, desc.devices + (desc.devices ? desc.deviceCount : 0));
	if (indices.empty())
		indices.push_back(manager->bestGpu());
	std::vector<std::unique_ptr<RenderBackend>> backends;
	for (uint32_t index : indices)
		backends.push_back(std::make_unique<VulkanBackend>(manager->createDevice(index, desc.background != 0), desc.deviceMemoryLimit,
			desc.pipelineCacheFile ? desc.pipelineCacheFile : ""));
	return backends;
}

} // namespace spektra::vk
