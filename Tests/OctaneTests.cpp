// Octane scene files: damaged input, picture decoding, and export, import, render.
#include "TestFramework.h"
#include "spektra/spektra_octane.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace
{

namespace fs = std::filesystem;

std::string folder()
{
	const fs::path path = fs::temp_directory_path() / "spektra_octane_tests";
	fs::create_directories(path);
	return path.string();
}

std::vector<uint8_t> readFile(const std::string& path)
{
	std::ifstream file(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
}

void writeFile(const std::string& path, const void* data, size_t size)
{
	std::ofstream(path, std::ios::binary).write(static_cast<const char*>(data), std::streamsize(size));
}

bool opens(const std::string& path)
{
	spkOctaneScene scene = nullptr;
	const spkResult result = spkOctaneOpen(path.c_str(), &scene);
	spkOctaneClose(scene);
	return result == SPK_OK;
}

void testDamagedFiles()
{
	const std::string path = folder() + "/broken.ocs";
	const std::string good = "<OCS2 version='14010002'><graph id='1' type='4'><node id='2' type='56' name='T'/></graph></OCS2>";
	const std::pair<const char*, std::string> cases[] = { { "empty file is rejected", "" }, { "text is rejected", "hello" },
		{ "open element is rejected", "<OCS2><graph>" }, { "crossed elements are rejected", "<OCS2><a><b></a></b></OCS2>" },
		{ "missing quote is rejected", "<OCS2 version='1><graph/></OCS2>" }, { "other roots are rejected", "<scene/>" },
		{ "scene without target is rejected", "<OCS2 version='1'/>" }, { "unknown entity is rejected", "<OCS2 a='&bogus;'/>" },
		{ "deep nesting is rejected", [] { std::string s; for (int i = 0; i < 200000; ++i) s += "<a>"; return s; }() } };
	for (const auto& [name, text] : cases)
	{
		writeFile(path, text.data(), text.size());
		expect(!opens(path), name, 0, 0);
	}
	writeFile(path, good.data(), good.size());
	expect(opens(path), "minimal scene opens", 1, 1);
	// Connections in a circle must end.
	const std::string circle = "<OCS2 version='14010002'><graph id='1' type='4'><node id='2' type='56'><pin name='mesh' connect='3'/></node>"
		"<node id='3' type='4'><pin name='geometry' connect='4'/></node><node id='4' type='30001'><pin name='input' connect='5'/></node>"
		"<node id='5' type='30001'><pin name='input' connect='4'/></node><node id='6' type='3'><pin name='Input 1' connect='6'/></node></graph></OCS2>";
	writeFile(path, circle.data(), circle.size());
	expect(opens(path), "circular connections end", 1, 1);
}

void testExr()
{
	for (const char* name : { "none", "rle", "zips", "zip" })
	{
		const std::vector<uint8_t> bytes = readFile(std::string(SPEKTRA_TEST_DATA) + "/" + name + ".exr");
		spkTextureDesc desc{};
		SPK_VERIFY(spkDecodeImage(bytes.data(), bytes.size(), &desc));
		double error = desc.width == 40 && desc.height == 19 && desc.format == SPK_TEXTURE_RGBA32F ? 0.0 : 1e9;
		const float* p = static_cast<const float*>(desc.pixels);
		for (int y = 0; y < 19 && error < 1e9; ++y)
			for (int x = 0; x < 40; ++x, p += 4)
				error = std::max({ error, std::abs(p[0] - x / 8.0), std::abs(p[1] - y / 4.0), std::abs(p[2] - double(x * y % 7)), std::abs(p[3] - 1.0) });
		spkFreePixels(desc.pixels);
		expectNear((std::string("EXR compression ") + name).c_str(), error, 0, 1e-6);
		uint32_t survived = 0;
		for (size_t size = 0; size < bytes.size(); size += 37)
		{
			spkTextureDesc partial{};
			if (spkDecodeImage(bytes.data(), size, &partial) == SPK_OK)
			{
				spkFreePixels(partial.pixels);
				++survived;
			}
		}
		expect(survived == 0, "truncated EXR is rejected", survived, 0);
	}
}

// A room with every exported kind of material.
struct Sample
{
	std::vector<MeshData> geometry;
	std::vector<spkMeshDesc> meshes;
	std::vector<spkMaterial> materials;
	std::vector<spkOctaneInstance> instances;
	std::vector<uint32_t> table;
	std::vector<uint8_t> picture;
	spkOctaneImage image{};
	std::vector<spkNode> nodes;
	std::vector<spkPinLink> links;
	spkGraph graph{};
	std::vector<spkNode> mixNodes;
	spkPinLink mixLink{ SPK_PIN_MIX_AMOUNT, 0 };
	spkGraph mixGraph{};
	spkOctaneView view{};
	spkOctaneExport contents{};

	void place(uint32_t mesh, const spkMaterial& material, const float (&transform)[12])
	{
		spkOctaneInstance i{};
		std::copy(transform, transform + 12, i.transform);
		i.mesh = mesh;
		i.materialOffset = uint32_t(table.size());
		instances.push_back(i);
		table.push_back(uint32_t(materials.size()));
		materials.push_back(material);
	}

	Sample()
	{
		geometry = { makeQuad({ -1, 0, 1 }, { 2, 0, 0 }, { 0, 0, -2 }), makeSphere(24, 12, true) };
		for (const MeshData& g : geometry)
		{
			spkMeshDesc d{};
			d.positions = g.positions.data();
			d.vertexCount = uint32_t(g.positions.size() / 3);
			d.indices = g.indices.data();
			d.triangleCount = uint32_t(g.indices.size() / 3);
			d.normals = g.normals.empty() ? nullptr : g.normals.data();
			d.uvs = g.uvs.data();
			meshes.push_back(d);
		}
		// Binary PPM is not a Windows codec, so the picture is an HDR file with flat pixels.
		const std::string header = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 2 +X 4\n";
		picture.assign(header.begin(), header.end());
		for (int i = 0; i < 8; ++i)
			for (int v : { i % 2 ? 220 : 30, i < 4 ? 200 : 60, 90, 128 })
				picture.push_back(uint8_t(v));
		image = { "checker.hdr", picture.data(), picture.size(), 1, SPK_WRAP_REPEAT };

		spkMaterial floor = makeMaterial(0.8f, 0.8f, 0.8f);
		for (float& v : floor.specular)
			v = 0;
		floor.ior = 1;
		nodes.resize(2);
		spkInitNode(&nodes[0], SPK_NODE_IMAGE);
		nodes[0].texture = 0;
		nodes[0].inputs[1].value[0] = 2;
		nodes[0].inputs[1].value[1] = 3;
		spkInitNode(&nodes[1], SPK_NODE_MULTIPLY);
		nodes[1].inputs[0].node = 0;
		for (int i = 0; i < 3; ++i)
			nodes[1].inputs[1].value[i] = i == 0 ? 1.0f : 0.7f;
		links = { { SPK_PIN_BASE_COLOR, 1 } };
		graph = { nodes.data(), 2, links.data(), 1 };
		floor.graph = &graph;
		place(0, floor, { 4, 0, 0, 0, 0, 4, 0, 0, 0, 0, 4, 0 });

		spkMaterial lamp = makeMaterial(0, 0, 0);
		for (float& v : lamp.specular)
			v = 0;
		lamp.ior = 1;
		lamp.emission[0] = 6;
		lamp.emission[1] = 5;
		lamp.emission[2] = 3;
		lamp.flags |= SPK_MATERIAL_EMIT_FRONT;
		place(0, lamp, { 1, 0, 0, 0.5f, 0, -1, 0, 4, 0, 0, -1, 0 });

		spkMaterial plastic = makeMaterial(0.7f, 0.1f, 0.1f);
		plastic.roughness = 0.2f;
		plastic.ior = 1.5f;
		// Rotated about all axes with different scales.
		const float c = std::cos(0.7f), s = std::sin(0.7f);
		place(1, plastic, { 0.6f * c, -0.3f * s, 0, -1.6f, 0.6f * s * c, 0.3f * c * c, -0.5f * s, 0.7f, 0.6f * s * s, 0.3f * c * s, 0.5f * c, 0.3f });

		spkMaterial metal = makeMaterial(0.9f, 0.7f, 0.3f);
		metal.metallic = 1;
		metal.roughness = 0.3f;
		place(1, metal, { 0.6f, 0, 0, 0, 0, 0.6f, 0, 0.6f, 0, 0, 0.6f, -0.8f });

		spkMaterial glass = makeMaterial(0.9f, 1.0f, 0.9f);
		glass.transmission = 1;
		glass.ior = 1.5f;
		glass.flags |= SPK_MATERIAL_TINT;
		place(1, glass, { 0.6f, 0, 0, 1.5f, 0, 0.6f, 0, 0.6f, 0, 0, 0.6f, 0.3f });

		// A mix whose amount comes from a texture.
		spkMaterial blue = makeMaterial(0.1f, 0.2f, 0.8f), mix;
		blue.roughness = 0.1f;
		spkInitMaterial(&mix);
		mix.mixFirst = uint32_t(materials.size());
		mix.mixSecond = 3;              // the metal above
		mix.mixAmount = 0.4f;
		materials.push_back(blue);
		mixNodes.resize(1);
		spkInitNode(&mixNodes[0], SPK_NODE_IMAGE);
		mixNodes[0].texture = 0;
		mixGraph = { mixNodes.data(), 1, &mixLink, 1 };
		mix.graph = &mixGraph;
		place(1, mix, { 0.5f, 0, 0, 0.1f, 0, 0.5f, 0, 0.5f, 0, 0, 0.5f, 1.2f });

		view.camera = Scene::lookAt({ 0, 2.5f, 6 }, { 0, 0.6f, 0 }, 45);
		view.camera.focusDistance = 6;
		view.camera.lensRadius = 0.05f;
		view.hasCamera = 1;
		view.environmentImage = SPK_NONE;
		for (float& v : view.environmentColor)
			v = 0.4f;
		view.width = 160;
		view.height = 100;
		view.samples = 77;
		view.maxDepth = 6;
		spkInitPostSettings(&view.post);
		view.post.exposure = 1.25f;
		contents = { materials.data(), nullptr, uint32_t(materials.size()), meshes.data(), nullptr, uint32_t(meshes.size()), instances.data(),
			uint32_t(instances.size()), table.data(), uint32_t(table.size()), &image, 1, &view };
	}
};

std::vector<float> renderFile(const std::string& path, uint32_t width, uint32_t height, uint32_t samples, spkOctaneView* view = nullptr, uint32_t target = 0)
{
	spkOctaneScene file = nullptr;
	SPK_VERIFY(spkOctaneOpen(path.c_str(), &file));
	if (target)
		SPK_VERIFY(spkOctaneSelectTarget(file, target));
	Scene s;
	SPK_VERIFY(spkOctaneLoad(file, s.engine));
	spkOctaneView v;
	SPK_VERIFY(spkOctaneGetView(file, &v));
	spkOctaneInfo info;
	SPK_VERIFY(spkOctaneGetInfo(file, &info));
	for (uint32_t i = 0; i < info.warningCount; ++i)
		std::printf("    note: %s\n", spkOctaneGetWarning(file, i));
	spkOctaneClose(file);
	if (view)
		*view = v;
	s.settings(width, height, v.maxDepth);
	return s.render(samples);
}

// Renders exported contents without a file in between.
std::vector<float> renderContents(const spkOctaneExport& c, uint32_t samples)
{
	Scene s;
	std::vector<uint32_t> meshes, textures;
	std::vector<spkTextureDesc> pictures;
	for (uint32_t i = 0; i < c.imageCount; ++i)
	{
		SPK_VERIFY(spkDecodeImage(c.images[i].bytes, c.images[i].size, &pictures.emplace_back()));
		SPK_VERIFY(spkCreateTexture(s.engine, &pictures.back(), &textures.emplace_back()));
	}
	for (uint32_t i = 0; i < c.meshCount; ++i)
		SPK_VERIFY(spkCreateMesh(s.engine, &c.meshes[i], &meshes.emplace_back()));
	std::vector<spkMaterial> materials(c.materials, c.materials + c.materialCount);
	std::vector<std::vector<spkNode>> nodes(materials.size());
	std::vector<spkGraph> graphs(materials.size());
	for (size_t i = 0; i < materials.size(); ++i)
		if (const spkGraph* g = materials[i].graph)
		{
			nodes[i].assign(g->nodes, g->nodes + g->nodeCount);
			for (spkNode& n : nodes[i])
				if (n.texture != SPK_NONE)
					n.texture = textures[n.texture];
			graphs[i] = *g;
			graphs[i].nodes = nodes[i].data();
			materials[i].graph = &graphs[i];
		}
	SPK_VERIFY(spkSetMaterials(s.engine, materials.data(), uint32_t(materials.size())));
	std::vector<spkInstance> instances;
	for (uint32_t k = 0; k < c.instanceCount; ++k)
	{
		const spkOctaneInstance& source = c.instances[k];
		spkInstance i{};
		std::copy(source.transform, source.transform + 12, i.transform);
		i.geometry = meshes[source.mesh];
		const spkOctaneDisplacement* d = c.displacements ? &c.displacements[c.materialTable[source.materialOffset]] : nullptr;
		if (d && d->image != SPK_NONE)
		{
			const spkTextureDesc& picture = pictures[d->image];
			const spkDisplacement values{ picture.pixels, picture.width, picture.height, picture.format, SPK_WRAP_REPEAT, { d->scale[0], d->scale[1] },
				{ d->offset[0], d->offset[1] }, d->rotation, d->invert, d->height, d->midLevel, d->levelOfDetail };
			const spkDisplacement* slot = &values;
			spkMeshDesc result{};
			SPK_VERIFY(spkDisplaceMesh(&c.meshes[source.mesh], &slot, 1, 8000000, nullptr, &result, nullptr, nullptr));
			SPK_VERIFY(spkCreateMesh(s.engine, &result, &i.geometry));
			spkFreeMesh(&result);
		}
		i.materialOffset = source.materialOffset;
		i.objectId = i.index = uint32_t(instances.size());
		i.visibility = SPK_VISIBLE_ALL;
		i.color[0] = i.color[1] = i.color[2] = 1;
		instances.push_back(i);
	}
	for (const spkTextureDesc& picture : pictures)
		spkFreePixels(picture.pixels);
	SPK_VERIFY(spkSetInstances(s.engine, instances.data(), uint32_t(instances.size()), c.materialTable, c.materialTableCount));
	SPK_VERIFY(spkSetCamera(s.engine, &c.view->camera));
	s.environment(c.view->environmentColor[0], c.view->environmentColor[1], c.view->environmentColor[2]);
	s.settings(c.view->width, c.view->height, c.view->maxDepth);
	return s.render(samples);
}

double relativeDifference(const std::vector<float>& image, const std::vector<float>& reference)
{
	double difference = 0, total = 0;
	for (size_t i = 0; i < image.size(); ++i)
		if (i % 4 != 3)
		{
			difference += std::abs(image[i] - reference[i]);
			total += reference[i];
		}
	return difference / total;
}

void checkTextureRoundTrip(std::vector<spkNode> nodes, spkNodeType expected, uint32_t variant = 0)
{
	Sample sample;
	spkPinLink pin{ SPK_PIN_BASE_COLOR, 0 };
	spkGraph graph{ nodes.data(), uint32_t(nodes.size()), &pin, 1 };
	sample.materials[0].graph = &graph;
	const std::string path = folder() + "/texture.orbx";
	SPK_VERIFY(spkOctaneSave(path.c_str(), &sample.contents));
	spkOctaneScene scene = nullptr;
	SPK_VERIFY(spkOctaneOpen(path.c_str(), &scene));
	spkMaterial material;
	SPK_VERIFY(spkOctaneGetMaterial(scene, 1, &material, nullptr));
	bool found = false;
	if (material.graph)
		for (uint32_t i = 0; i < material.graph->nodeCount; ++i)
		{
			const auto& n = material.graph->nodes[i];
			if (n.type == expected && n.variant == variant)
				found = expected != SPK_NODE_IMAGE_TILES || (n.tileCount == 1 && material.graph->nodes[n.firstTile].variant == 12);
		}
	spkOctaneClose(scene);
	expect(found, "texture survived ORBX", expected, variant);
}

// Materials that need the universal type, a displaced surface and the texture operators.
void testUniversalRoundTrip()
{
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_INSTANCE_HIGHLIGHT);
		texture.variant = 37;
		checkTextureRoundTrip({ texture }, SPK_NODE_INSTANCE_HIGHLIGHT, 37);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_VORONOI);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_VORONOI, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_VORONOI);
		texture.variant = 1;
		checkTextureRoundTrip({ texture }, SPK_NODE_VORONOI, 1);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_VORONOI);
		texture.variant = 2;
		checkTextureRoundTrip({ texture }, SPK_NODE_VORONOI, 2);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_C4D_NOISE);
		texture.variant = 29;
		checkTextureRoundTrip({ texture }, SPK_NODE_C4D_NOISE, 29);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_COSINE_MIX);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_COSINE_MIX, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_RAY_SWITCH);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_RAY_SWITCH, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_CHANNEL_PICK);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_CHANNEL_PICK, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_CHANNEL_MERGE);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_CHANNEL_MERGE, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_CHANNEL_INVERT);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_CHANNEL_INVERT, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_CURVATURE);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_CURVATURE, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_SINE_WAVE);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_SINE_WAVE, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_IMAGE_ADJUSTMENT);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_IMAGE_ADJUSTMENT, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_RIDGED_FRACTAL);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_RIDGED_FRACTAL, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_CHECKS);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_CHECKS, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_POLYGON_SIDE);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_POLYGON_SIDE, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_W_COORDINATE);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_W_COORDINATE, 0);
	}
	{
		spkNode texture;
		spkInitNode(&texture, SPK_NODE_OUTPUT_TINT);
		texture.variant = 0;
		checkTextureRoundTrip({ texture }, SPK_NODE_OUTPUT_TINT, 0);
	}
	spkNode grid, tile;
	spkInitNode(&grid, SPK_NODE_IMAGE_TILES);
	spkInitNode(&tile, SPK_NODE_IMAGE);
	grid.firstTile = grid.tileCount = 1;
	tile.texture = 0;
	tile.variant = 12;
	checkTextureRoundTrip({ grid, tile }, SPK_NODE_IMAGE_TILES);
	Sample s;
	s.instances.clear();
	s.table.clear();
	s.materials.clear();
	std::vector<std::vector<spkNode>> nodes;
	std::vector<std::vector<spkPinLink>> links;
	std::vector<spkGraph> graphs(8);
	nodes.reserve(8);
	links.reserve(8);
	auto node = [](std::vector<spkNode>& list, spkNodeType type) -> spkNode& {
		spkInitNode(&list.emplace_back(), type);
		return list.back();
	};
	auto attach = [&](spkMaterial& m, std::vector<spkNode> list, std::vector<spkPinLink> pins) {
		nodes.push_back(std::move(list));
		links.push_back(std::move(pins));
		spkGraph& g = graphs[nodes.size() - 1];
		g = { nodes.back().data(), uint32_t(nodes.back().size()), links.back().data(), uint32_t(links.back().size()) };
		m.graph = &g;
	};

	spkMaterial relief = makeMaterial(0.7f, 0.6f, 0.5f);
	relief.roughness = 0.5f;
	s.place(0, relief, { 4, 0, 0, 0, 0, 1, 0, 0, 0, 0, 4, 0 });
	spkMaterial coated = makeMaterial(0.6f, 0.05f, 0.05f);
	coated.roughness = 0.6f;
	coated.coat = 1;
	coated.coatRoughness = 0.05f;
	coated.coatIor = 1.7f;
	s.place(1, coated, { 0.55f, 0, 0, -1.8f, 0, 0.55f, 0, 1.0f, 0, 0, 0.55f, 0.6f });
	spkMaterial alloy = makeMaterial(0.8f, 0.6f, 0.2f);
	alloy.metallic = 0.5f;
	alloy.roughness = 0.25f;
	alloy.ior = 1.8f;
	s.place(1, alloy, { 0.55f, 0, 0, -0.6f, 0, 0.55f, 0, 1.0f, 0, 0, 0.55f, 0.6f });
	spkMaterial milky = makeMaterial(0.2f, 0.5f, 0.8f);
	milky.transmission = 0.6f;
	milky.roughness = 0.1f;
	milky.ior = 1.4f;
	s.place(1, milky, { 0.55f, 0, 0, 0.6f, 0, 0.55f, 0, 1.0f, 0, 0, 0.55f, 0.6f });
	spkMaterial glowing = makeMaterial(0.1f, 0.1f, 0.1f);
	glowing.emission[0] = 1.5f;
	glowing.emission[1] = 0.8f;
	glowing.emission[2] = 0.3f;
	glowing.roughness = 0.1f;
	glowing.flags |= SPK_MATERIAL_EMIT_FRONT;
	s.place(1, glowing, { 0.55f, 0, 0, 1.8f, 0, 0.55f, 0, 1.0f, 0, 0, 0.55f, 0.6f });

	// 1 - clamp(picture + 0.1, 0.2, 0.7), then a gradient, and a falloff in the coating.
	spkMaterial woven = makeMaterial(1, 1, 1);
	{
		std::vector<spkNode> n;
		node(n, SPK_NODE_IMAGE).texture = 0;
		spkNode& add = node(n, SPK_NODE_ADD);
		add.inputs[0].node = 0;
		for (int i = 0; i < 3; ++i)
			add.inputs[1].value[i] = 0.1f;
		spkNode& clamp = node(n, SPK_NODE_CLAMP);
		clamp.inputs[0].node = 1;
		for (int i = 0; i < 3; ++i)
		{
			clamp.inputs[1].value[i] = 0.2f;
			clamp.inputs[2].value[i] = 0.7f;
		}
		node(n, SPK_NODE_INVERT).inputs[0].node = 2;
		static const float stops[] = { 0, 0.1f, 0.2f, 0.6f, 0.55f, 0.8f, 0.1f, 0.3f, 1, 0.9f, 0.7f, 0.1f };
		spkNode& gradient = node(n, SPK_NODE_GRADIENT);
		gradient.inputs[0].node = 3;
		gradient.stops = stops;
		gradient.stopCount = 3;
		spkNode& falloff = node(n, SPK_NODE_FALLOFF);
		for (int i = 0; i < 3; ++i)
			falloff.inputs[2].value[i] = 3;
		attach(woven, n, { { SPK_PIN_BASE_COLOR, 4 }, { SPK_PIN_COAT, 5 } });
	}
	s.place(1, woven, { 0.7f, 0, 0, 0, 0, 0.7f, 0, 1.2f, 0, 0, 0.7f, -1.0f });

	std::vector<spkOctaneDisplacement> displacements(s.materials.size(), { SPK_NONE });
	displacements[0] = { 0, { 2, 3 }, { 0.1f, 0.2f }, 0.3f, 1, 1.5f, 0.4f, 256 };
	s.contents.materials = s.materials.data();
	s.contents.materialCount = uint32_t(s.materials.size());
	s.contents.instances = s.instances.data();
	s.contents.instanceCount = uint32_t(s.instances.size());
	s.contents.materialTable = s.table.data();
	s.contents.materialTableCount = uint32_t(s.table.size());
	s.contents.displacements = displacements.data();
	const auto reference = renderContents(s.contents, 256);
	const std::string path = folder() + "/universal.orbx";
	SPK_VERIFY(spkOctaneSave(path.c_str(), &s.contents));
	const auto image = renderFile(path, 160, 100, 256);
	dumpImage("octane_universal_reference", reference, 160);
	dumpImage("octane_universal", image, 160);
	expect(relativeDifference(image, reference) < 0.02, "universal materials and displacement survive", relativeDifference(image, reference), 0);
	// The comparison must be able to fail: the relief has to matter.
	s.contents.displacements = nullptr;
	expect(relativeDifference(renderContents(s.contents, 256), reference) > 0.04, "the relief is visible", relativeDifference(renderContents(s.contents, 256), reference), 0.04);

	spkOctaneScene scene = nullptr;
	SPK_VERIFY(spkOctaneOpen(path.c_str(), &scene));
	spkOctaneInfo info;
	SPK_VERIFY(spkOctaneGetInfo(scene, &info));
	expect(info.warningCount == 0, "nothing was approximated", info.warningCount, 0);
	spkOctaneDisplacement d{};
	SPK_VERIFY(spkOctaneGetDisplacement(scene, 1, &d));
	expectNear("displacement height", d.height, 1.5, 1e-6);
	expectNear("displacement mid level", d.midLevel, 0.4, 1e-6);
	expectNear("displacement rotation", d.rotation, 0.3, 1e-5);
	expectNear("displacement offset", d.offset[1], 0.2, 1e-5);
	expect(d.levelOfDetail == 256 && d.invert == 1, "displacement detail and inversion", d.levelOfDetail, 256);
	spkOctaneClose(scene);
}

