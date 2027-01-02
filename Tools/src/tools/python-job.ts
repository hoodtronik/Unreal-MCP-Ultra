import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import * as fs from "node:fs";
import * as path from "node:path";
import { z } from "zod";
import { ensureUE, UE_PROJECT_DIR } from "../ue-bridge.js";
import { runPose } from "./posing.js";

// CLAUDE-NOTE (2027-01-02): see Tools/python/ue_jobs.py for why jobs exist and how they run. This side only starts them and
// then reads their files from disk: the editor cannot answer while a plain script runs, the disk can.

const LIB = "ue_jobs.py";
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
let knownFolder: string | null = null;

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

export type JobState = "queued" | "running" | "done" | "failed" | "cancelled";
export interface JobFile {
  id: string; name: string; state: JobState; progress: string; error: string | null; steps: number; stepped: boolean;
  started: number | null; ended: number | null; updated: number; pid: number;
}

const isOver = (j: JobFile) => j.state === "done" || j.state === "failed" || j.state === "cancelled";

function isAlive(pid: number): boolean {
  try { process.kill(pid, 0); return true; } catch (e) { return (e as NodeJS.ErrnoException).code === "EPERM"; }
}

/** One job in words. Exported for tests. */
export function describeJob(j: JobFile, log: string, opts: { now: number; alive: boolean; tail: number }): string {
  const secs = j.started ? Math.round((j.ended ?? opts.now) - j.started) : 0;
  const lost = !isOver(j) && !opts.alive;
  const how = lost ? `LOST after ${secs} s: the editor (process ${j.pid}) closed or crashed while it ran`
    : j.state === "queued" ? "waiting for the editor's next frames"
    : j.state === "running" ? `running for ${secs} s${j.stepped ? `, ${j.steps} step(s)` : "; the editor is frozen until it ends (plain script, no steps())"}`
    : `${j.state} after ${secs} s${j.stepped ? `, ${j.steps} step(s)` : ""}`;
  const lines = [`Job ${j.id}${j.name ? ` "${j.name}"` : ""}: ${how}.`];
  if (j.progress) lines.push(`Progress: ${j.progress}`);
  const out = log.replace(/\s+$/, "").split(/\r?\n/);
  if (out.length > 1 || out[0]) {
    if (out.length > opts.tail) lines.push(`Output, last ${opts.tail} of ${out.length} lines:`);
    else lines.push("Output:");
    lines.push(...out.slice(-opts.tail));
  }
  return lines.join("\n");
}

async function jobFolder(): Promise<string> {
  if (knownFolder) return knownFolder;
  const guess = path.join(UE_PROJECT_DIR, "Saved", "BlueprintMCP", "Jobs");
  if (fs.existsSync(guess)) return (knownFolder = guess);
  const err = await ensureUE();
  if (err) throw new Error(err);
  const r = await runPose("folder()", {}, LIB);
  if (!r.ok) throw new Error(r.error);
  return (knownFolder = r.folder as string);
}

function readJob(folder: string, id: string): { job: JobFile; log: string } | null {
  try {
    const job = JSON.parse(fs.readFileSync(path.join(folder, `${id}.json`), "utf-8")) as JobFile;
    let log = "";
    try { log = fs.readFileSync(path.join(folder, `${id}.log`), "utf-8"); } catch { /* nothing printed yet */ }
    return { job, log };
  } catch { return null; }
}

async function report(folder: string, id: string, waitSeconds: number, tail: number) {
  const until = Date.now() + waitSeconds * 1000;
  let r = readJob(folder, id);
  while (Date.now() < until && (!r || (!isOver(r.job) && isAlive(r.job.pid)))) { await sleep(300); r = readJob(folder, id); }
  if (!r) return text(`Error: no job ${id} in ${folder}. Use action "list".`, true);
  const alive = isAlive(r.job.pid);
  const t = describeJob(r.job, r.log, { now: Date.now() / 1000, alive, tail });
  return text(isOver(r.job) || !alive ? t : `${t}\nNext: python_job(action="status", id="${id}", waitSeconds=60).`, r.job.state === "failed" || (!isOver(r.job) && !alive));
}

