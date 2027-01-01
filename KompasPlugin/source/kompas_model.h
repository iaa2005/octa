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

// A part as it is designed; an assembly can hold many copies.
struct Design
{
	std::string key;                            // survives sessions: file and marking
	std::string name, material;                 // as in KOMPAS
	std::shared_ptr<const Mesh> mesh;
	uint32_t copies = 0;
};

struct Placed
{
	uint32_t design = 0;
	std::array<float, 12> transform{};          // rows of a 3x4 matrix
};

// A line of the tree of an assembly. Equal neighbours share one.
struct Branch
{
	static constexpr uint32_t kNone = ~0u;

	std::string key;                            // within its parent
	std::string name;
	uint32_t parent = kNone;
	uint32_t design = kNone;                    // none: a subassembly
	uint32_t depth = 0, copies = 0;
	uint32_t end = 0;                           // the first line after everything below it
};

struct Model
{
	std::vector<Design> designs;
	std::vector<Placed> parts;
	std::vector<Branch> tree;                   // every line before those below it
	std::string title, file;                    // the name, and the path once the document was saved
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

	// Starts on the active document; false when there is none with a 3D model. Parts that did not change keep their mesh.
	bool begin(double fineness);
	// Whether the active document looks different from what was read last.
	bool changed();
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
