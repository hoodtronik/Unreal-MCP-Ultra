# ue_play.py - questions about the navigation mesh, and looking at or driving a running game (PIE).
# Behind nav_query, pie_input and ability_inspect (Tools/src/tools/play.ts). Plain editor scripting API.
import unreal

NAV = unreal.NavigationSystemV1


def _vec(v):
    return unreal.Vector(float(v[0]), float(v[1]), float(v[2]))


def _xyz(v):
    return [round(v.x, 1), round(v.y, 1), round(v.z, 1)]


def _pie_world():
    worlds = unreal.EditorLevelLibrary.get_pie_worlds(False)
    return worlds[0] if worlds else None


def _world(pie):
    """(world, name, problem). pie: True = the running game, False = the editor level, None = the game when it runs."""
    pw = _pie_world()
    if pie is True and not pw:
        return None, None, "The game is not running. Start it with start_pie first."
    if pw and pie is not False:
        return pw, "game (PIE)", None
    return unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world(), "editor level", None


def _nav_info(world):
    recast = unreal.GameplayStatics.get_all_actors_of_class(world, unreal.RecastNavMesh)
    bounds = unreal.GameplayStatics.get_all_actors_of_class(world, unreal.NavMeshBoundsVolume)
    rows = []
    for b in bounds:
        o, e = b.get_actor_bounds(False)
        rows.append({"name": b.get_actor_label() if hasattr(b, "get_actor_label") else b.get_name(), "center": _xyz(o), "size": _xyz(e * 2.0)})
    sys = NAV.get_navigation_system(world)
    return {"navMeshes": [r.get_name() for r in recast], "bounds": rows,
            "building": bool(sys.is_navigation_being_built(world)) if sys else False, "system": bool(sys)}


def nav_query(action, a, b, extent, radius, pie):
    world, wname, problem = _world(pie)
    if problem:
        return {"ok": False, "error": problem}
    info = _nav_info(world)
    out = {"ok": True, "world": wname, "info": info, "action": action}
    if action == "info":
        return out
    if action == "rebuild":
        unreal.SystemLibrary.execute_console_command(world, "RebuildNavigation")
        out["info"] = _nav_info(world)
        return out
    if not info["navMeshes"]:
        out["noNavMesh"] = True
        return out
    if action == "path":
        p = NAV.find_path_to_location_synchronously(world, _vec(a), _vec(b))
        pts = [_xyz(x) for x in (p.path_points if p else [])]
        out["path"] = {"found": bool(p and p.is_valid() and len(pts) > 0), "partial": bool(p and p.is_partial()),
                       "length": round(p.get_path_length(), 1) if p and pts else None, "points": pts,
                       "straight": round((_vec(b) - _vec(a)).length(), 1)}
    elif action == "project":
        e = _vec(extent or [50, 50, 250])
        r = NAV.project_point_to_navigation(world, _vec(a), None, None, e)
        out["project"] = {"point": _xyz(_vec(a)), "extent": _xyz(e), "onNavMesh": _xyz(r) if r else None}
    elif action == "random":
        r = NAV.get_random_reachable_point_in_radius(world, _vec(a), float(radius or 1000))
        out["random"] = {"origin": _xyz(_vec(a)), "radius": float(radius or 1000), "point": _xyz(r) if r else None}
    return out


# ------------------------------------------------------------------ input during play