/** Start a script as a job and report on it. Other tools with long work of their own use this too (metahuman). */
export async function startJob(name: string, code: string, opts: { frameMs: number; waitSeconds: number; tail: number; awake?: boolean }) {
  const id = `job-${new Date().toISOString().replace(/\D/g, "").slice(0, 14)}-${Math.random().toString(36).slice(2, 5)}`;
  const r = await runPose("start(P['id'], P['name'], P['code'], P['ms'], P['awake'])", { id, name, code, ms: opts.frameMs, awake: opts.awake ?? false }, LIB);
  if (!r.ok) return text(`Error: ${r.error}`, true);
  knownFolder = r.folder as string;
  return report(knownFolder, id, opts.waitSeconds, opts.tail);
}

export function registerPythonJobTools(server: McpServer): void {
  server.tool(
    "python_job",
    "Run LONG editor Python (imports, batch edits, bakes, autoplay) without losing it to run_python's 5-minute limit: start returns a job id, " +
      "status reads its progress and output from disk even while the editor is too busy to answer. Define a generator `def steps():` and `yield` " +
      "a progress text after each item: then the editor stays responsive between steps and the job can be cancelled. Without steps() the script runs " +
      "in one go and freezes the editor until it ends. With frameMs 0 and awake, one step per frame, it can also drive a play session (input, waiting, measuring).",
    {
      action: z.enum(["start", "status", "cancel", "list"]),
      code: z.string().optional().describe("start: the script. Runs as its own __main__; nothing of it stays in memory afterwards."),
      name: z.string().optional().describe("start: a short label for the list."),
      id: z.string().regex(/^[\w-]+$/).optional().describe("status / cancel: the job id."),
      waitSeconds: z.number().min(0).max(280).optional().describe("Wait up to this long for the job to end before answering (default 5 for start, 0 for status)."),
      frameMs: z.number().min(0).max(1000).optional().describe("start, with steps(): how long it may work per editor frame (default 30; longer while the editor runs slowed down in the background). 0 = exactly one step per frame."),
      awake: z.boolean().optional().describe("start: keep the editor at full speed while the job runs, even when its window is in the background, where Unreal otherwise drops to about 3 frames a second."),
      tail: z.number().int().min(1).max(500).optional().describe("Lines of output to show (default 40)."),
    },
    async (a) => {
      const tail = a.tail ?? 40;
      if (a.action === "start") {
        if (!a.code) return text("Error: start needs 'code'.", true);
        const err = await ensureUE();
        if (err) return text(err, true);
        return startJob(a.name ?? "", a.code, { frameMs: a.frameMs ?? 30, waitSeconds: a.waitSeconds ?? 5, tail, awake: a.awake });
      }
      let folder: string;
      try { folder = await jobFolder(); } catch (e) { return text(`Error: ${(e as Error).message}`, true); }
      if (a.action === "list") {
        const jobs = fs.readdirSync(folder).filter((f) => f.endsWith(".json")).sort().reverse().slice(0, 20)
          .map((f) => readJob(folder, f.slice(0, -5))).filter((r) => r !== null);
        return text(jobs.length ? jobs.map((r) => describeJob(r.job, "", { now: Date.now() / 1000, alive: isAlive(r.job.pid), tail })).join("\n") : "No jobs yet.");
      }
      if (!a.id) return text(`Error: ${a.action} needs 'id'.`, true);
      if (a.action === "cancel") {
        const r = await runPose("cancel(P['id'])", { id: a.id }, LIB);
        if (!r.ok) return text(`Error: ${r.error}`, true);
        return report(folder, a.id, a.waitSeconds ?? 5, tail);
      }
      return report(folder, a.id, a.waitSeconds ?? 0, tail);
    },
  );
}
