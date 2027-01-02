import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { execFileSync } from "node:child_process";
import * as fs from "node:fs";
import * as os from "node:os";
import * as path from "node:path";
import { z } from "zod";
import { findUProject } from "../ue-bridge.js";
import { callEpic, unreachable } from "./epic-bridge.js";

// CLAUDE-NOTE (2027-01-02, UE 5.9 live with a 6 GB pack): Epic's FabToolset does the searching and downloading, but an
// install took five calls and some guessing: its results are JSON inside JSON, an install needs fields copied unchanged out
// of a search result, and it only ever answers "handed to the editor". The editor log is the one place that says when a
// pack has arrived ("Fab workflow completed for asset <id>") and which files it brought, so install waits for that line.
// Nothing here can buy anything: Epic's tool installs what the account owns or what is free.

const TOOLSET = "FabToolset.FabToolset";
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

interface InstallOption { assetFormat: string; engineVersion?: string; distributionMethod?: string }
export interface FabListing {
  listingId: string; title: string; seller?: string; fabUrl?: string; owned?: boolean; free?: boolean; rating?: number; ratingCount?: number;
  category?: string; description?: string; licenses?: Array<string | { name: string }>; assetFormats?: string[]; engineVersions?: string[];
  installable?: boolean; notInstallableReason?: string; installOptions?: InstallOption[]; limitedTimeFree?: boolean; distributionMethod?: string;
}

class FabError extends Error {}

async function fab(tool: string, args: Record<string, unknown>): Promise<any> {
  const r = await callEpic(TOOLSET, tool, args);
  if (r.isError) throw new FabError(r.text);
  const outer = JSON.parse(r.text);
  return typeof outer.returnValue === "string" ? JSON.parse(outer.returnValue) : outer.returnValue ?? outer;
}

const optionText = (o: InstallOption) => [o.assetFormat, o.distributionMethod, o.engineVersion].filter(Boolean).join(" ");

/** One listing in two lines. Exported for tests. */
export function describeListing(l: FabListing): string {
  const price = l.owned ? "owned" : l.free ? "free" : "not owned, costs money";
  const how = l.installOptions?.length ? `installs as ${l.installOptions.map(optionText).join(" | ")}`
    : `does not install from here${l.notInstallableReason ? `: ${l.notInstallableReason}` : ""}`;
  const stars = l.rating ? `, rated ${l.rating.toFixed(1)} by ${l.ratingCount ?? "?"}` : "";
  return `- ${l.title}${l.seller ? ` by ${l.seller}` : ""} (${price}${stars}): ${how}\n  ${l.listingId}  ${l.fabUrl ?? ""}`;
}

/** What the editor log says about one install. Exported for tests. */
export function readInstallLog(log: string, listingId: string): { seen: boolean; end: "completed" | "cancelled" | null; files: string[]; errors: string[] } {
  const lines = log.split(/\r?\n/).filter((l) => l.includes("LogFab:"));
  const seen = lines.some((l) => l.includes(listingId));
  let end: "completed" | "cancelled" | null = null, last = lines.length;
  for (const [i, l] of lines.entries()) {
    const m = l.match(/Fab workflow (completed|cancelled) for asset (\S+)/);
    if (m && m[2] === listingId) { end = m[1] as "completed" | "cancelled"; last = i; }
  }
  const files: string[] = [], errors: string[] = [];
  for (const l of lines.slice(0, last)) {
    // Another pack's end: what came before it was that pack's.
    if (/Fab workflow (completed|cancelled) for asset/.test(l)) files.length = 0;
    const f = l.match(/LogFab: (?:Display: )?Found (.+)$/);
    if (f) files.push(f[1].trim());
    const e = l.match(/LogFab: Error: (.+)$/);
    if (e) errors.push(e[1].trim());
  }
  return { seen, end, files, errors };
}

/** Group files by their folder directly under Content or Plugins. Exported for tests. */
export function topFolders(files: string[]): Map<string, string[]> {
  const out = new Map<string, string[]>();
  for (const f of files) {
    const m = f.replace(/\\/g, "/").match(/^(.*\/(?:Content|Plugins)\/[^/]+)/);
    const k = m ? m[1] : path.posix.dirname(f.replace(/\\/g, "/"));
    if (!out.has(k)) out.set(k, []);
    out.get(k)!.push(f);
  }
  return out;
}

