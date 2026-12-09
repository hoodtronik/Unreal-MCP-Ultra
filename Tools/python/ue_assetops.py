# ue_assetops.py - project asset housekeeping + static mesh audit/setup. Behind asset_ops, validate_assets,
# get_mesh_report and mesh_setup (Tools/src/tools/asset-ops.ts). Plain editor scripting API, same on 5.6 and 5.8.
import os
import unreal

EAL = unreal.EditorAssetLibrary


def _ar():
    return unreal.AssetRegistryHelpers.get_asset_registry()


def _pkg(path):
    return str(path).split(".")[0].rstrip("/")


def _writable(path):
    p = _pkg(path)
    if not p.startswith("/") or (p + "/").startswith(("/Engine/", "/Script/", "/Temp/")):
        raise ValueError("Refusing to change '%s': only project and plugin content paths (e.g. /Game/...) are allowed" % path)
    return p


def package_file(pkg):
    """Absolute file of a package on disk, or None when it has never been saved."""
    root, _, rel = _pkg(pkg)[1:].partition("/")
    if root == "Game":
        base = unreal.Paths.project_content_dir()
    elif hasattr(unreal, "PluginBlueprintLibrary"):
        base = unreal.PluginBlueprintLibrary.get_plugin_content_dir(root)
    else:
        base = ""
    if not base or not rel:
        return None
    base = unreal.Paths.convert_relative_path_to_full(base)
    for ext in (".uasset", ".umap"):
        f = os.path.join(base, rel + ext).replace("\\", "/")
        if os.path.isfile(f):
            return f
    return None


def _read_only(pkg):
    f = package_file(pkg)
    return bool(f) and not os.access(f, os.W_OK)


def _class(ad):
    return str(ad.asset_class_path.asset_name)


def _deps(pkg, referencers):
    o = unreal.AssetRegistryDependencyOptions(True, True, False, False, False)
    r = _ar().get_referencers(pkg, o) if referencers else _ar().get_dependencies(pkg, o)
    return sorted(str(x) for x in (r or []) if str(x) != pkg)


def _is_level(pkg):
    return "/__External" in pkg or any(_class(a) == "World" for a in (_ar().get_assets_by_package_name(pkg, False) or []))


def _missing(pkg):
    return [d for d in _deps(pkg, False) if not d.startswith("/Script/") and not _ar().get_assets_by_package_name(d, False)]


def _asset_data(path):
    p = _pkg(path)
    if not EAL.does_asset_exist(p):
        raise ValueError("Asset not found: " + p)
    return EAL.find_asset_data(p)


def info(paths):
    out = []
    for p in paths:
        ad = _asset_data(p)
        pkg = str(ad.package_name)
        f = package_file(pkg)
        out.append({"path": pkg, "class": _class(ad), "bytes": os.path.getsize(f) if f else 0, "read_only": _read_only(pkg),
                    "dependencies": [d for d in _deps(pkg, False) if not d.startswith("/Script/")], "missing": _missing(pkg),
                    "referencers": _deps(pkg, True)})
    return {"ok": True, "assets": out}


def _copy_or_move(items, move, dry):
    rows, seen = [], set()
    # Check every row before touching anything, so a bad row cannot leave half a batch applied.
    for it in items:
        src, dst = _pkg(it["from"]), _writable(it["to"])
        ad = _asset_data(src)
        if move:
            _writable(src)
        if _class(ad) == "World":
            # CLAUDE-NOTE: duplicating a World and then loading it is a fatal "World Memory Leaks" crash in UE 5.6.
            raise ValueError("'%s' is a level; use Save Current Level As in the editor instead" % src)
        if EAL.does_asset_exist(dst) or dst in seen:
            raise ValueError("Destination already exists: " + dst)
        seen.add(dst)
        rows.append({"from": src, "to": dst, "class": _class(ad), "referencers": _deps(src, True) if move else []})
    # CLAUDE-NOTE (2026-12-09, live 5.6/5.8): renaming resaves every asset that uses the moved one, and when one of those is
    # read-only (= not checked out in Perforce) the editor opens a MODAL "Unable to Check Out" dialog that blocks every
    # later request. So refuse first. Levels are not resaved by a rename (they get a redirector), so they do not count.
    for r in rows:
        r["blocked"] = [x for x in [r["from"]] + r["referencers"] if move and _read_only(x) and not _is_level(x)]
    blocked = sorted({b for r in rows for b in r["blocked"]})
    if blocked and not dry:
        return {"ok": False, "error": "Read-only on disk, check out first: " + ", ".join(blocked)}
    if dry:
        return {"ok": True, "dry": True, "rows": rows}
    for r in rows:
        done = EAL.rename_asset(r["from"], r["to"]) if move else EAL.duplicate_asset(r["from"], r["to"]) is not None
        r["done"] = bool(done) and EAL.does_asset_exist(r["to"])
        r["saved"] = r["done"] and bool(EAL.save_asset(r["to"], False)) and package_file(r["to"]) is not None
        r["redirector"] = move and r["from"] in _redirectors(r["from"].rsplit("/", 1)[0])
    return {"ok": True, "dry": False, "rows": rows}


