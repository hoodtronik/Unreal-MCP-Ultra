# ue_levelops.py - bulk actor replacement, data layers, level instances. Behind replace_actors, data_layers and
# level_instances (Tools/src/tools/level-ops.ts).
import unreal

EAL = unreal.EditorAssetLibrary


def _eas():
    return unreal.get_editor_subsystem(unreal.EditorActorSubsystem)


def _world():
    return unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()


def _not_playing():
    if unreal.get_editor_subsystem(unreal.LevelEditorSubsystem).is_in_play_in_editor():
        raise ValueError("Stop Play In Editor first")


def _mesh_of(a):
    c = a.get_component_by_class(unreal.StaticMeshComponent)
    m = c.get_editor_property("static_mesh") if c else None
    return m.get_path_name().split(".")[0] if m else None


def _select(match):
    if not any(match.get(k) for k in ("labels", "labelContains", "className", "mesh", "folder", "tag")):
        raise ValueError("Give at least one match filter")
    labels = set(match.get("labels") or [])
    out = []
    for a in _eas().get_all_level_actors():
        lab = a.get_actor_label()
        if labels and lab not in labels:
            continue
        if match.get("labelContains") and match["labelContains"].lower() not in lab.lower():
            continue
        if match.get("className") and a.get_class().get_name() not in (match["className"], match["className"] + "_C"):
            continue
        if match.get("mesh") and _mesh_of(a) != match["mesh"].split(".")[0]:
            continue
        if match.get("folder"):
            f = str(a.get_folder_path())
            if f != match["folder"] and not f.startswith(match["folder"] + "/"):
                continue
        if match.get("tag") and match["tag"] not in [str(t) for t in a.tags]:
            continue
        out.append(a)
    missing = sorted(labels - {a.get_actor_label() for a in out})
    if missing:
        raise ValueError("No matching actor labelled: " + ", ".join(missing))
    if not out:
        raise ValueError("No actors match")
    return out


def _xf(a):
    t = a.get_actor_transform()
    r = t.rotation.rotator()
    return [t.translation.x, t.translation.y, t.translation.z, r.pitch, r.yaw, r.roll, t.scale3d.x, t.scale3d.y, t.scale3d.z]


def _same_xf(a, b):
    rot = [min(abs(x - y) % 360, 360 - abs(x - y) % 360) for x, y in zip(a[3:6], b[3:6])]
    return (max(abs(x - y) for x, y in zip(a[:3], b[:3])) < 0.1 and max(rot) < 0.1
            and max(abs(x - y) for x, y in zip(a[6:], b[6:])) < 0.001)


def _layer_sub():
    return unreal.get_editor_subsystem(unreal.DataLayerEditorSubsystem)


def _world_layers():
    return unreal.GameplayStatics.get_all_actors_of_class(_world(), unreal.WorldDataLayers)


