// Scenes and pictures on their way between engines.
#include "TestFramework.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace
{

std::string folderOf(const char* name)
{
	const auto path = std::filesystem::temp_directory_path() / "octa network tests" / name;
	std::filesystem::remove_all(path);
	std::filesystem::create_directories(path);
	return path.string();
}

// Pictures, graphs, curves, a volume, a distance field, lamps and a sky: everything that has numbers in it.
struct Shared
{
	Scene s;
	std::string folder;
	uint32_t ball = 0, picture = 0;
	std::vector<spkMaterial> materials;
	std::vector<spkInstance> instances;
	std::vector<uint32_t> table;
	spkGraph graph{};
	std::vector<spkNode> nodes;
	std::vector<spkPinLink> links;
	std::vector<float> stops{ 0, 1, 0, 0, 1, 0, 0, 1 };

	explicit Shared(const char* name) : folder(folderOf(name))
	{
		SPK_VERIFY(spkSetNetwork(s.engine, folder.c_str(), "test"));
		std::vector<uint8_t> pixels(64 * 64 * 4, 255);
		for (uint32_t i = 0; i < 64 * 64; ++i)
			if ((i % 64 / 8 + i / 64 / 8) % 2)
				pixels[i * 4] = pixels[i * 4 + 1] = 30;
		const spkTextureDesc d{ pixels.data(), 64, 64, SPK_TEXTURE_RGBA8_SRGB, SPK_WRAP_REPEAT, 0 };
		uint32_t unused;
		SPK_VERIFY(spkCreateTexture(s.engine, &d, &unused));        // numbers differ on the other side
		SPK_VERIFY(spkCreateTexture(s.engine, &d, &picture));
		SPK_VERIFY(spkDestroyTexture(s.engine, unused));

		nodes.resize(2);
		spkInitNode(&nodes[0], SPK_NODE_UV);
		spkInitNode(&nodes[1], SPK_NODE_GRADIENT);
		nodes[1].inputs[0].node = 0;
		nodes[1].stops = stops.data();
		nodes[1].stopCount = 2;
		links = { { SPK_PIN_BASE_COLOR, 1 } };
		graph = { nodes.data(), 2, links.data(), 1 };
		materials = { makeMaterial(0.7f, 0.7f, 0.7f), makeMaterial(0.8f, 0.8f, 0.8f), makeMaterial(0.5f, 0.5f, 0.5f) };
		materials[0].baseColorTexture = picture;
		materials[1].graph = &graph;
		materials[2].volumeDensity = 2.0f;
		SPK_VERIFY(spkSetMaterials(s.engine, materials.data(), 3));

		ball = s.mesh(makeSphere(48, 24));
		const uint32_t floor = s.mesh(makeQuad({ -3, -1, 3 }, { 6, 0, 0 }, { 0, 0, -6 }));
		std::vector<float> density(8 * 8 * 8, 1.0f);
		const spkVolumeDesc fog{ density.data(), nullptr, 8, 8, 8 };
		uint32_t volume;
		SPK_VERIFY(spkCreateVolume(s.engine, &fog, &volume));
		place(floor, 0, { 0, 0, 0 }, 1);
		place(ball, 1, { -0.6f, 0, 0 }, 1);
		place(volume, 2, { 0.6f, -1, -0.5f }, 1);
		commit();
		s.environment(0.6f, 0.7f, 0.9f);
		const spkCamera camera = Scene::lookAt({ 0, 0.6f, 4 }, { 0, 0, 0 }, 45);
		SPK_VERIFY(spkSetCamera(s.engine, &camera));
		s.settings(64, 48, 6, 11);
	}
	void place(uint32_t geometry, uint32_t material, std::array<float, 3> at, float scale)
	{
		spkInstance i{};
		i.transform[0] = i.transform[5] = i.transform[10] = scale;
		for (size_t k = 0; k < 3; ++k)
			i.transform[k * 4 + 3] = at[k];
		i.geometry = geometry;
		i.materialOffset = uint32_t(table.size());
		i.visibility = SPK_VISIBLE_ALL;
		table.push_back(material);
		instances.push_back(i);
	}
	void commit() { SPK_VERIFY(spkSetInstances(s.engine, instances.data(), uint32_t(instances.size()), table.data(), uint32_t(table.size()))); }
	std::string list()
	{
		const std::string path = folder + "/list.txt";
		SPK_VERIFY(spkWriteScene(s.engine, path.c_str()));
		return path;
	}
	size_t files() const { return size_t(std::distance(std::filesystem::directory_iterator(folder + "/scenes"), std::filesystem::directory_iterator())); }
};

void testTravel()
{
	Shared here("travel");
	const auto original = here.s.render(8);
	Scene there;
	const std::string scenes = here.folder + "/scenes";
	const std::string first = here.list();
	SPK_VERIFY(spkReadScene(there.engine, scenes.c_str(), first.c_str(), 0));
	there.pixels = here.s.pixels;
	// Shapes have other numbers there, which changes the last digits.
	const double same = maxDifference(there.render(8), original);
	expect(same < 1e-4, "a scene renders the same in another engine", same * 1e6, 0);

	// The same content again makes no new files.
	const size_t before = here.files();
	SPK_VERIFY(spkSetMaterials(here.s.engine, here.materials.data(), 3));
	here.commit();
	expect(here.files() == before, "unchanged parts are not stored again", double(here.files()), double(before));

	// Another ball, another picture, another place of the camera.
	const uint32_t other = here.s.mesh(makeSphere(12, 6));
	here.instances[1].geometry = other;
	here.commit();
	SPK_VERIFY(spkDestroyGeometry(here.s.engine, here.ball));
	std::vector<uint8_t> red(4 * 4 * 4, 200);
	const spkTextureDesc d{ red.data(), 4, 4, SPK_TEXTURE_RGBA8_LINEAR, SPK_WRAP_CLAMP, 0 };
	uint32_t texture;
	SPK_VERIFY(spkCreateTexture(here.s.engine, &d, &texture));
	here.materials[0].baseColorTexture = texture;
	SPK_VERIFY(spkSetMaterials(here.s.engine, here.materials.data(), 3));
	SPK_VERIFY(spkDestroyTexture(here.s.engine, here.picture));
	const spkCamera camera = Scene::lookAt({ 1, 1, 4 }, { 0, 0, 0 }, 40);
	SPK_VERIFY(spkSetCamera(here.s.engine, &camera));
	const auto changed = here.s.render(8);
	const std::string second = here.list();
	SPK_VERIFY(spkReadScene(there.engine, scenes.c_str(), second.c_str(), 0));
	const double after = maxDifference(there.render(8), changed);
	expect(after < 1e-4, "and so does a change of it", after * 1e6, 0);
	expect(maxDifference(changed, original) > 0.05, "which shows", maxDifference(changed, original), 0.05);
}

void testFilms()
{
	Shared here("films");
	const auto reference = here.s.render(2048);
	here.s.settings(64, 48, 6, 11);
	const auto few = here.s.render(64);
	Scene there;
	const std::string scenes = here.folder + "/scenes", list = here.list(), film = here.folder + "/film";
	SPK_VERIFY(spkReadScene(there.engine, scenes.c_str(), list.c_str(), 1000003));
	there.pixels = here.s.pixels;
	const auto others = there.render(448);
	expect(maxDifference(others, few) > 1e-3, "another seed gives other samples", maxDifference(others, few), 1e-3);
	SPK_VERIFY(spkWriteFilm(there.engine, film.c_str()));
	SPK_VERIFY(spkAddFilm(here.s.engine, film.c_str()));
	const auto together = here.s.read(SPK_IMAGE_BEAUTY);
	spkStats stats{};
	SPK_VERIFY(spkGetStats(here.s.engine, &stats));
	expect(stats.samples == 512 && stats.remoteSamples == 448, "samples of both count", stats.samples, 512);
	const auto error = [&](const std::vector<float>& image) {
		double sum = 0;
		for (size_t i = 0; i < image.size(); ++i)
			sum += double(image[i] - reference[i]) * (image[i] - reference[i]);
		return sum;
	};
	expect(error(together) < 0.3 * error(few), "the picture has less noise", error(together) / error(few), 0.3);
	double expected = 0;
	for (size_t i = 0; i < few.size(); ++i)
		expected = std::max(expected, std::abs(double(together[i]) - (few[i] * 64.0 + others[i] * 448.0) / 512.0) / (1.0 + few[i]));
	expect(expected < 2e-3, "and is the average of both", expected, 0);
	spkPostSettings post;
	spkInitPostSettings(&post);
	std::vector<float> developed(here.s.pixels * 4);
	SPK_VERIFY(spkProcessImage(here.s.engine, &post, developed.data(), developed.size()));
	expect(maxDifference(developed, together) < 1e-3, "so is the developed one", maxDifference(developed, together), 0);
	// A change of the scene throws it away.
	here.s.settings(64, 48, 6, 12);
	here.s.render(4);
	SPK_VERIFY(spkGetStats(here.s.engine, &stats));
	expect(stats.samples == 4 && stats.remoteSamples == 0, "a new scene starts without it", stats.samples, 4);
}

// Other computers send these files, so damaged ones must only give an error.
void testDamage()
{
	Shared here("damage");
	here.s.render(1);
	const std::string list = here.list(), scenes = here.folder + "/scenes";
	Scene there;
	size_t accepted = 0, tried = 0;
	for (const auto& file : std::filesystem::directory_iterator(scenes))
	{
		std::fstream bytes(file.path(), std::ios::in | std::ios::out | std::ios::binary);
		bytes.seekp(8);
		bytes.put(char(0x7f));
		bytes.close();
		++tried;
		accepted += spkReadScene(there.engine, scenes.c_str(), list.c_str(), 0) == SPK_OK;
	}
	expect(tried > 5 && accepted == 0, "changed files are refused", double(accepted), 0);
	const std::string film = here.folder + "/film";
	SPK_VERIFY(spkWriteFilm(here.s.engine, film.c_str()));
	std::filesystem::resize_file(film, std::filesystem::file_size(film) - 5);
	expect(spkAddFilm(here.s.engine, film.c_str()) != SPK_OK, "and so are pictures", 0, 0);
	const std::string nonsense = here.folder + "/nonsense.txt";
	std::ofstream(nonsense) << "octa-scene 2\nmesh/1 ../../windows/system32 5\n";
	expect(spkReadScene(there.engine, scenes.c_str(), nonsense.c_str(), 0) != SPK_OK, "names are checked", 0, 0);
}

// A full drive or a folder that is gone must not spoil the picture.
void testAlone()
{
	Shared here("alone");
	const auto before = here.s.render(8);
	const std::string scenes = here.folder + "/scenes";
	std::filesystem::remove_all(scenes);
	std::ofstream(scenes) << "no folder any more";
	here.materials[0].baseColor[0] *= 0.5f;
	expect(spkSetMaterials(here.s.engine, here.materials.data(), 3) == SPK_OK, "the scene can still be changed", 0, 0);
	const auto after = here.s.render(8);
	expect(maxDifference(before, after) > 1e-3, "and is rendered", maxDifference(before, after), 1e-3);
}

} // namespace

void addNetworkTests(TestList& tests)
{
	tests.insert(tests.end(), { { "travel", testTravel }, { "films", testFilms }, { "damage", testDamage }, { "alone", testAlone } });
}
