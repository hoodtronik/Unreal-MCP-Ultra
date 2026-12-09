# ue_prodcheck.py - source control through the editor's provider, CSV performance capture, Sequencer mistake checks.
# Behind source_control, perf_capture and validate_sequence. Exec'd after ue_assetops (uses package_file).
import glob
import os
import unreal


# ---- source control ----

def _files(paths):
    out = []
    for p in paths:
        f = package_file(p) if p.startswith("/") else (p.replace("\\", "/") if os.path.isfile(p) else None)
        if f is None:
            raise ValueError("No file on disk for: " + p)
        out.append(f)
    return out


def sc_connection():
    """Provider and Perforce connection as the editor has it. No password is read: p4 uses the user's own login ticket."""
    ini = os.path.join(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_saved_dir()),
                       "Config", "WindowsEditor", "SourceControlSettings.ini")
    sec, p4 = "", {}
    if os.path.isfile(ini):
        raw = open(ini, "rb").read()
        enc = "utf-16" if raw[:2] in (b"\xff\xfe", b"\xfe\xff") else "utf-8-sig"
        for line in raw.decode(enc, "ignore").splitlines():
            if line.startswith("["):
                sec = line
            elif "PerforceSourceControl" in sec and "=" in line:
                k, v = line.split("=", 1)
                if k in ("Port", "UserName", "Workspace", "UseP4Config"):
                    p4[k] = v.strip()
    on = bool(unreal.SourceControl.is_enabled())
    return {"ok": True, "provider": str(unreal.SourceControl.current_provider()), "enabled": on,
            "available": on and bool(unreal.SourceControl.is_available()), "p4": p4,
            "project_dir": unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_dir())}


def sc_files(paths):
    return {"ok": True, "files": _files(paths)}


def _need_sc():
    if not unreal.SourceControl.is_enabled():
        raise ValueError("Source control is off in this editor (Revision Control menu > Connect)")
    if not unreal.SourceControl.is_available():
        raise ValueError("Source control is on but not connected: %s" % (unreal.SourceControl.last_error_msg() or "check the login"))


_KEYS = ("is_source_controlled", "is_checked_out", "is_checked_out_other", "is_current", "is_added", "is_modified", "is_conflicted")


def sc_status(paths):
    _need_sc()
    fs = _files(paths)
    rows = []
    for p, f in zip(paths, fs):
        s = unreal.SourceControl.query_file_state(f, True)
        r = {"path": p, "valid": bool(s.is_valid), "other": str(s.checked_out_other), "writable": os.access(f, os.W_OK)}
        r.update({k: bool(getattr(s, k)) for k in _KEYS})
        rows.append(r)
    return {"ok": True, "rows": rows}


def sc_do(action, paths):
    _need_sc()
    fs = _files(paths)
    fn = {"checkout": unreal.SourceControl.check_out_files, "add": unreal.SourceControl.mark_files_for_add,
          "revert_unchanged": unreal.SourceControl.revert_unchanged_files}[action]
    done = bool(fn(fs, True))
    msg = str(unreal.SourceControl.last_error_msg())
    r = sc_status(paths)
    r["done"], r["message"] = done, msg
    return r


# ---- CSV performance capture ----

def _csvs():
    d = os.path.join(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_saved_dir()), "Profiling", "CSV")
    return {f.replace("\\", "/") for f in glob.glob(d + "/**/*.csv", recursive=True)}


def _console(cmd):
    unreal.SystemLibrary.execute_console_command(unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world(), cmd)


def _perf_settings():
    # Not exported as a Python class, but its default object is reachable by path and takes the C++ property name.
    return unreal.load_object(None, "/Script/UnrealEd.Default__EditorPerformanceSettings")


_THROTTLE = "bThrottleCPUWhenNotForeground"


def perf_start():
    s = _perf_settings()
    old = {"throttle": bool(s.get_editor_property(_THROTTLE)),
           "compression": unreal.SystemLibrary.get_console_variable_int_value("csv.CompressionMode"), "before": sorted(_csvs())}
    # CLAUDE-NOTE: an unfocused editor throttles itself to a few fps, and an agent-driven editor is usually unfocused.
    # Lifted for the capture only and put back by perf_stop.
    s.set_editor_property(_THROTTLE, False)
    _console("csv.CompressionMode 0")
    _console("csvprofile start")
    w = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
    return {"ok": True, "old": old, "level": w.get_path_name().split(".")[0],
            "playing": bool(unreal.get_editor_subsystem(unreal.LevelEditorSubsystem).is_in_play_in_editor())}


def perf_stop(old):
    _console("csvprofile stop")
    _perf_settings().set_editor_property(_THROTTLE, old["throttle"])
    return {"ok": True}


def perf_file(old):
    new = sorted(_csvs() - set(old["before"]), key=os.path.getmtime)
    return {"ok": True, "file": new[-1] if new else None, "size": os.path.getsize(new[-1]) if new else 0}


def perf_restore(old):
    _console("csv.CompressionMode %d" % old["compression"])
    return {"ok": True}


# ---- Sequencer checks ----

def _name(o):
    try:
        return str(o.get_display_name())
    except Exception:
        return o.get_name()


def _bid(b):
    return b.get_id().to_string()


