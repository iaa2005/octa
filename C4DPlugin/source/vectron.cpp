#include "vectron.h"

#include "c4d_symbols.h"
#include "ospektravectron.h"
#include "plugin_ids.h"
#include "viewer_icons.h"

#include "ocapsule.h"
#include "ocube.h"
#include "ocylinder.h"
#include "osphere.h"
#include "otorus.h"
#include "otube.h"

namespace spektra
{

namespace
{

Float Number(const BaseObject* op, Int32 id) { return GetFloat(op, id, 0.0); }

struct Extent
{
	Vector lo = Vector(1e30), hi = Vector(-1e30);
	Bool bounded = true;            // copies side by side make it unknown

	void Add(const Vector& center, Float radius)
	{
		for (Int32 i = 0; i < 3; ++i)
		{
			lo[i] = maxon::Min(lo[i], center[i] - radius);
			hi[i] = maxon::Max(hi[i], center[i] + radius);
		}
	}
	void Grow(Float amount)
	{
		lo -= Vector(amount);
		hi += Vector(amount);
	}
};

maxon::Result<void> Append(VectronProgram& program, spkSdfOp op, const Matrix& m, Float x = 0.0, Float y = 0.0, Float z = 0.0, Float w = 0.0, UInt32 slot = 0, UInt32 mode = 0)
{
	iferr_scope;
	spkSdfNode node;
	spkInitSdfNode(&node, op);
	node.materialSlot = slot;
	node.mode = mode;
	const Float a[4] = { x, y, z, w };
	for (Int32 i = 0; i < 4; ++i)
		node.a[i] = float(a[i]);
	// Distances allow for one scale only.
	const Float scale = maxon::Max((m.sqmat.v1.GetLength() + m.sqmat.v2.GetLength() + m.sqmat.v3.GetLength()) / 3.0, 1e-6);
	const Vector columns[4] = { !m.sqmat.v1 * scale, !m.sqmat.v2 * scale, !m.sqmat.v3 * scale, m.off };
	for (Int32 c = 0; c < 4; ++c)
	{
		node.transform[c] = float(columns[c].x);
		node.transform[4 + c] = float(columns[c].y);
		node.transform[8 + c] = float(columns[c].z);
	}
	program.codes.Append() iferr_return;
	program.pictures.Append() iferr_return;
	program.nodes.Append(node) iferr_return;
	return maxon::OK;
}

constexpr Int32 kScriptValues = 8;

const Char* const kScript = "shader Gyroid(\n\tfloat size = 60,\n\tfloat thickness = 5,\n\tfloat radius = 100,\n\toutput _sdf d = _SDFDEF)\n{\n"
	"\tpoint p = P * (M_2PI / size);\n\tfloat wave = dot(sin(p), cos(point(p[1], p[2], p[0])));\n"
	"\tfloat sheet = abs(wave) * size / 10 - thickness / 2;\n\td.dist = max(sheet, length(P) - radius);\n}\n";

// Parameters of the code of a shape. Empty when it is wrong.
maxon::Result<maxon::BaseArray<spkOslParameter>> GetParameters(const maxon::String& code)
{
	iferr_scope;
	maxon::BaseArray<spkOslParameter> result;
	maxon::BaseArray<Char> text = code.GetCString() iferr_return;
	text.Append(0) iferr_return;
	spkOslParameter all[32];
	uint32_t count = 0;
	if (spkGetOslParameters(text.GetFirst(), all, 32, &count) == SPK_OK)
		for (UInt32 i = 0; i < maxon::Min(count, uint32_t(32)); ++i)
			if (!all[i].output && all[i].type != 4 && result.GetCount() < kScriptValues)
			{
				result.Append(all[i]) iferr_return;
			}
	return result;
}

maxon::String GetCode(const BaseObject* op) { return op->GetDataInstanceRef().GetString(VECTRON_CODE); }

// Adds op and what is below it; true when that leaves a solid on the stack. m leads from op to the
// space the program is in.
maxon::Result<Bool> Emit(BaseObject* op, const Matrix& m, Int32 depth, VectronProgram& program, Extent& extent)
{
	iferr_scope;
	if (depth > 10 || op->GetRenderMode() == MODE_OFF)
		return false;
	const Int32 type = GetInt(op, VECTRON_TYPE, VECTRON_TYPE_GROUP);
	const Float scale = m.sqmat.v1.GetLength();
	const Float radius = maxon::Max(Number(op, VECTRON_RADIUS1), 0.0), second = maxon::Max(Number(op, VECTRON_RADIUS2), 0.0);
	const Float height = maxon::Max(0.5 * Number(op, VECTRON_HEIGHT), 0.0), fillet = maxon::Max(Number(op, VECTRON_FILLET), 0.0);
	if (type >= VECTRON_TYPE_BOX)
	{
		const UInt32 slot = UInt32(program.sources.GetCount());
		program.sources.Append(op) iferr_return;
		Float reach = 0.0;
		switch (type)
		{
			case VECTRON_TYPE_BOX:
			{
				const Vector size = 0.5 * GetVector(op, VECTRON_SIZE, Vector(200.0));
				const Vector half(Abs(size.x), Abs(size.y), Abs(size.z));
				Append(program, SPK_SDF_BOX, m, half.x, half.y, half.z, maxon::Min(fillet, half.GetMin()), slot) iferr_return;
				reach = half.GetLength();
				break;
			}
			case VECTRON_TYPE_CAPSULE:
				Append(program, SPK_SDF_CAPSULE, m, radius, maxon::Max(height - radius, 0.0), 0.0, 0.0, slot) iferr_return;
				reach = maxon::Max(height, radius);
				break;
			case VECTRON_TYPE_CYLINDER:
				Append(program, SPK_SDF_CYLINDER, m, radius, height, 0.0, maxon::Min(fillet, maxon::Min(radius, height)), slot) iferr_return;
				reach = Sqrt(radius * radius + height * height);
				break;
			case VECTRON_TYPE_PRISM:
				Append(program, SPK_SDF_PRISM, m, radius, height, Float(maxon::Max(GetInt(op, VECTRON_SIDES, 6), Int32(3))), maxon::Min(fillet, 0.5 * maxon::Min(radius, height)), slot) iferr_return;
				reach = Sqrt(radius * radius + height * height);
				break;
			case VECTRON_TYPE_TORUS:
				Append(program, SPK_SDF_TORUS, m, radius, second, 0.0, 0.0, slot) iferr_return;
				reach = radius + second;
				break;
			case VECTRON_TYPE_TUBE:
			{
				const Float inner = maxon::Min(radius, second), outer = maxon::Max(radius, second);
				Append(program, SPK_SDF_TUBE, m, outer, height, inner, maxon::Min(fillet, maxon::Min(0.5 * (outer - inner), height)), slot) iferr_return;
				reach = Sqrt(outer * outer + height * height);
				break;
			}
			case VECTRON_TYPE_SCRIPT:
			{
				maxon::BaseArray<Char> code = GetCode(op).GetCString() iferr_return;
				code.Append(0) iferr_return;
				char message[256] = {};
				if (spkCheckOsl(code.GetFirst(), message, sizeof(message)) != SPK_OK)
				{
					GePrint(FormatString("Octa: @: @", op->GetName(), String(message, STRINGENCODING::UTF8)));
					program.sources.Pop();
					return false;
				}
				const maxon::BaseArray<spkOslParameter> parameters = GetParameters(GetCode(op)) iferr_return;
				Append(program, SPK_SDF_SCRIPT, m, 0.0, 0.0, 0.0, 0.0, slot) iferr_return;
				spkSdfNode& node = program.nodes[program.nodes.GetCount() - 1];
				for (Int32 i = 0; i < parameters.GetCount(); ++i)
					if (parameters[i].type <= 1)
						for (float& v : node.inputs[i])
							v = float(Number(op, VECTRON_VALUE_1 + i));
				program.codes[program.nodes.GetCount() - 1] = std::move(code);
				reach = 0.5 * GetVector(op, VECTRON_SIZE, Vector(200.0)).GetLength();
				break;
			}
			default:
				Append(program, SPK_SDF_SPHERE, m, radius, 0.0, 0.0, 0.0, slot) iferr_return;
				reach = radius;
				break;
		}
		extent.Add(m.off, reach * scale);
		return true;
	}

	Matrix space = m;
	const Bool domain = type == VECTRON_TYPE_DOMAIN;
	const UInt32 before = UInt32(program.nodes.GetCount());
	if (domain)
	{
		const Vector copies = GetVector(op, VECTRON_DISTANCE, Vector());
		const UInt32 mirror = (GetInt(op, VECTRON_MIRROR_X, 0) ? 1u : 0u) | (GetInt(op, VECTRON_MIRROR_Y, 0) ? 2u : 0u) | (GetInt(op, VECTRON_MIRROR_Z, 0) ? 4u : 0u);
		Append(program, SPK_SDF_DOMAIN, m, maxon::Max(copies.x, 0.0), maxon::Max(copies.y, 0.0), maxon::Max(copies.z, 0.0),
			Float(maxon::Max(GetInt(op, VECTRON_COUNT, 0), Int32(0))), 0, mirror) iferr_return;
		space = Matrix();
	}
	spkSdfOp combine = SPK_SDF_UNION;
	Float blend = 0.0;
	if (type == VECTRON_TYPE_UNION || type == VECTRON_TYPE_INTERSECT || type == VECTRON_TYPE_SUBTRACT)
	{
		combine = type == VECTRON_TYPE_UNION ? SPK_SDF_UNION : type == VECTRON_TYPE_INTERSECT ? SPK_SDF_INTERSECT : SPK_SDF_SUBTRACT;
		blend = maxon::Max(Number(op, VECTRON_RADIUS), 0.0);
	}
	else if (type == VECTRON_TYPE_INK)
	{
		combine = SPK_SDF_INK;
		blend = Number(op, VECTRON_RADIUS);
	}
	Bool any = false;
	for (BaseObject* child = op->GetDown(); child; child = child->GetNext())
	{
		if (child->GetType() != ID_SPEKTRA_VECTRON)
			continue;
		// Holes and colours do not make the solid larger.
		Extent unused;
		Extent& target = any && (combine == SPK_SDF_SUBTRACT || combine == SPK_SDF_INK) ? unused : extent;
		const Bool added = Emit(child, space * child->GetMl(), depth + 1, program, target) iferr_return;
		if (!added)
			continue;
		if (any)
		{
			Append(program, combine, space, blend) iferr_return;
		}
		any = true;
	}
	if (domain)
	{
		extent.bounded = false;
		if (!any)
		{
			// Nothing was added in between, so the beginning goes as well.
			program.nodes.Resize(before) iferr_return;
			program.codes.Resize(before) iferr_return;
			program.pictures.Resize(before) iferr_return;
			return false;
		}
		Append(program, SPK_SDF_DOMAIN_END, m) iferr_return;
		return true;
	}
	if (!any)
		return false;
	if (type == VECTRON_TYPE_UNION)
		extent.Grow(0.25 * blend * scale);
	const Float amount = Number(op, VECTRON_RADIUS);
	switch (type)
	{
		case VECTRON_TYPE_INSET:
			Append(program, SPK_SDF_OFFSET, m, -amount * scale) iferr_return;
			break;
		case VECTRON_TYPE_OFFSET:
			Append(program, SPK_SDF_OFFSET, m, amount * scale) iferr_return;
			extent.Grow(maxon::Max(amount, 0.0) * scale);
			break;
		case VECTRON_TYPE_CLIP:
			Append(program, SPK_SDF_CLIP, m) iferr_return;
			break;
		case VECTRON_TYPE_DISPLACEMENT:
		{
			const Float rise = Number(op, VECTRON_DISPLACE_HEIGHT), offset = Number(op, VECTRON_DISPLACE_OFFSET);
			extent.Grow((Abs(rise) + Abs(offset)) * scale);
			const Filename picture = GetFilename(op, VECTRON_DISPLACE_TEXTURE);
			if (picture.IsPopulated())
			{
				const Float tile = maxon::Max(Number(op, VECTRON_DISPLACE_SIZE), 1e-3);
				Append(program, SPK_SDF_RELIEF, m * MatrixScale(Vector(tile)), rise * scale, offset * scale, Float(maxon::Max(GetInt(op, VECTRON_DISPLACE_REPEAT, 1), Int32(1))), 0.0, 0,
					UInt32(maxon::ClampValue(GetInt(op, VECTRON_DISPLACE_PROJECTION, 0), Int32(0), Int32(3)))) iferr_return;
				program.pictures[program.nodes.GetCount() - 1] = picture;
				break;
			}
			Append(program, SPK_SDF_DISPLACE, m, rise * scale, offset * scale, 1.0 / maxon::Max(Number(op, VECTRON_DISPLACE_SIZE) * scale, 1e-3),
				Float(maxon::ClampValue(GetInt(op, VECTRON_DISPLACE_OCTAVES, 4), Int32(1), Int32(10)))) iferr_return;
			break;
		}
		default: break;
	}
	return true;
}

// Shows its shape in the viewport as an ordinary primitive. The renderer never looks at that.
class VectronObject : public ObjectData
{
	INSTANCEOF(VectronObject, ObjectData)

public:
	static NodeData* Alloc() { return NewObjClear(VectronObject); }

