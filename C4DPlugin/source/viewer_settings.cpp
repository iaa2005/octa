#include "viewer_settings.h"

#include "c4d_symbols.h"
#include "octane_editor.h"
#include "plugin_ids.h"
#include "viewer_create.h"

#include "customgui_description.h"

namespace spektra
{

namespace
{

enum
{
	ID_TABS = 1000,
	ID_TAB_KERNEL,
	ID_TAB_CAMERA,
	ID_TAB_OCTANE,
	ID_OCTANE,
	ID_KERNEL,
	ID_CAMERA,
	ID_CAMERA_HINT,
	ID_CREATE_CAMERA
};

BaseTag* FindCameraTag(BaseDocument* doc)
{
	BaseDraw* view = doc ? doc->GetRenderBaseDraw() : nullptr;
	BaseObject* camera = view ? view->GetSceneCamera(doc) : nullptr;
	return camera ? camera->GetTag(ID_SPEKTRA_CAMERA_TAG) : nullptr;
}

class SettingsDialog : public GeDialog
{
public:
	virtual ~SettingsDialog() { DeleteObj(_octane); }

	virtual Bool CreateLayout() override
	{
		SetTitle(GeLoadString(IDS_LV_SETTINGS_TITLE));
		TabGroupBegin(ID_TABS, BFH_SCALEFIT | BFV_SCALEFIT, TAB_TABS);
		GroupBegin(ID_TAB_OCTANE, BFH_SCALEFIT | BFV_SCALEFIT, 1, 0, GeLoadString(IDS_LV_TAB_OCTANE), 0);
		if (!_octane)
			_octane = CreateOctaneEditor();
		if (_octane)
		{
			AddSubDialog(ID_OCTANE, BFH_SCALEFIT | BFV_SCALEFIT, 0, 0);
			AttachSubDialog(_octane, ID_OCTANE);
		}
		GroupEnd();
		GroupBegin(ID_TAB_KERNEL, BFH_SCALEFIT | BFV_SCALEFIT, 1, 0, GeLoadString(IDS_LV_TAB_KERNELS), 0);
		_kernel = AddDescription(ID_KERNEL);
		GroupEnd();
		GroupBegin(ID_TAB_CAMERA, BFH_SCALEFIT | BFV_SCALEFIT, 1, 0, GeLoadString(IDS_LV_TAB_CAMERA), 0);
		GroupBegin(0, BFH_SCALEFIT | BFV_TOP, 2, 0, ""_s, 0);
		GroupBorderSpace(6, 6, 6, 6);
		AddStaticText(ID_CAMERA_HINT, BFH_SCALEFIT, 0, 0, ""_s, BORDER_NONE);
		AddButton(ID_CREATE_CAMERA, BFH_RIGHT, 0, 0, GeLoadString(IDS_LV_ADD_CAMERA_TAG));
		GroupEnd();
		_camera = AddDescription(ID_CAMERA);
		GroupEnd();
		GroupEnd();
		return true;
	}

	virtual Bool InitValues() override
	{
		Refresh(true);
		return true;
	}

	virtual Bool CoreMessage(Int32 id, const BaseContainer& msg) override
	{
		if (id == EVMSG_CHANGE || id == EVMSG_DOCUMENTRECALCULATED)
			Refresh(false);
		return GeDialog::CoreMessage(id, msg);
	}

	virtual Bool Command(Int32 id, const BaseContainer& msg) override
	{
		if (id == ID_CREATE_CAMERA)
		{
			BaseDocument* doc = GetActiveDocument();
			BaseDraw* view = doc->GetRenderBaseDraw();
			BaseObject* camera = view ? view->GetSceneCamera(doc) : nullptr;
			if (camera)
			{
				StopAllThreads();
				doc->StartUndo();
				if (BaseTag* tag = camera->MakeTag(ID_SPEKTRA_CAMERA_TAG))
					doc->AddUndo(UNDOTYPE::NEWOBJ, tag);
				doc->EndUndo();
				EventAdd();
			}
			else if (BaseObject* created = CreateObject(doc, NewObject::CAMERA))
			{
				if (view)
					view->SetSceneCamera(created);
				EventAdd();
			}
			Refresh(true);
		}
		return true;
	}

private:
	DescriptionCustomGui* AddDescription(Int32 id)
	{
		BaseContainer settings;
		settings.SetBool(DESCRIPTION_ALLOWFOLDING, true);
		settings.SetBool(DESCRIPTION_HIDE_LAYOUT_SWITCH, true);
		return AddCustomGui<DescriptionCustomGui>(id, ""_s, BFH_SCALEFIT | BFV_SCALEFIT, 460, 420, settings);
	}

	// The objects belong to the document and may have gone since the last call.
	void Refresh(Bool force)
	{
		BaseDocument* doc = GetActiveDocument();
		BaseVideoPost* post = GetRenderSettings(doc, false);
		BaseTag* tag = FindCameraTag(doc);
		if (force || !_shownPost || _shownPost->GetLink(doc) != post)
		{
			if (_kernel)
				_kernel->SetObject(post);
			if (_shownPost)
				_shownPost->SetLink(post);
		}
		if (force || !_shownTag || _shownTag->GetLink(doc) != tag)
		{
			if (_camera)
				_camera->SetObject(tag);
			if (_shownTag)
				_shownTag->SetLink(tag);
			SetString(ID_CAMERA_HINT, tag ? tag->GetObject()->GetName() : GeLoadString(IDS_LV_NO_CAMERA_TAG));
			Enable(ID_CREATE_CAMERA, !tag);
		}
	}

	SubDialog* _octane = nullptr;
	DescriptionCustomGui* _kernel = nullptr;
	DescriptionCustomGui* _camera = nullptr;
	AutoAlloc<BaseLink> _shownPost, _shownTag;
};

SettingsDialog* g_dialog = nullptr;

} // namespace

Bool ToggleSettingsWindow()
{
	if (!g_dialog)
		g_dialog = NewObjClear(SettingsDialog);
	if (!g_dialog)
		return false;
	if (g_dialog->IsOpen())
		return g_dialog->Close();
	BaseDocument* doc = GetActiveDocument();
	doc->StartUndo();
	GetRenderSettings(doc, true);
	doc->EndUndo();
	return g_dialog->Open(DLG_TYPE::ASYNC, ID_SPEKTRA_SETTINGS, -1, -1, 520, 620);
}

Bool RestoreSettingsWindow(void* secret)
{
	if (!g_dialog)
		g_dialog = NewObjClear(SettingsDialog);
	return g_dialog && g_dialog->RestoreLayout(ID_SPEKTRA_SETTINGS, 0, secret);
}

void FreeSettingsWindow()
{
	if (g_dialog && g_dialog->IsOpen())
		g_dialog->Close();
	DeleteObj(g_dialog);
}

} // namespace spektra