function sizeMB(files: string[]): number {
  let b = 0;
  for (const f of files) try { b += fs.statSync(f).size; } catch { /* removed again */ }
  return b / 1048576;
}

function folderMB(dir: string): number {
  try { return sizeMB(fs.readdirSync(dir, { recursive: true, withFileTypes: true }).filter((e) => e.isFile()).map((e) => path.join(e.parentPath, e.name))); } catch { return 0; }
}

/** True when the folder lies in a Git repository that would pick it up. */
function wouldBeCommitted(folder: string): boolean {
  const git = (...a: string[]) => execFileSync("git", ["-C", path.dirname(folder), ...a], { stdio: ["ignore", "pipe", "ignore"], windowsHide: true });
  try { git("rev-parse", "--is-inside-work-tree"); } catch { return false; }
  try { git("check-ignore", "-q", folder); return false; } catch { return true; }
}

const downloads = path.join(process.env.LOCALAPPDATA ?? os.tmpdir(), "Temp", "FabLibrary");

function logFile(): string | null {
  const p = findUProject();
  return p && path.join(path.dirname(p), "Saved", "Logs", `${path.basename(p, ".uproject")}.log`);
}

function readFrom(file: string, offset: number): string {
  try {
    const fd = fs.openSync(file, "r");
    try {
      const size = fs.fstatSync(fd).size, from = offset <= size ? offset : 0, b = Buffer.alloc(size - from);
      fs.readSync(fd, b, 0, b.length, from);
      return b.toString("utf-8");
    } finally { fs.closeSync(fd); }
  } catch { return ""; }
}

/** Follow the log until the pack is in, or the time is up. */
async function follow(listingId: string, title: string, offset: number, waitSeconds: number, before = 0) {
  const log = logFile()!;
  const until = Date.now() + waitSeconds * 1000;
  let s = readInstallLog(readFrom(log, offset), listingId);
  if (!offset && !s.seen) return text(`The editor has not installed "${title}" since it was started. Look in the Content folder for an earlier install.`);
  while (!s.end && Date.now() < until) { await sleep(1000); s = readInstallLog(readFrom(log, offset), listingId); }
  const lines: string[] = [];
  if (!s.end) {
    lines.push(`"${title}" is still on its way${before ? `, ${Math.max(0, folderMB(downloads) - before).toFixed(0)} MB downloaded since it began` : ""}.`);
  } else if (s.end === "cancelled") {
    lines.push(`Error: the install of "${title}" was cancelled or failed.`);
  } else {
    lines.push(`"${title}" is installed: ${s.files.length} file(s).`);
    for (const [folder, files] of topFolders(s.files)) {
      lines.push(`  ${folder}: ${files.length} file(s), ${sizeMB(files).toFixed(0)} MB${wouldBeCommitted(folder) ? "  <- not in .gitignore; marketplace files usually must not go into a repository" : ""}`);
    }
  }
  for (const e of s.errors.slice(-5)) lines.push(`  <- the editor logged: ${e}`);
  if (!s.end) lines.push(`Next: fab_library(action="status", listingId="${listingId}", waitSeconds=120).`);
  return text(lines.join("\n"), s.end === "cancelled");
}

