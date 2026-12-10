# ue_input.py - Enhanced Input assets: Input Actions and Input Mapping Contexts. Behind input_setup
# (Tools/src/tools/game-systems.ts). Plain editor scripting API.
# CLAUDE-NOTE (2026-12-10): 5.7 moved a context's mappings from "mappings" into the struct "default_key_mappings"; both
# are handled in _rows / _set_rows. Mappings are written through map_key (the same on both), then triggers and
# modifiers are put on the rows, because map_key hands Python a copy.
import unreal

EAL = unreal.EditorAssetLibrary
_KNOWN = ("hold_time_threshold", "tap_release_time_threshold", "actuation_threshold", "interval", "trigger_limit", "b_is_one_shot",
          "lower_threshold", "upper_threshold", "scalar", "order", "b_x", "b_y", "b_z", "exponent", "speed")


def _pkg(path):
    return str(path).split(".")[0].rstrip("/")


def _load(path, cls):
    a = EAL.load_asset(_pkg(path)) if EAL.does_asset_exist(_pkg(path)) else None
    return a if isinstance(a, cls) else None


def _plain(v):
    if isinstance(v, (bool, int, float, str)):
        return v
    if isinstance(v, unreal.EnumBase):
        return v.name
    if isinstance(v, unreal.Vector):
        return [v.x, v.y, v.z]
    return str(v)


def _sub(o):
    name = o.get_class().get_name()
    for prefix in ("InputTrigger", "InputModifier"):
        if name.startswith(prefix) and len(name) > len(prefix):
            name = name[len(prefix):]
    cdo = unreal.get_default_object(o.get_class())
    props = {}
    for k in _KNOWN:
        try:
            v = o.get_editor_property(k)
            if v != cdo.get_editor_property(k):
                props[k] = _plain(v)
        except Exception:
            pass
    return {"class": name, "props": props}


def _subs(arr):
    return [_sub(o) for o in (arr or []) if o]


def _make(spec, prefix, outer, problems, where):
    """A trigger or modifier object from {class, props}."""
    name = str(spec.get("class") or "")
    cls = getattr(unreal, prefix + name, None) or getattr(unreal, name, None)
    base = unreal.InputTrigger if prefix == "InputTrigger" else unreal.InputModifier
    if not (isinstance(cls, type) and issubclass(cls, base)):
        problems.append("%s: '%s' is not a%s" % (where, name, " trigger (Hold, Pressed, Released, Tap, Pulse, Down)" if base is unreal.InputTrigger
                                                 else " modifier (Negate, DeadZone, Scalar, SwizzleAxis, Smooth)"))
        return None
    o = unreal.new_object(cls, outer) if outer else unreal.new_object(cls)  # no outer: a tryout object in the transient package
    for k, v in (spec.get("props") or {}).items():
        try:
            cur = o.get_editor_property(k)
            if isinstance(cur, unreal.EnumBase) and isinstance(v, str):
                v = getattr(type(cur), v.upper())
            elif isinstance(cur, unreal.Vector) and isinstance(v, (list, tuple)):
                v = unreal.Vector(*v)
            o.set_editor_property(k, v)
        except Exception as e:
            problems.append("%s: %s.%s: %s" % (where, name, k, str(e).splitlines()[0][:200]))
    return o


def _rows(imc):
    try:
        d = imc.get_editor_property("default_key_mappings")
        return list(d.get_editor_property("mappings")), d
    except Exception:
        return list(imc.get_editor_property("mappings")), None


def _set_rows(imc, rows, d):
    if d is None:
        imc.set_editor_property("mappings", rows)
    else:
        d.set_editor_property("mappings", rows)
        imc.set_editor_property("default_key_mappings", d)


def _key(name):
    k = unreal.Key()
    k.set_editor_property("key_name", name)
    return k


def _key_name(k):
    return str(k.get_editor_property("key_name"))


def _action_row(a):
    return {"path": _pkg(a.get_path_name()), "valueType": a.get_editor_property("value_type").name.title().replace("1d", "1D").replace("2d", "2D").replace("3d", "3D"),
            "triggers": _subs(a.get_editor_property("triggers")), "modifiers": _subs(a.get_editor_property("modifiers"))}


def _context_row(c):
    rows, _ = _rows(c)
    return {"path": _pkg(c.get_path_name()), "mappings": [
        {"action": _pkg(r.get_editor_property("action").get_path_name()) if r.get_editor_property("action") else "(none)",
         "key": _key_name(r.get_editor_property("key")),
         "triggers": _subs(r.get_editor_property("triggers")), "modifiers": _subs(r.get_editor_property("modifiers"))} for r in rows]}