def move(items, dry=False):
    return _copy_or_move(items, True, dry)


def duplicate(items, dry=False):
    return _copy_or_move(items, False, dry)


def _redirectors(folder):
    f = unreal.ARFilter(class_paths=[unreal.TopLevelAssetPath("/Script/CoreUObject", "ObjectRedirector")],
                        package_paths=[folder], recursive_paths=True)
    return sorted({str(a.package_name) for a in (_ar().get_assets(f) or [])})


def fix_redirectors(folder, dry=False):
    """Step 1: resave what still points at each redirector. Step 2 is drop_redirectors, in a LATER request."""
    folder = _writable(folder)
    rows = []
    for red in _redirectors(folder):
        row = {"redirector": red, "resaved": [], "blocked": [], "deleted": False}
        rows.append(row)
        if _read_only(red):
            row["blocked"].append(red + " (redirector is read-only, check out first)")
        for ref in _deps(red, True):
            if _is_level(ref):
                # Loading levels in the background is not safe; those are resaved by opening them.
                row["blocked"].append(ref + " (level: open and save it)")
            elif _read_only(ref):
                row["blocked"].append(ref + " (read-only, check out first)")
            elif dry:
                row["resaved"].append(ref)
            else:
                obj = unreal.load_asset(ref)
                if obj and EAL.save_loaded_asset(obj, False):
                    row["resaved"].append(ref)
                else:
                    row["blocked"].append(ref + " (could not be saved)")
        files = [f for f in (package_file(r) for r in row["resaved"]) if f]
        if files and not dry:
            _ar().scan_files_synchronous(files, True)
    return {"ok": True, "dry": dry, "rows": rows}


def drop_redirectors(rows):
    # CLAUDE-NOTE (live 5.6): the asset registry learns about a just-saved file a few ticks later, so "nothing uses this"
    # is only trusted in a separate request after a pause (the tool waits), never in the one that saved.
    for row in rows:
        row["still_referenced_by"] = _deps(row["redirector"], True)
        if not row["still_referenced_by"] and not row["blocked"]:
            EAL.delete_asset(row["redirector"])
            row["deleted"] = package_file(row["redirector"]) is None
    return {"ok": True, "rows": rows}


def _collect(paths, folder, cls=None, limit=500):
    if bool(paths) == bool(folder):
        raise ValueError("Give either 'paths' or 'folder'")
    if paths:
        ads = [_asset_data(p) for p in paths]
        bad = [str(a.package_name) for a in ads if cls and _class(a) != cls]
        if bad:
            raise ValueError("Not a %s: %s" % (cls, ", ".join(bad)))
    else:
        if not EAL.does_directory_exist(folder):
            raise ValueError("Folder not found: " + folder)
        ads = [a for a in (_ar().get_assets_by_path(folder.rstrip("/"), True, False) or [])
               if "/__External" not in str(a.package_name) and _class(a) != "ObjectRedirector" and (not cls or _class(a) == cls)]
    ads = sorted(ads, key=lambda a: str(a.package_name))
    return ads[:limit], len(ads)


def validate(paths=None, folder=None, limit=500):
    ads, total = _collect(paths, folder, None, limit)
    # Levels are only validated when already open: pulling a map in from script is what crashes the editor.
    skipped = [str(a.package_name) for a in ads if _class(a) == "World" and not a.is_asset_loaded()]
    ads = [a for a in ads if str(a.package_name) not in skipped]
    sub = unreal.get_editor_subsystem(unreal.EditorValidatorSubsystem) if hasattr(unreal, "EditorValidatorSubsystem") else None
    if sub is None:
        raise ValueError("The Data Validation plugin is not enabled in this project")
    # Per asset on purpose: the batch call's per-asset messages are not readable from Python on 5.6 or 5.8.
    R = unreal.DataValidationResult
    n, rows = {R.VALID: 0, R.INVALID: 0, R.NOT_VALIDATED: 0}, []
    for a in ads:
        res, e, w = sub.is_asset_valid(a, unreal.DataValidationUsecase.SCRIPT)
        n[res] += 1
        row = {"asset": str(a.package_name), "errors": [str(x) for x in e], "warnings": [str(x) for x in w], "missing": _missing(str(a.package_name))}
        if res == R.INVALID or row["errors"] or row["warnings"] or row["missing"]:
            rows.append(row)
    return {"ok": True, "total": total, "checked": len(ads), "invalid": n[R.INVALID], "unable": n[R.NOT_VALIDATED], "rows": rows,
            "levels_skipped": skipped}


