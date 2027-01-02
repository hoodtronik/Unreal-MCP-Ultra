import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { execFileSync, spawn } from "node:child_process";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import { z } from "zod";
import { findEditorCmd, findUProject, getUEHealth, readEngineVersion } from "../ue-bridge.js";
import { findEngineRoot } from "./upgrade-check.js";

// CLAUDE-NOTE (2027-01-02, UE 5.9 live): perf_capture times the editor, which includes the editor. This one starts the level
// as a game in its own process with the CSV profiler, optionally drawing both eyes, and reads the file it leaves. Lessons
// built in: the first quarter of the frames is loading and is skipped; the GPU passes only appear with -csvGpuStats; an
// installed engine writes the CSV under %LOCALAPPDATA%, not in the project; and a browser playing video on the same card
// added 2 to 5 ms per frame to an otherwise unchanged scene, so the card's load is measured first and reported.

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

export interface TimingPart { frames: number; times: Record<string, number>; passes: Array<[string, number]> }
const THREADS = ["FrameTime", "GPUTime", "RenderThreadTime", "GameThreadTime", "RHIThreadTime"];

const median = (v: number[]) => {
  const s = v.filter(Number.isFinite).sort((a, b) => a - b);
  return s.length ? (s[(s.length - 1) >> 1] + s[s.length >> 1]) / 2 : NaN;
};

/** Medians per thread and per GPU pass, over `parts` equal stretches of the run. Exported for tests. */
export function readTiming(csv: string, parts = 1, skip = 0.25): TimingPart[] {
  const rows = csv.split(/\r?\n/).filter(Boolean).map((l) => l.split(","));
  // The header is written again, longer, at the end: stats that first appeared during the run are only in that one.
  const head = rows.filter((r) => r[0] === "EVENTS").reduce((a, b) => (b.length > a.length ? b : a), [] as string[]);
  const data = rows.filter((r) => r[0] !== "EVENTS" && !r[0].startsWith("[") && r.length > 5);
  const first = Math.floor(data.length * skip), n = data.length - first;
  const col = (i: number, a: number, b: number) => data.slice(a, b).map((r) => (r[i] === undefined || r[i] === "" ? NaN : Number(r[i])));
  return Array.from({ length: n > 0 ? parts : 0 }, (_, p) => {
    const a = first + Math.floor((n * p) / parts), b = first + Math.floor((n * (p + 1)) / parts);
    const times: Record<string, number> = {};
    for (const t of THREADS) { const i = head.indexOf(t); if (i >= 0) times[t] = median(col(i, a, b)); }
    const passes = head.map((h, i) => [h, i] as const).filter(([h]) => h.startsWith("GPU/") && h !== "GPU/Total")
      .map(([h, i]) => [h.slice(4), median(col(i, a, b))] as [string, number]).filter(([, v]) => v > 0.005).sort((x, y) => y[1] - x[1]);
    return { frames: b - a, times, passes };
  });
}

/** Exported for tests. */
export function formatTiming(parts: TimingPart[], fps: number, top: number): string[] {
  const budget = 1000 / fps, ms = (v: number | undefined) => (v === undefined || Number.isNaN(v) ? "?" : v.toFixed(2));
  return parts.flatMap((p, i) => {
    const t = p.times, spare = budget - t.FrameTime;
    return [
      `${parts.length > 1 ? `Part ${i + 1}: ` : ""}frame ${ms(t.FrameTime)} ms (${Math.round(1000 / t.FrameTime)} fps), budget ${ms(budget)} for ${fps} fps: ` +
        (spare >= 0 ? `${ms(spare)} ms to spare` : `OVER by ${ms(-spare)} ms  <-`),
      `  GPU ${ms(t.GPUTime)} · render thread ${ms(t.RenderThreadTime)} · game thread ${ms(t.GameThreadTime)} · RHI ${ms(t.RHIThreadTime)}`,
      `  GPU passes: ${p.passes.slice(0, top).map(([n, v]) => `${n} ${ms(v)}`).join(" · ") || "none recorded"}`,
    ];
  });
}

