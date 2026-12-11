# ue_pack7.py - LED video plates (media_plate), curve tables, morph targets and Sequencer event keys.
# Behind Tools/src/tools/pack7.ts. Plain editor scripting API, the same on 5.6 and 5.8.
# CLAUDE-NOTE (2026-12-11): video facts come from the FILE (the MP4/MOV boxes, the image headers), not from a media
# player: a player opens asynchronously over many frames, which one Python call cannot wait for. So `check` measures
# codec, size, frame rate, colour and frame gaps from disk, and `status` reads what a placed Media Plate is doing now.
import json
import os
import re
import struct

import unreal

EAL = unreal.EditorAssetLibrary


def _pkg(path):
    return str(path).split(".")[0].rstrip("/")


def _asset_tools():
    return unreal.AssetToolsHelpers.get_asset_tools()


# ---------------------------------------------------------------- video files (ISO base media: .mp4 .mov .m4v)

def _boxes(f, start, end):
    pos = start
    while pos + 8 <= end:
        f.seek(pos)
        size, typ = struct.unpack(">I4s", f.read(8))
        head = 8
        if size == 1:
            size = struct.unpack(">Q", f.read(8))[0]
            head = 16
        elif size == 0:
            size = end - pos
        if size < head:
            return
        yield typ.decode("latin1"), pos + head, pos + size
        pos += size


def _child(f, start, end, name):
    for typ, a, b in _boxes(f, start, end):
        if typ == name:
            return a, b
    return None


# Codec four-character codes -> (name, plugins that can play it; any one is enough)
CODECS = {
    "avc1": ("H.264", ["WmfMedia", "ElectraPlayer"]), "avc3": ("H.264", ["WmfMedia", "ElectraPlayer"]),
    "hvc1": ("H.265/HEVC", ["ElectraPlayer", "WmfMedia"]), "hev1": ("H.265/HEVC", ["ElectraPlayer", "WmfMedia"]),
    "apco": ("ProRes 422 Proxy", ["AppleProResMedia"]), "apcs": ("ProRes 422 LT", ["AppleProResMedia"]),
    "apcn": ("ProRes 422", ["AppleProResMedia"]), "apch": ("ProRes 422 HQ", ["AppleProResMedia"]),
    "ap4h": ("ProRes 4444", ["AppleProResMedia"]), "ap4x": ("ProRes 4444 XQ", ["AppleProResMedia"]),
    "Hap1": ("HAP", ["HAPMedia"]), "Hap5": ("HAP Alpha", ["HAPMedia"]), "HapY": ("HAP Q", ["HAPMedia"]),
    "HapM": ("HAP Q Alpha", ["HAPMedia"]), "HapA": ("HAP Alpha-only", ["HAPMedia"]), "Hap7": ("HAP R", ["HAPMedia"]),
    "AVdn": ("DNxHD", ["AvidDNxMedia"]), "AVdh": ("DNxHR", ["AvidDNxMedia"]),
    "av01": ("AV1", ["AV1DecoderElectra"]), "vp09": ("VP9", ["VPxDecoderElectra"]), "vp08": ("VP8", ["VPxDecoderElectra"]),
    "jpeg": ("Motion JPEG", ["MJPEGDecoderElectra"]), "mjpa": ("Motion JPEG", ["MJPEGDecoderElectra"]),
}
TRANSFER = {1: "BT.709 (SDR)", 6: "BT.601 (SDR)", 13: "sRGB", 14: "BT.2020 (SDR)", 15: "BT.2020 (SDR)", 16: "PQ (HDR10)", 18: "HLG (HDR)"}
PRIMARIES = {1: "BT.709", 5: "BT.601", 6: "BT.601", 9: "BT.2020", 12: "P3"}


