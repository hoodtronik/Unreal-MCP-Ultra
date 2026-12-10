# ue_audio.py - sound asset audit/setup and MetaSound building. Behind audio_report, audio_setup and metasound_build
# (Tools/src/tools/audio.ts). Loaded after ue_assetops.py, whose path helpers it uses. Same on 5.6 and 5.8.
# Loudness is measured in TypeScript (Tools/src/loudness.ts) from WAV files exported here.
import os
import unreal

# tool name -> (editor property, kind)
SOUND_PROPS = {
    "looping": ("looping", "value"), "volume": ("volume", "value"), "pitch": ("pitch", "value"), "priority": ("priority", "value"),
    "streaming": ("streaming", "value"), "compressionQuality": ("compression_quality", "value"),
    "soundClass": ("sound_class_object", "SoundClass"), "submix": ("sound_submix_object", "SoundSubmixBase"),
    "attenuation": ("attenuation_settings", "SoundAttenuation"), "concurrency": ("concurrency_set", "SoundConcurrency"),
    "compression": (None, "SoundAssetCompressionType"), "loading": ("loading_behavior", "SoundWaveLoadingBehavior"),
    "group": ("sound_group", "SoundGroup"),
}


def _get(obj, prop, default=None):
    try:
        return obj.get_editor_property(prop)
    except Exception:
        return default


def _ref(obj):
    return str(obj.get_path_name()).split(".")[0] if obj else None


def _enum(v):
    return v.name if hasattr(v, "name") else str(v)


def _sounds(paths):
    """Sound packages for a list of assets and folders. Waves with their own audio data only, unless named directly."""
    out = []
    for p in paths:
        p = _pkg(p)
        if EAL.does_asset_exist(p):
            out.append(p)
        elif EAL.does_directory_exist(p):
            f = unreal.ARFilter(class_paths=[unreal.TopLevelAssetPath("/Script/Engine", "SoundWave")], package_paths=[p], recursive_paths=True)
            out += sorted(str(a.package_name) for a in (_ar().get_assets(f) or []))
        else:
            raise ValueError("No such asset or folder: " + p)
    return list(dict.fromkeys(out))


def _sound_state(a):
    """Every value audio_setup can change, as plain data."""
    out = {}
    for key, (prop, kind) in SOUND_PROPS.items():
        if key == "compression":
            out[key] = _enum(a.get_sound_asset_compression_type()) if isinstance(a, unreal.SoundWave) else None
            continue
        v = _get(a, prop)
        if kind == "value":
            out[key] = round(v, 5) if isinstance(v, float) else v
        elif key == "concurrency":
            out[key] = sorted(_ref(c) for c in v if c) if v else []
        elif kind.startswith("Sound") and (v is None or isinstance(v, unreal.Object)):
            out[key] = _ref(v)
        else:
            out[key] = _enum(v)
    return out


def sound_report(paths, limit, export_dir=None):
    found = _sounds(paths)
    rows = []
    for p in found[:limit]:
        a = unreal.load_asset(p)
        if not isinstance(a, unreal.SoundBase):
            raise ValueError("%s is a %s, not a sound" % (p, a.get_class().get_name() if a else "missing asset"))
        f = package_file(p)
        row = {"path": p, "class": a.get_class().get_name(), "duration": round(float(_get(a, "duration", 0) or 0), 4), "channels": _get(a, "num_channels"),
               "bytes": os.path.getsize(f) if f else 0, "read_only": _read_only(p), "state": _sound_state(a)}
        rows.append(row)
        if export_dir and row["class"] == "SoundWave":
            t = unreal.AssetExportTask()
            wav = os.path.join(export_dir, "%d.wav" % len(rows)).replace("\\", "/")
            t.set_editor_properties({"object": a, "filename": wav, "automated": True, "prompt": False, "replace_identical": True, "exporter": unreal.SoundExporterWAV()})
            row["wav"] = wav if unreal.Exporter.run_asset_export_task(t) and os.path.isfile(wav) else None
    return {"ok": True, "total": len(found), "rows": rows}


def _enum_value(kind, name):
    e = getattr(unreal, kind)
    want = str(name).replace("_", "").lower()
    for n in dir(e):
        if n.isupper() and n.replace("_", "").lower() == want:
            return getattr(e, n)
    raise ValueError("%s has no '%s'. It has: %s" % (kind, name, ", ".join(n for n in dir(e) if n.isupper())))


