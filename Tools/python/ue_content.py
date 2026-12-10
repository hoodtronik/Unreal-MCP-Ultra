# ue_content.py - bringing files in and editing table assets. Behind import_files and data_table
# (Tools/src/tools/content.ts). Plain editor scripting API, the same on 5.6 and 5.8.
import json
import os

import unreal

EAL = unreal.EditorAssetLibrary
DTL = unreal.DataTableFunctionLibrary


def _pkg(path):
    return str(path).split(".")[0].rstrip("/")


def _describe(obj):
    """What was actually made, measured on the asset."""
    d = {"path": _pkg(obj.get_path_name()), "class": obj.get_class().get_name()}
    try:
        if isinstance(obj, unreal.Texture2D):
            d["detail"] = "%dx%d, %s%s" % (obj.blueprint_get_size_x(), obj.blueprint_get_size_y(),
                                          obj.get_editor_property("compression_settings").name,
                                          ", sRGB" if obj.get_editor_property("srgb") else ", linear")
        elif isinstance(obj, unreal.StaticMesh):
            sub = unreal.get_editor_subsystem(unreal.StaticMeshEditorSubsystem)
            b = obj.get_bounds().box_extent
            d["detail"] = "%d vertices, %d LODs, %d material slots, %.0fx%.0fx%.0f cm" % (
                sub.get_number_verts(obj, 0), sub.get_lod_count(obj), len(obj.static_materials), b.x * 2, b.y * 2, b.z * 2)
        elif isinstance(obj, unreal.SkeletalMesh):
            d["detail"] = "%d material slots, skeleton %s" % (len(obj.materials), _pkg(obj.skeleton.get_path_name()) if obj.skeleton else "none")
        elif isinstance(obj, unreal.SoundWave):
            d["detail"] = "%.2f s, %d channels" % (obj.get_editor_property("duration"), obj.get_editor_property("num_channels"))
        elif isinstance(obj, unreal.AnimSequence):
            d["detail"] = "%.2f s" % obj.get_play_length()
    except Exception as e:  # a detail that cannot be read is not a failed import
        d["detail"] = "(details unreadable: %s)" % e
    return d


def import_files(files, folder, replace, dry_run):
    folder = _pkg(folder)
    problems = []
    if not folder.startswith("/Game") and not folder.startswith("/"):
        problems.append("folder must be a content path such as /Game/Imported")
    plan = []
    for f in files:
        src = f["file"]
        name = f.get("name") or os.path.splitext(os.path.basename(src))[0]
        if not os.path.isfile(src):
            problems.append("%s: no such file" % src)
            continue
        dest = "%s/%s" % (folder, name)
        if EAL.does_asset_exist(dest) and not replace:
            problems.append("%s exists already (pass replace=true to import over it)" % dest)
        plan.append({"file": src, "name": name, "dest": dest, "bytes": os.path.getsize(src)})
    if problems or dry_run:
        return {"ok": True, "problems": problems, "plan": plan}

    tasks = []
    for p in plan:
        t = unreal.AssetImportTask()
        t.filename = p["file"]
        t.destination_path = folder
        t.destination_name = p["name"]
        t.automated = True       # no option dialogs: Unreal's defaults for the file type
        t.replace_existing = bool(replace)
        t.save = True
        tasks.append(t)
    unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks(tasks)

    rows = []
    for p, t in zip(plan, tasks):
        made = [unreal.load_object(None, str(x)) for x in (t.imported_object_paths or [])]
        made = [m for m in made if m]
        rows.append({"file": p["file"], "assets": [_describe(m) for m in made],
                     "onDisk": all(EAL.does_asset_exist(_pkg(m.get_path_name())) for m in made) if made else False})
    return {"ok": True, "problems": [], "imported": rows}


# ------------------------------------------------------------------ data tables

def _table(path):
    a = EAL.load_asset(_pkg(path)) if EAL.does_asset_exist(_pkg(path)) else None
    return a if isinstance(a, unreal.DataTable) else None


def _export(table):
    r = DTL.export_data_table_to_json_string(table)
    s = r[-1] if isinstance(r, tuple) else r
    return json.loads(s) if s else []


def _struct(name):
    for cand in (name, "/Script/Engine." + name, "/Script/CoreUObject." + name, "/Script/GameplayAbilities." + name):
        try:
            o = unreal.load_object(None, cand)
        except Exception:
            o = None
        if isinstance(o, unreal.ScriptStruct):
            return o
    a = EAL.load_asset(_pkg(name)) if name.startswith("/") and EAL.does_asset_exist(_pkg(name)) else None
    return a if isinstance(a, unreal.ScriptStruct) else None


