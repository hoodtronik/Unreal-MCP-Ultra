# ue_viewstills - the editor side of view_stills: what has to be put back afterwards, and the shot itself.
import os

import unreal

DELAY = "r.HighResScreenshotDelay"


def _world():
    return unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()


def _cvar(value):
    unreal.SystemLibrary.execute_console_command(_world(), "%s %d" % (DELAY, value))


def begin(folder, frames, game_view):
    levels = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
    if levels.is_in_play_in_editor():
        return {"ok": False, "error": "a play session is running. Stop it first (stop_pie), the stills use the editor viewport."}
    if not os.path.isabs(folder):
        folder = os.path.join(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_saved_dir()), "Screenshots", folder)
    os.makedirs(folder, exist_ok=True)
    old = {"delay": unreal.SystemLibrary.get_console_variable_int_value(DELAY), "game_view": levels.editor_get_game_view()}
    _cvar(frames)
    levels.editor_set_game_view(game_view)
    return {"ok": True, "folder": os.path.abspath(folder).replace("\\", "/"), "old": old, "level": _world().get_path_name().split(".")[0]}


def shoot(path, w, h):
    """Asks for the shot. CLAUDE-NOTE: nothing is drawn yet; the next Draw of the viewport takes it (FViewport::Draw ->
    HighResScreenshot), and an editor in the background does not draw by itself. The tool forces that draw right after."""
    if os.path.exists(path):
        os.remove(path)
    unreal.SystemLibrary.execute_console_command(_world(), 'HighResShot %dx%d filename="%s"' % (w, h, path))
    return {"ok": True}


def end(old):
    _cvar(old["delay"])
    unreal.get_editor_subsystem(unreal.LevelEditorSubsystem).editor_set_game_view(old["game_view"])
    return {"ok": True}