def _convert(key, value):
    kind = SOUND_PROPS[key][1]
    if kind == "value":
        return value
    if kind in ("SoundAssetCompressionType", "SoundWaveLoadingBehavior", "SoundGroup"):
        return _enum_value(kind, value)
    assets = []
    for v in (value if isinstance(value, list) else [value] if value else []):
        a = unreal.load_asset(_pkg(v)) if EAL.does_asset_exist(_pkg(v)) else None
        if not isinstance(a, getattr(unreal, kind)):
            raise ValueError("%s: %s is %s" % (key, v, "a " + a.get_class().get_name() if a else "not found"))
        assets.append(a)
    return assets if key == "concurrency" else assets[0] if assets else None


def sound_setup(paths, settings, per_asset, save, dry):
    """settings: for every sound; per_asset: {path: {..}} on top (loudness matching)."""
    found = _sounds(paths)
    # Everything is checked before anything is changed, so a bad value cannot leave half a batch applied.
    plan = []
    for p in found:
        _writable(p)
        a = unreal.load_asset(p)
        if not isinstance(a, unreal.SoundBase):
            raise ValueError("%s is not a sound" % p)
        want = dict(settings)
        want.update(per_asset.get(p, {}))
        now = _sound_state(a)
        for k in want:
            if now[k] is None and SOUND_PROPS[k][1] in ("value", "SoundAssetCompressionType"):
                raise ValueError("%s (%s) has no setting '%s'" % (p, a.get_class().get_name(), k))
        plan.append((p, a, {k: _convert(k, v) for k, v in want.items()}, want, now))
    rows = []
    for p, a, values, want, now in plan:
        row = {"path": p, "before": {k: now[k] for k in want}, "read_only": _read_only(p), "saved": False}
        rows.append(row)
        if dry or row["read_only"]:
            row["after"] = row["before"]
            continue
        with unreal.ScopedEditorTransaction("Audio setup"):
            for k, v in values.items():
                if k == "compression":
                    a.modify()
                    a.set_sound_asset_compression_type(v)
                else:
                    a.set_editor_property(SOUND_PROPS[k][0], v)
        state = _sound_state(a)
        row["after"] = {k: state[k] for k in want}
        row["wrong"] = [k for k in want if not _same(k, values[k], state[k])]
        if save and not row["wrong"]:
            row["saved"] = bool(EAL.save_loaded_asset(a, False))
    return {"ok": True, "dry": dry, "rows": rows}


def _same(key, value, state):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        if key == "concurrency":
            return sorted(_ref(v) for v in value) == state
        return (_ref(value) if isinstance(value, unreal.Object) else _enum(value) if SOUND_PROPS[key][1] != "value" and value is not None else value) == state
    return abs(value - state) < 1e-3


def sound_create(kind, path, parent=None, falloff=None, inner=None, max_count=None):
    """A Sound Class, Submix, Attenuation or Concurrency asset."""
    cls = {"class": "SoundClass", "submix": "SoundSubmix", "attenuation": "SoundAttenuation", "concurrency": "SoundConcurrency"}[kind]
    path = _writable(path)
    if EAL.does_asset_exist(path):
        raise ValueError("Already exists: " + path)
    up = None
    if parent:
        up = unreal.load_asset(_pkg(parent)) if EAL.does_asset_exist(_pkg(parent)) else None
        if kind not in ("class", "submix") or not isinstance(up, getattr(unreal, cls)):
            raise ValueError("parent must be an existing %s, and only classes and submixes have one" % cls)
        if _read_only(_pkg(parent)):
            raise ValueError("The parent is read-only, check it out first: " + parent)
    folder, name = path.rsplit("/", 1)
    a = unreal.AssetToolsHelpers.get_asset_tools().create_asset(name, folder, getattr(unreal, cls), getattr(unreal, cls + "Factory")())
    if not a:
        raise RuntimeError("Unreal did not create " + path)
    changed = [a]
    if up:
        # The editor keeps both directions: the child's parent and the parent's list of children.
        prop = "child_classes" if kind == "class" else "child_submixes"
        if kind == "class":
            up.set_editor_property(prop, list(up.get_editor_property(prop)) + [a])
        else:
            unreal.BlueprintMCPAudioLibrary.set_submix_parent(a, up)
        if a not in list(up.get_editor_property(prop)):
            raise RuntimeError("The parent did not accept the new " + cls)
        changed.append(up)
    if kind == "attenuation" and (falloff or inner):
        s = a.get_editor_property("attenuation")
        if falloff:
            s.set_editor_property("falloff_distance", float(falloff))
        if inner:
            s.set_editor_property("attenuation_shape_extents", unreal.Vector(float(inner), 0, 0))
        a.set_editor_property("attenuation", s)
    if kind == "concurrency" and max_count:
        s = a.get_editor_property("concurrency")
        s.set_editor_property("max_count", int(max_count))
        a.set_editor_property("concurrency", s)
    saved = [bool(EAL.save_loaded_asset(x, False)) for x in changed]
    out = {"ok": True, "path": path, "class": cls, "saved": all(saved), "parent": _ref(_get(a, "parent_class" if kind == "class" else "parent_submix")) if up else None}
    if kind == "attenuation":
        s = a.get_editor_property("attenuation")
        out["falloff"], out["inner"] = s.get_editor_property("falloff_distance"), s.get_editor_property("attenuation_shape_extents").x
    if kind == "concurrency":
        out["max_count"] = a.get_editor_property("concurrency").get_editor_property("max_count")
    return out