// Pins as Octane itself names them; the numbers are the types of OTOY's public list.
spkMaterial readPins(const std::string& pins, uint32_t& warnings, const char* type = "130")
{
	const std::string text = std::string("<OCS2 version='14010002'><graph id='1' type='4'><node id='2' type='56' name='T'><pin name='mesh'><node id='3' type='1'>"
		"<attr name='filename' type='11'>pins.obj</attr><pin name='a'><node id='4' type='") + type + "' name='M'>" + pins + "</node></pin></node></pin></node></graph></OCS2>";
	const std::string mesh = "v 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl a\nf 1 2 3\n", path = folder() + "/pins.ocs";
	writeFile(folder() + "/pins.obj", mesh.data(), mesh.size());
	writeFile(path, text.data(), text.size());
	spkOctaneScene scene = nullptr;
	SPK_VERIFY(spkOctaneOpen(path.c_str(), &scene));
	spkMaterial m;
	SPK_VERIFY(spkOctaneGetMaterial(scene, 1, &m, nullptr));
	spkOctaneInfo info;
	SPK_VERIFY(spkOctaneGetInfo(scene, &info));
	warnings = info.warningCount;
	spkOctaneClose(scene);
	m.graph = nullptr;
	return m;
}

void testUniversalPins()
{
	auto read = [](const std::string& pins, uint32_t& warnings, const char* type = "130") { return readPins(pins, warnings, type); };
	auto number = [](const char* name, const char* v) { return std::string("<pin name='") + name + "'><node id='9' type='6'><attr name='value' type='8'>" + v + " 0 0</attr></node></pin>"; };
	auto color = [](const char* name, const char* v) { return std::string("<pin name='") + name + "'><node id='9' type='33'><attr name='value' type='8'>" + v + "</attr></node></pin>"; };
	auto choice = [](const char* name, const char* v) { return std::string("<pin name='") + name + "'><node id='9' type='57'><attr name='value' type='2'>" + v + "</attr></node></pin>"; };
	uint32_t warnings = 0;
	spkMaterial m = read(number("index", "0.2") + number("index4", "1.33") + number("coatingIndex", "1.8") + color("coating", "1 1 1"), warnings);
	expectNear("the dielectric index is the fourth", m.ior, 1.33, 1e-6);
	expectNear("coating index", m.coatIor, 1.8, 1e-6);
	expect(warnings == 0, "no warnings for plain pins", warnings, 0);
	m = read("", warnings);
	expectNear("default roughness", m.roughness, 0.0632, 1e-6);
	expectNear("default index", m.ior, 1.5, 1e-6);
	m = read(color("transmission", "1 0.5 0.25") + choice("transmissionType", "0"), warnings);
	expect(m.transmission == 1 && (m.flags & SPK_MATERIAL_TINT) && m.baseColor[1] == 0.5f, "specular transmission", m.transmission, 1);
	m = read(color("transmission", "1 0.5 0.25") + choice("transmissionType", "3"), warnings);
	expect(m.transmission == 0 && (m.flags & SPK_MATERIAL_THIN_WALL), "thin diffuse transmission", m.transmission, 0);
	expectNear("light divided by albedo and transmission", m.diffuseTransmission, 1 / 1.7, 1e-5);
	m = read(color("transmission", "0.2 0.4 0.1") + color("albedo", "0.3 0.1 0.2") + choice("transmissionType", "1"), warnings);
	expectNear("dim bodies keep their albedo", m.baseColor[0] * (1 - m.diffuseTransmission), 0.3, 1e-5);
	expectNear("dim bodies keep their transmission", m.diffuseTransmissionColor[1] * m.diffuseTransmission, 0.4, 1e-5);
	m = read(color("transmission", "0.8 0.8 0.8") + color("albedo", "0 0 0") + choice("transmissionType", "2"), warnings);
	expect(m.transmission == 1 && m.baseColor[0] == 0.8f, "thin wall without a body", m.baseColor[0], 0.8);
	// Gold, from OTOY's Universal Material Starter Set.
	auto index = [](const char* name, const char* v) { return std::string("<pin name='") + name + "'><node id='9' type='6'><attr name='value' type='8'>" + v + " 0</attr></node></pin>"; };
	m = read(color("albedo", "0 0 0") + number("metallic", "1") + number("specular", "1") + choice("metallicMode", "2") + index("index", "0.183 3.424") + index("index2", "0.421 2.346")
		+ index("index3", "1.373 1.77"), warnings);
	expectNear("red of gold from its index", m.baseColor[0], 0.9442, 0.001);
	expectNear("blue of gold from its index", m.baseColor[2], 0.3733, 0.001);
	m = read(number("dispersion_coefficient_B", "30") + choice("dispersionMode", "1"), warnings);
	expectNear("Abbe number", m.dispersion, spkDispersionFromAbbe(1.5f, 30), 1e-7);
	m = read(number("dispersion_coefficient_B", "0.01"), warnings);
	expectNear("Cauchy coefficient of older files", m.dispersion, 0.01, 1e-7);
	m = read(color("specular", "0.9 0.6 0.2") + number("roughness", "0.3"), warnings, "120");
	expect(m.metallic == 1 && m.baseColor[1] == 0.6f && m.roughness == 0.3f && warnings == 0, "metallic material", m.baseColor[1], 0.6);
}