def video_info(path):
    """Codec, size, frame rate, length and colour of the first video track, read from the file's boxes."""
    with open(path, "rb") as f:
        f.seek(0, 2)
        end = f.tell()
        moov = _child(f, 0, end, "moov")
        if not moov:
            return {"error": "no 'moov' box: not an MP4/MOV file, or the file is cut off"}
        for typ, a, b in _boxes(f, moov[0], moov[1]):
            if typ != "trak":
                continue
            mdia = _child(f, a, b, "mdia")
            hdlr = mdia and _child(f, mdia[0], mdia[1], "hdlr")
            if not hdlr:
                continue
            f.seek(hdlr[0] + 8)
            if f.read(4) != b"vide":
                continue
            info = {}
            tkhd = _child(f, a, b, "tkhd")
            if tkhd:
                f.seek(tkhd[0])
                ver = f.read(1)[0]
                f.seek(tkhd[1] - 8)
                w, h = struct.unpack(">II", f.read(8))
                info["width"], info["height"] = w >> 16, h >> 16
            mdhd = _child(f, mdia[0], mdia[1], "mdhd")
            f.seek(mdhd[0])
            ver = f.read(1)[0]
            if ver == 1:
                f.seek(mdhd[0] + 20)
                scale, dur = struct.unpack(">IQ", f.read(12))
            else:
                f.seek(mdhd[0] + 12)
                scale, dur = struct.unpack(">II", f.read(8))
            info["seconds"] = round(dur / float(scale), 3) if scale else None
            minf = _child(f, mdia[0], mdia[1], "minf")
            stbl = minf and _child(f, minf[0], minf[1], "stbl")
            if stbl:
                stts = _child(f, stbl[0], stbl[1], "stts")
                if stts:
                    f.seek(stts[0] + 4)
                    n = struct.unpack(">I", f.read(4))[0]
                    frames = total = 0
                    deltas = set()
                    for _ in range(min(n, 100000)):
                        c, d = struct.unpack(">II", f.read(8))
                        frames += c
                        total += c * d
                        deltas.add(d)
                    info["frames"] = frames
                    if total and scale:
                        info["fps"] = round(frames * scale / float(total), 3)
                    info["variableRate"] = len(deltas) > 1
                stsd = _child(f, stbl[0], stbl[1], "stsd")
                if stsd:
                    entry = stsd[0] + 8
                    f.seek(entry)
                    esize, code = struct.unpack(">I4s", f.read(8))
                    code = code.decode("latin1")
                    info["fourcc"] = code
                    info["codec"] = CODECS.get(code, (code, []))[0]
                    # visual sample entry: 8 bytes header + 70 bytes fields, then child boxes (colr, pasp, ...)
                    colr = _child(f, entry + 86, entry + esize, "colr")
                    if colr:
                        f.seek(colr[0])
                        if f.read(4) in (b"nclx", b"nclc"):
                            p, t, m = struct.unpack(">HHH", f.read(6))
                            info["primaries"] = PRIMARIES.get(p, str(p))
                            info["transfer"] = TRANSFER.get(t, str(t))
            if "transfer" not in info:
                # CLAUDE-NOTE: ffmpeg MP4s often carry colour only inside the codec stream (HEVC/H.264 VUI), which this
                # box reader does not decode; say so instead of implying SDR.
                info["note"] = "colour space not stated in the container (an HDR flag inside the stream is not read)"
            return info
    return {"error": "no video track in the file"}


# ---------------------------------------------------------------- image sequences

IMG_EXT = ("exr", "png", "jpg", "jpeg", "bmp", "tga", "tif", "tiff")
FRAME_RE = re.compile(r"^(.*?)(\d+)\.(%s)$" % "|".join(IMG_EXT), re.I)
EXR_COMPRESSION = ["none", "RLE", "ZIPS", "ZIP", "PIZ", "PXR24", "B44", "B44A", "DWAA", "DWAB", "HTJ2K"]


def image_size(path):
    """(width, height, extra) from the file header; extra holds EXR compression."""
    with open(path, "rb") as f:
        head = f.read(65536)
    if head[:8] == b"\x89PNG\r\n\x1a\n":
        w, h = struct.unpack(">II", head[16:24])
        return w, h, {}
    if head[:4] == b"\x76\x2f\x31\x01":  # OpenEXR
        pos, extra, size = 8, {}, None
        while pos < len(head) and head[pos] != 0:
            n_end = head.index(b"\0", pos)
            name = head[pos:n_end].decode("latin1")
            t_end = head.index(b"\0", n_end + 1)
            ln = struct.unpack("<i", head[t_end + 1:t_end + 5])[0]
            val = head[t_end + 5:t_end + 5 + ln]
            if name == "dataWindow":
                x0, y0, x1, y1 = struct.unpack("<iiii", val[:16])
                size = (x1 - x0 + 1, y1 - y0 + 1)
            elif name == "compression":
                extra["compression"] = EXR_COMPRESSION[val[0]] if val[0] < len(EXR_COMPRESSION) else str(val[0])
            elif name == "tiles":
                extra["tiled"] = True
            pos = t_end + 5 + ln
        return (size[0], size[1], extra) if size else (None, None, extra)
    if head[:2] == b"\xff\xd8":
        i = 2
        while i < len(head) - 9:
            if head[i] != 0xFF:
                i += 1
                continue
            mark = head[i + 1]
            if mark in (0xC0, 0xC1, 0xC2):
                h, w = struct.unpack(">HH", head[i + 5:i + 9])
                return w, h, {}
            i += 2 + struct.unpack(">H", head[i + 2:i + 4])[0]
    if head[:2] == b"BM":
        w, h = struct.unpack("<ii", head[18:26])
        return w, abs(h), {}
    return None, None, {}


