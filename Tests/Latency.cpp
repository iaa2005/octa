// Measures how long edits take to become visible, the way the Live Viewer works.
// Usage: spektra_latency <scene.orbx|.ocs> [target] [width] [height] [interactive]
#include "SceneHelpers.h"
#include "spektra/spektra_octane.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <thread>

namespace
{

double measure(const std::function<void()>& work)
{
	const auto start = std::chrono::steady_clock::now();
	work();
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

double median(std::vector<double> v)
{
	std::sort(v.begin(), v.end());
	return v[v.size() / 2];
}

// A chain of operators whose structure follows the bits of a number.
struct Graph
{
	std::vector<spkNode> nodes;
	spkPinLink link{};
	spkGraph view{};

	void build(spkMaterial& m, uint32_t bits)
	{
		nodes.assign(1, {});
		spkInitNode(&nodes[0], SPK_NODE_NOISE);
		for (uint32_t i = 0; i < 14; ++i)
		{
			spkInitNode(&nodes.emplace_back(), (bits >> i & 1) ? SPK_NODE_MULTIPLY : SPK_NODE_ADD);
			nodes.back().inputs[0].node = i;
			for (float& v : nodes.back().inputs[1].value)
				v = (bits >> i & 1) ? 0.9f : 0.02f;
		}
		link = { SPK_PIN_BASE_COLOR, uint32_t(nodes.size() - 1) };
		view = { nodes.data(), uint32_t(nodes.size()), &link, 1 };
		m.graph = &view;
	}
};

} // namespace

int main(int argc, char** argv)
{
	if (argc < 2)
		return 2;
	try
	{
		spkOctaneScene scene = nullptr;
		SPK_VERIFY(spkOctaneOpen(argv[1], &scene));
		if (argc > 2)
			SPK_VERIFY(spkOctaneSelectTarget(scene, uint32_t(std::atoi(argv[2]))));
		Scene s;
		SPK_VERIFY(spkOctaneLoad(scene, s.engine));
		if (argc > 5)
			SPK_VERIFY(spkSetInteractive(s.engine, 1, 0.012));
		const uint32_t width = argc > 3 ? uint32_t(std::atoi(argv[3])) : 1000, height = argc > 4 ? uint32_t(std::atoi(argv[4])) : 700;
		std::vector<float> image(size_t(width) * height * 4);
		spkPostSettings post;
		spkInitPostSettings(&post);
		post.denoiser = SPK_DENOISER_SVGF;
		post.temporal = 1;
		auto develop = [&](uint32_t w, uint32_t h) { SPK_VERIFY(spkProcessImage(s.engine, &post, image.data(), size_t(w) * h * 4)); };
		auto settings = [&](uint32_t divisor) { s.settings(width / divisor, height / divisor, 8); };

		settings(1);
		std::printf("first sample with all preparations  %8.1f ms\n", measure([&] { SPK_VERIFY(spkRender(s.engine, 1)); }));
		SPK_VERIFY(spkRender(s.engine, 2));
		std::vector<double> samples, pictures, plain;
		for (int i = 0; i < 5; ++i)
		{
			samples.push_back(measure([&] { SPK_VERIFY(spkRender(s.engine, 1)); }));
			pictures.push_back(measure([&] { develop(width, height); }));
		}
		std::printf("one sample at %u x %u              %8.1f ms\n", width, height, median(samples));
		std::printf("developing with the fast denoiser   %8.1f ms\n", median(pictures));

		// Values of the materials change, the way a slider does.
		spkOctaneInfo info;
		SPK_VERIFY(spkOctaneGetInfo(scene, &info));
		std::vector<spkMaterial> materials(info.materialCount);
		for (uint32_t i = 0; i < info.materialCount; ++i)
		{
			SPK_VERIFY(spkOctaneGetMaterial(scene, i, &materials[i], nullptr));
			materials[i].graph = nullptr;       // textures are indices of the file here
		}
		SPK_VERIFY(spkSetMaterials(s.engine, materials.data(), info.materialCount));
		for (uint32_t divisor : { 1u, 2u, 4u })
		{
			settings(divisor);
			SPK_VERIFY(spkRender(s.engine, 1));
			std::vector<double> edits;
			for (int i = 0; i < 5; ++i)
				edits.push_back(measure([&] {
					materials[1].roughness = 0.2f + 0.1f * float(i);
					SPK_VERIFY(spkSetMaterials(s.engine, materials.data(), info.materialCount));
					SPK_VERIFY(spkRender(s.engine, 1));
					develop(width / divisor, height / divisor);
				}));
			std::printf("material value to picture, 1/%u      %8.1f ms\n", divisor, median(edits));
			std::vector<double> parts[4];
			for (int i = 0; i < 5; ++i)
			{
				materials[1].roughness = 0.25f + 0.1f * float(i);
				parts[0].push_back(measure([&] { SPK_VERIFY(spkSetMaterials(s.engine, materials.data(), info.materialCount)); }));
				parts[1].push_back(measure([&] { SPK_VERIFY(spkRender(s.engine, 1)); }));
				parts[2].push_back(measure([&] { SPK_VERIFY(spkRender(s.engine, 1)); }));
				parts[3].push_back(measure([&] { develop(width / divisor, height / divisor); }));
			}
			std::printf("    handing over %.1f, first sample %.1f, next sample %.1f, developing %.1f ms\n", median(parts[0]), median(parts[1]), median(parts[2]), median(parts[3]));
		}

		// A new structure of nodes on top of a few that are there already.
		std::vector<Graph> graphs(9);
		// Structures nobody compiled before, so that no cache of the driver helps.
		const uint32_t seed = uint32_t(std::chrono::system_clock::now().time_since_epoch().count() / 1000000);
		auto attach = [&](uint32_t material, uint32_t kind) { graphs[material].build(materials[material], (seed * 31u + kind * 2654435761u) >> 7); };
		settings(4);
		for (uint32_t i = 1; i < 8 && i < info.materialCount; ++i)
			attach(i, i);
		SPK_VERIFY(spkSetMaterials(s.engine, materials.data(), info.materialCount));
		std::printf("seven new node structures           %8.1f ms\n", measure([&] { SPK_VERIFY(spkRender(s.engine, 1)); }));
		std::vector<double> structures;
		for (uint32_t i = 0; i < 3; ++i)
			structures.push_back(measure([&] {
				attach(1, 20 + i);
				SPK_VERIFY(spkSetMaterials(s.engine, materials.data(), info.materialCount));
				SPK_VERIFY(spkRender(s.engine, 1));
			}));
		std::printf("one more node structure             %8.1f ms\n", median(structures));

		// How long the renderer keeps the document waiting.
		settings(1);
		SPK_VERIFY(spkRender(s.engine, 1));
		std::vector<double> waits;
		for (int i = 0; i < 7; ++i)
		{
			std::thread worker([&] { spkRender(s.engine, 1); });
			std::this_thread::sleep_for(std::chrono::milliseconds(35 + 11 * i));
			waits.push_back(measure([&] {
				spkCancel(s.engine);
				worker.join();
			}));
			spkRender(s.engine, 1);
		}
		std::printf("cancelling a sample                 %8.1f ms\n", median(waits));
		spkOctaneClose(scene);
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "error: %s\n", error.what());
		return 1;
	}
	return 0;
}
