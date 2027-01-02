# ue_metahuman - finish MetaHuman Character assets: face rig, skin textures, assembly (behind the metahuman tool).
# Runs as a python_job: Tools/src/tools/metahuman.ts puts P in front of this file and it is stepped by ue_jobs.py.
#
# CLAUDE-NOTE (2027-01-02, UE 5.9 live): the order is fixed by the engine. A build needs a rigged face AND downloaded skin
# textures; the texture download needs the sign-in that the rigging request starts. Both requests answer much later and the
# subsystem does not show Python whether one is running, but it does say so in the log: notifications, and the reason
# can_build_meta_human(log_error=True) prints. So this file reads the editor's own log.
import ctypes
import glob
import os
import re
import time

import unreal

EAL = unreal.EditorAssetLibrary
MIN_FREE_GB = 20   # one optimized/high build was seen to take up to about that much


class _Memory(ctypes.Structure):
    _fields_ = [("size", ctypes.c_ulong), ("load", ctypes.c_ulong)] + [(n, ctypes.c_ulonglong) for n in ("phys", "phys_free", "commit", "commit_free", "virt", "virt_free", "ext")]


def free_gb():
    """What Windows can still hand out, RAM and page file together."""
    m = _Memory()
    m.size = ctypes.sizeof(m)
    ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
    return m.commit_free / 1073741824.0


def unload(assets):
    """CLAUDE-NOTE (2027-01-02): every build leaves its textures and meshes loaded. With 128 GB of memory the editor died on
    the ninth character of a batch, in the middle of saving. So let go of each one before the next is opened."""
    packages = [d.get_asset().get_outermost() for d in (EAL.find_asset_data(a) for a in assets) if d.is_asset_loaded()]
    if packages:
        unreal.EditorLoadingAndSavingUtils.unload_packages(packages)
    del packages
    unreal.SystemLibrary.collect_garbage()


def subsystem():
    cls = getattr(unreal, "MetaHumanCharacterEditorSubsystem", None)
    if cls is None:
        raise RuntimeError("the MetaHuman Character plugin is off. Turn it on for the project, or start the editor with "
                           "-EnablePlugins=MetaHumanCharacter")
    return unreal.get_editor_subsystem(cls)


class Log:
    """What the editor writes to its log from now on."""

    def __init__(self):
        logs = glob.glob(os.path.join(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_log_dir()), "*.log"))
        self.path = max(logs, key=os.path.getmtime)
        self.at, self.text = os.path.getsize(self.path), ""

    def read(self):
        with open(self.path, "rb") as f:
            f.seek(self.at)
            b = f.read()
        self.at += len(b)
        self.text += b.decode("utf-8", "replace")
        return self.text


def characters(paths):
    """Asset paths, or folders holding MetaHuman characters."""
    out = []
    for p in paths:
        if EAL.does_asset_exist(p):
            out.append(p)
        elif EAL.does_directory_exist(p):
            reg = unreal.AssetRegistryHelpers.get_asset_registry()
            out += sorted(str(a.package_name) for a in reg.get_assets_by_path(p, False) if str(a.asset_class_path.asset_name) == "MetaHumanCharacter")
        else:
            raise ValueError("no such asset or folder: " + p)
    if not out:
        raise ValueError("no MetaHuman characters in " + ", ".join(paths))
    return out


def has_textures(c):
    v = c.has_high_resolution_textures
    return bool(v() if callable(v) else v)


def reason(s, c):
    """Why this character cannot be built, in the engine's words; "" when it can. A generator: the log is written with a delay."""
    log = Log()
    if s.can_build_meta_human(c, True):
        return ""
    for _ in range(200):
        m = re.search(r"Failed to build MetaHuman Character '%s: (.+)" % re.escape(c.get_name()), log.read())
        if m:
            return m.group(1).strip()
        yield None
        time.sleep(0.02)
    return "the engine gave no reason"


def wait(log, tag, good, bad, seconds):
    """Waits for every pattern in good; raises on a line matching bad."""
    t = time.time()
    while time.time() - t < seconds:
        txt = log.read()
        m = re.search(bad, txt)
        if m:
            raise RuntimeError(txt[txt.rfind("\n", 0, m.start()) + 1:].split("\n")[0].split(": ", 1)[-1].strip())
        if all(re.search(g, txt) for g in good):
            return
        yield "%s, %d s" % (tag, time.time() - t)
        time.sleep(0.05)
    raise RuntimeError("no answer after %d s. Is a sign-in window waiting in the browser?" % seconds)