def sequence_info(target):
    """Frames of an image sequence: the folder, or any frame of it."""
    folder, pick = (target, None) if os.path.isdir(target) else (os.path.dirname(target), os.path.basename(target))
    groups = {}
    for n in os.listdir(folder):
        m = FRAME_RE.match(n)
        if m:
            groups.setdefault((m.group(1), m.group(3).lower()), []).append((int(m.group(2)), n, len(m.group(2))))
    if not groups:
        return {"error": "no numbered image frames (name0001.exr ...) in %s" % folder}
    if pick:
        m = FRAME_RE.match(pick)
        key = (m.group(1), m.group(3).lower()) if m else None
        if key not in groups:
            return {"error": "%s is not a numbered frame of a sequence" % pick}
    else:
        key = max(groups, key=lambda k: len(groups[k]))
    frames = sorted(groups[key])
    nums = [n for n, _, _ in frames]
    have = set(nums)
    missing = [n for n in range(nums[0], nums[-1] + 1) if n not in have]
    sizes = [os.path.getsize(os.path.join(folder, name)) for _, name, _ in frames]
    med = sorted(sizes)[len(sizes) // 2]
    small = [frames[i][1] for i, s in enumerate(sizes) if med and s < med * 0.5]
    samples = sorted({0, len(frames) // 2, len(frames) - 1})
    dims, extra = [], {}
    for i in samples:
        w, h, ex = image_size(os.path.join(folder, frames[i][1]))
        dims.append({"frame": frames[i][1], "width": w, "height": h})
        extra.update(ex)
    info = {
        "folder": folder, "first": frames[0][1], "last": frames[-1][1], "frames": len(frames), "format": key[1],
        "range": [nums[0], nums[-1]], "missing": missing[:50], "missingCount": len(missing),
        "smallFrames": small[:20], "smallCount": len(small), "medianBytes": med, "sizes": dims,
        "mixedSizes": len({(d["width"], d["height"]) for d in dims}) > 1,
        "otherSequences": len(groups) - 1,
    }
    info.update(extra)
    if dims and dims[0]["width"]:
        info["width"], info["height"] = dims[0]["width"], dims[0]["height"]
    return info


# ---------------------------------------------------------------- media_plate

def _plugin_state(names):
    enabled = set(str(n) for n in unreal.PluginBlueprintLibrary.get_enabled_plugin_names())
    out = []
    for n in names:
        out.append({"name": n, "enabled": n in enabled, "inEngine": bool(unreal.PluginBlueprintLibrary.get_plugin_base_dir(n))})
    return out


def _rate(sequence):
    seq = unreal.load_asset(sequence) if sequence else None
    if not seq:
        return None
    r = seq.get_display_rate()
    return round(r.numerator / float(r.denominator), 3)


def media_check(target, fps=None, size=None, sequence=None):
    """Measure a video file or an image sequence and say whether this project can play it on the wall."""
    if not target or not os.path.exists(target):
        return {"ok": False, "error": "no such file or folder: %s" % target}
    ext = os.path.splitext(target)[1].lower().lstrip(".")
    seq_rate = _rate(sequence)
    want_fps = fps or seq_rate
    res = {"ok": True, "target": target, "problems": [], "notes": [], "wantFps": want_fps}
    if os.path.isdir(target) or ext in IMG_EXT:
        info = sequence_info(target)
        res["kind"] = "image sequence"
        needs = ["ImgMedia"]
        if not info.get("error"):
            if info["missingCount"]:
                res["problems"].append("%d frame number(s) missing between %d and %d, first: %s" % (
                    info["missingCount"], info["range"][0], info["range"][1], ", ".join(str(n) for n in info["missing"][:10])))
            if info["smallCount"]:
                res["problems"].append("%d frame(s) are less than half the usual file size (cut off or black?): %s" % (
                    info["smallCount"], ", ".join(info["smallFrames"][:5])))
            if info["mixedSizes"]:
                res["problems"].append("frames differ in size: %s" % ", ".join("%s %sx%s" % (d["frame"], d["width"], d["height"]) for d in info["sizes"]))
            if info.get("compression") in ("PIZ", "B44", "B44A", "PXR24", "DWAB", "HTJ2K"):
                res["notes"].append("EXR compression %s is slow to decode; uncompressed or ZIP/ZIPS (or DWAA) play smoother" % info["compression"])
            if info["format"] == "exr" and not info.get("tiled"):
                res["notes"].append("EXR frames are not tiled: playback reads whole frames (fine at 4K, heavy above)")
            if info["otherSequences"]:
                res["notes"].append("the folder holds %d other numbered sequence(s); %s was measured" % (info["otherSequences"], info["first"]))
            res["notes"].append("an image sequence plays at the frame rate set on its media source (24 fps unless set)%s" % (
                "; give fps=%s on create to match" % want_fps if want_fps else ""))
    elif ext in ("mp4", "mov", "m4v", "qt"):
        info = video_info(target)
        res["kind"] = "video file"
        needs = CODECS.get(info.get("fourcc", ""), ("", []))[1]
        if not info.get("error"):
            if not needs:
                res["problems"].append("codec %s (%s) has no player in Unreal: re-encode to H.264, H.265, ProRes or HAP" % (info.get("codec"), info.get("fourcc")))
            if info.get("variableRate"):
                res["problems"].append("variable frame rate: frames will not land on wall frames evenly; re-encode at a constant rate")
            if want_fps and info.get("fps") and abs(info["fps"] - want_fps) > 0.01:
                res["problems"].append("video runs at %s fps but the %s runs at %s fps: frames will be dropped or repeated" % (
                    info["fps"], "sequence" if seq_rate and not fps else "wall", want_fps))
            if info.get("transfer", "").startswith(("PQ", "HLG")):
                res["notes"].append("HDR video (%s): check the media texture's colour handling on the wall" % info["transfer"])
            if info.get("codec") == "H.264" and (info.get("width") or 0) * (info.get("height") or 0) > 4096 * 2304:
                res["problems"].append("H.264 above 4K (%sx%s): most hardware decoders refuse it; use H.265, HAP or an image sequence" % (info["width"], info["height"]))
    elif ext == "bk2":
        info, needs, res["kind"] = {"note": "Bink video: size and rate not read from the file"}, ["BinkMedia"], "video file"
    elif ext == "webm":
        info, needs, res["kind"] = {"note": "WebM: size and rate not read from the file"}, ["WebMMedia"], "video file"
    else:
        return {"ok": False, "error": "not a video (mp4, mov, bk2, webm) or image frame (%s): %s" % (", ".join(IMG_EXT), target)}
    res["info"] = info
    if info.get("error"):
        res["problems"].append(info["error"])
    if size and info.get("width") and (info["width"], info["height"]) != (size[0], size[1]):
        smaller = info["width"] < size[0] or info["height"] < size[1]
        (res["problems"] if smaller else res["notes"]).append("media is %sx%s, the wall is %sx%s: it will be %s" % (
            info["width"], info["height"], size[0], size[1], "scaled UP (soft)" if smaller else "scaled down"))
    res["plugins"] = _plugin_state(needs)
    if needs and not any(p["enabled"] for p in res["plugins"]):
        avail = [p["name"] for p in res["plugins"] if p["inEngine"]]
        res["problems"].append("needs plugin %s, not turned on in this project%s" % (
            " or ".join(needs), (": turn on %s in Edit > Plugins and restart" % avail[0]) if avail else " and not in this engine"))
    return res


def _new(name, folder, cls, factory, replace):
    path = "%s/%s" % (folder, name)
    if EAL.does_asset_exist(path):
        if not replace:
            return None, "%s exists already (pass replace to overwrite)" % path
        old = unreal.load_asset(path)
        if old.get_class() != cls.static_class():
            return None, "%s exists and is a %s, not a %s" % (path, old.get_class().get_name(), cls.__name__)
        return old, None
    return _asset_tools().create_asset(name, folder, cls, factory), None


def media_create(target, folder, name, fps=None, loop=True, plate=None, player=None, location=None, label=None, replace=False, dry_run=False):
    chk = media_check(target, fps)
    if not chk.get("ok"):
        return chk
    folder = _pkg(folder)
    is_seq = chk["kind"] == "image sequence"
    plate_ok = "MediaPlate" in set(str(n) for n in unreal.PluginBlueprintLibrary.get_enabled_plugin_names())
    if plate is None:
        plate = plate_ok
    if player is None:
        player = not plate
    problems = []
    if plate and not plate_ok:
        problems.append("plate needs the Media Plate plugin: turn it on in Edit > Plugins and restart, or pass plate=false")
    for n in (["MS_" + name] + (["MP_" + name, "MT_" + name] if player else [])):
        if EAL.does_asset_exist("%s/%s" % (folder, n)) and not replace:
            problems.append("%s/%s exists already (pass replace to overwrite)" % (folder, n))
    if problems or dry_run:
        return {"ok": True, "check": chk, "problems": problems, "dryRun": dry_run}
    made = {}
    if is_seq:
        src, err = _new("MS_" + name, folder, unreal.ImgMediaSource, None, replace)
        if err:
            return {"ok": True, "check": chk, "problems": [err]}
        first = os.path.join(chk["info"]["folder"], chk["info"]["first"]).replace("\\", "/")
        src.set_sequence_path(first)
        if fps:
            num, den = (30000, 1001) if abs(fps - 29.97) < 0.01 else (60000, 1001) if abs(fps - 59.94) < 0.01 else (int(round(fps * 1000)), 1000)
            r = unreal.FrameRate(num, den)
            src.set_editor_property("frame_rate_override", r)
    else:
        src, err = _new("MS_" + name, folder, unreal.FileMediaSource, unreal.FileMediaSourceFactoryNew(), replace)
        if err:
            return {"ok": True, "check": chk, "problems": [err]}
        src.set_file_path(target.replace("\\", "/"))
    EAL.save_loaded_asset(src)
    made["source"] = _pkg(src.get_path_name())
    if player:
        mp, err = _new("MP_" + name, folder, unreal.MediaPlayer, unreal.MediaPlayerFactoryNew(), replace)
        mt, err2 = _new("MT_" + name, folder, unreal.MediaTexture, unreal.MediaTextureFactoryNew(), replace)
        if err or err2:
            return {"ok": True, "check": chk, "problems": [e for e in (err, err2) if e], "made": made}
        mp.set_editor_property("loop", bool(loop))
        mp.set_editor_property("play_on_open", True)
        mt.set_editor_property("media_player", mp)
        EAL.save_loaded_asset(mp)
        EAL.save_loaded_asset(mt)
        made["player"], made["texture"] = _pkg(mp.get_path_name()), _pkg(mt.get_path_name())
    if plate:
        eas = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
        loc = unreal.Vector(*(location or [0, 0, 200]))
        actor = eas.spawn_actor_from_class(unreal.MediaPlate, loc)
        actor.set_actor_label(label or ("MediaPlate_" + name))
        comp = actor.get_component_by_class(unreal.MediaPlateComponent)
        # CLAUDE-NOTE (live, 5.8): writing media_plate_resource reads back fine but the plate then logs "Open Failed:
        # no media source specified"; SelectMediaSourceAsset (5.6 and 5.8) is the call that really selects it.
        comp.set_editor_property("loop", bool(loop))
        comp.set_editor_property("play_on_open", True)
        comp.select_media_source_asset(src)
        comp.open()
        made["plate"] = actor.get_actor_label()
    return {"ok": True, "check": chk, "problems": [], "made": made, "readback": media_readback(made)}


def media_readback(made):
    out = {}
    src = unreal.load_asset(made["source"]) if made.get("source") else None
    if src:
        out["source"] = {"class": src.get_class().get_name(), "url": src.get_url(), "valid": bool(src.validate())}
        if isinstance(src, unreal.ImgMediaSource):
            r = src.get_editor_property("frame_rate_override")
            out["source"]["fps"] = round(r.numerator / float(r.denominator), 3) if r.denominator and r.numerator else None
    if made.get("player"):
        mp, mt = unreal.load_asset(made["player"]), unreal.load_asset(made["texture"])
        out["player"] = {"loop": mp.get_editor_property("loop"), "textureUsesPlayer": bool(mt and mt.get_media_player() == mp)}
    if made.get("plate"):
        a = _actor(made["plate"])
        if a:
            comp = a.get_component_by_class(unreal.MediaPlateComponent)
            res = comp.get_editor_property("media_plate_resource")
            asset = res.get_editor_property("media_asset")
            out["plate"] = {"actor": a.get_actor_label(), "source": _pkg(asset.get_path_name()) if asset else None,
                            "loop": comp.get_editor_property("loop"), "location": [round(v, 1) for v in (a.get_actor_location().x, a.get_actor_location().y, a.get_actor_location().z)]}
    return out


def _actor(label):
    for a in unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_all_level_actors():
        if a.get_actor_label() == label or a.get_name() == label:
            return a
    return None


def _val(obj, name):
    """A getter that is a method on one engine version and a property on another."""
    v = getattr(obj, name)
    return v() if callable(v) else v


def media_status(label):
    """What a placed Media Plate (or any actor with one) is doing right now."""
    a = _actor(label)
    if not a:
        plates = [x.get_actor_label() for x in unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_all_level_actors() if x.get_component_by_class(unreal.MediaPlateComponent)]
        return {"ok": False, "error": "no actor %s in the editor level; Media Plates here: %s" % (label, ", ".join(plates) or "none")}
    comp = a.get_component_by_class(unreal.MediaPlateComponent)
    if not comp:
        return {"ok": False, "error": "%s has no Media Plate component" % label}
    mp = comp.get_media_player()
    res = comp.get_editor_property("media_plate_resource")
    asset = res.get_editor_property("media_asset")
    st = {"ok": True, "actor": a.get_actor_label(), "source": _pkg(asset.get_path_name()) if asset else None,
          "type": str(res.get_editor_property("type").name), "playing": bool(_val(comp, "is_media_plate_playing"))}
    if mp:
        d = mp.get_video_track_dimensions(-1, -1)
        st.update({"player": mp.get_player_name() and str(mp.get_player_name()), "url": mp.get_url(), "ready": mp.is_ready(),
                   "error": mp.has_error(), "preparing": mp.is_preparing(), "width": d.x, "height": d.y,
                   "fps": round(mp.get_video_track_frame_rate(-1, -1), 3), "seconds": round(unreal.MathLibrary.get_total_seconds(mp.get_duration()), 3),
                   "time": round(unreal.MathLibrary.get_total_seconds(mp.get_time()), 3)})
    return st


# ---------------------------------------------------------------- curve tables

DTL = unreal.DataTableFunctionLibrary
# CLAUDE-NOTE (live, 2026-12-11): UE 5.6's Python cannot read curve-table keys or rename/remove morph targets (only
# evaluate_curve_table_row and get_all_morph_target_names exist; no exporter for curve tables either). 5.8 added the
# calls used here. Rather than a Python error, those actions say they need 5.8; a C++ route would lift it.
NEEDS_58 = "needs UE 5.8 or later: UE %s's Python has no call to %s" % (unreal.SystemLibrary.get_engine_version().split("-")[0], "%s")


def _curves(table):
    out = []
    for n in DTL.get_curve_table_row_names(table):
        keys = [[float(k.get_editor_property("time")), float(k.get_editor_property("value"))] for k in DTL.get_curve_table_keys(table, n)]
        out.append({"name": str(n), "keys": sorted(keys)})
    return out


def curve_read(path):
    if not hasattr(DTL, "get_curve_table_keys"):
        return {"ok": False, "error": NEEDS_58 % "read the keys of a curve table"}
    t = unreal.load_asset(path)
    if not isinstance(t, unreal.CurveTable):
        return {"ok": False, "error": "%s is not a Curve Table" % path}
    return {"ok": True, "path": _pkg(t.get_path_name()), "rows": _curves(t)}


def _put_row(table, name, keys):
    # CLAUDE-NOTE (live, 5.8): json_to_curve_table makes every row share the first row's key times, so rows are
    # written one by one: drop the row, add it as a simple curve, add its keys.
    DTL.remove_curve_table_row(table, name)
    DTL.add_simple_curve_to_table(table, name)
    for t, v in keys:
        DTL.add_curve_table_key(table, name, float(t), float(v))


def curve_write(path, rows, remove, dry_run):
    if not hasattr(DTL, "get_curve_table_keys"):
        return {"ok": False, "error": NEEDS_58 % "read or change the rows of a curve table"}
    t = unreal.load_asset(path)
    if not isinstance(t, unreal.CurveTable):
        return {"ok": False, "error": "%s is not a Curve Table (make one with create_curve_table)" % path}
    before = _curves(t)
    have = {r["name"]: r["keys"] for r in before}
    problems = []
    for r in rows:
        if not r.get("keys"):
            problems.append("row %s: give at least one key [time, value]" % r.get("name"))
            continue
        times = [k[0] for k in r["keys"]]
        if len(set(times)) != len(times):
            problems.append("row %s: two keys at the same time" % r["name"])
    for n in remove:
        if n not in have:
            problems.append("row %s does not exist, cannot remove it" % n)
    if problems or dry_run:
        return {"ok": True, "problems": problems, "dryRun": dry_run}
    want = dict(have)
    for n in remove:
        DTL.remove_curve_table_row(t, n)
        want.pop(n, None)
    for r in rows:
        keys = sorted([[float(a), float(b)] for a, b in r["keys"]])
        _put_row(t, r["name"], keys)
        want[r["name"]] = keys
    after = _curves(t)
    got = {r["name"]: r["keys"] for r in after}
    diff = [n for n, v in want.items() if n not in got or len(got[n]) != len(v)
            or any(abs(a[0] - b[0]) > 1e-4 or abs(a[1] - b[1]) > 1e-4 for a, b in zip(got[n], v))]
    diff += [n for n in got if n not in want]
    if diff:
        for n in list(got):
            DTL.remove_curve_table_row(t, n)
        for r in before:
            _put_row(t, r["name"], r["keys"])
        return {"ok": True, "problems": ["row %s did not read back as written" % n for n in diff] + ["the table was put back as it was"]}
    saved = EAL.save_loaded_asset(t)
    return {"ok": True, "problems": [], "saved": bool(saved), "path": _pkg(t.get_path_name()), "rows": after}


# ---------------------------------------------------------------- morph targets

def morph_targets(path, action, filter_, renames, remove, dry_run):
    m = unreal.load_asset(path)
    if not isinstance(m, unreal.SkeletalMesh):
        return {"ok": False, "error": "%s is not a Skeletal Mesh" % path}
    names = [str(n) for n in m.get_all_morph_target_names()]
    if action == "list":
        f = (filter_ or "").lower()
        return {"ok": True, "path": _pkg(m.get_path_name()), "total": len(names), "names": [n for n in names if f in n.lower()]}
    if not hasattr(m, "rename_morph_target"):
        return {"ok": False, "error": NEEDS_58 % "rename or remove morph targets (list works)"}
    problems = []
    for old, new in (renames or {}).items():
        if old not in names:
            problems.append("no morph target %s" % old)
        if new in names and new not in (renames or {}):
            problems.append("a morph target %s exists already" % new)
    for n in remove or []:
        if n not in names:
            problems.append("no morph target %s" % n)
    if problems or dry_run:
        return {"ok": True, "problems": problems, "dryRun": dry_run}
    for old, new in (renames or {}).items():
        m.rename_morph_target(old, new)
    for n in remove or []:
        m.remove_morph_target(n)
    after = [str(n) for n in m.get_all_morph_target_names()]
    bad = [o for o, n in (renames or {}).items() if n not in after or o in after] + [n for n in remove or [] if n in after]
    if bad:
        return {"ok": True, "problems": ["did not take effect: %s" % ", ".join(bad)]}
    return {"ok": True, "problems": [], "saved": bool(EAL.save_loaded_asset(m)), "total": len(after), "names": after}


# ---------------------------------------------------------------- Sequencer event keys

def _binding(seq, label):
    for b in seq.get_bindings():
        if str(b.get_display_name()) == label:
            return b
    return None


def _director(seq):
    return unreal.find_object(None, "%s:%s_DirectorBP" % (seq.get_path_name(), seq.get_name()))


def _event_desc(ev):
    t = ev.export_text()
    pay = re.findall(r'\("([^"]+)", \(Value="([^"]*)"\)\)', t)
    node = None
    m = re.search(r"WeakEndpoint=\"[^']*'([^']+)'", t)
    if m:
        node = unreal.find_object(None, m.group(1))
    name = None
    if node:
        try:
            name = str(node.get_node_title())
        except Exception:
            name = None
    name = re.sub(r"_\d+$", "", name) if name else None  # each key gets its own endpoint: Foo, Foo_0, Foo_1
    # UE 5.6 nodes have no get_node_title in Python; the endpoint's object name (K2Node_CustomEvent_0) would mislead.
    return {"event": name, "args": {k: v for k, v in pay}}


def events_read(sequence):
    seq = unreal.load_asset(sequence)
    if not isinstance(seq, unreal.LevelSequence):
        return {"ok": False, "error": "%s is not a Level Sequence" % sequence}
    rate = seq.get_display_rate()
    tracks = []
    owners = [(None, seq.get_tracks() if hasattr(seq, "get_tracks") else seq.get_master_tracks())] + [(str(b.get_display_name()), b.get_tracks()) for b in seq.get_bindings()]
    for owner, trs in owners:
        for t in trs:
            if not isinstance(t, unreal.MovieSceneEventTrack):
                continue
            keys = []
            for s in t.get_sections():
                for ch in s.get_all_channels():
                    for k in ch.get_keys():
                        d = _event_desc(k.get_value())
                        d["frame"] = k.get_time().frame_number.value
                        keys.append(d)
            tracks.append({"binding": owner, "name": str(t.get_display_name()), "keys": sorted(keys, key=lambda k: k["frame"])})
    return {"ok": True, "sequence": _pkg(seq.get_path_name()), "fps": round(rate.numerator / float(rate.denominator), 3), "tracks": tracks}


def events_add(sequence, binding, keys, dry_run):
    seq = unreal.load_asset(sequence)
    if not isinstance(seq, unreal.LevelSequence):
        return {"ok": False, "error": "%s is not a Level Sequence" % sequence}
    b = _binding(seq, binding)
    problems = []
    if not b:
        problems.append("no binding %s in the sequence (bind the actor first: seq_bind)" % binding)
        return {"ok": True, "problems": problems}
    world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
    bound = []
    try:
        bound = list(seq.locate_bound_objects(b, world))
    except Exception:
        try:
            # CLAUDE-NOTE (live, 5.8): an open SequencerScriptingRange here is a fatal assertion (RangeBound.h, "Type !=
            # Open") that takes the editor down; the sequence's own playback range is always closed.
            for r in unreal.SequencerTools.get_bound_objects(world, seq, [b], seq.get_playback_range()):
                bound += list(r.bound_objects)
        except Exception:
            pass
    target = bound[0] if bound else None
    if not target:
        problems.append("binding %s has no object in the editor level to call functions on (is the actor in this level?)" % binding)
    else:
        names_here = {n.replace("_", "").lower() for n in dir(target)}
        for k in keys:
            # Python exposes Blueprint-callable functions in snake_case (SetActorScale3D -> set_actor_scale3d); the
            # quick binding needs the C++ name, so compare both without underscores or case.
            if k["function"].replace("_", "").lower() not in names_here:
                problems.append("frame %s: %s has no function %s (use the C++ name, e.g. SetActorHiddenInGame)" % (k["frame"], target.get_class().get_name(), k["function"]))
    if problems or dry_run:
        return {"ok": True, "problems": problems, "dryRun": dry_run}
    track = None
    for t in b.get_tracks():
        if isinstance(t, unreal.MovieSceneEventTrack):
            track = t
            break
    if not track:
        track = b.add_track(unreal.MovieSceneEventTrack)
    sec = None
    for s in track.get_sections():
        if isinstance(s, unreal.MovieSceneEventTriggerSection):
            sec = s
            break
    if not sec:
        sec = track.add_event_trigger_section()
        sec.set_range(seq.get_playback_start(), seq.get_playback_end())
    ch = sec.get_all_channels()[0]
    added = []
    for k in keys:
        ep = unreal.SequencerTools.create_quick_binding(seq, target, k["function"], bool(k.get("inEditor", False)))
        if not unreal.SequencerTools.is_event_endpoint_valid(ep):
            problems.append("frame %s: could not make an event for %s" % (k["frame"], k["function"]))
            continue
        names = list(ep.get_editor_property("payload_names"))
        args = k.get("args") or {}
        missing = [n for n in args if n not in names]
        if missing:
            problems.append("frame %s: %s takes %s, not %s" % (k["frame"], k["function"], ", ".join(names) or "no arguments", ", ".join(missing)))
            continue
        ev = unreal.SequencerTools.create_event(seq, sec, ep, [str(args.get(n, "")) for n in names])
        ch.add_key(unreal.FrameNumber(int(k["frame"])), ev)
        added.append(k["frame"])
    d = _director(seq)
    compiled = None
    if d:
        unreal.BlueprintEditorLibrary.compile_blueprint(d)
        compiled = True
    saved = EAL.save_loaded_asset(seq)
    return {"ok": True, "problems": problems, "added": added, "compiled": compiled, "saved": bool(saved), "read": events_read(sequence)}
