// Lists the contents of an Octane scene and renders one of its targets.
// A .raw output holds the undeveloped picture.
// Usage: spektra_octane <scene.orbx|scene.ocs> [target] [output.png|.raw] [samples] [width]
#include "PngWriter.h"
#include "SceneHelpers.h"
#include "spektra/spektra_octane.h"

#include <chrono>
#include <algorithm>
#include <cstdlib>

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		std::printf("usage: spektra_octane <scene.orbx|scene.ocs> [target] [output.png|.raw] [samples] [width]\n");
		return 2;
	}
	try
	{
		spkOctaneScene scene = nullptr;
		SPK_VERIFY(spkOctaneOpen(argv[1], &scene));
		if (argc > 2)
			SPK_VERIFY(spkOctaneSelectTarget(scene, uint32_t(std::atoi(argv[2]))));
		spkOctaneInfo info;
		SPK_VERIFY(spkOctaneGetInfo(scene, &info));
		std::printf("Octane version %u\n", info.version);
		for (uint32_t i = 0; i < info.targetCount; ++i)
			std::printf("  target %u: %s\n", i, spkOctaneGetTargetName(scene, i));
		if (argc > 3)
		{
			Scene s;
			// The folder of Octa Network: other computers help, and the samples of all count.
			const char* network = std::getenv("OCTA_NETWORK");
			if (network)
				SPK_VERIFY(spkSetNetwork(s.engine, network, "spektra_octane"));
			SPK_VERIFY(spkOctaneLoad(scene, s.engine));
			spkOctaneView view;
			SPK_VERIFY(spkOctaneGetView(scene, &view));
			const uint32_t width = argc > 5 ? uint32_t(std::atoi(argv[5])) : 960;
			const uint32_t height = std::max(1u, uint32_t(uint64_t(width) * view.height / view.width));
			s.settings(width, height, view.maxDepth);
			const uint32_t samples = argc > 4 ? uint32_t(std::atoi(argv[4])) : 64;
			if (network)
			{
				const auto start = std::chrono::steady_clock::now();
				while (s.stats().samples < samples)
					SPK_VERIFY(spkRender(s.engine, 1));
				const spkStats stats = s.stats();
				std::printf("network: %u samples, %u of them from others, %.1f s\n", stats.samples, stats.remoteSamples,
					std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
				spkNetworkNode nodes[16]{};
				const uint32_t count = std::min(spkGetNetworkNodes(s.engine, nodes, 16), 16u);
				for (uint32_t i = 0; i < count; ++i)
					std::printf("network: %s, state %u, %u samples\n", nodes[i].name, nodes[i].state, nodes[i].samples);
			}
			else
				SPK_VERIFY(spkRender(s.engine, samples));
			std::vector<float> image(s.pixels * 4);
			SPK_VERIFY(spkReadImage(s.engine, SPK_IMAGE_BEAUTY, image.data(), image.size()));
			double mean[3] = {};
			for (size_t i = 0; i < image.size(); ++i)
				if (i % 4 < 3)
					mean[i % 4] += image[i] / double(s.pixels);
			if (std::string(argv[3]).ends_with(".raw"))
			{
				// Linear floating point RGBA, for comparisons with other programs.
				std::ofstream(argv[3], std::ios::binary).write(reinterpret_cast<const char*>(image.data()), std::streamsize(image.size() * 4));
				spkOctaneClose(scene);
				return 0;
			}
			for (uint32_t y = 1; y < 4; ++y)
				for (uint32_t x = 1; x < 4; ++x)
				{
					spkPick hit;
					SPK_VERIFY(spkPickPixel(s.engine, width * x / 4, height * y / 4, &hit));
					spkMaterial m;
					const char* name = "nothing";
					if (hit.hit)
						SPK_VERIFY(spkOctaneGetMaterial(scene, hit.material, &m, &name));
					std::printf("  at %u/4 %u/4: %s, distance %.4g\n", x, y, name, hit.distance);
				}
			std::printf("mean radiance %.5g %.5g %.5g, exposure %.4g\n", mean[0], mean[1], mean[2], view.post.exposure);
			spkPostSettings post = view.post;
			SPK_VERIFY(spkProcessImage(s.engine, &post, image.data(), image.size()));
			writePng(argv[3], toneMap(image), width, height);
			const spkStats stats = s.stats();
			std::printf("%.2f Msamples/s, %llu triangles, %u graphs, %llu MiB\n", stats.megaSamplesPerSecond, (unsigned long long)stats.triangles,
				stats.graphPrograms, (unsigned long long)(stats.deviceBytesUsed >> 20));
		}
		SPK_VERIFY(spkOctaneGetInfo(scene, &info));
		std::printf("%u materials, %u meshes, %u instances, %u pictures\n", info.materialCount, info.meshCount, info.instanceCount, info.imageCount);
		for (uint32_t i = 0; i < info.materialCount; ++i)
		{
			spkMaterial m;
			const char* name = nullptr;
			SPK_VERIFY(spkOctaneGetMaterial(scene, i, &m, &name));
			if (m.emission[0] + m.emission[1] + m.emission[2] > 0)
				std::printf("  light %s: radiance %.4g %.4g %.4g%s\n", name, m.emission[0], m.emission[1], m.emission[2],
					(m.flags & SPK_MATERIAL_EMIT_FRONT) ? "" : ", both sides");
		}
		for (uint32_t i = 0; i < info.warningCount; ++i)
			std::printf("  note: %s\n", spkOctaneGetWarning(scene, i));
		spkOctaneClose(scene);
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "error: %s\n", error.what());
		return 1;
	}
	return 0;
}