	virtual Bool Init(GeListNode* node, Bool isCloneInit) override
	{
		if (!isCloneInit)
		{
			BaseContainer& data = static_cast<BaseObject*>(node)->GetDataInstanceRef();
			data.SetInt32(VECTRON_TYPE, VECTRON_TYPE_SPHERE);
			data.SetVector(VECTRON_BOUNDS, Vector(1000.0));
			data.SetFloat(VECTRON_RADIUS, 0.0);
			data.SetVector(VECTRON_SIZE, Vector(200.0));
			data.SetFloat(VECTRON_RADIUS1, 100.0);
			data.SetFloat(VECTRON_RADIUS2, 40.0);
			data.SetFloat(VECTRON_HEIGHT, 200.0);
			data.SetFloat(VECTRON_FILLET, 0.0);
			data.SetInt32(VECTRON_SIDES, 6);
			data.SetInt32(VECTRON_MIRROR_X, 0);
			data.SetInt32(VECTRON_MIRROR_Y, 0);
			data.SetInt32(VECTRON_MIRROR_Z, 0);
			data.SetVector(VECTRON_DISTANCE, Vector());
			data.SetInt32(VECTRON_COUNT, 2);
			data.SetFloat(VECTRON_DISPLACE_HEIGHT, 20.0);
			data.SetFloat(VECTRON_DISPLACE_OFFSET, 0.0);
			data.SetFloat(VECTRON_DISPLACE_SIZE, 50.0);
			data.SetInt32(VECTRON_DISPLACE_OCTAVES, 4);
			data.SetInt32(VECTRON_DISPLACE_PROJECTION, VECTRON_PROJECTION_BOX);
			data.SetInt32(VECTRON_DISPLACE_REPEAT, 1);
			data.SetString(VECTRON_CODE, String(kScript));
			const Float values[kScriptValues] = { 60.0, 5.0, 100.0 };
			for (Int32 i = 0; i < kScriptValues; ++i)
				data.SetFloat(VECTRON_VALUE_1 + i, values[i]);
		}
		return SUPER::Init(node, isCloneInit);
	}