# ---------------- MetaSound ----------------

FORMATS = {"mono": "MONO", "stereo": "STEREO"}




def _literal(sub, data_type, value):
    """Unreal literal for a pin type, or None when the value does not suit it."""
    base, _, arr = str(data_type).partition(":Array")
    is_array = str(data_type).endswith(":Array")
    if is_array != isinstance(value, list):
        return None
    vals = value if is_array else [value]
    num = all(isinstance(v, (int, float)) and not isinstance(v, bool) for v in vals)
    suffix = "_array_meta_sound_literal" if is_array else "_meta_sound_literal"

    def make(kind, vs):
        r = getattr(sub, "create_%s%s" % (kind, suffix))(vs if is_array else vs[0])
        return r[0] if isinstance(r, tuple) else r

    if base in ("Float", "Time", "Audio"):
        return make("float", [float(v) for v in vals]) if num else None
    if base == "Int32" or base.startswith("Enum:"):
        return make("int", [int(v) for v in vals]) if num and all(float(v).is_integer() for v in vals) else None
    if base in ("Bool", "Trigger"):
        return make("bool", vals) if all(isinstance(v, bool) for v in vals) else None
    if base == "String":
        return make("string", vals) if all(isinstance(v, str) for v in vals) else None
    if all(isinstance(v, str) for v in vals):
        objs = [unreal.load_asset(_pkg(v)) if v and EAL.does_asset_exist(_pkg(v)) else None for v in vals]
        return make("object", objs) if all(objs) else None
    return None


