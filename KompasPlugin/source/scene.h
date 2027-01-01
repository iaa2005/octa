// Turns a model of KOMPAS into a scene of the engine: materials, surroundings, ground and camera.
#pragma once

#include "kompas_model.h"

#include "spektra/spektra.h"

#include <map>
#include <optional>

namespace octa
{

enum class Look { AUTOMATIC, PAINT, GLOSS, MATTE, METAL, POLISHED, FOIL, PLASTIC, RUBBER, GLASS, SOLAR, LIGHT, COUNT };
enum class Surroundings { STUDIO, DAY, OVERCAST, SPACE, COUNT };
enum class Ground { NONE, SHADOW, FLOOR, LUNAR, COUNT };
enum class Lens { KOMPAS, MM85, MM50, MM35, COUNT };

extern const char* const kLookNames[int(Look::COUNT)];
extern const char* const kSurroundingsNames[int(Surroundings::COUNT)];
extern const char* const kGroundNames[int(Ground::COUNT)];
extern const char* const kLensNames[int(Lens::COUNT)];

// What a colour of KOMPAS most likely stands for.
Look guessLook(const Paint& paint);

struct Options
{
	Surroundings surroundings = Surroundings::STUDIO;
	Ground ground = Ground::SHADOW;
	Lens lens = Lens::KOMPAS;
	float lightAngle = 0.0f;        // turns, about the vertical axis
	float lightHeight = 0.5f;       // 0 at the horizon, 1 overhead
	float exposure = 0.0f;          // stops
	bool denoise = true;
	std::map<Paint, Look> looks;

	bool operator==(const Options&) const = default;
};

class SceneBuilder
{
public:
	explicit SceneBuilder(spkEngine engine) : engine_(engine) {}

	void setModel(std::shared_ptr<const Model> model);
	void apply(const Options& options);
	void setCamera(const View& view, const Options& options, uint32_t width, uint32_t height);
	// The colour behind a material of the engine.
	std::optional<Paint> paintOf(uint32_t material) const;

private:
	void sendMaterials(const Options& options);
	void sendInstances(const Options& options);
	void sendSurroundings(const Options& options);
	uint32_t lunarMesh();

	spkEngine engine_;
	std::shared_ptr<const Model> model_;
	std::optional<Options> sent_;
	std::vector<uint32_t> meshes_;
	std::vector<Paint> paints_;
	std::vector<uint32_t> table_, offsets_;
	uint32_t floor_ = SPK_NONE, lunar_ = SPK_NONE, white_ = SPK_NONE;
	float radius_ = 100.0f;
	std::array<float, 3> centre_{};
};

} // namespace octa