	virtual Bool GetDDescription(const GeListNode* node, Description* description, DESCFLAGS_DESC& flags) const override
	{
		if (!description->LoadDescription(node->GetType()))
			return false;
		iferr_scope_handler
		{
			return false;
		};
		flags |= DESCFLAGS_DESC::LOADED;
		// The values are named after the parameters of the code.
		const BaseObject* op = static_cast<const BaseObject*>(node);
		maxon::BaseArray<spkOslParameter> parameters;
		const Bool script = GetInt(op, VECTRON_TYPE, 0) == VECTRON_TYPE_SCRIPT;
		if (script)
		{
			parameters = GetParameters(GetCode(op)) iferr_return;
		}
		for (Int32 i = 0; i < kScriptValues; ++i)
			if (BaseContainer* item = description->GetParameterI(CreateDescID(DescLevel(VECTRON_VALUE_1 + i)), nullptr))
			{
				const Bool used = i < parameters.GetCount() && parameters[i].type <= 1;
				item->SetBool(DESC_HIDE, !used);
				if (used)
				{
					item->SetString(DESC_NAME, String(parameters[i].label, STRINGENCODING::UTF8));
					item->SetString(DESC_SHORT_NAME, String(parameters[i].label, STRINGENCODING::UTF8));
				}
			}
		return SUPER::GetDDescription(node, description, flags);
	}

