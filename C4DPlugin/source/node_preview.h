// Thumbnails of materials and nodes, rendered by Octa.
#pragma once

#include "material_sync.h"

#include "maxon/previewimageprovider.h"

namespace spektra
{

// A node or material taken out of its graph, ready to be drawn by the preview engine.
class PreviewSubject
{
public:
	// Copies everything that is needed; the graph may change afterwards.
	maxon::Result<void> Read(const maxon::GraphNode& node, BaseDocument* doc, const ColorSpace& colors);
	// Materials appear on a sphere; the value of any other node fills the picture, linear and with
	// the start of the texture in the upper left corner.
	maxon::Result<void> Render(maxon::IntVector2d size, UInt32 samples, maxon::BaseArray<float>& rgba) const;
	UInt64 GetHash() const;
	Bool IsMaterial() const { return _isMaterial; }

private:
	Bool _isMaterial = false;
	maxon::BaseArray<MaterialBuild> _builds;        // the subject is the last one
	maxon::BaseArray<MaterialSync::Picture> _pictures;
};

// Chooses the provider below for preview requests of the node space.
maxon::Result<void> ConfigurePreview(maxon::DataDictionaryObjectRef request);

void FreePreviewEngine();

} // namespace spektra