void testSpecial()
{
	Sample sample;
	sample.contents.instanceCount = 1;
	sample.contents.materialTableCount = 1;
	const auto path = folder() + "/special.orbx";
	auto roundTrip = [&](const std::vector<spkMaterial>& materials, auto check) {
		sample.table[0] = uint32_t(materials.size() - 1);
		sample.contents.materials = materials.data();
		sample.contents.materialCount = uint32_t(materials.size());
		SPK_VERIFY(spkOctaneSave(path.c_str(), &sample.contents));
		spkOctaneScene scene = nullptr;
		SPK_VERIFY(spkOctaneOpen(path.c_str(), &scene));
		auto get = [&](uint32_t id) {
			spkMaterial m{};
			SPK_VERIFY(spkOctaneGetMaterial(scene, id, &m, nullptr));
			return m;
		};
		const spkOctaneInstance* instances;
		const uint32_t* table;
		uint32_t count;
		SPK_VERIFY(spkOctaneGetInstances(scene, &instances, &table, &count));
		if (!count || !instances || !table || instances[0].materialOffset >= count)
		{
			spkOctaneClose(scene);
			throw std::runtime_error("missing special material assignment");
		}
		const auto root = get(table[instances[0].materialOffset]);
		expectNear("special material kind", root.kind, materials.back().kind, 0);
		check(root, get);
		spkOctaneInfo info;
		SPK_VERIFY(spkOctaneGetInfo(scene, &info));
		expectNear("special import warnings", info.warningCount, 0, 0);
		spkOctaneClose(scene);
	};
	auto rgb = [](const char* label, const float* a, const float* b) {
		double error = 0;
		for (int i = 0; i < 3; ++i)
			error = std::max(error, std::abs(double(a[i]) - b[i]));
		expectNear(label, error, 0, 0.001);
	};
	spkMaterial m = makeMaterial(0.2f, 0.4f, 0.8f);
	m.specular[1] = 0.37f;
	m.roughness = 0.23f;
	m.ior = 1.61f;
	m.azimuthalRoughness = 0.47f;
	m.cuticleTilt = 0.062f;
	m.outlineColor[2] = 0.72f;
	m.outlineThickness = 0.08f;
	for (auto kind : { SPK_KIND_HAIR, SPK_KIND_TOON })
		for (uint32_t mode : { 0u, 1u })
		{
			m.kind = kind;
			m.toonLights = mode;
			m.melanin = mode ? 0.4f : -1;
			m.pheomelanin = mode ? 0.7f : -1;
			roundTrip({ m }, [&](const auto& a, auto) {
				rgb("albedo", a.baseColor, m.baseColor);
				rgb("specular", a.specular, m.specular);
				expectNear("roughness", a.roughness, m.roughness, 0.001);
				if (kind == SPK_KIND_HAIR)
				{
					expectNear("melanin", a.melanin, m.melanin, 0.001);
					expectNear("pheomelanin", a.pheomelanin, m.pheomelanin, 0.001);
					expectNear("azimuthal roughness", a.azimuthalRoughness, m.azimuthalRoughness, 0.001);
					expectNear("cuticle radians", a.cuticleTilt, m.cuticleTilt, 0.001);
					expectNear("hair IOR", a.ior, m.ior, 0.001);
				}
				else
				{
					rgb("outline", a.outlineColor, m.outlineColor);
					expectNear("width", a.outlineThickness, m.outlineThickness, 0.001);
					expectNear("toon lights", a.toonLights, mode, 0);
				}
			});
		}
	for (auto kind : { SPK_KIND_PORTAL, SPK_KIND_SHADOW_CATCHER })
	{
		m.kind = kind;
		roundTrip({ m }, [&](const auto& a, auto) { expectNear("no mix", a.mixFirst, SPK_NONE, 0); });
	}
	m.kind = SPK_KIND_CLIPPING;
	m.priority = 73;
	m.mixFirst = 0;
	const auto cut = makeMaterial(0.12f, 0.33f, 0.57f);
	roundTrip({ cut, m }, [&](const auto& a, auto get) {
		expectNear("clipping priority", a.priority, m.priority, 0);
		expectNear("cut is not a mix", a.mixSecond, SPK_NONE, 0);
		rgb("cut material", get(a.mixFirst).baseColor, cut.baseColor);
	});
	m = cut;
	m.ior = m.transmission = 1;
	m.opacity = m.roughness = 0;
	roundTrip({ m }, [&](const auto& a, auto) {
		expectNear("null opacity", a.opacity, 0, 0.001);
		expectNear("null transmission", a.transmission, 1, 0.001);
		expectNear("null IOR", a.ior, 1, 0.001);
		expectNear("null roughness", a.roughness, 0, 0.001);
	});
	m.opacity = 1;
	m.transmissionDepth = 0.7f;
	m.transmissionColor[0] = 0.46f;
	roundTrip({ m }, [&](const auto& a, auto) {
		expectNear("null with medium", a.opacity, 1, 0.001);
		expectNear("null absorption depth", a.transmissionDepth, m.transmissionDepth, 0.001);
		rgb("null absorption", a.transmissionColor, m.transmissionColor);
	});
	uint32_t warnings = 0;
	m = readPins("<pin name='base'><node type='31'><attr name='value'>0.5</attr></node></pin>"
		"<pin name='baseColor'><node type='33'><attr name='value'>0.8 0.3 0.2</attr></node></pin>"
		"<pin name='specular'><node type='31'><attr name='value'>0.4</attr></node></pin>"
		"<pin name='specularColor'><node type='33'><attr name='value'>0.1 0.6 0.3</attr></node></pin>"
		"<pin name='coating'><node type='31'><attr name='value'>0.8</attr></node></pin>"
		"<pin name='coatingColor'><node type='33'><attr name='value'>0.3 0.5 0.8</attr></node></pin>", warnings, "277");
	expectNear("standard base weight", m.baseColor[0], 0.4, 0.001);
	expectNear("standard specular weight", m.specular[1], 0.24, 0.001);
	roundTrip({ m }, [&](const auto& a, auto) {
		rgb("standard base", a.baseColor, m.baseColor);
		rgb("standard specular", a.specular, m.specular);
		rgb("standard coat", a.coatColor, m.coatColor);
		expectNear("standard coat weight", a.coat, m.coat, 0.001);
	});

	for (int variant : { 0, 1, 2 })
	{
		const bool layered = variant != 0;
		std::vector<spkMaterial> chain{ cut };
		for (int i = 0; i < 3; ++i)
		{
			auto top = makeMaterial(0.2f * float(i + 1), 0.25f, 0.4f);
			std::copy_n(top.baseColor, 3, top.specular);
			top.metallic = variant == 1 && i == 0 ? 1.0f : 0.0f;
			chain.push_back(top);
			auto mix = makeMaterial(0, 0, 0);
			mix.mixLayer = !layered || i == 0 ? SPK_LAYER_OPAQUE : i == 1 ? SPK_LAYER_SPECULAR : SPK_LAYER_SHEEN;
			mix.mixFirst = uint32_t(chain.size() - 1);
			mix.mixSecond = mix.mixFirst - 1;
			mix.mixAmount = 0.15f + float(i) * 0.3f;
			chain.push_back(mix);
		}
		roundTrip(chain, [&](spkMaterial a, auto get) {
			for (int i = 6; i > 0; i -= 2)
			{
				expectNear("layer kind", a.mixLayer, chain[i].mixLayer, 0);
				expectNear("layer amount", a.mixAmount, chain[i].mixAmount, 0.001);
				const auto top = get(a.mixFirst);
				rgb("layer order", top.baseColor, chain[i-1].baseColor);
				expectNear("metal layer", top.metallic, chain[i-1].metallic, 0.001);
				if (a.mixLayer == SPK_LAYER_SHEEN)
					expectNear("sheen roughness", top.sheenRoughness, chain[i-1].sheenRoughness, 0.001);
				else
					expectNear("layer roughness", top.roughness, chain[i-1].roughness, 0.001);
				a = get(a.mixSecond);
			}
			rgb("stack base", a.baseColor, cut.baseColor);
		});
	}
}