def _check_one(seq, world, out):
    where = seq.get_path_name().split(".")[0]
    rate = seq.get_display_rate()
    fps = rate.numerator / float(rate.denominator)
    tick = seq.get_tick_resolution()
    tpf = tick.numerator / float(tick.denominator) / fps
    p0, p1 = seq.get_playback_start(), seq.get_playback_end()
    subs = []

    def add(level, rule, msg):
        out.append({"level": level, "rule": rule, "where": where, "message": msg})

    def off_grid(seconds):
        return abs(seconds * fps - round(seconds * fps)) > 0.01

    def check_track(t, owner):
        tn = "%s / %s" % (owner, _name(t)) if owner else _name(t)
        secs = t.get_sections()
        if not secs:
            add("warning", "empty-track", "%s has no sections" % tn)
        for s in secs:
            a = s.get_start_frame() if s.has_start_frame() else None
            b = s.get_end_frame() if s.has_end_frame() else None
            at = "%s-%s" % ("start" if a is None else a, "end" if b is None else b)
            if (a is not None and a >= p1) or (b is not None and b <= p0):
                add("warning", "outside-playback", "%s: section %s never plays (playback %d-%d)" % (tn, at, p0, p1))
            if (a is not None and off_grid(s.get_start_frame_seconds())) or (b is not None and off_grid(s.get_end_frame_seconds())):
                add("warning", "sub-frame-section", "%s: section %s starts or ends between frames" % (tn, at))
            if not s.is_active():
                add("info", "muted", "%s: section %s is muted" % (tn, at))
            if isinstance(s, unreal.MovieSceneSkeletalAnimationSection) and s.get_editor_property("params").get_editor_property("animation") is None:
                add("error", "missing-asset", "%s: animation section %s has no animation" % (tn, at))
            if isinstance(s, unreal.MovieSceneAudioSection) and s.get_sound() is None:
                add("error", "missing-asset", "%s: audio section %s has no sound" % (tn, at))
            if isinstance(s, unreal.MovieSceneSubSection):
                q = s.get_sequence()
                if q is None:
                    add("error", "missing-asset", "%s: shot or subsequence %s has no sequence" % (tn, at))
                else:
                    subs.append(q)
            dup = frac = 0
            for ch in s.get_all_channels():
                if not hasattr(ch, "get_keys"):
                    continue
                times = sorted(k.get_time(unreal.MovieSceneTimeUnit.TICK_RESOLUTION).frame_number.value / tpf for k in ch.get_keys())
                frac += sum(1 for x in times if abs(x - round(x)) > 0.01)
                dup += sum(1 for x, y in zip(times, times[1:]) if y - x < 0.5)
            if dup:
                add("warning", "duplicate-keys", "%s: %d key(s) less than half a frame after the previous key" % (tn, dup))
            if frac:
                add("warning", "sub-frame-keys", "%s: %d key(s) between frames" % (tn, frac))

    def check_cuts(t):
        cuts = []
        for s in t.get_sections():
            a = s.get_start_frame() if s.has_start_frame() else p0
            b = s.get_end_frame() if s.has_end_frame() else p1
            cuts.append((a, b))
            if not s.get_camera_binding_id().get_editor_property("guid").to_string().strip("0-{}"):
                add("error", "camera-cut", "camera cut %d-%d has no camera" % (a, b))
        at = p0
        for i, (a, b) in enumerate(sorted(cuts)):
            if a > at:
                add("error", "camera-cut", "no camera for frames %d-%d" % (at, min(a, p1)))
            elif i and a < at:
                add("warning", "camera-cut", "camera cuts overlap at frames %d-%d" % (a, min(at, b)))
            at = max(at, b)
            if at >= p1:
                break
        if at < p1:
            add("error", "camera-cut", "no camera for frames %d-%d" % (at, p1))

    if p1 <= p0:
        add("error", "playback-range", "playback range is empty (%d-%d)" % (p0, p1))
    for t in seq.get_tracks():
        check_track(t, "")
        if isinstance(t, unreal.MovieSceneCameraCutTrack):
            check_cuts(t)
    ids = {_bid(b) for b in seq.get_bindings()}
    spawn = {_bid(b) for b in seq.get_spawnables()}
    for b in seq.get_bindings():
        for t in b.get_tracks():
            check_track(t, _name(b))
        par = b.get_parent()
        # Component bindings resolve through their actor, so only top-level actors are looked up in the open level.
        if _bid(b) in spawn or (par is not None and _bid(par) in ids):
            continue
        if not seq.locate_bound_objects(b, world):
            add("error", "missing-binding", "'%s' is not in the open level" % _name(b))
    return subs


def check_sequence(path, recurse=True):
    if not unreal.EditorAssetLibrary.does_asset_exist(path):
        raise ValueError("LevelSequence not found: " + path)
    seq = unreal.load_asset(path)
    if not isinstance(seq, unreal.LevelSequence):
        raise ValueError(path + " is not a LevelSequence")
    world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
    out, seen, todo = [], [], [seq]
    while todo:
        q = todo.pop(0)
        if q in seen:
            continue
        seen.append(q)
        subs = _check_one(q, world, out)
        if recurse:
            todo.extend(subs)
    return {"ok": True, "sequences": [q.get_path_name().split(".")[0] for q in seen], "level": world.get_path_name().split(".")[0], "issues": out}
