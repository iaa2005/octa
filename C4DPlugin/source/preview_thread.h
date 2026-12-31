// Renders thumbnails of materials and nodes one after another, away from the main thread.
#pragma once

#include "node_preview.h"

namespace spektra
{

constexpr Int32 kThumbPixels = 128;

class PreviewThread : public C4DThread
{
public:
	virtual const Char* GetThreadName() override { return "SpektraNodePreviews"; }

	Bool Has(UInt64 key)
	{
		maxon::ScopedLock guard(_lock);
		return _pictures.Find(key) != nullptr;
	}

	void Request(UInt64 key, maxon::UniqueRef<PreviewSubject>&& subject)
	{
		iferr_scope_handler
		{
			return;
		};
		maxon::ScopedLock guard(_lock);
		if (_pictures.Find(key))
			return;
		for (const Job& job : _jobs)
			if (job.key == key)
				return;
		// While a value is dragged only the last states matter.
		while (_jobs.GetCount() > 40)
		{
			_jobs.Erase(0) iferr_return;
		}
		Job& job = _jobs.Append() iferr_return;
		job.key = key;
		job.subject = std::move(subject);
	}
	Int GetWaiting()
	{
		maxon::ScopedLock guard(_lock);
		return _jobs.GetCount();
	}

	// Main thread only.
	BaseBitmap* GetBitmap(UInt64 key)
	{
		maxon::ScopedLock guard(_lock);
		auto* entry = _pictures.Find(key);
		if (!entry)
			return nullptr;
		Picture& p = *entry->GetValue();
		if (!p.pixels.IsEmpty() && p.bitmap && p.bitmap->Init(kThumbPixels, kThumbPixels, 24) == IMAGERESULT::OK)
		{
			for (Int32 y = 0; y < kThumbPixels; ++y)
				p.bitmap->SetPixelCnt(0, y, kThumbPixels, &p.pixels[Int(y) * kThumbPixels * 3], 3, COLORMODE::RGB, PIXELCNT::NONE);
			p.pixels.Reset();
		}
		return p.bitmap && p.bitmap->GetBw() == kThumbPixels ? static_cast<BaseBitmap*>(p.bitmap) : nullptr;
	}

	maxon::AtomicInt32 finished;        // counts pictures

	virtual void Main() override
	{
		while (!TestBreak())
		{
			Job job;
			{
				maxon::ScopedLock guard(_lock);
				if (!_jobs.IsEmpty())
				{
					job = std::move(_jobs[0]);
					iferr (_jobs.Erase(0))
						return;
				}
			}
			if (!job.subject)
			{
				GeSleep(15);
				continue;
			}
			iferr (Render(job))
				GePrint(FormatString("Octa: preview: @", err));
			finished.SwapAdd(1);
		}
	}

private:
	struct Job
	{
		UInt64 key = 0;
		maxon::UniqueRef<PreviewSubject> subject;
	};
	struct Picture
	{
		maxon::BaseArray<UChar> pixels;
		AutoAlloc<BaseBitmap> bitmap;       // made by the main thread
	};

	maxon::Result<void> Render(const Job& job)
	{
		iferr_scope;
		maxon::BaseArray<float> rgba;
		job.subject->Render(maxon::IntVector2d(kThumbPixels), job.subject->IsMaterial() ? 24 : 8, rgba) iferr_return;
		auto picture = NewObj(Picture) iferr_return;
		const Int count = Int(kThumbPixels) * kThumbPixels;
		maxon::BaseArray<Vector32> line;
		line.Resize(count) iferr_return;
		for (Int i = 0; i < count; ++i)
			line[i] = Vector32(rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2]);
		BasicTransformColors(line.GetFirst(), count, COLORSPACETRANSFORMATION::LINEAR_TO_SRGB);
		picture->pixels.Resize(count * 3) iferr_return;
		for (Int i = 0; i < count; ++i)
			for (Int32 k = 0; k < 3; ++k)
			{
				const Float32 v = line[i][k];
				picture->pixels[i * 3 + k] = UChar(v > 0.0f ? maxon::Min(v, 1.0f) * 255.0f + 0.5f : 0.0f);
			}
		maxon::ScopedLock guard(_lock);
		if (_pictures.GetCount() > 600)
			_pictures.Reset();
		_pictures.Insert(job.key, std::move(picture)) iferr_return;
		return maxon::OK;
	}

	maxon::Spinlock _lock;
	maxon::BaseArray<Job> _jobs;
	maxon::HashMap<UInt64, maxon::UniqueRef<Picture>> _pictures;
};

} // namespace spektra
