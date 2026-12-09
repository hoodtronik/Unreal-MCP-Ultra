import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { ensureUE } from "../ue-bridge.js";
import { runPose } from "./posing.js";

// CLAUDE-NOTE (2026-12-09): stage-production pack, part 1 (assets + static meshes). Like the previz tools these run
// through /api/run-python (Tools/python/ue_assetops.py), so one copy serves 5.6 and 5.8 with no DLL rebuild. The
// feature list was chosen by looking at what Epic's 5.9 MCP offers; the code is our own on public scripting API.
// Epic's source is under the Unreal EULA and this repo is public MIT: never paste from it.

const LIB = "ue_assetops.py";

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

export interface MeshRow {
  path: string; tris: number[]; lods: number; screen: number[]; nanite: boolean; nanite_tris: number; simple: number; convex: number;
  complexity: string; materials: number; empty_slots: number; uvs: number; size: number[];
}

/** Things worth a look on one mesh for real-time stage use. Exported for tests. */
export function meshFlags(m: MeshRow, heavyTris: number): string[] {
  const f: string[] = [];
  if (m.tris[0] >= heavyTris && !m.nanite && m.lods === 1) f.push("heavy, no Nanite or LODs");
  if (m.simple + m.convex === 0 && m.complexity !== "complex_as_simple") f.push("no collision");
  if (m.complexity === "complex_as_simple" && m.tris[0] >= heavyTris) f.push("collides per triangle on a heavy mesh");
  if (m.empty_slots) f.push(`${m.empty_slots} empty material slot(s)`);
  if (m.uvs === 0) f.push("no UVs");
  return f;
}

type Setup = { nanite?: boolean; lods?: number[][]; collision?: string; convex?: unknown; collisionComplexity?: string };

/** Compare what mesh_setup asked for with the mesh read back afterwards. Empty = applied. Exported for tests. */
export function meshMismatches(a: Setup, got: MeshRow): string[] {
  const bad: string[] = [];
  if (a.nanite !== undefined && got.nanite !== a.nanite) bad.push(`nanite is ${got.nanite}`);
  if (a.lods) {
    if (got.lods !== a.lods.length) bad.push(`${got.lods} LOD(s), wanted ${a.lods.length}`);
    for (let i = 1; i < got.tris.length; i++) if (a.lods[i]?.[0] < 1 && got.tris[i] >= got.tris[0]) bad.push(`LOD${i} was not reduced (${got.tris[i]} tris)`);
  }
  if (a.collision === "none" && !a.convex && got.simple + got.convex > 0) bad.push("collision was not removed");
  if (((a.collision && a.collision !== "none") || a.convex) && got.simple + got.convex === 0) bad.push("no collision was created");
  if (a.collisionComplexity && got.complexity !== a.collisionComplexity) bad.push(`collision complexity is ${got.complexity}`);
  return bad;
}

const short = (m: MeshRow) =>
  `${m.tris.join("/")} ${m.nanite ? "fallback " : ""}tris, ${m.lods} LOD(s), Nanite ${m.nanite ? `on (${m.nanite_tris} tris)` : "off"}, collision ${m.simple} simple + ${m.convex} convex (${m.complexity})`;

const pathsArg = z.array(z.string()).min(1).optional().describe("Asset paths, e.g. ['/Game/Props/SM_Chair']. Give this or 'folder'.");
const folderArg = z.string().optional().describe("Content folder, searched recursively, e.g. '/Game/Props'. Give this or 'paths'.");

