// Turns a model of KOMPAS into a scene of the engine: materials, surroundings, ground and camera.
#pragma once

#include "kompas_model.h"

#include "spektra/spektra.h"

#include <map>
#include <optional>

namespace octa
{

enum class Look { AUTOMATIC, PAINT, GLOSS, MATTE, METAL, POLISHED, FOIL, PLASTIC, RUBBER, GLASS, SOLAR, LIGHT, COUNT };
enum class Surroundings { STUDIO, DAY, OVERCAST, SPACE, PICTURE, COUNT };
enum class Ground { NONE, SHADOW, FLOOR, LUNAR, COUNT };
enum class Backdrop { AUTOMATIC, PAGE, SKY, COUNT };

extern const char* const kLookNames[int(Look::COUNT)];
extern const char* const kSurroundingsNames[int(Surroundings::COUNT)];
extern const char* const kGroundNames[int(Ground::COUNT)];
extern const char* const kBackdropNames[int(Backdrop::COUNT)];

// How a surface looks, everything from 0 to 1. Negative: as the look has it.
struct Finish
{
	Look look = Look::AUTOMATIC;
	std::optional<std::array<float, 3>> colour;     // sRGB; otherwise that of the model
	float roughness = -1.0f, metallic = -1.0f, coat = -1.0f, relief = -1.0f, clear = -1.0f, glow = -1.0f;

	bool operator==(const Finish&) const = default;
};

// Whose finish it is: a colour of a part, a whole part (no colour), or a colour wherever it occurs (no part).
struct Target
{
	std::string part;
	std::optional<Paint> paint;

	auto operator<=>(const Target&) const = default;
};

struct Options
{
	Surroundings surroundings = Surroundings::STUDIO;
	Ground ground = Ground::SHADOW;
	Backdrop backdrop = Backdrop::AUTOMATIC;
	std::array<float, 3> page = { 0.93f, 0.93f, 0.93f };        // sRGB
	std::string picture;                // latitude-longitude map in Radiance format, UTF-8 path
	float lightAngle = 0.0f;            // turns, about the vertical axis
	float lightHeight = 0.5f;           // 0 at the horizon, 1 overhead
	float lightPower = 0.0f;            // stops
	float sunSize = 0.0f;               // 0 sharp shadows, 1 very soft ones

	float focal = 0.0f;                 // millimetres for a film 24 mm high; 0: parallel, as in KOMPAS
	float blur = 0.0f;                  // 0..1, depth of field
	std::optional<std::array<float, 3>> focus;

	float exposure = 0.0f;              // stops
	float contrast = 1.0f, saturation = 1.0f, highlights = 0.25f, bloom = 0.0f, vignette = 0.0f;
	bool denoise = true;

	std::map<Target, Finish> finishes;

	bool operator==(const Options&) const = default;
};

// The sky is hidden behind a plain page.
bool onPage(const Options& options);

// What a colour of KOMPAS most likely stands for, given the material the part has in its database.
Look guessLook(const Paint& paint, const std::string& material);
// The finish of a surface with nothing left open.
Finish finishOf(const Design& design, const Paint& paint, const Options& options);

class SceneBuilder
{
public:
	explicit SceneBuilder(spkEngine engine) : engine_(engine) {}

	void setModel(std::shared_ptr<const Model> model);
	void apply(const Options& options);
	void setCamera(const View& view, const Options& options, uint32_t width, uint32_t height);
	// The part and the colour behind a material of the engine.
	std::optional<Target> targetOf(uint32_t material) const;
	// What went wrong without stopping the picture, such as a file that cannot be read.
	const std::string& notice() const { return notice_; }

private:
	void sendMaterials(const Options& options);
	void sendInstances(const Options& options);
	void sendSurroundings(const Options& options);
	uint32_t lunarMesh();

	spkEngine engine_;
	std::shared_ptr<const Model> model_;
	std::optional<Options> sent_;
	struct Sent
	{
		std::shared_ptr<const Mesh> mesh;
		uint32_t id;
	};
	std::vector<Sent> meshes_;                  // one per design
	std::vector<std::pair<uint32_t, Paint>> surfaces_;  // design and colour of every material of the model
	std::vector<uint32_t> table_, offsets_;
	uint32_t floor_ = SPK_NONE, lunar_ = SPK_NONE, white_ = SPK_NONE;
	float radius_ = 100.0f;
	std::string notice_;
	std::array<float, 3> centre_{};
};

} // namespace octa