/** How busy the card already is, in percent; null without nvidia-smi. */
async function gpuLoad(): Promise<number | null> {
  const seen: number[] = [];
  for (let i = 0; i < 4; i++) {
    try {
      seen.push(Number(execFileSync("nvidia-smi", ["--query-gpu=utilization.gpu", "--format=csv,noheader,nounits"], { encoding: "utf-8", windowsHide: true }).split("\n")[0]));
    } catch { return null; }
    await sleep(400);
  }
  return median(seen);
}

function engineRoot(): string | null {
  const byEnv = process.env.UE_EDITOR_CMD && fs.existsSync(process.env.UE_EDITOR_CMD) ? process.env.UE_EDITOR_CMD : null;
  if (byEnv) return path.resolve(path.dirname(byEnv), "..", "..", "..");
  const v = readEngineVersion();
  const cmd = (v && findEngineRoot(v)) || null;
  if (cmd) return cmd;
  const any = findEditorCmd();
  return any ? path.resolve(path.dirname(any), "..", "..", "..") : null;
}

/** The level's package path, or null. CLAUDE-NOTE: a wrong name must not reach the game, it could load the default map and time that. */
function findLevel(project: string, map: string): string | null {
  const content = path.join(path.dirname(project), "Content");
  if (map.startsWith("/Game/")) return fs.existsSync(path.join(content, `${map.slice(6)}.umap`)) ? map : null;
  if (map.startsWith("/")) return map; // a plugin's level; where that lies on disk is not known here
  const hit = (fs.readdirSync(content, { recursive: true }) as string[]).find((f) => path.basename(f) === `${map}.umap`);
  return hit ? `/Game/${hit.replace(/\\/g, "/").slice(0, -5)}` : null;
}

/** The newest profile written after `since`, wherever this engine puts them. */
function newestCsv(project: string, engine: string, since: number): string | null {
  const local = process.env.LOCALAPPDATA ?? path.join(os.homedir(), "AppData", "Local");
  const dirs = [path.join(path.dirname(project), "Saved"), path.join(engine, "Engine", "Saved")];
  try { for (const v of fs.readdirSync(path.join(local, "UnrealEngine"))) dirs.push(path.join(local, "UnrealEngine", v, "Saved")); } catch { /* none */ }
  let best: { f: string; t: number } | null = null;
  for (const d of dirs) {
    const csvs = path.join(d, "Profiling", "CSV");
    try {
      for (const f of fs.readdirSync(csvs)) {
        const t = fs.statSync(path.join(csvs, f)).mtimeMs;
        if (f.endsWith(".csv") && t >= since && (!best || t > best.t)) best = { f: path.join(csvs, f), t };
      }
    } catch { /* not this one */ }
  }
  return best?.f ?? null;
}

