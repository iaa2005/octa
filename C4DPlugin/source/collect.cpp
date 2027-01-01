#include "collect.h"

#include "octane_document.h"

#include "maxon/iostreams.h"

namespace spektra
{

namespace
{

class Collector
{
public:
	explicit Collector(BaseDocument* doc) : _doc(doc), _folder(doc->GetDocumentPath()) { }

	maxon::Result<Int32> Run()
	{
		iferr_scope;
		if (!_folder.IsPopulated())
			return Int32(0);
		// What Cinema 4D knows, such as the pictures of its own shaders and of node materials.
		maxon::BaseArray<AssetEntry> assets;
		Filename last;
		if (GetAllAssets(_doc, false, assets, last, ASSETDATA_FLAG::TEXTURESONLY) != GETALLASSETSRESULT::FAILED)
			for (const AssetEntry& asset : assets)
			{
				Add(asset._filename) iferr_return;
			}
		// Cinema 4D does not know what the parameters of Octane mean.
		for (BaseMaterial* m = _doc->GetFirstMaterial(); m; m = m->GetNext())
		{
			Read(m->GetDataInstanceRef()) iferr_return;
			Shaders(m->GetFirstShader()) iferr_return;
		}
		Objects(_doc->GetFirstObject()) iferr_return;

		const Filename target = _folder + Filename("tex"_s);
		Int32 copied = 0;
		for (const Filename& file : _files)
		{
			const Filename copy = target + file.GetFile();
			if (GeFExist(copy))
				continue;
			if (!GeFExist(target, true) && !GeFCreateDir(target))
				return maxon::IoError(MAXON_SOURCE_LOCATION, MaxonConvert(target, MAXONCONVERTMODE::WRITE), "The folder for the files of the scene cannot be made."_s);
			if (GeFCopyFile(file, copy, false))
				++copied;
			else
				GePrint(FormatString("Octa: @ could not be copied next to the scene", file.GetString()));
		}
		return copied;
	}

private:
	static Bool IsWanted(const Filename& name)
	{
		const String suffix = name.GetSuffix().ToLower();
		for (const Char* known : { "jpg", "jpeg", "png", "tif", "tiff", "exr", "hdr", "psd", "psb", "tga", "bmp", "webp", "iff", "rla", "rpf", "dds", "tx", "vdb", "ies", "cube", "osl" })
			if (suffix == String(known))
				return true;
		return false;
	}

	maxon::Result<void> Add(const Filename& name)
	{
		iferr_scope;
		if (!name.IsPopulated() || !IsWanted(name))
			return maxon::OK;
		const Filename file = FindFile(_doc, name);
		if (!GeFExist(file))
			return maxon::OK;
		// Whatever lies below the scene goes with it already.
		String folder = _folder.GetString().ToLower(), path = file.GetString().ToLower();
		if (path.SubStr(0, folder.GetLength()) == folder)
			return maxon::OK;
		for (const Filename& known : _files)
			if (known == file)
				return maxon::OK;
		_files.Append(file) iferr_return;
		return maxon::OK;
	}

	// Tiles are named by numbers from 1001 on.
	maxon::Result<void> AddTiles(const Filename& name)
	{
		iferr_scope;
		const String text = name.GetString();
		Int32 pos = 0;
		if (!text.FindFirst("<UDIM>"_s, &pos))
			return Add(name);
		for (Int32 tile = 1001; tile < 1200; ++tile)
		{
			String one = text.SubStr(0, pos);
			one += String::IntToString(tile);
			one += text.SubStr(pos + 6, text.GetLength() - pos - 6);
			Add(Filename(one)) iferr_return;
		}
		return maxon::OK;
	}

	// All frames of a fog that moves: the last number of the name counts up.
	maxon::Result<void> AddFrames(const BaseContainer& data)
	{
		iferr_scope;
		const Int32 first = data.GetInt32(10013), last = maxon::Min(data.GetInt32(10014), first + 10000);
		const Filename name = data.GetFilename(10003);
		const String text = name.GetString();
		Int32 end = text.GetLength() - name.GetSuffix().GetLength() - 1;
		auto digit = [&](Int32 i) { return text[i] >= '0' && text[i] <= '9'; };
		Int32 begin = end;
		while (begin > 0 && digit(begin - 1))
			--begin;
		if (last <= first || begin == end)
			return maxon::OK;
		for (Int32 frame = first; frame <= last; ++frame)
		{
			String number = String::IntToString(frame);
			while (number.GetLength() < end - begin)
				number = FormatString("0@", number);
			String one = text.SubStr(0, begin);
			one += number;
			one += text.SubStr(end, text.GetLength() - end);
			Add(Filename(one)) iferr_return;
		}
		return maxon::OK;
	}

	maxon::Result<void> Read(const BaseContainer& data)
	{
		iferr_scope;
		for (Int32 i = 0; data.GetIndexId(i) != NOTOK; ++i)
		{
			const Int32 id = data.GetIndexId(i);
			if (data.GetType(id) == DA_FILENAME)
			{
				AddTiles(data.GetFilename(id)) iferr_return;
			}
			else if (data.GetType(id) == DA_STRING)
			{
				AddTiles(Filename(data.GetString(id))) iferr_return;
			}
		}
		return maxon::OK;
	}

	maxon::Result<void> Shaders(BaseShader* first)
	{
		iferr_scope;
		for (BaseShader* s = first; s; s = s->GetNext())
		{
			Read(s->GetDataInstanceRef()) iferr_return;
			Shaders(s->GetDown()) iferr_return;
		}
		return maxon::OK;
	}

	maxon::Result<void> Objects(BaseObject* first)
	{
		iferr_scope;
		for (BaseObject* op = first; op; op = op->GetNext())
		{
			Read(op->GetDataInstanceRef()) iferr_return;
			if (IsOctaneVolume(op))
			{
				AddFrames(op->GetDataInstanceRef()) iferr_return;
			}
			Shaders(op->GetFirstShader()) iferr_return;
			for (BaseTag* tag = op->GetFirstTag(); tag; tag = tag->GetNext())
			{
				Read(tag->GetDataInstanceRef()) iferr_return;
				Shaders(tag->GetFirstShader()) iferr_return;
			}
			Objects(op->GetDown()) iferr_return;
		}
		return maxon::OK;
	}

	BaseDocument* _doc;
	Filename _folder;
	maxon::BaseArray<Filename> _files;
};

} // namespace

Filename FindFile(const BaseDocument* doc, const Filename& name)
{
	const Filename folder = doc ? doc->GetDocumentPath() : Filename();
	Filename path;
	if (name.IsPopulated() && (GenerateTexturePath(folder, name, Filename(), &path) || GenerateTexturePath(folder, name.GetFile(), Filename(), &path)))
		return path;
	return name;
}

maxon::Result<Int32> CollectFiles(BaseDocument* doc) { return Collector(doc).Run(); }

} // namespace spektra
