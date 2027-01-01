// Renders scenes of other computers. Octa Network starts this program and talks to it through its standard input and
// output, one line for every message, so a driver that fails takes nothing else down.
//
//   in:  scene <revision> <list file>      the files it names lie in the folder given at the start
//        power <percent>                   how much of the time the GPU works
//        pause | resume | stop | quit
//   out: ready <name of the GPU> | state <0..3> | film <revision> <samples> <file> | error <text> | log <text>
#include "spektra/spektra.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

namespace
{

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::mutex g_output;
void say(const std::string& line)
{
	std::lock_guard lock(g_output);
	std::string clean = line;
	for (char& c : clean)
		if (c == '\n' || c == '\r')
			c = ' ';
	std::fwrite(clean.data(), 1, clean.size(), stdout);
	std::fputc('\n', stdout);
	std::fflush(stdout);
}

struct Orders
{
	std::mutex mutex;
	std::condition_variable signal;
	uint64_t revision = 0;
	std::string list;
	bool fresh = false, paused = false, stopped = true, quit = false;
	double power = 1.0;
};

} // namespace

// octa_worker <folder of the scenes> <folder for pictures> <seed> <pipeline cache>
int wmain(int argc, wchar_t** argv)
{
	if (argc < 5)
	{
		std::fputs("This program belongs to Octa Network, which starts it when another computer needs help.\n", stderr);
		return 2;
	}
	const auto utf8 = [](const std::filesystem::path& path) {
		const std::u8string text = path.u8string();
		return std::string(text.begin(), text.end());
	};
	const std::string scenes = utf8(argv[1]), cache = utf8(argv[4]);
	const std::filesystem::path films = argv[2];
	const uint32_t seed = uint32_t(_wtoi(argv[3]));
	// Whoever sits at this computer comes first.
	SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);

	Orders orders;
	std::atomic<spkEngine> running{ nullptr };
	std::thread reader([&] {
		std::string line;
		while (std::getline(std::cin, line))
		{
			std::istringstream words(line);
			std::string command;
			words >> command;
			std::lock_guard lock(orders.mutex);
			if (command == "scene")
			{
				words >> orders.revision >> std::ws;
				std::getline(words, orders.list);
				orders.fresh = true;
				orders.stopped = false;
			}
			else if (command == "power")
			{
				double percent = 100.0;
				words >> percent;
				orders.power = std::min(std::max(percent, 5.0), 100.0) / 100.0;
			}
			else if (command == "pause")
				orders.paused = true;
			else if (command == "resume")
				orders.paused = false;
			else if (command == "stop")
				orders.stopped = true;
			else if (command == "quit")
				break;
			if (spkEngine engine = running.load(); engine && (orders.fresh || orders.stopped || orders.paused))
				spkCancel(engine);
			orders.signal.notify_all();
		}
		// The program that started this one is gone, or wants this one to go.
		std::lock_guard lock(orders.mutex);
		orders.quit = true;
		if (spkEngine engine = running.load())
			spkCancel(engine);
		orders.signal.notify_all();
	});

	spkEngine engine = nullptr;
	int losses = 0;
	const auto create = [&] {
		spkEngineDesc desc{};
		desc.apiVersion = SPK_API_VERSION;
		desc.pipelineCacheFile = cache.c_str();
		desc.background = 1;
		desc.log = [](int isError, const char* message, void*) { say(std::string(isError ? "log error: " : "log ") + message); };
		if (spkCreateEngine(&desc, &engine) != SPK_OK)
			return false;
		// Small pieces keep the desktop smooth, and smaller ones are a try after a card was reset.
		spkSetInteractive(engine, 0, 0.02 / (1 + losses));
		running = engine;
		return true;
	};
	if (!create())
	{
		say(std::string("error ") + spkGetLastError());
		reader.detach();
		return 1;
	}
	spkDeviceInfo devices[8]{};
	const uint32_t count = std::min(spkEnumerateDevices(devices, 8), 8u);
	const spkDeviceInfo* best = nullptr;
	for (uint32_t i = 0; i < count; ++i)
		if (devices[i].supported && (!best || (best->integrated && !devices[i].integrated)))
			best = &devices[i];
	say(std::string("ready ") + (best ? best->name : "GPU"));

	uint64_t revision = 0;
	uint32_t written = 0;
	bool scene = false, partial = false;
	double lastFilm = 0.0;
	int state = -1;
	const auto tell = [&](int value) {
		if (std::exchange(state, value) != value)
			say("state " + std::to_string(value));
	};
	for (;;)
	{
		std::string list;
		double power;
		{
			std::unique_lock lock(orders.mutex);
			if (!orders.fresh && (orders.stopped || orders.paused || !scene) && !orders.quit)
				tell(0);
			orders.signal.wait(lock, [&] { return orders.quit || orders.fresh || (scene && !orders.stopped && !orders.paused); });
			if (orders.quit)
				break;
			if (std::exchange(orders.fresh, false))
			{
				list = orders.list;
				revision = orders.revision;
			}
			power = orders.power;
		}
		if (!list.empty())
		{
			scene = partial = false;
			written = 0;
			lastFilm = now();
			if (spkReadScene(engine, scenes.c_str(), list.c_str(), seed) != SPK_OK)
			{
				say(std::string("error ") + spkGetLastError());
				tell(3);
				continue;
			}
			scene = true;
		}
		tell(2);
		const double start = now();
		const spkResult result = spkRender(engine, 1);
		if (result == SPK_CANCELLED)
		{
			partial = true;
			continue;
		}
		if (result == SPK_ERROR_DEVICE_LOST && losses < 3)
		{
			// Everything on the card is gone; a new engine reads the scene again.
			++losses;
			running = nullptr;
			spkDestroyEngine(engine);
			engine = nullptr;
			if (!create())
				break;
			std::lock_guard lock(orders.mutex);
			orders.fresh = !orders.list.empty();
			continue;
		}
		if (result != SPK_OK)
		{
			say(std::string("error ") + spkGetLastError());
			tell(3);
			scene = false;
			continue;
		}
		partial = false;
		const double took = now() - start;
		spkStats stats{};
		spkGetStats(engine, &stats);
		// The first pictures come soon, later ones only when they are much better.
		if (stats.samples >= written + std::max(written / 2, 1u) && now() - lastFilm > 0.7 || now() - lastFilm > 10.0)
		{
			const std::filesystem::path file = films / ("film-" + std::to_string(revision) + "-" + std::to_string(stats.samples));
			if (spkWriteFilm(engine, utf8(file).c_str()) == SPK_OK)
			{
				written = stats.samples;
				lastFilm = now();
				say("film " + std::to_string(revision) + " " + std::to_string(stats.samples) + " " + utf8(file));
			}
		}
		if (power < 0.995)
			std::this_thread::sleep_for(std::chrono::duration<double>(std::min(took * (1.0 / power - 1.0), 10.0)));
	}
	running = nullptr;
	spkDestroyEngine(engine);
	// The reader may still wait for a line.
	std::fflush(stdout);
	ExitProcess(0);
}