	virtual Bool SetDParameter(GeListNode* node, const DescID& id, const GeData& data, DESCFLAGS_SET& flags) override
	{
		// Parameters that new code brings along begin with their default values.
		if (id[0].id == VECTRON_CODE)
		{
			iferr_scope_handler
			{
				return false;
			};
			BaseContainer& values = static_cast<BaseObject*>(node)->GetDataInstanceRef();
			const maxon::BaseArray<spkOslParameter> before = GetParameters(values.GetString(VECTRON_CODE)) iferr_return;
			const maxon::BaseArray<spkOslParameter> after = GetParameters(data.GetString()) iferr_return;
			for (Int32 i = 0; i < after.GetCount(); ++i)
				if (i >= before.GetCount() || strcmp(before[i].name, after[i].name) != 0)
					values.SetFloat(VECTRON_VALUE_1 + i, after[i].value[0]);
		}
		return SUPER::SetDParameter(node, id, data, flags);
	}

	virtual Bool GetDEnabling(const GeListNode* node, const DescID& id, const GeData& data, DESCFLAGS_ENABLE flags, const BaseContainer* itemdesc) const override
	{
		const BaseObject* op = static_cast<const BaseObject*>(node);
		const Int32 type = GetInt(op, VECTRON_TYPE, 0);
		auto any = [type](std::initializer_list<Int32> types) {
			for (Int32 t : types)
				if (t == type)
					return true;
			return false;
		};
		switch (id[0].id)
		{
			case VECTRON_RADIUS: return any({ VECTRON_TYPE_UNION, VECTRON_TYPE_INTERSECT, VECTRON_TYPE_SUBTRACT, VECTRON_TYPE_INK, VECTRON_TYPE_INSET, VECTRON_TYPE_OFFSET });
			case VECTRON_SIZE: return any({ VECTRON_TYPE_BOX, VECTRON_TYPE_SCRIPT });
			case VECTRON_CODE: return type == VECTRON_TYPE_SCRIPT;
			case VECTRON_RADIUS1: return any({ VECTRON_TYPE_CAPSULE, VECTRON_TYPE_CYLINDER, VECTRON_TYPE_PRISM, VECTRON_TYPE_SPHERE, VECTRON_TYPE_TORUS, VECTRON_TYPE_TUBE });
			case VECTRON_RADIUS2: return any({ VECTRON_TYPE_TORUS, VECTRON_TYPE_TUBE });
			case VECTRON_HEIGHT: return any({ VECTRON_TYPE_CAPSULE, VECTRON_TYPE_CYLINDER, VECTRON_TYPE_PRISM, VECTRON_TYPE_TUBE });
			case VECTRON_FILLET: return any({ VECTRON_TYPE_BOX, VECTRON_TYPE_CYLINDER, VECTRON_TYPE_PRISM, VECTRON_TYPE_TUBE });
			case VECTRON_SIDES: return type == VECTRON_TYPE_PRISM;
			case VECTRON_MIRROR_X:
			case VECTRON_MIRROR_Y:
			case VECTRON_MIRROR_Z:
			case VECTRON_DISTANCE:
			case VECTRON_COUNT: return type == VECTRON_TYPE_DOMAIN;
			case VECTRON_DISPLACE_HEIGHT:
			case VECTRON_DISPLACE_OFFSET:
			case VECTRON_DISPLACE_SIZE:
			case VECTRON_DISPLACE_TEXTURE: return type == VECTRON_TYPE_DISPLACEMENT;
			case VECTRON_DISPLACE_OCTAVES: return type == VECTRON_TYPE_DISPLACEMENT && !GetFilename(op, VECTRON_DISPLACE_TEXTURE).IsPopulated();
			case VECTRON_DISPLACE_PROJECTION: return type == VECTRON_TYPE_DISPLACEMENT && GetFilename(op, VECTRON_DISPLACE_TEXTURE).IsPopulated();
			case VECTRON_DISPLACE_REPEAT:
				return type == VECTRON_TYPE_DISPLACEMENT && GetFilename(op, VECTRON_DISPLACE_TEXTURE).IsPopulated()
					&& (GetInt(op, VECTRON_DISPLACE_PROJECTION, 0) == VECTRON_PROJECTION_SPHERE || GetInt(op, VECTRON_DISPLACE_PROJECTION, 0) == VECTRON_PROJECTION_CYLINDER);
			default: return SUPER::GetDEnabling(node, id, data, flags, itemdesc);
		}
	}

