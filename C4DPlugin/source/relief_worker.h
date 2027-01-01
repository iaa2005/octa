// Builds the relief of displaced objects in a thread of its own, so that Cinema 4D stays free meanwhile.
// Kept free of Cinema 4D headers: the thread must not touch a document.
#pragma once

#include "spektra/spektra.h"

#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace spektra
{

// An object before its points are moved.
struct ReliefSource
{
	std::vector<float> positions, normals, uvs;
	std::vector<uint32_t> indices, slots;
	std::vector<spkDisplacement> displacements;     // one per material slot, without pixels: none
	std::vector<std::shared_ptr<const void>> pixels; // keeps the height maps
	uint32_t maxTriangles = 0;
};

class ReliefWorker
{
public:
	~ReliefWorker();

	struct Result
	{
		spkMeshDesc mesh{};
		bool limited = false;
		bool failed = false;
		~Result() { spkFreeMesh(&mesh); }
	};

	// Asks for a mesh in place of earlier ones of the same key. It starts once nothing new was asked for during a moment,
	// so a moving camera does not keep the processor busy. The old mesh is stopped when its source is not the same.
	void request(uint64_t key, std::shared_ptr<const ReliefSource> source, const spkDisplacementView* view);
	void drop(uint64_t key);
	// The newest finished mesh of a key, once.
	std::unique_ptr<Result> take(uint64_t key);
	bool hasResults();
	// Objects that are waiting or being built.
	uint32_t pending();

private:
	struct Job
	{
		std::shared_ptr<const ReliefSource> source;
		spkDisplacementView view{};
		bool hasView = false;
		bool waiting = false;       // wants to be built
		double due = 0.0;
		uint64_t order = 0;
		std::unique_ptr<Result> result;
	};
	void run();

	std::mutex mutex_;
	std::condition_variable signal_;
	std::map<uint64_t, Job> jobs_;
	std::vector<std::shared_ptr<const ReliefSource>> retired_;  // freed by the thread that made them
	uint64_t order_ = 0;
	uint64_t running_ = 0;          // key; 0: none
	volatile uint32_t cancel_ = 0;
	bool stop_ = false;
	std::thread thread_;
};

} // namespace spektra
