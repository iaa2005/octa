// Small scene builder on top of the public C API, shared by the tests and the demo.
#pragma once

#include "spektra/spektra.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

inline void verify(spkResult result, const char* what)
{
	if (result != SPK_OK)
		throw std::runtime_error(std::string(what) + ": " + spkGetLastError());
}
#define SPK_VERIFY(call) verify((call), #call)

struct Vec
{
	float x, y, z;
};
inline Vec operator-(Vec a, Vec b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec cross(Vec a, Vec b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
inline Vec normalize(Vec a)
{
	const float l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
	return { a.x / l, a.y / l, a.z / l };
}

struct MeshData
{
	std::vector<float> positions;
	std::vector<uint32_t> indices;
	std::vector<float> normals;
	std::vector<float> uvs;
};

inline MeshData makeSphere(uint32_t segments, uint32_t rings, bool smooth = true)
{
	MeshData m;
	for (uint32_t y = 0; y <= rings; ++y)
		for (uint32_t x = 0; x <= segments; ++x)
		{
			const float phi = 6.2831853f * float(x % segments) / float(segments);
			const float theta = 3.14159265f * float(y) / float(rings);
			m.positions.insert(m.positions.end(), { std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi) });
		}
	const uint32_t stride = segments + 1;
	for (uint32_t y = 0; y < rings; ++y)
		for (uint32_t x = 0; x < segments; ++x)
		{
			const uint32_t a = y * stride + x, b = a + 1, c = a + stride, d = c + 1;
			if (y > 0)
				m.indices.insert(m.indices.end(), { a, b, c });
			if (y + 1 < rings)
				m.indices.insert(m.indices.end(), { b, d, c });
		}
	for (uint32_t i : m.indices)
	{
		if (smooth)
			m.normals.insert(m.normals.end(), { m.positions[i * 3], m.positions[i * 3 + 1], m.positions[i * 3 + 2] });
		m.uvs.insert(m.uvs.end(), { float(i % stride) / float(segments), float(i / stride) / float(rings) });
	}
	return m;
}

// Parallelogram with corner p; the front side faces cross(u, v).
inline MeshData makeQuad(Vec p, Vec u, Vec v)
{
	MeshData m;
	m.positions = { p.x, p.y, p.z, p.x + u.x, p.y + u.y, p.z + u.z, p.x + u.x + v.x, p.y + u.y + v.y, p.z + u.z + v.z,
		p.x + v.x, p.y + v.y, p.z + v.z };
	m.indices = { 0, 1, 2, 0, 2, 3 };
	m.uvs = { 0, 0, 1, 0, 1, 1, 0, 0, 1, 1, 0, 1 };
	return m;
}

inline spkImage aovImage(spkAov aov) { return spkImage(int(SPK_IMAGE_AOV) + int(aov)); }

inline spkMaterial makeMaterial(float r, float g, float b)
{
	spkMaterial m;
	spkInitMaterial(&m);
	m.baseColor[0] = r;
	m.baseColor[1] = g;
	m.baseColor[2] = b;
	return m;
}

class Scene
{
public:
	explicit Scene(uint32_t devices = 1, uint64_t memoryLimit = 0, bool validation = false)
	{
		spkEngineDesc desc{};
		desc.apiVersion = SPK_API_VERSION;
		std::vector<uint32_t> indices;
		std::vector<spkDeviceInfo> infos(spkEnumerateDevices(nullptr, 0));
		spkEnumerateDevices(infos.data(), uint32_t(infos.size()));
		uint32_t supported = 0;
		while (supported < infos.size() && !infos[supported].supported)
			++supported;
		if (devices > 1)
		{
			indices.assign(devices, supported);
			desc.devices = indices.data();
			desc.deviceCount = devices;
		}
		desc.deviceMemoryLimit = memoryLimit;
		desc.validation = validation;
		desc.log = [](int isError, const char* message, void*) {
			if (isError || std::getenv("SPEKTRA_VERBOSE"))
				std::fprintf(stderr, "%s\n", message);
		};
		SPK_VERIFY(spkCreateEngine(&desc, &engine));
	}
	~Scene() { spkDestroyEngine(engine); }
	Scene(const Scene&) = delete;
	Scene& operator=(const Scene&) = delete;

	uint32_t mesh(const MeshData& m, bool deformable = false)
	{
		spkMeshDesc d{};
		d.positions = m.positions.data();
		d.vertexCount = uint32_t(m.positions.size() / 3);
		d.indices = m.indices.data();
		d.triangleCount = uint32_t(m.indices.size() / 3);
		d.normals = m.normals.empty() ? nullptr : m.normals.data();
		d.uvs = m.uvs.empty() ? nullptr : m.uvs.data();
		d.deformable = deformable;
		uint32_t id = 0;
		SPK_VERIFY(spkCreateMesh(engine, &d, &id));
		return id;
	}

	uint32_t material(const spkMaterial& m)
	{
		materials.push_back(m);
		return uint32_t(materials.size() - 1);
	}

	void add(uint32_t geometry, uint32_t materialIndex, Vec position = {}, Vec scale = { 1, 1, 1 }, uint32_t visibility = SPK_VISIBLE_ALL)
	{
		spkInstance i{};
		i.transform[0] = scale.x;
		i.transform[5] = scale.y;
		i.transform[10] = scale.z;
		i.transform[3] = position.x;
		i.transform[7] = position.y;
		i.transform[11] = position.z;
		i.geometry = geometry;
		i.materialOffset = materialIndex;
		i.objectId = uint32_t(instances.size());
		i.visibility = visibility;
		i.color[0] = i.color[1] = i.color[2] = 1.0f;
		i.index = uint32_t(instances.size());
		instances.push_back(i);
	}

	void commit()
	{
		SPK_VERIFY(spkSetMaterials(engine, materials.data(), uint32_t(materials.size())));
		std::vector<uint32_t> table(materials.size());
		for (uint32_t i = 0; i < table.size(); ++i)
			table[i] = i;
		SPK_VERIFY(spkSetInstances(engine, instances.data(), uint32_t(instances.size()), table.data(), uint32_t(table.size())));
	}

	void environment(float r, float g, float b)
	{
		spkEnvironment e{};
		e.color[0] = r;
		e.color[1] = g;
		e.color[2] = b;
		SPK_VERIFY(spkSetEnvironment(engine, &e));
	}

	// Right-handed look-at camera.
	static spkCamera lookAt(Vec eye, Vec target, float fovDegrees)
	{
		spkCamera c{};
		const Vec f = normalize(target - eye);
		const Vec r = normalize(cross(f, std::abs(f.y) > 0.99f ? Vec{ 0, 0, 1 } : Vec{ 0, 1, 0 }));
		const Vec u = cross(r, f);
		const float values[] = { eye.x, eye.y, eye.z, r.x, r.y, r.z, u.x, u.y, u.z, f.x, f.y, f.z };
		for (int i = 0; i < 3; ++i)
		{
			c.position[i] = values[i];
			c.right[i] = values[3 + i];
			c.up[i] = values[6 + i];
			c.forward[i] = values[9 + i];
		}
		c.projection = SPK_PERSPECTIVE;
		c.horizontalFov = fovDegrees * 3.14159265f / 180.0f;
		c.focusDistance = 1.0f;
		c.apertureTexture = SPK_NONE;
		return c;
	}

	void settings(uint32_t width, uint32_t height, uint32_t depth, uint32_t seed = 0, uint32_t aovMask = 0, bool cryptomatte = false)
	{
		spkRenderSettings s{};
		s.width = width;
		s.height = height;
		s.maxDepth = depth;
		s.rouletteDepth = 4;
		s.seed = seed;
		s.aovMask = aovMask;
		s.cryptomatte = cryptomatte;
		SPK_VERIFY(spkSetRenderSettings(engine, &s));
		pixels = size_t(width) * height;
	}

	std::vector<float> render(uint32_t samples, spkImage image = SPK_IMAGE_BEAUTY)
	{
		SPK_VERIFY(spkRender(engine, samples));
		return read(image);
	}

	std::vector<float> read(spkImage image)
	{
		std::vector<float> rgba(pixels * 4);
		SPK_VERIFY(spkReadImage(engine, image, rgba.data(), rgba.size()));
		return rgba;
	}

	spkStats stats()
	{
		spkStats s;
		SPK_VERIFY(spkGetStats(engine, &s));
		return s;
	}

	spkEngine engine = nullptr;
	std::vector<spkMaterial> materials;
	std::vector<spkInstance> instances;
	size_t pixels = 0;
};