def replace_actors(match, asset, keep_materials=False, dry=False, limit=500):
    _not_playing()
    acts = _select(match)
    if len(acts) > limit:
        raise ValueError("%d actors match, over the limit of %d; narrow the filter or raise 'limit'" % (len(acts), limit))
    if not EAL.does_asset_exist(asset.split(".")[0]):
        raise ValueError("Asset not found: " + asset)
    if str(EAL.find_asset_data(asset.split(".")[0]).asset_class_path.asset_name) == "World":
        raise ValueError("Target is a level; place it with level_instances")
    target = unreal.load_asset(asset)
    is_mesh = isinstance(target, unreal.StaticMesh)
    # Swapping the mesh in place keeps the same actor, so Sequencer and Blueprint references survive.
    rows = [{"label": a.get_actor_label(), "class": a.get_class().get_name(), "mesh": _mesh_of(a),
             "in_place": is_mesh and type(a) is unreal.StaticMeshActor} for a in acts]
    if dry:
        return {"ok": True, "dry": True, "rows": rows}
    layers = _layer_sub().get_all_data_layers() if _world_layers() else []
    members = [(l, set(_layer_sub().get_actors_from_data_layer(l))) for l in layers]
    keep = unreal.AttachmentRule.KEEP_WORLD
    with unreal.ScopedEditorTransaction("BlueprintMCP: replace actors"):
        for a, row in zip(acts, rows):
            want = _xf(a)
            if row["in_place"]:
                c = a.static_mesh_component
                a.modify()
                c.modify()
                c.set_editor_property("static_mesh", target)
                if not keep_materials:
                    c.set_editor_property("override_materials", [])
                row["ok"] = _mesh_of(a) == target.get_path_name().split(".")[0] and _same_xf(want, _xf(a))
                continue
            t = a.get_actor_transform()
            n = _eas().spawn_actor_from_object(target, t.translation, t.rotation.rotator())
            if n is None:
                row["ok"], row["why"] = False, "asset cannot be placed as an actor; original kept"
                continue
            if a.root_component and n.root_component:
                n.root_component.set_editor_property("mobility", a.root_component.get_editor_property("mobility"))
            n.set_actor_transform(t, False, False)
            n.set_folder_path(a.get_folder_path())
            n.tags = a.tags
            par = a.get_attach_parent_actor()
            if par:
                n.attach_to_actor(par, a.get_attach_parent_socket_name(), keep, keep, keep, False)
            kids = list(a.get_attached_actors())
            for k in kids:
                k.attach_to_actor(n, k.get_attach_parent_socket_name(), keep, keep, keep, False)
            for l, m in members:
                if a in m:
                    _layer_sub().add_actor_to_data_layer(n, l)
            gone = _eas().destroy_actor(a)
            n.set_actor_label(row["label"])
            row["children"] = len(kids)
            row["ok"] = bool(gone) and _same_xf(want, _xf(n)) and all(k.get_attach_parent_actor() == n for k in kids)
    return {"ok": True, "dry": False, "rows": rows}


# ---- data layers ----

def _need_layers():
    if not _world_layers():
        raise ValueError("This level has no data layers: they need a World Partition level (use folders or sublevels here)")


def _layer_row(l):
    rt = bool(l.is_runtime())
    return {"name": str(l.get_data_layer_short_name()), "type": "runtime" if rt else "editor",
            "visible": bool(l.is_visible()), "initially_visible": bool(l.is_initially_visible()),
            "initial_state": l.get_initial_runtime_state().name.lower() if rt else None,
            "actors": sorted(a.get_actor_label() for a in _layer_sub().get_actors_from_data_layer(l))}


def layers():
    _need_layers()
    return {"ok": True, "layers": [_layer_row(l) for l in _layer_sub().get_all_data_layers()]}


def _layer(name):
    _need_layers()
    hits = [l for l in _layer_sub().get_all_data_layers() if str(l.get_data_layer_short_name()) == name]
    if len(hits) != 1:
        raise ValueError("%d data layers named '%s'" % (len(hits), name))
    return hits[0]


def layer_create(asset, kind="editor"):
    _not_playing()
    _need_layers()
    asset = asset.split(".")[0]
    if not asset.startswith("/") or asset.count("/") < 2 or asset.startswith(("/Engine/", "/Script/")):
        raise ValueError("'asset' must be a project content path such as /Game/DataLayers/DL_Stage")
    pkg, name = asset.rsplit("/", 1)
    sub = _layer_sub()
    if any(str(l.get_data_layer_short_name()) == name for l in sub.get_all_data_layers()):
        raise ValueError("This level already has a data layer named '%s'" % name)
    want = getattr(unreal.DataLayerType, kind.upper())
    if EAL.does_asset_exist(asset):
        a = unreal.load_asset(asset)
        if not isinstance(a, unreal.DataLayerAsset):
            raise ValueError(asset + " is not a data layer asset")
        if a.get_type() != want:
            raise ValueError("%s already exists as a %s layer" % (asset, a.get_type().name.lower()))
    else:
        a = unreal.AssetToolsHelpers.get_asset_tools().create_asset(name, pkg, unreal.DataLayerAsset, unreal.DataLayerFactory())
        if a is None:
            raise ValueError("Could not create " + asset)
        a.set_editor_property("data_layer_type", want)
        EAL.save_loaded_asset(a, False)
    p = unreal.DataLayerCreationParameters()
    p.data_layer_asset = a
    p.world_data_layers = _world_layers()[0]
    with unreal.ScopedEditorTransaction("BlueprintMCP: create data layer"):
        if sub.create_data_layer_instance(p) is None:
            raise ValueError("The level refused the data layer")
    return {"ok": True, "layer": _layer_row(_layer(name))}


