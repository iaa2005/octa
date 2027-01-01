// Reads the open document of KOMPAS-3D: meshes of its parts, where they stand, their colours and the view.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace octa
{

// What KOMPAS knows about the look of a face.
struct Paint
{
	uint8_t r = 128, g = 128, b = 128;
	uint8_t specularity = 0, shininess = 0, opacity = 255;     // 0..255 for 0..1

	auto operator<=>(const Paint&) const = default;
};

// Centimetres, y up.
struct Mesh
{
	std::vector<float> positions, normals;      // per corner
	std::vector<uint32_t> slots;                // per triangle: index into paints
	std::vector<Paint> paints;
};

struct Placed
{
	uint32_t mesh = 0;
	std::string name;
	std::array<float, 12> transform{};          // rows of a 3x4 matrix
};

struct Model
{
	std::vector<Mesh> meshes;
	std::vector<Placed> parts;
	std::string title;
	std::array<float, 3> low{}, high{};
};

// The camera of the KOMPAS window, in the same units as the model.
struct View
{
	std::array<float, 3> position{}, right{}, up{}, forward{};
	float height = 100.0f;                      // visible height: in the plane of the model, or at distance 1 with perspective
	bool perspective = false;

	bool operator==(const View&) const = default;
};

class ModelReader
{
public:
	ModelReader();
	~ModelReader();

	// Starts on the active document; false when there is none with a 3D model.
	bool begin(double fineness);
	// Works for about this time; false when everything is read.
	bool step(double seconds);
	float progress() const;
	std::unique_ptr<Model> take();

	bool readView(View& view) const;
	// Changes when another document is active.
	uintptr_t document() const;

private:
	struct State;
	std::unique_ptr<State> s_;
};

} // namespace octa