def pie_input(action_path, value, mode):
    world = _pie_world()
    if not world:
        return {"ok": False, "error": "The game is not running. Start it with start_pie first."}
    # CLAUDE-NOTE: EditorAssetLibrary refuses to load while the game runs; unreal.load_asset does not.
    try:
        ia = unreal.load_asset(str(action_path).split(".")[0])
    except Exception:
        ia = None
    if not isinstance(ia, unreal.InputAction):
        return {"ok": False, "error": "%s is not an Input Action" % action_path}
    pc = unreal.GameplayStatics.get_player_controller(world, 0)
    # CLAUDE-NOTE: Python has no getter for a local player subsystem, so the live one is picked from all instances:
    # the one that belongs to a LocalPlayer (the other is the class default object).
    sub = next((x for x in unreal.ObjectIterator(unreal.EnhancedInputLocalPlayerSubsystem)
                if x.get_outer() and x.get_outer().get_class().get_name() == "LocalPlayer"), None) if pc else None
    if not sub:
        return {"ok": False, "error": "The running game has no local player with Enhanced Input"}
    v = _vec(value)
    if mode == "release":
        sub.stop_continuous_input_injection_for_action(ia)
    elif mode == "hold":
        # CLAUDE-NOTE: FInputActionValue has no fields in Python; import_text of a vector fills it.
        raw = unreal.InputActionValue()
        raw.import_text("(X=%f,Y=%f,Z=%f)" % (v.x, v.y, v.z))
        sub.start_continuous_input_injection_for_action(ia, raw, [], [])
    else:
        sub.inject_input_vector_for_action(ia, v, [], [])
    pawn = pc.get_controlled_pawn()
    return {"ok": True, "action": ia.get_name(), "mode": mode, "value": [v.x, v.y, v.z],
            "valueType": ia.get_editor_property("value_type").name,
            "pawn": pawn.get_name() if pawn else None, "pawnLocation": _xyz(pawn.get_actor_location()) if pawn else None}


# ------------------------------------------------------------------ abilities of a live actor

def _label(a):
    try:
        return a.get_actor_label()
    except Exception:
        return a.get_name()


def ability_inspect(actor_name, pie):
    world, wname, problem = _world(pie)
    if problem:
        return {"ok": False, "error": problem}
    lib = unreal.AbilitySystemLibrary
    with_asc = []
    for a in unreal.GameplayStatics.get_all_actors_of_class(world, unreal.Actor):
        asc = lib.get_ability_system_component(a)
        if asc:
            with_asc.append((a, asc))
    if not actor_name:
        return {"ok": True, "world": wname, "actors": [{"name": _label(a), "class": a.get_class().get_name()} for a, _ in with_asc]}
    hit = [(a, c) for a, c in with_asc if actor_name in (_label(a), a.get_name())]
    if not hit:
        return {"ok": False, "error": "No actor '%s' with an Ability System Component in the %s. Actors that have one: %s" % (
            actor_name, wname, ", ".join(_label(a) for a, _ in with_asc) or "none")}
    actor, asc = hit[0]
    abilities = []
    for h in asc.get_all_abilities():
        r = lib.get_gameplay_ability_from_spec_handle(asc, h)
        ab = r[0] if isinstance(r, tuple) else r
        abilities.append(ab.get_class().get_name() if ab else "(unknown)")
    attrs = []
    for at in asc.get_all_attributes():
        r = asc.get_gameplay_attribute_value(at)
        val = r[0] if isinstance(r, tuple) else r
        attrs.append({"name": lib.get_debug_string_from_gameplay_attribute(at), "value": round(float(val), 4),
                      "base": round(float(lib.get_float_attribute_base_from_ability_system_component(asc, at)[0]), 4)})
    effects = []
    for h in asc.get_active_effects(unreal.GameplayEffectQuery()):
        ge = lib.get_gameplay_effect_from_active_effect_handle(h)
        effects.append({"effect": ge.get_class().get_name() if ge else "(unknown)",
                        "stacks": lib.get_active_gameplay_effect_stack_count(h),
                        "remaining": round(float(lib.get_active_gameplay_effect_remaining_duration(world, h)), 2),
                        "duration": round(float(lib.get_active_gameplay_effect_total_duration(h)), 2)})
    tags = sorted(str(t.tag_name) for t in unreal.GameplayTagLibrary.get_owned_gameplay_tags(asc).gameplay_tags)
    return {"ok": True, "world": wname, "actor": _label(actor), "class": actor.get_class().get_name(),
            "abilities": abilities, "attributes": attrs, "effects": effects, "tags": tags}