void testRoundTrip()
{
	Sample sample;
	const auto reference = renderContents(sample.contents, 256);
	dumpImage("octane_reference", reference, 160);

	for (const char* extension : { ".orbx", ".ocs" })
	{
		const std::string path = folder() + "/room" + extension;
		SPK_VERIFY(spkOctaneSave(path.c_str(), &sample.contents));
		spkOctaneView view;
		const auto image = renderFile(path, 160, 100, 256, &view);
		dumpImage((std::string("octane") + extension).c_str(), image, 160);
		double difference = 0, total = 0;
		for (size_t i = 0; i < image.size(); ++i)
			if (i % 4 != 3)
			{
				difference += std::abs(image[i] - reference[i]);
				total += reference[i];
			}
		expect(difference / total < 0.02, (std::string("export, import, render ") + extension).c_str(), difference / total, 0);
		expectNear("brightness after the round trip", mean(image, 1) / mean(reference, 1), 1, 0.003);
		expect(view.width == 160 && view.height == 100 && view.samples == 77 && view.maxDepth == 6, "film and kernel survive", view.samples, 77);
		expectNear("exposure survives", view.post.exposure, 1.25, 1e-5);
		expectNear("aperture survives", view.camera.lensRadius, 0.05, 1e-6);
	}

	// Every damaged package ends in an error or a scene, never in a crash.
	std::vector<uint8_t> package = readFile(folder() + "/room.orbx");
	// The end as Octane's own files have it: directory, length, signature, and all of it once more.
	const size_t end = package.size();
	const size_t length = package[end - 8] | package[end - 7] << 8 | package[end - 6] << 16;
	const uint8_t signature[] = { 0x04, 0x11, 0x5a, 0x9f };
	expect(std::equal(signature, signature + 4, package.end() - 4), "signature at the end", package[end - 1], 0x9f);
	expect(2 * (length + 8) < end && std::memcmp(&package[end - length - 8], "yy\x1e\x04" "file", 8) == 0, "the length leads to the directory", double(length), 0);
	expect(std::equal(package.end() - std::ptrdiff_t(length + 8), package.end(), package.end() - std::ptrdiff_t(2 * (length + 8))), "the directory is there twice", 1, 1);
	const std::string path = folder() + "/damaged.orbx";
	uint32_t rejected = 0;
	uint32_t state = 12345;
	for (int i = 0; i < 150; ++i)
	{
		std::vector<uint8_t> copy = package;
		if (i % 3 == 0)
			copy.resize(copy.size() * size_t(i) / 150);
		else
			for (int k = 0; k < 4; ++k)
			{
				state = state * 1664525u + 1013904223u;
				const size_t range = i % 3 == 1 ? copy.size() : std::min<size_t>(copy.size(), 400);
				copy[i % 3 == 1 ? (state >> 4) % range : copy.size() - 1 - (state >> 4) % range] ^= uint8_t(1u << (state & 7));
			}
		writeFile(path, copy.data(), copy.size());
		rejected += !opens(path);
	}
	expect(rejected >= 50, "damaged packages are rejected", rejected, 50);
}