export function registerAssetOpsTools(server: McpServer): void {
  server.tool(
    "asset_ops",
    "Housekeeping for any asset type. info: class, size on disk, what it uses, what uses it, missing dependencies. " +
      "move / duplicate: batches of {from, to}, checked as a whole before anything changes. fix_redirectors: resave the assets " +
      "that still point at moved assets, then delete each redirector only once nothing uses it. Read-only (not checked out) " +
      "files are reported, never forced. Levels are not moved or duplicated. Use delete_asset to delete.",
    {
      action: z.enum(["info", "move", "duplicate", "fix_redirectors"]),
      paths: z.array(z.string()).min(1).optional().describe("info: asset paths."),
      items: z.array(z.object({ from: z.string(), to: z.string().describe("Full new asset path, including the name") }).strict()).min(1).optional()
        .describe("move / duplicate."),
      folder: z.string().optional().describe("fix_redirectors: folder to clean, recursive."),
      dryRun: z.boolean().optional().describe("Report what would happen without changing anything."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const dry = a.dryRun ?? false;
      if (a.action === "info") {
        if (!a.paths) return text("Error: info needs 'paths'.", true);
        const r = await runPose("info(P['p'])", { p: a.paths }, LIB);
        if (!r.ok) return text(`Error: ${r.error}`, true);
        const list = (n: string, v: string[]) => `  ${n} (${v.length})${v.length ? `: ${v.slice(0, 40).join(", ")}${v.length > 40 ? ", ..." : ""}` : ""}`;
        return text(r.assets.map((x: any) => [`${x.path}  ${x.class}  ${(x.bytes / 1048576).toFixed(2)} MB${x.read_only ? "  read-only" : ""}`,
          list("uses", x.dependencies), list("used by", x.referencers), ...(x.missing.length ? [`${list("MISSING", x.missing)}  <-`] : [])].join("\n")).join("\n"));
      }
      if (a.action === "fix_redirectors") {
        if (!a.folder) return text("Error: fix_redirectors needs 'folder'.", true);
        const r = await runPose("fix_redirectors(P['f'], P['d'])", { f: a.folder, d: dry }, LIB);
        if (!r.ok) return text(`Error: ${r.error}`, true);
        if (!r.rows.length) return text(`No redirectors under ${a.folder}.`);
        if (!dry) {
          await new Promise((res) => setTimeout(res, 2000));
          const d = await runPose("drop_redirectors(P['r'])", { r: r.rows }, LIB);
          if (!d.ok) return text(`Error: ${d.error}`, true);
          r.rows = d.rows;
        }
        const lines = r.rows.map((x: any) => `  ${x.redirector}: ${dry ? "would resave" : "resaved"} ${x.resaved.length}` +
          `${dry ? "" : x.deleted ? ", deleted" : "  <- KEPT"}${x.blocked.length ? `; blocked by ${x.blocked.join(", ")}` : ""}` +
          `${!dry && x.still_referenced_by?.length ? `; still used by ${x.still_referenced_by.join(", ")}` : ""}`);
        const kept = r.rows.filter((x: any) => !x.deleted).length;
        return text([dry ? `Dry run: ${r.rows.length} redirector(s).` : `${r.rows.length - kept} of ${r.rows.length} redirector(s) removed.`, ...lines].join("\n"), !dry && kept > 0);
      }
      if (!a.items) return text(`Error: ${a.action} needs 'items'.`, true);
      const r = await runPose(`${a.action}(P['i'], P['d'])`, { i: a.items, d: dry }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      if (dry) return text([`Dry run: would ${a.action} ${r.rows.length} asset(s).`, ...r.rows.map((x: any) =>
        `  ${x.from} -> ${x.to} (${x.class}${x.referencers.length ? `, used by ${x.referencers.length}` : ""}${x.blocked.length ? `; BLOCKED until checked out: ${x.blocked.join(", ")}` : ""})`)].join("\n"));
      const bad = r.rows.filter((x: any) => !x.done || !x.saved).length;
      const red = r.rows.filter((x: any) => x.redirector).length;
      return text([`${a.action}: ${r.rows.length - bad} of ${r.rows.length} done and saved.`,
        ...r.rows.map((x: any) => `  ${x.from} -> ${x.to}${x.done ? (x.saved ? "" : "  <- NOT SAVED") : "  <- FAILED"}${x.redirector ? "  (left a redirector)" : ""}`),
        ...(red ? ["Next: asset_ops(action='fix_redirectors', folder=...) once every file that uses them is checked out."] : [])].join("\n"), bad > 0);
    },
  );

  server.tool(
    "validate_assets",
    "Run the project's data validation rules on assets or a folder, and list dependencies that no longer exist. Loads the " +
      "assets but changes nothing. Levels are checked only if already open. Good before a Perforce submit or sending content to a site.",
    { paths: pathsArg, folder: folderArg, limit: z.number().int().min(1).max(5000).optional().describe("Most assets to check (default 500).") },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await runPose("validate(P['p'], P['f'], P['l'])", { p: a.paths ?? null, f: a.folder ?? null, l: a.limit ?? 500 }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      const count = (k: string) => r.rows.filter((x: any) => x[k].length).length;
      const lines = [`Checked ${r.checked} of ${r.total} asset(s): ${r.invalid} invalid, ${count("warnings")} with warnings, ${count("missing")} with missing dependencies.`];
      for (const x of r.rows) lines.push(`  ${x.asset}`, ...x.errors.map((e: string) => `    ERROR ${e}`), ...x.warnings.map((e: string) => `    warning ${e}`),
        ...(x.missing.length ? [`    MISSING ${x.missing.join(", ")}`] : []));
      if (r.unable) lines.push(`No validation rule applied to ${r.unable} asset(s).`);
      if (r.levels_skipped.length) lines.push(`Levels not open, so not checked: ${r.levels_skipped.join(", ")}`);
      if (r.total > (a.limit ?? 500)) lines.push(`Only the first ${a.limit ?? 500} were checked; raise 'limit' for the rest.`);
      return text(lines.join("\n"));
    },
  );

  server.tool(
    "get_mesh_report",
    "Audit static meshes in a folder for real-time use: triangles per LOD, Nanite, collision, material slots, UV channels, " +
      "size in cm, heaviest first, with problems flagged. Read-only. Fix what it finds with mesh_setup.",
    {
      paths: pathsArg, folder: folderArg,
      heavyTris: z.number().int().optional().describe("Triangles from which a mesh counts as heavy (default 50000)."),
      flaggedOnly: z.boolean().optional().describe("List only meshes with a problem."),
      limit: z.number().int().min(1).max(2000).optional().describe("Most meshes to load (default 200)."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await runPose("mesh_report(P['p'], P['f'], P['l'])", { p: a.paths ?? null, f: a.folder ?? null, l: a.limit ?? 200 }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      const rows = (r.meshes as MeshRow[]).map((m) => ({ m, f: meshFlags(m, a.heavyTris ?? 50000) })).sort((x, y) => y.m.tris[0] - x.m.tris[0]);
      const flagged = rows.filter((x) => x.f.length);
      return text([`${rows.length} of ${r.total} static mesh(es), ${flagged.length} flagged.`,
        ...(a.flaggedOnly ? flagged : rows).map(({ m, f }) => `  ${m.path}: ${short(m)}, ${m.materials} material(s), ${m.uvs} UV, ${m.size.join(" x ")} cm${f.length ? `  <- ${f.join("; ")}` : ""}`)].join("\n"));
    },
  );

  server.tool(
    "mesh_setup",
    "Set up static meshes in bulk: Nanite, generated LODs, simple or convex collision, collision complexity. Every mesh is read " +
      "back and compared with the request. Not saved unless save=true; read-only files are never saved. Changes the mesh ASSET, so " +
      "every level using it is affected: use dryRun on a folder first.",
    {
      paths: pathsArg, folder: folderArg,
      nanite: z.boolean().optional(),
      lods: z.array(z.tuple([z.number().min(0.001).max(1), z.number().min(0).max(1)])).min(1).max(8).optional()
        .describe("One [fraction of triangles, screen size] per LOD including LOD0, e.g. [[1,1],[0.5,0.4],[0.2,0.15]]. Replaces existing LODs."),
      collision: z.enum(["none", "box", "sphere", "capsule", "ndop10_x", "ndop10_y", "ndop10_z", "ndop18", "ndop26"]).optional()
        .describe("Replace simple collision with this shape."),
      convex: z.object({ hulls: z.number().int().min(1).max(64), verts: z.number().int().min(6).max(32) }).strict().optional()
        .describe("Replace simple collision with convex hulls that follow the shape."),
      collisionComplexity: z.enum(["default", "simple_and_complex", "simple_as_complex", "complex_as_simple"]).optional(),
      save: z.boolean().optional().describe("Save changed meshes (default false)."),
      dryRun: z.boolean().optional(),
      limit: z.number().int().min(1).max(2000).optional().describe("Refuse if more meshes match (default 200)."),
    },
    async (a) => {
      if (a.nanite === undefined && !a.lods && !a.collision && !a.convex && !a.collisionComplexity) return text("Error: nothing to change.", true);
      if (a.collision && a.convex) return text("Error: give 'collision' or 'convex', not both.", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await runPose("mesh_setup(**P)", { paths: a.paths ?? null, folder: a.folder ?? null, nanite: a.nanite ?? null, lods: a.lods ?? null,
        collision: a.collision ?? null, convex: a.convex ?? null, complexity: a.collisionComplexity ?? null, save: a.save ?? false, dry: a.dryRun ?? false, limit: a.limit ?? 200 }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      if (r.dry) return text([`Dry run: ${r.rows.length} mesh(es) would change.`, ...r.rows.map((x: any) => `  ${x.path}: now ${short(x.before)}${x.read_only ? "  (read-only)" : ""}`)].join("\n"));
      let bad = 0;
      const lines = r.rows.map((x: any) => {
        const m = meshMismatches(a, x.after);
        if (a.save && !x.saved) m.push(x.read_only ? "not saved: read-only, check out first" : "not saved");
        if (m.length) bad++;
        return `  ${x.path}: ${short(x.before)}\n    -> ${short(x.after)}${m.length ? `  <- ${m.join("; ")}` : ""}`;
      });
      return text([`${r.rows.length - bad} of ${r.rows.length} mesh(es) set as asked.${a.save ? "" : " Not saved yet: check them, then save_all."}`, ...lines].join("\n"), bad > 0);
    },
  );
}