def rig(s, c, tag, again):
    if not again and "not rigged" not in (yield from reason(s, c)):
        return "already rigged"
    q = unreal.MetaHumanCharacterAutoRiggingRequestParams()
    q.rig_type, q.blocking = getattr(unreal.MetaHumanRigType, P["rig"].upper()), False
    log, t = Log(), time.time()
    s.request_auto_rigging(c, q)
    yield from wait(log, tag + ": face rig at Epic", ["Auto-Rigging finished"], "Auto-Rigging of Face failed|Auto-Rigging failed|RequestAutoRigging c", P["limit"])
    return "rigged in %d s" % (time.time() - t)


def textures(s, c, tag, again):
    if not again and has_textures(c):
        return "already has its skin textures"
    log, t = Log(), time.time()
    q = unreal.MetaHumanCharacterTextureRequestParams()
    q.blocking = False
    s.request_texture_sources(c, q)
    yield from wait(log, tag + ": skin textures from Epic", ["source face textures finished", "source body textures finished"],
                    "source (face|body) textures failed|not logged in|RequestTextureSources c", P["limit"])
    if not has_textures(c):
        raise RuntimeError("the download ended but the character has no textures")
    return "skin textures in %d s" % (time.time() - t)


def build(s, c, tag, again):
    why = yield from reason(s, c)
    if why:
        raise RuntimeError("not ready to build: " + why)
    name = c.get_name()
    if P["stripPrefix"] and name.startswith(P["stripPrefix"]):
        name = name[len(P["stripPrefix"]):]
    bp = "%s/%s/BP_%s" % (P["buildPath"], name, name)
    if not again and EAL.does_asset_exist(bp):
        return "already built: " + bp
    b = unreal.MetaHumanCharacterEditorBuildParameters()
    b.pipeline_type = getattr(unreal.MetaHumanDefaultPipelineType, P["pipeline"].upper())
    b.pipeline_quality = getattr(unreal.MetaHumanQualityLevel, P["quality"].upper())
    b.absolute_build_path, b.common_folder_path, b.name_override = P["buildPath"], P["buildPath"] + "/Common", name
    b.enable_wardrobe_item_validation = P["validateWardrobe"]
    yield tag + ": building (the editor is frozen until it is done)"
    t = time.time()
    s.build_meta_human(c, b)
    if not EAL.does_asset_exist(bp):
        raise RuntimeError("the build ended without %s; see the end of the editor log" % bp)
    # CLAUDE-NOTE: the Blueprint last. It is the mark of a finished build; saved first, it also marked the one that crashed.
    made = [a.split(".")[0] for a in EAL.list_assets(bp.rsplit("/", 1)[0], True)]
    for a in EAL.list_assets(P["buildPath"] + "/Common", True) + sorted(made, key=lambda a: a == bp):
        EAL.save_asset(a, True)
    unload(made)
    return "built %s in %d s" % (bp, time.time() - t)


def _now(gen):
    while True:
        try:
            next(gen)
        except StopIteration as e:
            return e.value


def status(paths):
    """Plain call, no job: what each character still needs."""
    s, out = subsystem(), []
    for p in characters(paths):
        c = unreal.load_asset(p)
        mine = not s.is_object_added_for_editing(c)
        if mine and not s.try_add_object_to_edit(c):
            out.append({"path": p, "error": "could not be opened for editing"})
            continue
        try:
            out.append({"path": p, "why": _now(reason(s, c)), "textures": has_textures(c)})
        finally:
            if mine:
                s.remove_object_to_edit(c)
    return {"ok": True, "characters": out}


def steps():
    s, todo, failed = subsystem(), characters(P["characters"]), []
    for i, p in enumerate(todo):
        tag = "%d/%d %s" % (i + 1, len(todo), p.rsplit("/", 1)[1])
        if free_gb() < MIN_FREE_GB:
            raise RuntimeError("stopped before %s: only %d GB of memory left and a build can need %d. Close other programs or restart "
                               "the editor, then run this again; what is done is skipped." % (tag, free_gb(), MIN_FREE_GB))
        c = unreal.load_asset(p)
        yield tag
        mine = not s.is_object_added_for_editing(c)
        try:
            if mine and not s.try_add_object_to_edit(c):
                raise RuntimeError("could not be opened for editing")
            for do in P["steps"]:
                print("%s: %s" % (tag, (yield from {"rig": rig, "textures": textures, "build": build}[do](s, c, tag, P["again"]))))
                EAL.save_loaded_asset(c, True)
        except Exception as e:   # one bad character must not stop the others
            failed.append(c.get_name())
            print("%s: FAILED, %s" % (tag, e))
        finally:
            if mine and s.is_object_added_for_editing(c):
                s.remove_object_to_edit(c)
            del c
        if mine:
            unload([p])
    if failed:
        raise RuntimeError("%d of %d failed: %s" % (len(failed), len(todo), ", ".join(failed)))
    return "%d character(s) done" % len(todo)