# ---- static meshes ----

_FLAGS = {"default": unreal.CollisionTraceFlag.CTF_USE_DEFAULT,
          "simple_and_complex": unreal.CollisionTraceFlag.CTF_USE_SIMPLE_AND_COMPLEX,
          "simple_as_complex": unreal.CollisionTraceFlag.CTF_USE_SIMPLE_AS_COMPLEX,
          "complex_as_simple": unreal.CollisionTraceFlag.CTF_USE_COMPLEX_AS_SIMPLE}


def _sm():
    return unreal.get_editor_subsystem(unreal.StaticMeshEditorSubsystem)


def _mesh_row(m):
    s = _sm()
    n = m.get_num_lods()
    ext = m.get_bounds().box_extent
    nanite = bool(s.get_nanite_settings(m).enabled)
    # CLAUDE-NOTE: with Nanite on, get_num_triangles counts the small fallback mesh; the real count is only in the asset
    # tags. A mesh still compiling (new convex collision starts another build) has no such tag: None, not 0. Wait only then.
    nt = unreal.AssetRegistryHelpers.create_asset_data(m).get_tag_value("NaniteTriangles") if nanite else 0
    if nt is None:
        unreal.AutomationLibrary.finish_loading_before_screenshot()
        nt = unreal.AssetRegistryHelpers.create_asset_data(m).get_tag_value("NaniteTriangles")
    return {"path": _pkg(m.get_path_name()), "nanite_tris": int(nt or 0), "tris": [m.get_num_triangles(i) for i in range(n)], "lods": n,
            "screen": [round(x, 4) for x in s.get_lod_screen_sizes(m)], "nanite": nanite,
            "simple": s.get_simple_collision_count(m), "convex": s.get_convex_collision_count(m),
            "complexity": next(k for k, v in _FLAGS.items() if v == s.get_collision_complexity(m)),
            "materials": len(m.static_materials), "empty_slots": sum(1 for x in m.static_materials if x.material_interface is None),
            "uvs": s.get_num_uv_channels(m, 0), "size": [round(2 * v, 1) for v in (ext.x, ext.y, ext.z)]}


def mesh_report(paths=None, folder=None, limit=200):
    ads, total = _collect(paths, folder, "StaticMesh", limit)
    return {"ok": True, "total": total, "meshes": [_mesh_row(a.get_asset()) for a in ads]}


def mesh_setup(paths=None, folder=None, nanite=None, lods=None, collision=None, convex=None, complexity=None,
               save=False, dry=False, limit=200):
    ads, total = _collect(paths, folder, "StaticMesh", limit)
    if total > limit:
        raise ValueError("%d meshes match, over the limit of %d; narrow the folder or raise 'limit'" % (total, limit))
    if not ads:
        raise ValueError("No static meshes found")
    for a in ads:
        _writable(str(a.package_name))
    s, rows = _sm(), []
    for a in ads:
        m = a.get_asset()
        before = _mesh_row(m)
        row = {"path": before["path"], "before": before, "read_only": _read_only(before["path"])}
        rows.append(row)
        if dry:
            continue
        m.modify()
        if nanite is not None and bool(nanite) != before["nanite"]:
            ns = s.get_nanite_settings(m)
            ns.set_editor_property("enabled", bool(nanite))
            s.set_nanite_settings(m, ns, True)
        if lods:
            o = unreal.StaticMeshReductionOptions()
            o.set_editor_property("auto_compute_lod_screen_size", False)
            o.set_editor_property("reduction_settings", [unreal.StaticMeshReductionSettings(float(p), float(sc)) for p, sc in lods])
            s.set_lods(m, o)
        if collision or convex:
            s.remove_collisions(m)
        if collision and collision != "none":
            s.add_simple_collisions(m, getattr(unreal.ScriptCollisionShapeType, collision.upper()))
        if convex:
            s.set_convex_decomposition_collisions(m, int(convex["hulls"]), int(convex["verts"]), 100000)
        if complexity:
            m.get_editor_property("body_setup").set_editor_property("collision_trace_flag", _FLAGS[complexity])
        row["after"] = _mesh_row(m)
        if save:
            row["saved"] = (not row["read_only"]) and bool(EAL.save_loaded_asset(m, False))
    return {"ok": True, "dry": dry, "rows": rows}
