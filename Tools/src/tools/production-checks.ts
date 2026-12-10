import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { execFile } from "node:child_process";
import { readFileSync } from "node:fs";
import { z } from "zod";
import { ensureUE } from "../ue-bridge.js";
import { runPose } from "./posing.js";

// CLAUDE-NOTE (2026-12-09): stage-production pack, part 3 (Perforce, performance, Sequencer checks). Python in
// Tools/python/ue_prodcheck.py. File state and checkout go through the editor's own provider so the Content Browser stays
// in step; changelists have no scripting API on 5.6/5.8, so those use the p4 command line with the editor's connection.
// There is deliberately NO submit, plain revert, sync or login: submitting affects the whole team, revert loses work.

const LIBS = ["ue_assetops.py", "ue_prodcheck.py"];

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

/** p4 reads @ # * % in a file argument as syntax; escape them (% first). Exported for tests. */
export function p4Escape(file: string): string {
  return file.replace(/%/g, "%25").replace(/@/g, "%40").replace(/#/g, "%23").replace(/\*/g, "%2A");
}

/** Parse `p4 -ztag` output into records. A record ends at a blank line or when a key repeats. Exported for tests. */
export function parseZtag(out: string): Record<string, string>[] {
  const recs: Record<string, string>[] = [];
  let cur: Record<string, string> = {};
  let last = "";
  for (const line of out.split(/\r?\n/)) {
    const m = /^\.\.\. (\w+) ?(.*)$/.exec(line);
    if (m) {
      if (m[1] in cur) { recs.push(cur); cur = {}; }
      cur[m[1]] = m[2];
      last = m[1];
    } else if (last && line.trim()) cur[last] += `\n${line}`;
  }
  if (Object.keys(cur).length) recs.push(cur);
  return recs;
}

/** Changelist form for `p4 change -i`. Exported for tests. */
export function changeSpec(client: string, user: string, description: string): string {
  return `Change: new\nClient: ${client}\nUser: ${user}\nStatus: new\nDescription:\n${description.split(/\r?\n/).map((l) => `\t${l}`).join("\n")}\n`;
}

function p4(args: string[], cwd: string, input?: string): Promise<string> {
  return new Promise((resolve, reject) => {
    const c = execFile("p4", args, { cwd, timeout: 30000, maxBuffer: 16 << 20, windowsHide: true }, (e, out, errOut) => {
      if (!e) return resolve(out);
      if ((e as NodeJS.ErrnoException).code === "ENOENT") return reject(new Error("the p4 command line is not installed or not on PATH"));
      reject(new Error(e.killed ? "Perforce did not answer within 30 s" : (errOut || out || e.message).trim()));
    });
    c.stdin?.on("error", () => undefined);
    c.stdin?.end(input ?? "");
  });
}

/** Connection arguments for p4 as the editor has them, or null when nothing is saved. */
function p4Connection(c: any): string[] | null {
  if (/^true$/i.test(c.p4.UseP4Config ?? "")) return [];
  return c.p4.Port && c.p4.UserName && c.p4.Workspace ? ["-p", c.p4.Port, "-u", c.p4.UserName, "-c", c.p4.Workspace] : null;
}

/** Who has files open elsewhere, from `p4 -ztag opened -a`: depot file -> "user @ workspace (action)". Exported for tests. */
export function openedElsewhere(out: string, ownClient: string): Map<string, string> {
  const by = new Map<string, string[]>();
  for (const o of parseZtag(out)) {
    if (!o.depotFile || o.client === ownClient) continue;
    by.set(o.depotFile, [...(by.get(o.depotFile) ?? []), `${o.user} @ ${o.client} (${o.action})`]);
  }
  return new Map([...by].map(([f, who]) => [f, who.join(", ")]));
}

export interface PerfSummary { frames: number; stats: Record<string, { avg: number; p95: number; max: number }>; work: { avg: number; p95: number; over: number } | null; limiter: string | null }

/** Summarise a CSV profiler file. "work" is the slowest of game/render/GPU per frame, which an fps cap does not hide. Exported for tests. */
export function summarizeCsv(csv: string, budgetMs: number, skip = 5): PerfSummary {
  const lines = csv.split(/\r?\n/).filter((l) => l.trim());
  const head = lines[0].split(",").map((h) => h.trim());
  const rows = lines.slice(1).map((l) => l.split(","))
    // The file ends with a repeated header and a [metadata] row.
    .filter((r) => !r[0].startsWith("[") && r.join(",") !== lines[0] && r.some((v, i) => head[i] !== "EVENTS" && v !== "" && Number.isFinite(Number(v))))
    .slice(skip);
  const col = (name: string): number[] => {
    const i = head.findIndex((h) => h.toLowerCase() === name.toLowerCase());
    return i < 0 ? [] : rows.map((r) => Number(r[i])).map((v) => (Number.isFinite(v) ? v : 0));
  };
  const agg = (v: number[]) => {
    const s = [...v].sort((a, b) => a - b);
    return { avg: v.reduce((a, b) => a + b, 0) / v.length, p95: s[Math.min(s.length - 1, Math.ceil(0.95 * s.length) - 1)], max: s[s.length - 1] };
  };
  const stats: PerfSummary["stats"] = {};
  if (!rows.length) return { frames: 0, stats, work: null, limiter: null };
  for (const n of ["FrameTime", "GameThreadTime", "RenderThreadTime", "RHIThreadTime", "GPUTime"]) {
    const v = col(n);
    if (v.some((x) => x > 0)) stats[n] = agg(v);
  }
  const parts = ["GameThreadTime", "RenderThreadTime", "GPUTime"].filter((n) => stats[n]);
  if (!parts.length) return { frames: rows.length, stats, work: null, limiter: null };
  const cols = parts.map(col);
  const work = rows.map((_, i) => Math.max(...cols.map((c) => c[i])));
  const w = agg(work);
  return { frames: rows.length, stats, work: { avg: w.avg, p95: w.p95, over: work.filter((x) => x > budgetMs).length },
    limiter: parts.reduce((a, b) => (stats[b].avg > stats[a].avg ? b : a)) };
}

const stateOf = (s: any): string => {
  if (!s.valid) return "state unknown  <-";
  if (!s.is_source_controlled) return "not in source control";
  const p: string[] = [];
  if (s.is_added) p.push("marked for add");
  else if (s.is_checked_out) p.push("checked out by you");
  if (s.is_checked_out_other) p.push(`checked out by ${s.other || "someone else"}`);
  if (!s.is_current) p.push("OUT OF DATE, get latest first");
  if (s.is_conflicted) p.push("CONFLICTED");
  return p.join(", ") || "checked in";
};

export function registerProductionCheckTools(server: McpServer): void {
  server.tool(
    "source_control",
    "Perforce (or whichever provider the editor is connected to). status / checkout / add / revert_unchanged work on asset paths and " +
      "read the state back. changelists lists your pending changelists in this workspace; create_changelist makes one; " +
      "move_to_changelist moves your opened files into it. It cannot submit, discard edits or get latest: a person does those in the editor or P4V.",
    {
      action: z.enum(["status", "checkout", "add", "revert_unchanged", "changelists", "create_changelist", "move_to_changelist"]),
      paths: z.array(z.string()).min(1).max(200).optional().describe("Asset paths (/Game/...) or absolute file paths."),
      description: z.string().min(1).optional().describe("create_changelist."),
      changelist: z.number().int().positive().optional().describe("move_to_changelist."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      if (a.action === "changelists" || a.action === "create_changelist" || a.action === "move_to_changelist") {
        const c = await runPose("sc_connection()", {}, LIBS);
        if (!c.ok) return text(`Error: ${c.error}`, true);
        if (c.provider !== "Perforce") return text(`Error: changelists need Perforce; this editor's source control is '${c.provider}'.`, true);
        const conn = p4Connection(c);
        if (!conn) return text("Error: the editor has no saved Perforce server, user and workspace. Connect once from the Revision Control menu.", true);
        const run = (args: string[], input?: string) => p4([...conn, ...args], c.project_dir, input);
        try {
          const inf = parseZtag(await run(["-ztag", "info"]))[0] ?? {};
          const client = inf.clientName, user = inf.userName;
          if (!client || client === "*unknown*") return text("Error: Perforce does not know this workspace.", true);
          if (a.action === "create_changelist") {
            if (!a.description) return text("Error: create_changelist needs 'description'.", true);
            const n = /Change (\d+) created/.exec(await run(["change", "-i"], changeSpec(client, user, a.description)))?.[1];
            return n ? text(`Created changelist ${n}. Next: source_control(action='move_to_changelist', changelist=${n}, paths=[...]).`) : text("Error: Perforce did not return a changelist number.", true);
          }
          if (a.action === "move_to_changelist") {
            if (!a.changelist || !a.paths) return text("Error: move_to_changelist needs 'changelist' and 'paths'.", true);
            const f = await runPose("sc_files(P['p'])", { p: a.paths }, LIBS);
            if (!f.ok) return text(`Error: ${f.error}`, true);
            const files = (f.files as string[]).map(p4Escape);
            await run(["reopen", "-c", String(a.changelist), ...files]);
            const now = parseZtag(await run(["-ztag", "opened", "-c", String(a.changelist), ...files]));
            const ok = now.length === files.length;
            return text(`${now.length} of ${files.length} file(s) are in changelist ${a.changelist}.${ok ? "" : "  <- the others are not checked out by you"}`, !ok);
          }
          const changes = parseZtag(await run(["-ztag", "changes", "-l", "-s", "pending", "-c", client, "-u", user]));
          const opened = parseZtag(await run(["-ztag", "opened"]));
          const of = (n: string) => opened.filter((o) => o.change === n);
          const show = (o: Record<string, string>[]) => o.slice(0, 30).map((x) => `    ${x.action} ${x.depotFile}`).concat(o.length > 30 ? [`    ... ${o.length - 30} more`] : []);
          return text([`${changes.length} pending changelist(s), ${opened.length} file(s) open.`, `  default: ${of("default").length} file(s)`, ...show(of("default")),
            ...changes.flatMap((x) => [`  ${x.change}: ${(x.desc ?? "").trim().split("\n")[0]} (${of(x.change).length} file(s))`, ...show(of(x.change))])].join("\n"));
        } catch (e) {
          return text(`Error: Perforce: ${(e as Error).message}`, true);
        }
      }
      if (!a.paths) return text(`Error: ${a.action} needs 'paths'.`, true);
      const r = a.action === "status" ? await runPose("sc_status(P['p'])", { p: a.paths }, LIBS) : await runPose("sc_do(P['a'], P['p'])", { a: a.action, p: a.paths }, LIBS);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      // CLAUDE-NOTE (2026-12-10): the editor reports only "user @ " here. Teams that share one login need the workspace to know who it is.
      const taken = r.rows.filter((s: any) => s.is_checked_out_other);
      if (taken.length) {
        const c = await runPose("sc_connection()", {}, LIBS);
        const conn = c.ok && c.provider === "Perforce" ? p4Connection(c) : null;
        const f = await runPose("sc_files(P['p'])", { p: taken.map((s: any) => s.path) }, LIBS);
        if (conn && f.ok) {
          try {
            const own = parseZtag(await p4([...conn, "-ztag", "info"], c.project_dir))[0]?.clientName ?? "";
            for (const [i, s] of taken.entries()) {
              const who = openedElsewhere(await p4([...conn, "-ztag", "opened", "-a", p4Escape(f.files[i])], c.project_dir), own);
              s.other = [...who.values()].join(", ") || s.other;
            }
          } catch { /* the editor's own answer stays */ }
        }
      }
      const want = (s: any) => a.action === "checkout" ? s.is_checked_out || s.is_added : a.action === "add" ? s.is_added || s.is_source_controlled : true;
      const bad = r.rows.filter((s: any) => !want(s)).length + (r.done === false ? 1 : 0);
      return text([a.action === "status" ? `${r.rows.length} file(s):` : `${a.action}: ${bad ? `NOT fully applied${r.message ? `: ${r.message}` : ""}` : "done and verified"}`,
        ...r.rows.map((s: any) => `  ${s.path}: ${stateOf(s)}${want(s) ? "" : "  <-"}`)].join("\n"), bad > 0);
    },
  );

  server.tool(
    "perf_capture",
    "Record real frame timings for a few seconds and judge them against a frame rate (default 30 fps, the LED-wall floor): average, 95th " +
      "percentile and worst time for game thread, render thread and GPU, which one is the limit, and how many frames miss. Measures whatever is " +
      "running: the open editor viewport, or Play In Editor. Numbers include editor overhead, so compare before/after rather than quoting them as show performance.",
    { seconds: z.number().min(1).max(60).optional().describe("Default 5."), targetFps: z.number().min(1).max(240).optional().describe("Default 30.") },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const budget = 1000 / (a.targetFps ?? 30);
      const s = await runPose("perf_start()", {}, LIBS);
      if (!s.ok) return text(`Error: ${s.error}`, true);
      let stop;
      try { await sleep((a.seconds ?? 5) * 1000); } finally { stop = await runPose("perf_stop(P['o'])", { o: s.old }, LIBS); }
      if (!stop.ok) return text(`Error stopping the capture: ${stop.error}`, true);
      // The file is written on a background thread: wait until it exists and has stopped growing.
      let file: string | null = null, size = -1;
      for (let i = 0; i < 40; i++) {
        await sleep(500);
        const f = await runPose("perf_file(P['o'])", { o: s.old }, LIBS);
        if (f.ok && f.file && f.size > 0 && f.size === size) { file = f.file; break; }
        size = f.size ?? -1;
      }
      await runPose("perf_restore(P['o'])", { o: s.old }, LIBS);
      if (!file) return text("Error: no capture file appeared. Is another CSV capture running?", true);
      const p = summarizeCsv(readFileSync(file, "utf-8"), budget);
      if (!p.work) return text(`Error: the capture has ${p.frames} usable frame(s) and no thread timings. File: ${file}`, true);
      const row = (n: string, v: { avg: number; p95: number; max: number }) => `  ${n}: avg ${v.avg.toFixed(2)}, 95% under ${v.p95.toFixed(2)}, worst ${v.max.toFixed(2)} ms`;
      const ok = p.work.p95 <= budget;
      return text([`${ok ? "Within" : "OVER"} budget for ${a.targetFps ?? 30} fps (${budget.toFixed(1)} ms): work per frame avg ${p.work.avg.toFixed(2)}, 95% under ${p.work.p95.toFixed(2)} ms; ${p.work.over} of ${p.frames} frames over.`,
        `Limit: ${p.limiter}. ${s.level}${s.playing ? " (Play In Editor)" : " (editor viewport)"}`, ...Object.entries(p.stats).map(([n, v]) => row(n, v)),
        ...(p.stats.GPUTime ? [] : ["  No GPU time was recorded, so the GPU may be the real limit."]),
        ...(p.frames < 30 ? ["  Few frames were captured; is the viewport set to Realtime?"] : []), `File: ${file}`].join("\n"));
    },
  );

  server.tool(
    "validate_sequence",
    "Check a Level Sequence (and its shots and subsequences) for common mistakes before rendering: bindings missing from the open level, " +
      "animation, audio or shots with nothing in them, camera cut gaps, overlaps or cuts without a camera, sections that never play or are muted, " +
      "empty tracks, keys or section edges between frames, doubled keys. Read-only. Open the level the sequence belongs to first.",
    { sequence: z.string(), recurse: z.boolean().optional().describe("Also check shots and subsequences (default true).") },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await runPose("check_sequence(P['s'], P['r'])", { s: a.sequence, r: a.recurse ?? true }, LIBS);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      const n = (l: string) => r.issues.filter((i: any) => i.level === l).length;
      const rank: Record<string, number> = { error: 0, warning: 1, info: 2 };
      return text([`${r.sequences.length} sequence(s) checked against ${r.level}: ${n("error")} error(s), ${n("warning")} warning(s), ${n("info")} note(s).`,
        ...r.issues.sort((x: any, y: any) => rank[x.level] - rank[y.level]).map((i: any) => `  ${i.level.toUpperCase()} [${i.rule}] ${r.sequences.length > 1 ? `${i.where}: ` : ""}${i.message}`)].join("\n"));
    },
  );
}
