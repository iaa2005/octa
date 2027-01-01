#include "relief_worker.h"

#include <algorithm>
#include <chrono>

namespace spektra
{

namespace
{

constexpr double kQuiet = 0.35;     // seconds without a new wish before the work starts

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

} // namespace

ReliefWorker::~ReliefWorker()
{
	{
		std::lock_guard lock(mutex_);
		stop_ = true;
		cancel_ = 1;
	}
	signal_.notify_all();
	if (thread_.joinable())
		thread_.join();
}

void ReliefWorker::request(uint64_t key, std::shared_ptr<const ReliefSource> source, const spkDisplacementView* view)
{
	{
		std::lock_guard lock(mutex_);
		retired_.clear();
		Job& job = jobs_[key];
		// The first mesh is wanted at once; a better one for another view can wait.
		const bool other = job.source != source;
		if (running_ == key && other)
			cancel_ = 1;
		job.due = other ? 0.0 : now() + kQuiet;
		job.source = std::move(source);
		job.hasView = view != nullptr;
		if (view)
			job.view = *view;
		job.waiting = true;
		job.order = ++order_;
		if (!thread_.joinable())
			thread_ = std::thread([this] { run(); });
	}
	signal_.notify_all();
}

void ReliefWorker::drop(uint64_t key)
{
	std::lock_guard lock(mutex_);
	if (running_ == key)
		cancel_ = 1;
	jobs_.erase(key);
}

std::unique_ptr<ReliefWorker::Result> ReliefWorker::take(uint64_t key)
{
	std::lock_guard lock(mutex_);
	retired_.clear();
	const auto found = jobs_.find(key);
	return found == jobs_.end() ? nullptr : std::move(found->second.result);
}

bool ReliefWorker::hasResults()
{
	std::lock_guard lock(mutex_);
	return std::any_of(jobs_.begin(), jobs_.end(), [](const auto& entry) { return entry.second.result != nullptr; });
}

uint32_t ReliefWorker::pending()
{
	std::lock_guard lock(mutex_);
	uint32_t count = 0;
	for (const auto& [key, job] : jobs_)
		count += job.waiting || running_ == key;
	return count;
}

void ReliefWorker::run()
{
	std::unique_lock lock(mutex_);
	while (!stop_)
	{
		Job* next = nullptr;
		uint64_t key = 0;
		double wait = 3600.0;
		for (auto& [k, job] : jobs_)
			if (job.waiting)
			{
				const double left = job.due - now();
				wait = std::min(wait, std::max(left, 0.0));
				if (left <= 0.0 && (!next || job.order < next->order))
				{
					next = &job;
					key = k;
				}
			}
		if (!next)
		{
			signal_.wait_for(lock, std::chrono::duration<double>(wait));
			continue;
		}
		std::shared_ptr<const ReliefSource> source = next->source;
		const spkDisplacementView view = next->view;
		const bool hasView = next->hasView;
		next->waiting = false;
		running_ = key;
		cancel_ = 0;
		lock.unlock();

		auto result = std::make_unique<Result>();
		spkMeshDesc mesh{};
		mesh.positions = source->positions.data();
		mesh.vertexCount = uint32_t(source->positions.size() / 3);
		mesh.indices = source->indices.data();
		mesh.triangleCount = uint32_t(source->indices.size() / 3);
		mesh.normals = source->normals.empty() ? nullptr : source->normals.data();
		mesh.uvs = source->uvs.data();
		mesh.materialSlots = source->slots.empty() ? nullptr : source->slots.data();
		std::vector<const spkDisplacement*> slots;
		for (const spkDisplacement& d : source->displacements)
			slots.push_back(d.pixels ? &d : nullptr);
		uint32_t limited = 0;
		const spkResult code = spkDisplaceMesh(&mesh, slots.data(), uint32_t(slots.size()), source->maxTriangles, hasView ? &view : nullptr,
			&result->mesh, &limited, &cancel_);
		result->limited = limited != 0;
		result->failed = code != SPK_OK && code != SPK_CANCELLED;

		lock.lock();
		retired_.push_back(std::move(source));
		running_ = 0;
		const auto found = jobs_.find(key);
		if (code != SPK_CANCELLED && found != jobs_.end())
			found->second.result = std::move(result);
	}
}

} // namespace spektra