	virtual BaseObject* GetVirtualObjects(BaseObject* op, const HierarchyHelp* hh) override
	{
		Bool dirty = op->CheckCache(hh) || op->IsDirty(DIRTYFLAGS::DATA);
		if (!dirty)
			return op->GetCache();
		auto alloc = [](Int32 type) { return BaseObject::Alloc(type); };
		auto set = [](BaseObject* target, Int32 id, const GeData& value) { target->SetParameter(CreateDescID(DescLevel(id)), value, DESCFLAGS_SET::NONE); };
		const Float radius = Number(op, VECTRON_RADIUS1), second = Number(op, VECTRON_RADIUS2), height = Number(op, VECTRON_HEIGHT);
		BaseObject* shape = nullptr;
		switch (GetInt(op, VECTRON_TYPE, 0))
		{
			case VECTRON_TYPE_BOX:
			case VECTRON_TYPE_SCRIPT:
				if ((shape = alloc(Ocube)) != nullptr)
					set(shape, PRIM_CUBE_LEN, GetVector(op, VECTRON_SIZE, Vector(200.0)));
				break;
			case VECTRON_TYPE_SPHERE:
				if ((shape = alloc(Osphere)) != nullptr)
					set(shape, PRIM_SPHERE_RAD, radius);
				break;
			case VECTRON_TYPE_CAPSULE:
				if ((shape = alloc(Ocapsule)) != nullptr)
				{
					set(shape, PRIM_CAPSULE_RADIUS, radius);
					set(shape, PRIM_CAPSULE_HEIGHT, height);
				}
				break;
			case VECTRON_TYPE_CYLINDER:
			case VECTRON_TYPE_PRISM:
				if ((shape = alloc(Ocylinder)) != nullptr)
				{
					set(shape, PRIM_CYLINDER_RADIUS, radius);
					set(shape, PRIM_CYLINDER_HEIGHT, height);
					if (GetInt(op, VECTRON_TYPE, 0) == VECTRON_TYPE_PRISM)
						set(shape, PRIM_CYLINDER_SEG, maxon::Max(GetInt(op, VECTRON_SIDES, 6), Int32(3)));
				}
				break;
			case VECTRON_TYPE_TORUS:
				if ((shape = alloc(Otorus)) != nullptr)
				{
					set(shape, PRIM_TORUS_OUTERRAD, radius);
					set(shape, PRIM_TORUS_INNERRAD, second);
				}
				break;
			case VECTRON_TYPE_TUBE:
				if ((shape = alloc(Otube)) != nullptr)
				{
					set(shape, PRIM_TUBE_ORAD, maxon::Max(radius, second));
					set(shape, PRIM_TUBE_IRAD, maxon::Min(radius, second));
					set(shape, PRIM_TUBE_HEIGHT, height);
				}
				break;
			default: break;
		}
		return shape ? shape : BaseObject::Alloc(Onull);
	}
};

} // namespace

maxon::Result<Bool> CompileVectron(BaseObject* root, VectronProgram& program)
{
	iferr_scope;
	Extent extent;
	const Bool any = Emit(root, Matrix(), 0, program, extent) iferr_return;
	if (!any)
		return false;
	Vector limit = 0.5 * GetVector(root, VECTRON_BOUNDS, Vector(1000.0));
	for (Int32 i = 0; i < 3; ++i)
	{
		limit[i] = maxon::Max(Abs(limit[i]), 1e-3);
		program.lo[i] = extent.bounded ? maxon::Max(extent.lo[i], -limit[i]) : -limit[i];
		program.hi[i] = extent.bounded ? maxon::Min(extent.hi[i], limit[i]) : limit[i];
		if (program.lo[i] >= program.hi[i])
			return false;
		// Surfaces that touch the bounds exactly would be cut off here and there.
		const Float margin = 1e-3 * (program.hi[i] - program.lo[i]);
		program.lo[i] -= margin;
		program.hi[i] += margin;
	}
	return true;
}

} // namespace spektra

Bool RegisterSpektraVectron()
{
	BaseBitmap* icon = spektra::CreateIcon(spektra::Icon::SHADER, true);
	const Bool done = RegisterObjectPlugin(ID_SPEKTRA_VECTRON, GeLoadString(IDS_SPEKTRA_VECTRON), OBJECT_GENERATOR, spektra::VectronObject::Alloc,
		"Ospektravectron"_s, icon, 0);
	BaseBitmap::Free(icon);
	return done;
}