def layer_members(name, match, add=True):
    _not_playing()
    l, acts = _layer(name), _select(match)
    with unreal.ScopedEditorTransaction("BlueprintMCP: data layer members"):
        for a in acts:
            (_layer_sub().add_actor_to_data_layer if add else _layer_sub().remove_actor_from_data_layer)(a, l)
    now = set(_layer_sub().get_actors_from_data_layer(l))
    return {"ok": True, "layer": _layer_row(l), "changed": len(acts), "failed": sorted(a.get_actor_label() for a in acts if (a in now) != add)}


def layer_set(name, visible=None, initially_visible=None, initial_state=None):
    _not_playing()
    l, sub = _layer(name), _layer_sub()
    if initial_state and not l.is_runtime():
        raise ValueError("'%s' is an editor layer; only runtime layers have an initial state" % name)
    with unreal.ScopedEditorTransaction("BlueprintMCP: data layer state"):
        if visible is not None:
            sub.set_data_layer_visibility(l, bool(visible))
        if initially_visible is not None:
            sub.set_data_layer_is_initially_visible(l, bool(initially_visible))
        if initial_state:
            sub.set_data_layer_initial_runtime_state(l, getattr(unreal.DataLayerRuntimeState, initial_state.upper()))
    return {"ok": True, "layer": _layer_row(l)}


# ---- level instances ----

def _li_row(a):
    w = a.get_world_asset()
    # Measured on the loaded contents: the instance actor's own bounds include its editor icon.
    lvl, lo, hi = a.get_loaded_level(), None, None
    if lvl:
        for c in unreal.GameplayStatics.get_all_actors_of_class(_world(), unreal.Actor):
            if c.get_outer() == lvl and c.get_components_by_class(unreal.MeshComponent):
                o, e = c.get_actor_bounds(False)
                mn, mx = [o.x - e.x, o.y - e.y, o.z - e.z], [o.x + e.x, o.y + e.y, o.z + e.z]
                lo = [min(p, q) for p, q in zip(lo or mn, mn)]
                hi = [max(p, q) for p, q in zip(hi or mx, mx)]
    x = _xf(a)
    return {"label": a.get_actor_label(), "class": a.get_class().get_name(), "level": w.get_path_name().split(".")[0] if w else None,
            "location": [round(v, 2) for v in x[:3]], "rotation": [round(v, 2) for v in x[3:6]], "loaded": lvl is not None,
            "size": [round(q - p, 1) for p, q in zip(lo, hi)] if lo else None}


def instances():
    return {"ok": True, "instances": [_li_row(a) for a in _eas().get_all_level_actors() if isinstance(a, unreal.LevelInstance)]}


def instance_place(level, location, rotation, label=None):
    _not_playing()
    pkg = level.split(".")[0]
    if not EAL.does_asset_exist(pkg) or str(EAL.find_asset_data(pkg).asset_class_path.asset_name) != "World":
        raise ValueError("Level not found: " + level)
    if _world().get_path_name().split(".")[0] == pkg:
        raise ValueError("A level cannot contain an instance of itself")
    with unreal.ScopedEditorTransaction("BlueprintMCP: place level instance"):
        a = _eas().spawn_actor_from_class(unreal.LevelInstance, unreal.Vector(*location),
                                          unreal.Rotator(pitch=rotation[0], yaw=rotation[1], roll=rotation[2]))
        if not a.set_world_asset(unreal.load_asset(pkg)):
            _eas().destroy_actor(a)
            raise ValueError("Unreal refused this level as an instance (circular reference or unsupported World Partition level)")
        a.set_actor_label(label or pkg.rsplit("/", 1)[1])
        a.load_level_instance()
    return {"ok": True, "label": a.get_actor_label()}