def _read(table):
    st = DTL.get_data_table_row_struct(table)
    cols = [str(c) for c in DTL.get_data_table_column_export_names(table)]
    return {"ok": True, "path": _pkg(table.get_path_name()), "rowStruct": st.get_path_name() if st else None,
            "columns": cols, "rows": _export(table)}


def table_read(path):
    t = _table(path)
    if not t:
        return {"ok": False, "error": "%s is not a Data Table" % path}
    return _read(t)


def _same(want, got):
    if isinstance(want, bool) or isinstance(got, bool):
        return bool(want) == bool(got) if not isinstance(got, str) else str(want).lower() == got.lower()
    if isinstance(want, (int, float)) and isinstance(got, (int, float)):
        return abs(float(want) - float(got)) <= 1e-4 * max(1.0, abs(float(want)))
    if isinstance(want, dict) and isinstance(got, dict):
        return all(k in got and _same(v, got[k]) for k, v in want.items())
    if isinstance(want, list) and isinstance(got, list):
        return len(want) == len(got) and all(_same(a, b) for a, b in zip(want, got))
    return str(want) == str(got)


def table_write(path, row_struct, rows, remove, replace, dry_run):
    path = _pkg(path)
    t = _table(path)
    problems = []
    created = False
    if EAL.does_asset_exist(path) and not t:
        return {"ok": False, "error": "%s exists and is not a Data Table" % path}
    st = None
    if not t:
        if not row_struct:
            return {"ok": False, "error": "%s does not exist: pass rowStruct to create it" % path}
        st = _struct(row_struct)
        if not st:
            return {"ok": False, "error": "row struct '%s' not found (a /Script/Module.Name path or a struct asset path)" % row_struct}
        if dry_run:
            return {"ok": True, "problems": [], "dryRun": True, "wouldCreate": path}
        f = unreal.DataTableFactory()
        f.set_editor_property("struct", st)
        t = unreal.AssetToolsHelpers.get_asset_tools().create_asset(path.rsplit("/", 1)[1], path.rsplit("/", 1)[0], unreal.DataTable, f)
        if not t:
            return {"ok": False, "error": "Could not create %s" % path}
        created = True

    before = _export(t)
    cols = set(str(c) for c in DTL.get_data_table_column_export_names(t))
    by_name = {} if replace else {r["Name"]: dict(r) for r in before}
    for name in remove or []:
        if name not in by_name and not replace:
            problems.append("row '%s' does not exist" % name)
        by_name.pop(name, None)
    for r in rows or []:
        name = r.get("name")
        if not name:
            problems.append("a row has no name")
            continue
        for k in (r.get("values") or {}):
            if k not in cols:
                problems.append("row '%s': no column '%s' (columns: %s)" % (name, k, ", ".join(sorted(cols))))
        cur = by_name.get(name, {"Name": name})
        cur.update(r.get("values") or {})
        by_name[name] = cur
    if problems:
        if created:
            EAL.delete_asset(path)
        return {"ok": True, "problems": problems}

    # CLAUDE-NOTE: FillDataTableFromJSONString empties the table first and reports little, so the result is read back
    # and compared with the request; on any difference the rows from before are put back.
    wanted = list(by_name.values())
    DTL.fill_data_table_from_json_string(t, json.dumps(wanted))
    after = {r["Name"]: r for r in _export(t)}
    for w in wanted:
        got = after.get(w["Name"])
        if got is None:
            problems.append("row '%s' was not accepted" % w["Name"])
            continue
        for r in rows or []:
            if r.get("name") == w["Name"]:
                for k, v in (r.get("values") or {}).items():
                    if not _same(v, got.get(k)):
                        problems.append("row '%s', %s: wrote %s but the table holds %s" % (w["Name"], k, json.dumps(v), json.dumps(got.get(k))))
    if len(after) != len(wanted):
        problems.append("the table holds %d rows, %d were expected" % (len(after), len(wanted)))
    if problems or dry_run:
        if created:
            EAL.delete_asset(path)
        else:
            DTL.fill_data_table_from_json_string(t, json.dumps(before))
        return {"ok": True, "problems": problems, "dryRun": bool(dry_run)}
    saved = EAL.save_asset(path, only_if_is_dirty=False)
    out = _read(t)
    out.update({"problems": [], "saved": bool(saved), "created": created})
    return out