def input_read(folder):
    ar = unreal.AssetRegistryHelpers.get_asset_registry()
    out = {"ok": True, "actions": [], "contexts": []}
    for ad in sorted(ar.get_assets_by_path(_pkg(folder), True) or [], key=lambda a: str(a.package_name)):
        cls = str(ad.asset_class_path.asset_name)
        if cls == "InputAction":
            out["actions"].append(_action_row(ad.get_asset()))
        elif cls == "InputMappingContext":
            out["contexts"].append(_context_row(ad.get_asset()))
    return out


_TYPES = {"Boolean": "BOOLEAN", "Axis1D": "AXIS1D", "Axis2D": "AXIS2D", "Axis3D": "AXIS3D"}


def _check_new(path, problems):
    p = _pkg(path)
    if not p.startswith("/") or p.count("/") < 2 or (p + "/").startswith(("/Engine/", "/Script/", "/Temp/")):
        problems.append("'%s' is not a project asset path like /Game/Input/IA_Jump" % path)
    elif EAL.does_asset_exist(p):
        problems.append("'%s' is another kind of asset" % p)


def input_write(actions, contexts):
    problems = []
    valid_keys = None
    # 1. Everything is checked before anything is made or changed.
    new_actions = set()
    for a in actions:
        if not _load(a["path"], unreal.InputAction):
            _check_new(a["path"], problems)
            new_actions.add(_pkg(a["path"]))
        for kind, prefix in (("triggers", "InputTrigger"), ("modifiers", "InputModifier")):
            for s in a.get(kind) or []:
                _make(s, prefix, None, problems, _pkg(a["path"]))
    for c in contexts:
        if not _load(c["path"], unreal.InputMappingContext):
            _check_new(c["path"], problems)
        for m in c["mappings"]:
            where = "%s, %s" % (_pkg(c["path"]), m.get("key"))
            if _pkg(m["action"]) not in new_actions and not _load(m["action"], unreal.InputAction):
                problems.append("%s: there is no Input Action '%s'" % (where, m["action"]))
            if not unreal.InputLibrary.key_is_valid(_key(m["key"])):
                problems.append("%s: '%s' is not a key. Examples: W, SpaceBar, LeftMouseButton, Gamepad_FaceButton_Bottom, Gamepad_Left2D, Mouse2D" % (_pkg(c["path"]), m["key"]))
            for kind, prefix in (("triggers", "InputTrigger"), ("modifiers", "InputModifier")):
                for s in m.get(kind) or []:
                    _make(s, prefix, None, problems, where)
    if problems:
        return {"ok": True, "problems": problems}

    tools = unreal.AssetToolsHelpers.get_asset_tools()

    def create(path, cls, factory):
        p = _pkg(path)
        folder, _, name = p.rpartition("/")
        return tools.create_asset(name, folder, cls, factory)

    touched = []
    with unreal.ScopedEditorTransaction("Input setup"):
        for a in actions:
            ia = _load(a["path"], unreal.InputAction) or create(a["path"], unreal.InputAction, unreal.InputAction_Factory())
            if not ia:
                return {"ok": False, "error": "Could not create %s" % a["path"]}
            ia.modify()
            if a.get("valueType"):
                ia.set_editor_property("value_type", getattr(unreal.InputActionValueType, _TYPES[a["valueType"]]))
            for kind, prefix in (("triggers", "InputTrigger"), ("modifiers", "InputModifier")):
                if a.get(kind) is not None:
                    ia.set_editor_property(kind, [_make(s, prefix, ia, problems, "") for s in a[kind]])
            touched.append(ia)
        for c in contexts:
            imc = _load(c["path"], unreal.InputMappingContext) or create(c["path"], unreal.InputMappingContext, unreal.InputMappingContext_Factory())
            if not imc:
                return {"ok": False, "error": "Could not create %s" % c["path"]}
            imc.modify()
            if c.get("replace"):
                imc.unmap_all()
            for m in c["mappings"]:
                ia = _load(m["action"], unreal.InputAction)
                imc.unmap_key(ia, _key(m["key"]))
                imc.map_key(ia, _key(m["key"]))
            rows, d = _rows(imc)
            for m in c["mappings"]:
                ia = _load(m["action"], unreal.InputAction)
                for r in rows:
                    if r.get_editor_property("action") == ia and _key_name(r.get_editor_property("key")) == m["key"]:
                        for kind, prefix in (("triggers", "InputTrigger"), ("modifiers", "InputModifier")):
                            r.set_editor_property(kind, [_make(s, prefix, imc, problems, "") for s in m.get(kind) or []])
            _set_rows(imc, rows, d)
            touched.append(imc)

    unsaved = [_pkg(t.get_path_name()) for t in touched if not EAL.save_loaded_asset(t, False)]
    out = {"ok": True, "problems": [], "unsaved": unsaved, "actions": [], "contexts": []}
    for t in touched:
        (out["actions"] if isinstance(t, unreal.InputAction) else out["contexts"]).append(_action_row(t) if isinstance(t, unreal.InputAction) else _context_row(t))
    return out