export function registerLevelTimingTools(server: McpServer): void {
  server.tool(
    "level_timing",
    "Time a SAVED level the way a player runs it: as a game in its own hidden process, not in the editor. Returns the median frame time against a " +
      "frame-rate budget, GPU / render / game thread times and the most expensive GPU passes, for the whole run or split over time. stereo draws both " +
      "eyes without a headset, the number that matters for VR. Use cvars to measure what a setting would save before changing it. Needs no open editor; " +
      "one that is open shares the graphics card and makes the numbers worse. Warns when another program is using the card.",
    {
      map: z.string().describe("Level name or path, e.g. 'L_Town' or '/Game/Maps/L_Town'. The version on disk is timed: save first."),
      stereo: z.boolean().optional().describe("Draw both eyes (default false)."),
      width: z.number().int().min(320).max(8192).optional().describe("Default 1920; with stereo 4128, both eyes together."),
      height: z.number().int().min(240).max(8192).optional().describe("Default 1080; with stereo 2208."),
      targetFps: z.number().min(10).max(240).optional().describe("Default 60; with stereo 90."),
      frames: z.number().int().min(200).max(20000).optional().describe("Frames to record (default 900). The first quarter is ignored as loading."),
      parts: z.number().int().min(1).max(12).optional().describe("Split the run into this many stretches, for a level that changes over time (default 1)."),
      cvars: z.array(z.string().regex(/^[\w.]+=[^,\s"]+$/)).max(20).optional().describe("Console variables for this run only, e.g. ['r.ScreenPercentage=70']."),
      passes: z.number().int().min(0).max(60).optional().describe("How many GPU passes to list (default 14)."),
      timeoutSeconds: z.number().min(30).max(1800).optional().describe("Default 240."),
    },
    async (a) => {
      const project = findUProject();
      if (!project) return text("Error: no .uproject found. Set UE_PROJECT_DIR to the project folder.", true);
      const level = findLevel(project, a.map);
      if (!level) return text(`Error: there is no saved level '${a.map}' in ${path.dirname(project)}.`, true);
      const engine = engineRoot();
      const exe = engine && path.join(engine, "Engine", "Binaries", "Win64", "UnrealEditor.exe");
      if (!exe || !fs.existsSync(exe)) return text("Error: the engine was not found. Set UE_EDITOR_CMD to its UnrealEditor-Cmd.exe.", true);
      const stereo = a.stereo ?? false, w = a.width ?? (stereo ? 4128 : 1920), h = a.height ?? (stereo ? 2208 : 1080), fps = a.targetFps ?? (stereo ? 90 : 60);
      const load = await gpuLoad(), editorOpen = (await getUEHealth(1500)) !== null;
      const since = Date.now() - 1000;
      const args = [project, level, "-game", "-RenderOffScreen", "-ForceRes", `-ResX=${w}`, `-ResY=${h}`, "-nohmd", ...(stereo ? ["-emulatestereo"] : []),
        "-csvGpuStats", `-csvCaptureFrames=${a.frames ?? 900}`, "-ExitAfterCsvProfiling", "-unattended", "-nosound", "-nosplash", "-novsync",
        ...(a.cvars?.length ? [`-dpcvars=${a.cvars.join(",")}`] : [])];
      const limit = (a.timeoutSeconds ?? 240) * 1000;
      const end = await new Promise<string | null>((resolve) => {
        const child = spawn(exe, args, { stdio: "ignore", windowsHide: true });
        const timer = setTimeout(() => { child.kill(); resolve(`the level did not finish within ${limit / 1000} s and was stopped`); }, limit);
        child.once("error", (e) => { clearTimeout(timer); resolve(e.message); });
        child.once("exit", (code) => { clearTimeout(timer); resolve(code ? `the game process ended with code ${code}` : null); });
      });
      const file = newestCsv(project, engine, since);
      if (!file) return text(`Error: no timing file appeared${end ? ` (${end})` : ""}. See the newest log in Saved/Logs.`, true);
      const parts = readTiming(fs.readFileSync(file, "utf-8"), a.parts ?? 1);
      if (!parts.length || parts.some((p) => !Number.isFinite(p.times.FrameTime))) return text(`Error: the timing file has no usable frames: ${file}`, true);
      const lines = [`${level}, ${stereo ? "both eyes together " : ""}${w}x${h}, ${parts.reduce((s, p) => s + p.frames, 0)} frames${a.cvars?.length ? `, ${a.cvars.join(" ")}` : ""}:`,
        ...formatTiming(parts, fps, a.passes ?? 14)];
      if (end) lines.push(`<- ${end}; the numbers cover what was recorded until then.`);
      if (load !== null && load >= 10) lines.push(`<- Before the run another program was already using ${Math.round(load)} % of the graphics card: frame times are too high. Compare the GPU passes, or close it and repeat.`);
      if (editorOpen) lines.push("<- The editor is open and shares the graphics card: close it for numbers to quote.");
      lines.push(`File: ${file}`);
      return text(lines.join("\n"));
    },
  );
}
