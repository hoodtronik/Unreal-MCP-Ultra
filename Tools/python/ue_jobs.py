# ue_jobs - long Python work that must outlive one HTTP request (behind the python_job tool).
# Shipped base64 + exec()'d by Tools/src/tools/python-job.ts, like the other ue_*.py files.
#
# CLAUDE-NOTE (2027-01-02, UE 5.9 live): run_python answers only when the script is done, and the MCP server (like Node's
# fetch itself) gives up after 300 s. The script went on in the editor, but its output and its errors were lost. A job runs
# from a Slate tick callback, after the request has been answered, and writes to two files: <id>.json (state, progress) and
# <id>.log (all it printed). The tool reads those from disk, so it can report while the editor is busy and answers nothing.
# Editor Python has ONE thread, the editor's own:
#  * a plain script still freezes the editor while it runs;
#  * a script that defines a generator steps() is advanced a few yields per editor frame. The editor keeps drawing and
#    answering, what it yields is the progress text, and the job can be cancelled between two steps.
import inspect
import json
import os
import sys
import time
import traceback
import types

import unreal

START_AFTER = 3   # editor frames to wait, so that the answer to the request leaves first


def _slow_in_background(on):
    """Unreal drops to about 3 frames a second while another window is in front. Returns what was set before."""
    # CLAUDE-NOTE: the class itself is not exposed to Python, its default object is
    s, name = unreal.load_object(None, "/Script/UnrealEd.Default__EditorPerformanceSettings"), "bThrottleCPUWhenNotForeground"
    old = s.get_editor_property(name)
    s.set_editor_property(name, on, unreal.PropertyAccessChangeNotifyMode.NEVER)   # NEVER: not written to the user's settings
    return old


def jobs():
    """The jobs that are running, kept in sys.modules because every run_python call has its own globals."""
    m = sys.modules.get("_mcp_jobs")
    if m is None:
        m = sys.modules["_mcp_jobs"] = types.ModuleType("_mcp_jobs")
        m.running = {}
    return m.running


class _Tee:
    """Whatever the job prints goes to its log file at once, and on to Unreal's own log."""

    def __init__(self, log, out):
        self.log, self.out = log, out

    def write(self, s):
        self.log.write(s)
        self.log.flush()
        return self.out.write(s)

    def __getattr__(self, name):
        return getattr(self.out, name)


class Job:
    def __init__(self, jid, name, code, folder, frame_ms, awake):
        self.id, self.name, self.code, self.frame = jid, name, code, frame_ms / 1000.0
        self.base = os.path.join(folder, jid)
        self.state, self.progress, self.error, self.steps, self.stepped = "queued", "", None, 0, False
        self.started = self.ended = None
        self.wait, self.busy, self.cancel, self.gen, self.ns = START_AFTER, False, False, None, {"__name__": "__main__"}
        self.shown = ""
        self.log = open(self.base + ".log", "w", encoding="utf-8")
        self.throttle = _slow_in_background(False) if awake else None
        self.save()
        self.handle = unreal.register_slate_post_tick_callback(self.tick)

    def save(self):
        self.saved, self.shown = time.time(), self.progress
        d = {k: getattr(self, k) for k in ("id", "name", "state", "progress", "error", "steps", "stepped", "started", "ended")}
        d["pid"], d["updated"] = os.getpid(), self.saved
        with open(self.base + ".tmp", "w", encoding="utf-8") as f:
            json.dump(d, f)
        for _ in range(40):   # Windows refuses the swap while the tool is reading the old file
            try:
                os.replace(self.base + ".tmp", self.base + ".json")
                return
            except PermissionError:
                time.sleep(0.02)

    def tick(self, dt):
        # CLAUDE-NOTE: an import or a MetaHuman build shows a progress window, and that window ticks Slate, which calls this
        # again from inside the step that is still running.
        if self.busy:
            return
        if self.cancel:
            self.finish("cancelled")
            return
        if self.wait:
            self.wait -= 1
            return
        self.busy, end = True, None
        out, err = sys.stdout, sys.stderr
        sys.stdout = sys.stderr = _Tee(self.log, out)
        try:
            if self.state == "queued":
                self.state, self.started = "running", time.time()
                self.save()
                exec(compile(self.code, "<job %s>" % self.id, "exec"), self.ns)
                fn = self.ns.get("steps")
                if inspect.isgeneratorfunction(fn):
                    self.gen, self.stepped = fn(), True
                else:
                    end = "done"
            else:
                # A slowed-down editor sleeps a third of a second between frames; use some of that, or a job crawls.
                t, budget = time.time(), self.frame and max(self.frame, min(0.25, dt * 0.8))
                while True:
                    v = next(self.gen)
                    self.steps += 1
                    if v is not None:
                        self.progress = str(v)[:400]
                    if time.time() - t >= budget:
                        break
        except StopIteration as e:
            self.progress, end = str(e.value)[:400] if e.value is not None else self.progress, "done"
        except BaseException as e:   # also SystemExit: a job must never take the editor's tick down with it
            self.error, end = "".join(traceback.format_exception(type(e), e, e.__traceback__.tb_next)), "failed"
            print(self.error)
        finally:
            sys.stdout, sys.stderr, self.busy = out, err, False
        if end:
            self.finish(end)
        elif self.progress != self.shown or time.time() - self.saved > 0.5:   # new text goes out before the next, maybe long, step
            self.save()

    def finish(self, state):
        unreal.unregister_slate_post_tick_callback(self.handle)
        try:
            if self.gen:
                self.gen.close()
        except BaseException:   # the script's own clean-up failed
            state, self.error = "failed", traceback.format_exc()
            self.log.write(self.error)
        if self.throttle is not None:
            _slow_in_background(self.throttle)
        self.state, self.ended, self.gen = state, time.time(), None
        # CLAUDE-NOTE: Unreal objects left in Python variables make the next level switch crash the editor
        # (docs/KNOWN-ISSUE-python-globals-map-switch.md).
        self.ns.clear()
        self.save()
        self.log.close()
        jobs().pop(self.id, None)


def folder():
    f = os.path.join(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_saved_dir()), "BlueprintMCP", "Jobs")
    os.makedirs(f, exist_ok=True)
    return {"ok": True, "folder": f}


def start(jid, name, code, frame_ms=30, awake=False):
    try:
        compile(code, "<job>", "exec")
    except SyntaxError as e:
        return {"ok": False, "error": "SyntaxError: %s (line %s)" % (e.msg, e.lineno)}
    r = folder()
    jobs()[jid] = Job(jid, name, code, r["folder"], frame_ms, awake)
    return dict(r, id=jid)


def cancel(jid):
    j = jobs().get(jid)
    if j is None:
        return {"ok": False, "error": "no running job has the id " + jid}
    j.cancel = True
    return {"ok": True}