void testInvisibleLight()
{
	auto floorBrightness = [](float opacity, uint32_t flags) {
		Scene s;
		spkMaterial floor = makeMaterial(0.5f, 0.5f, 0.5f);
		floor.ior = 1;
		s.add(s.mesh(makeQuad({ -20, 0, 20 }, { 40, 0, 0 }, { 0, 0, -40 })), s.material(floor));
		spkMaterial lamp = makeMaterial(0, 0, 0);
		lamp.emission[0] = lamp.emission[1] = lamp.emission[2] = 2;
		lamp.opacity = opacity;
		lamp.flags |= flags;
		s.add(s.mesh(makeQuad({ -1, 2, -1 }, { 2, 0, 0 }, { 0, 0, 2 })), s.material(lamp));
		s.commit();
		const spkCamera camera = Scene::lookAt({ 0, 1, 0.0001f }, { 0, 0, 0 }, 1);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(16, 16, 1);
		return mean(s.render(256), 1);
	};
	const double visible = floorBrightness(1, 0);
	expectNear("transparent emitter still illuminates", floorBrightness(0, SPK_MATERIAL_EMIT_TRANSPARENT) / visible, 1, 0.01);
	expectNear("without the flag it does not", floorBrightness(0, 0), 0, 1e-6);
}