def metasound_build(spec, dry=False):
    """Build a MetaSound Source from {asset, format, oneShot, inputs, nodes, wires, overwrite}. Nothing is written unless
    every node, value and wire was accepted."""
    path = _writable(spec["asset"])
    existing = unreal.load_asset(path) if EAL.does_asset_exist(path) else None
    if existing and not spec.get("overwrite"):
        raise ValueError("Already exists: %s. Pass overwrite to replace its graph" % path)
    if existing and not isinstance(existing, unreal.MetaSoundSource):
        raise ValueError("%s is a %s, not a MetaSound Source" % (path, existing.get_class().get_name()))
    if existing and _read_only(path):
        raise ValueError("Read-only on disk, check out first: " + path)
    sub = unreal.get_engine_subsystem(unreal.MetaSoundBuilderSubsystem)
    ok = unreal.MetaSoundBuilderResult.SUCCEEDED
    bad = []
    tmp = "MCP_%s" % unreal.Guid.new_guid() if hasattr(unreal.Guid, "new_guid") else "MCP_%d" % id(spec)
    made = sub.create_source_builder(tmp, getattr(unreal.MetaSoundOutputAudioFormat, FORMATS[spec["format"]]), bool(spec["oneShot"]))
    b, on_play, on_finished, audio_out, res = made
    if res != ok or not b:
        raise RuntimeError("Unreal could not start a MetaSound builder")
    try:
        sources = {("input", "OnPlay"): on_play}
        targets = {}
        outs = ["Audio"] if spec["format"] == "mono" else ["Left", "Right"]
        for n, h in zip(outs, audio_out):
            targets[("output", n)] = h
        if spec["oneShot"]:
            targets[("output", "OnFinished")] = on_finished
        types = {}
        for i in spec["inputs"]:
            lit = _literal(sub, i["type"], i["default"])
            if lit is None:
                bad.append("input %s: %r is not a value of type %s" % (i["name"], i["default"], i["type"]))
                continue
            h, res = b.add_graph_input_node(i["name"], i["type"], lit)
            if res != ok:
                bad.append("input %s: not accepted (is '%s' a MetaSound type? Float, Int32, Bool, Trigger, String, Time, Audio, WaveAsset)" % (i["name"], i["type"]))
                continue
            sources[("input", i["name"])] = h
        nodes = {}
        for n in spec["nodes"]:
            if n["name"] in nodes or n["name"] in ("input", "output"):
                bad.append("node name '%s' is used twice or reserved" % n["name"])
                continue
            parts = n["class"].split(".")
            cn = unreal.MetasoundFrontendClassName()
            # "Namespace.Name.Variant"; the namespace itself never has a dot, the variant may be missing.
            cn.set_editor_property("namespace", parts[0])
            cn.set_editor_property("name", parts[1] if len(parts) > 1 else "")
            cn.set_editor_property("variant", ".".join(parts[2:]))
            h, res = b.add_node_by_class_name(cn, int(n.get("major") or 1))
            if res != ok:
                bad.append("node %s: there is no node class '%s' (major version %s). Search with metasound_nodes" % (n["name"], n["class"], n.get("major") or 1))
                continue
            nodes[n["name"]] = h
            pins_in, pins_out = {}, {}
            for p in b.find_node_inputs(h)[0]:
                pn, pt, _ = b.get_node_input_data(p)
                pins_in[str(pn)] = p
                types[(n["name"], str(pn))] = str(pt)
            for p in b.find_node_outputs(h)[0]:
                pn, pt, _ = b.get_node_output_data(p)
                pins_out[str(pn)] = p
            for pn, p in pins_in.items():
                targets[(n["name"], pn)] = p
            for pn, p in pins_out.items():
                sources[(n["name"], pn)] = p
            for pn, v in (n.get("values") or {}).items():
                if pn not in pins_in:
                    bad.append("node %s has no input '%s'. Inputs: %s" % (n["name"], pn, ", ".join(pins_in) or "(none)"))
                    continue
                t = types[(n["name"], pn)]
                lit = _literal(sub, t, v)
                if lit is None or b.set_node_input_default(pins_in[pn], lit) != ok:
                    bad.append("node %s, %s: %r is not a value of type %s" % (n["name"], pn, v, t))
        wired = set()
        failed_nodes = {n["name"] for n in spec["nodes"]} - set(nodes)
        for w in spec["wires"]:
            f, t = tuple(w["from"]), tuple(w["to"])
            label = "%s.%s -> %s.%s" % (f + t)
            if f[0] in failed_nodes or t[0] in failed_nodes:
                continue
            for end, table, what in ((f, sources, "output"), (t, targets, "input")):
                if end not in table:
                    have = [k[1] for k in table if k[0] == end[0]]
                    bad.append("wire %s: %s" % (label, "%s has no %s '%s'. It has: %s" % (end[0], what, end[1], ", ".join(have)) if have else "there is no '%s' with %ss" % (end[0], what)))
            if f not in sources or t not in targets:
                continue
            if t in wired:
                bad.append("wire %s: that input already has a wire" % label)
            elif b.connect_nodes(sources[f], targets[t]) != ok or not b.nodes_are_connected(sources[f], targets[t]):
                bad.append("wire %s: Unreal refused it (the two types differ, or it makes a loop)" % label)
            wired.add(t)
        if not any(("output", o) in wired for o in outs):
            bad.append("nothing is wired to output.%s, so it would be silent" % " or output.".join(outs))
        if bad:
            return {"ok": True, "written": False, "problems": bad}
        if dry:
            return {"ok": True, "written": False, "problems": []}
        ed = unreal.get_editor_subsystem(unreal.MetaSoundEditorSubsystem)
        # Left to right by distance from the start, so a person opening it sees a graph and not a pile.
        col = {n: 0 for n in nodes}
        for _ in nodes:
            for w in spec["wires"]:
                if w["from"][0] in col and w["to"][0] in col:
                    col[w["to"][0]] = min(len(nodes), max(col[w["to"][0]], col[w["from"][0]] + 1))
        used = {}
        for n, h in nodes.items():
            r = used.get(col[n], 0)
            used[col[n]] = r + 1
            ed.set_node_location(b, h, unreal.Vector2D(400 + 350 * col[n], 250 * r))
        if existing:
            err = unreal.BlueprintMCPAudioLibrary.overwrite_meta_sound(b, existing)
            if err:
                raise RuntimeError(err)
            asset = existing
        else:
            folder, name = path.rsplit("/", 1)
            r = ed.build_to_asset(b, "BlueprintMCP", name, folder)
            asset = unreal.load_asset(path) if r[1] == ok else None
        if not asset:
            raise RuntimeError("Unreal did not create " + path)
        saved = bool(EAL.save_loaded_asset(asset, False)) and package_file(path) is not None
        return {"ok": True, "written": True, "saved": saved, "problems": [], "path": path}
    finally:
        sub.unregister_source_builder(tmp)
