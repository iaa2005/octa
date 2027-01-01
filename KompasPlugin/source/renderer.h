// Renders in a thread of its own and hands over finished pictures.
#pragma once

#include "scene.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace octa
{

struct Picture
{
	uint32_t width = 0, height = 0;
	std::vector<uint8_t> bgra;
	uint32_t samples = 0;
	double speed = 0.0;             // million samples per second
};

class Renderer
{
public:
	// changed is called from the render thread when there is something new to show.
	explicit Renderer(std::function<void()> changed);
	~Renderer();

	void setModel(std::shared_ptr<const Model> model);
	void setView(const View& view);
	void setOptions(const Options& options);
	void setSize(uint32_t width, uint32_t height);
	void setPaused(bool paused);
	void setLimit(uint32_t samples);
	// What lies under a point of the picture, 0..1; the answer arrives with the next change.
	void pick(float x, float y);

	// Copies the last picture when it is newer than serial.
	bool take(Picture& picture, uint64_t& serial);
	struct Hit
	{
		std::optional<Target> target;
		std::array<float, 3> position{};
	};
	std::optional<Hit> picked();
	std::string error();
	// The graphics driver is compiling: nothing new for a while. Some take minutes, once per version.
	bool preparing() const;

private:
	void start();
	bool run(double pieceSeconds);      // true: the graphics card was reset
	void develop(SceneBuilder& scene, bool final);
	void wake();

	std::function<void()> changed_;
	std::mutex mutex_;
	std::condition_variable signal_;
	std::shared_ptr<const Model> model_;
	View view_;
	Options options_;
	uint32_t width_ = 0, height_ = 0, limit_ = 512;
	bool newModel_ = false, newView_ = false, newOptions_ = false, newSize_ = false, paused_ = false;
	std::optional<std::pair<float, float>> pick_;
	std::optional<Hit> picked_;
	Picture picture_;
	uint64_t serial_ = 0;
	std::string error_;
	std::atomic<bool> stop_ = false;
	std::atomic<double> since_ = 0.0;           // when the driver began to compile a program; 0: it does not
	std::atomic<spkEngine> engine_ = nullptr;
	std::vector<float> pixels_;
	std::string oidn_;
	uint32_t shownWidth_ = 0, shownHeight_ = 0;
	std::thread thread_;
};

} // namespace octa