// Needs the OctaneBench scene, which cannot be shipped: set SPEKTRA_OCTANE_BENCH to benchmark.orbx.
void testBenchmarkScene()
{
	const char* path = std::getenv("SPEKTRA_OCTANE_BENCH");
	if (!path)
	{
		std::printf("    skipped, SPEKTRA_OCTANE_BENCH is not set\n");
		return;
	}
	const struct { const char* name; double low, high; } targets[] = { { "Idea PT", 0.2, 1 }, { "ATV PT", 0.01, 0.3 }, { "Box PT", 0.1, 1 }, { "Interior PT", 0.05, 0.6 } };
	for (const auto& target : targets)
	{
		spkOctaneScene scene = nullptr;
		SPK_VERIFY(spkOctaneOpen(path, &scene));
		spkOctaneInfo info;
		SPK_VERIFY(spkOctaneGetInfo(scene, &info));
		uint32_t index = 0;
		while (index < info.targetCount && std::strcmp(spkOctaneGetTargetName(scene, index), target.name) != 0)
			++index;
		spkOctaneClose(scene);
		spkOctaneView view;
		const auto image = renderFile(path, 160, 90, 32, &view, index);
		const double exposed = mean(image, 1) * view.post.exposure;
		expect(exposed > target.low && exposed < target.high, target.name, exposed, target.low);
	}
}

} // namespace

void addOctaneTests(TestList& tests)
{
	tests.insert(tests.end(), { { "octane damaged", testDamagedFiles }, { "octane exr", testExr }, { "octane round trip", testRoundTrip },
		{ "octane special", testSpecial }, { "octane universal", testUniversalRoundTrip }, { "octane pins", testUniversalPins },
		{ "invisible light", testInvisibleLight }, { "octane benchmark", testBenchmarkScene } });
}