export function registerFabLibraryTools(server: McpServer): void {
  server.tool(
    "fab_library",
    "The user's Fab library and the Fab store from inside the editor (UE 5.9 with Epic's MCP server on): search what they own or the store, read a " +
      "listing, and install something they own or something free, waiting until the files are really in the project and reporting folders and size. " +
      "It cannot buy. Install only what the user asked for. Complete projects do not install this way; code plugins need an editor restart.",
    {
      action: z.enum(["search", "details", "install", "status", "sign_in"]),
      query: z.string().optional().describe("search: a few words; leave out to list the newest in the library."),
      where: z.enum(["library", "store"]).optional().describe("search: what the user owns (default) or the whole store."),
      freeOnly: z.boolean().optional().describe("search the store: free listings only."),
      count: z.number().int().min(1).max(24).optional().describe("search: default 8."),
      cursor: z.string().optional().describe("search: the cursor a previous search ended with, for the next page."),
      listingId: z.string().regex(/^[\w-]+$/).optional().describe("details / install / status."),
      title: z.string().optional().describe("install: the listing's title, used to look it up again."),
      format: z.string().optional().describe("install: one of the listed formats (default: the first, which is Unreal content when there is any)."),
      fileId: z.string().optional().describe("install: for a listing with several files, the one the user chose."),
      waitSeconds: z.number().min(0).max(280).optional().describe("install / status: how long to wait for it to finish (default 240 / 0)."),
    },
    async (a) => {
      try {
        if (a.action === "sign_in") {
          const r = await callEpic(TOOLSET, "FabSignIn", {});
          return text(`${r.text}\nThe user finishes the sign-in in their browser; then search again without restarting the editor.`, r.isError);
        }
        if (a.action === "search") {
          const store = a.where === "store";
          const r = await fab(store ? "SearchFabListings" : "SearchFabMyLibrary", {
            count: a.count ?? 8, ...(a.query ? { keywords: a.query } : store ? {} : { sortBy: "newest" }), ...(a.cursor ? { cursor: a.cursor } : {}), ...(store && a.freeOnly ? { bFreeOnly: true } : {}),
          });
          const list: FabListing[] = r.results ?? [];
          if (!list.length) return text(`Nothing found ${store ? "in the store" : "in the library"}${a.query ? ` for "${a.query}"` : ""}.`);
          return text(list.map(describeListing).join("\n") + (r.nextCursor ? `\nMore: cursor="${r.nextCursor}"` : ""));
        }
        if (!a.listingId) return text(`Error: ${a.action} needs 'listingId'.`, true);
        if (a.action === "details") {
          const l: FabListing = await fab("GetFabListingDetails", { listingId: a.listingId });
          const plain = (l.description ?? "").replace(/<[^>]+>/g, " ").replace(/\s+/g, " ").trim();
          return text([describeListing({ ...l, installOptions: l.installOptions ?? (l.distributionMethod === "complete_project" ? [] : (l.assetFormats ?? []).map((assetFormat) => ({ assetFormat }))) }),
            `  ${[l.category, l.distributionMethod, `licences: ${(l.licenses ?? []).map((x) => (typeof x === "string" ? x : x.name)).join(", ")}`, `engines: ${(l.engineVersions ?? []).join(" ")}`].filter(Boolean).join(" · ")}`,
            `  ${plain.slice(0, 1500)}`].join("\n"));
        }
        const log = logFile();
        if (!log) return text("Error: no .uproject found. Set UE_PROJECT_DIR to the project folder.", true);
        if (a.action === "status") return follow(a.listingId, a.title ?? a.listingId, 0, a.waitSeconds ?? 0);

        // install: take the option out of a fresh search result, as Epic's tool asks, instead of trusting a copied one
        const title = a.title ?? ((await fab("GetFabListingDetails", { listingId: a.listingId })) as FabListing).title;
        const mine: FabListing[] = (await fab("SearchFabMyLibrary", { keywords: title, count: 24 })).results ?? [];
        let l = mine.find((x) => x.listingId === a.listingId);
        if (!l) {
          const store: FabListing[] = (await fab("SearchFabListings", { keywords: title, count: 24 })).results ?? [];
          l = store.find((x) => x.listingId === a.listingId);
          if (!l) return text(`Error: "${title}" (${a.listingId}) is neither in the user's library nor in the store under that title.`, true);
          if (!l.free) return text(`Error: "${l.title}" is not owned and not free. The user can get it at ${l.fabUrl}.`, true);
        }
        const options = l.installOptions ?? [];
        const option = a.format ? options.find((o) => o.assetFormat === a.format) : options[0];
        if (!option) return text(`Error: ${describeListing(l).slice(2)}`, true);
        const offset = fs.existsSync(log) ? fs.statSync(log).size : 0;
        const before = folderMB(downloads);
        const r = await fab("InstallFabListing", { listingId: l.listingId, title: l.title, ...option, ...(a.fileId ? { fileId: a.fileId } : {}) });
        if (r.status === "choose-file") {
          return text(`"${l.title}" has several files. Ask the user which one, then install again with its fileId:\n` +
            (r.files ?? []).map((f: { fileId: string; fileName: string }) => `- ${f.fileName}  ${f.fileId}`).join("\n"));
        }
        const done = await follow(l.listingId, l.title, offset, a.waitSeconds ?? 240, before);
        if (option.distributionMethod === "code_plugin") done.content.push({ type: "text", text: "This is a code plugin: it does nothing until the editor has been restarted." });
        return done;
      } catch (e) {
        return text(e instanceof FabError ? `Error: ${e.message}${/sign/i.test(e.message) ? '\nNext: fab_library(action="sign_in").' : ""}` : unreachable(e), true);
      }
    },
  );
}
