// The connection of an engine to the program "Octa Network" on the same computer, which passes its scene on to others and
// brings back what they have rendered.
#pragma once

#include "network/SceneLog.h"
#include "render/Renderer.h"

#include <condition_variable>
#include <thread>

namespace spektra::net
{

class Cluster
{
public:
	// folder: where that program keeps its files and says how it can be reached.
	Cluster(const std::filesystem::path& folder, std::string job, LogFunction log);
	~Cluster();

	SceneLog& scene() { return scene_; }
	// Before a sample: offers the scene when it is new. A scene somebody works on first has to rest for a moment.
	void offer(bool editing);
	// After a sample: adds what has come in meanwhile.
	void collect(Renderer& renderer);
	// After every attempt to render, however it ended.
	void rest();

	std::vector<spkNetworkNode> nodes();

private:
	void run();
	void talk(uintptr_t socket);
	void receive(const std::string& message);

	struct Arrival
	{
		uint64_t revision = 0;
		Renderer::Film film;
	};

	std::filesystem::path folder_;
	std::string job_;
	LogFunction log_;
	SceneLog scene_;
	std::mutex mutex_;
	std::condition_variable signal_;
	std::string outgoing_;                      // the newest scene, until it is sent
	uint64_t offered_ = 0;
	bool rendering_ = false;
	double wanted_ = 0.0;                       // when the last sample was finished
	bool busy_ = true;                          // what the service thinks
	std::map<std::string, Arrival> arrivals_;   // the newest picture of every computer
	bool fresh_ = false;
	std::vector<spkNetworkNode> nodes_;
	bool stop_ = false;
	uintptr_t socket_ = ~uintptr_t(0);
	std::thread thread_;
};

} // namespace spektra::net
