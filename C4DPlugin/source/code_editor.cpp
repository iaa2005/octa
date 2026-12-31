#include "code_editor.h"

#include "c4d_symbols.h"
#include "sync_utils.h"

namespace spektra
{

namespace
{

enum
{
	ID_CODE = 1000,
	ID_MESSAGE,
	ID_LOAD,
	ID_SAVE,
	ID_APPLY
};

class CodeDialog : public GeDialog
{
public:
	virtual Bool CreateLayout() override
	{
		SetTitle(FormatString("@: @", GeLoadString(IDS_CE_TITLE), name));
		GroupBegin(0, BFH_SCALEFIT | BFV_SCALEFIT, 1, 0, ""_s, 0);
		GroupBorderSpace(6, 6, 6, 6);
		AddMultiLineEditText(ID_CODE, BFH_SCALEFIT | BFV_SCALEFIT, 520, 320, DR_MULTILINE_MONOSPACED | DR_MULTILINE_STATUSBAR | DR_MULTILINE_HIGHLIGHTLINE);
		AddStaticText(ID_MESSAGE, BFH_SCALEFIT, 0, 0, ""_s, BORDER_NONE);
		GroupBegin(0, BFH_SCALEFIT, 3, 0, ""_s, 0);
		AddButton(ID_LOAD, BFH_LEFT, 0, 0, GeLoadString(IDS_CE_LOAD));
		AddButton(ID_SAVE, BFH_LEFT, 0, 0, GeLoadString(IDS_CE_SAVE));
		AddButton(ID_APPLY, BFH_RIGHT | BFH_SCALE, 0, 0, GeLoadString(IDS_CE_APPLY));
		GroupEnd();
		GroupEnd();
		return true;
	}

	virtual Bool InitValues() override
	{
		SetString(ID_CODE, code);
		SetString(ID_MESSAGE, maxon::String());
		return true;
	}

	virtual Bool Command(Int32 id, const BaseContainer& msg) override
	{
		iferr_scope_handler
		{
			SetString(ID_MESSAGE, err.GetMessage());
			return true;
		};
		if (id == ID_APPLY)
		{
			maxon::BaseArray<Char> text = ReadCode() iferr_return;
			char message[512] = {};
			maxon::String answer;
			if (spkCheckOsl(text.GetFirst(), message, sizeof(message)) != SPK_OK)
				answer = maxon::String(String(message, STRINGENCODING::UTF8));
			else if (!receiver || receiver(code, answer))
				answer = GeLoadString(IDS_CE_OK);
			SetString(ID_MESSAGE, answer);
		}
		else if (id == ID_LOAD)
		{
			Filename file;
			if (!file.FileSelect(FILESELECTTYPE::ANYTHING, FILESELECT::LOAD, GeLoadString(IDS_CE_LOAD)))
				return true;
			AutoAlloc<BaseFile> stream;
			if (!stream || !stream->Open(file, FILEOPEN::READ, FILEDIALOG::ANY))
				return true;
			maxon::BaseArray<Char> text;
			text.Resize(Int(maxon::Min(stream->GetLength(), Int64(1 << 20)))) iferr_return;
			stream->ReadBytes(text.GetFirst(), text.GetCount());
			text.Append(0) iferr_return;
			SetString(ID_CODE, maxon::String(String(text.GetFirst(), STRINGENCODING::UTF8)));
		}
		else if (id == ID_SAVE)
		{
			Filename file;
			if (!file.FileSelect(FILESELECTTYPE::ANYTHING, FILESELECT::SAVE, GeLoadString(IDS_CE_SAVE), "osl"_s))
				return true;
			maxon::BaseArray<Char> text = ReadCode() iferr_return;
			AutoAlloc<BaseFile> stream;
			if (stream && stream->Open(file, FILEOPEN::WRITE, FILEDIALOG::ANY))
				stream->WriteBytes(text.GetFirst(), text.GetCount() - 1);
		}
		return true;
	}

	maxon::String name, code;
	CodeReceiver receiver;

private:
	// Zero terminated; also kept in code.
	maxon::Result<maxon::BaseArray<Char>> ReadCode()
	{
		iferr_scope;
		String text;
		GetString(ID_CODE, text);
		code = text;
		maxon::BaseArray<Char> bytes = code.GetCString() iferr_return;
		bytes.Append(0) iferr_return;
		return std::move(bytes);
	}
};

CodeDialog* g_dialog = nullptr;

} // namespace

Bool OpenCodeEditor(const maxon::String& name, const maxon::String& code, CodeReceiver receiver)
{
	if (!g_dialog)
		g_dialog = NewObjClear(CodeDialog);
	if (!g_dialog)
		return false;
	if (g_dialog->IsOpen())
		g_dialog->Close();
	g_dialog->name = name;
	g_dialog->code = code;
	g_dialog->receiver = std::move(receiver);
	return g_dialog->Open(DLG_TYPE::ASYNC, 0, -1, -1, 720, 560);
}

void FreeCodeEditor()
{
	if (g_dialog && g_dialog->IsOpen())
		g_dialog->Close();
	DeleteObj(g_dialog);
}

} // namespace spektra
