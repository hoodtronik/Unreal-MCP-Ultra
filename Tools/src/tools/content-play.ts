import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { ensureUE, uePost } from "../ue-bridge.js";
import { runPose } from "./posing.js";

// CLAUDE-NOTE (2026-12-10): pack 5, the Python-backed half. Bringing files in and editing Data Table rows
// (../../python/ue_content.py); questions about the navigation mesh, input and abilities of a running game
// (../../python/ue_play.py). No C++ route, so the same on 5.6 and 5.8; they need a full editor, not the commandlet.

const CONTENT_LIB = "ue_content.py";
const PLAY_LIB = "ue_play.py";

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

const refused = (list: string[], what = "NOT written. Nothing was changed.") => [what, ...list.map((p) => `  <- ${p}`)].join("\n");
const vec = z.array(z.number()).length(3);
const xyz = (v: number[] | null | undefined) => (v ? `(${v.map((n) => Math.round(n * 10) / 10).join(", ")})` : "none");

export function formatImport(r: any): { text: string; isError: boolean } {
  if (r.problems?.length) return { text: refused(r.problems, "NOT imported. Nothing was changed."), isError: true };
  if (r.plan) return { text: ["Dry run, nothing imported. Would import:", ...r.plan.map((p: any) => `  ${p.file} (${p.bytes} bytes) -> ${p.dest}`)].join("\n"), isError: false };
  const lines: string[] = [];
  let bad = false;
  for (const row of r.imported ?? []) {
    if (!row.assets.length) {
      bad = true;
      lines.push(`<- ${row.file}: Unreal made no asset from it (unsupported or broken file; see get_output_log)`);
      continue;
    }
    for (const a of row.assets) lines.push(`${a.path} (${a.class})${a.detail ? `: ${a.detail}` : ""}`);
    if (!row.onDisk) {
      bad = true;
      lines.push(`<- ${row.file}: imported but NOT saved to disk`);
    }
  }
  return { text: [bad ? "Imported with problems:" : "Imported and saved; measured on the new assets:", ...lines].join("\n"), isError: bad };
}

const cell = (v: unknown) => (typeof v === "string" ? v : JSON.stringify(v));

export function formatTable(r: any): string {
  const lines = [`${r.path}  row struct ${r.rowStruct ?? "?"}`, `columns: ${r.columns.join(", ")}`, `${r.rows.length} row(s)`];
  for (const row of r.rows) lines.push(`  ${row.Name}: ${r.columns.filter((c: string) => c in row).map((c: string) => `${c}=${cell(row[c])}`).join(", ")}`);
  return lines.join("\n");
}

export function formatNav(r: any): { text: string; isError: boolean } {
  const i = r.info;
  const lines = [
    `Navigation in the ${r.world}: ${i.navMeshes.length ? `nav mesh ${i.navMeshes.join(", ")}` : "<- NO nav mesh"}${i.building ? " (still building)" : ""}`,
    ...(i.bounds.length ? i.bounds.map((b: any) => `  bounds ${b.name}: center ${xyz(b.center)}, size ${xyz(b.size)} cm`) : ["  <- no Nav Mesh Bounds Volume in the level: nothing is walkable for AI"]),
  ];
  let isError = false;
  if (r.noNavMesh) {
    lines.push("<- No nav mesh to ask. Add a NavMeshBoundsVolume around the walkable area (spawn_actor), then ask again.");
    isError = true;
  } else if (r.path) {
    const p = r.path;
    if (!p.found) {
      lines.push("<- NO path between the two points (one of them is off the nav mesh, or they are not connected)");
      isError = true;
    } else {
      lines.push(`${p.partial ? "<- PARTIAL path (the goal cannot be reached; this ends at the nearest point)" : "Path found"}: ${p.length} cm in ${p.points.length} points (straight line ${p.straight} cm)`);
      lines.push(`  ${p.points.map(xyz).join(" -> ")}`);
      isError = p.partial;
    }
  } else if (r.project) {
    lines.push(r.project.onNavMesh
      ? `${xyz(r.project.point)} is on the nav mesh at ${xyz(r.project.onNavMesh)}`
      : `<- ${xyz(r.project.point)} is NOT on the nav mesh (searched ${xyz(r.project.extent)} cm around it)`);
    isError = !r.project.onNavMesh;
  } else if (r.random) {
    lines.push(r.random.point
      ? `Reachable point within ${r.random.radius} cm of ${xyz(r.random.origin)}: ${xyz(r.random.point)}`
      : `<- nothing reachable within ${r.random.radius} cm of ${xyz(r.random.origin)}`);
    isError = !r.random.point;
  } else if (r.action === "rebuild") {
    lines.push("Rebuild requested. It runs over the next frames: ask again with action=info until it no longer says 'still building'.");
  }
  return { text: lines.join("\n"), isError };
}

export function formatAbilities(r: any): string {
  if (r.actors) {
    return r.actors.length
      ? [`Actors with an Ability System Component in the ${r.world}:`, ...r.actors.map((a: any) => `  ${a.name} (${a.class})`)].join("\n")
      : `No actor in the ${r.world} has an Ability System Component.`;
  }
  const lines = [`${r.actor} (${r.class}) in the ${r.world}`];
  lines.push(`abilities (${r.abilities.length}): ${r.abilities.join(", ") || "none granted"}`);
  lines.push(`attributes (${r.attributes.length}):`);
  for (const a of r.attributes) lines.push(`  ${a.name} = ${a.value}${a.base !== a.value ? ` (base ${a.base})` : ""}`);
  lines.push(`active effects (${r.effects.length}):`);
  for (const e of r.effects) lines.push(`  ${e.effect}${e.stacks > 1 ? ` x${e.stacks}` : ""}: ${e.duration > 0 ? `${e.remaining} s left of ${e.duration} s` : "no time limit"}`);
  lines.push(`tags: ${r.tags?.join(", ") || "none"}`);
  if (r.world === "editor level" && !r.attributes.length) lines.push("Note: this is the editor level. Attributes and abilities exist only while the game runs (start_pie).");
  return lines.join("\n");
}

const limit = (v: unknown) => (typeof v === "number" ? `${Math.round(v * 100) / 100}\u00b0` : String(v));

export function formatPhysicsAsset(d: any): string {
  const lines = [`${d.path}${d.mesh ? `  (fitted to ${d.mesh})` : ""}`, `${d.bodies.length} bodies:`];
  for (const b of d.bodies) {
    const n = (v: number) => Math.round(v * 100) / 100;
    const shapes = b.shapes.map((s: any) => s.type === "sphere" ? `sphere r=${n(s.radius)}` : s.type === "box" ? `box ${s.size.map(n).join("x")}` : `capsule r=${n(s.radius)} length=${n(s.length)}`);
    if (b.otherShapes) shapes.push(`${b.otherShapes} other (convex or similar)`);
    lines.push(`  ${b.bone}: ${b.physics}${b.massScale !== 1 ? `, mass x${b.massScale}` : ""}; ${shapes.join(", ") || "<- no shape"}`);
  }
  lines.push(`${d.constraints.length} constraints (child -> parent: swing1, swing2, twist):`);
  for (const c of d.constraints) lines.push(`  ${c.child} -> ${c.parent}: ${limit(c.swing1)}, ${limit(c.swing2)}, ${limit(c.twist)}`);
  return lines.join("\n");
}

export function formatSettings(d: any): string {
  if (d.sections) {
    return d.sections.length
      ? [`${d.sections.length} settings section(s):`, ...d.sections.map((s: any) => `  ${s.class}  "${s.title}"  (${s.savedIn})`)].join("\n")
      : "No settings section matches. Try a shorter filter.";
  }
  const names = Object.keys(d.values ?? {});
  return [`${d.class}  (saved in ${d.savedIn})`, ...names.map((n) => `  ${n} = ${d.values[n]}`), ...(names.length ? [] : ["  (no setting matches)"])].join("\n");
}

const cppProblems = (list: any[]) => list.map((p) => `  <- ${p.message}`);

export function registerContentPlayTools(server: McpServer): void {
  server.tool(
    "project_settings",
    "Read or change project and editor settings (what Project Settings and Editor Preferences show), by section. list finds sections by name, " +
      "read shows a section's values, write changes them and saves the config file. A write is checked first and changes nothing if a value cannot " +
      "be read; afterwards the value is read back from the config file. Some settings only take effect after an editor restart.",
    {
      action: z.enum(["list", "read", "write"]),
      section: z.string().optional().describe("read/write: section class name from list, e.g. RendererSettings, GameMapsSettings, PhysicsSettings"),
      filter: z.string().optional().describe("list: part of a section name or title. read: part of a setting name"),
      values: z.record(z.string(), z.union([z.string(), z.number(), z.boolean()])).optional().describe("write: setting name -> value, in the form read shows"),
      dryRun: z.boolean().optional().describe("write: check the values, change nothing"),
    },
    async (a) => {
      if (a.action !== "list" && !a.section) return text("Error: section is required", true);
      if (a.action === "write" && !Object.keys(a.values ?? {}).length) return text("Error: write needs values", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const d = await uePost("/api/project-settings", { action: a.action, class: a.section, filter: a.filter, values: a.values, dryRun: a.dryRun });
      if (d.error) return text(`Error: ${d.error}`, true);
      if (a.action !== "write") return text(formatSettings(d));
      if (d.problems?.length) return text(["NOT all written:", ...cppProblems(d.problems), "Values now:", formatSettings(d)].join("\n"), true);
      return text([d.dryRun ? "Dry run: the values are readable. Nothing was changed. Values now:" : "Written; read back from the config file:", formatSettings(d)].join("\n"));
    },
  );

  server.tool(
    "edit_enum",
    "Read or change the entries of a user-defined enum (made with create_enum). `entries` is the whole list in the order wanted: new names are added, " +
      "the order is applied. `rename` renames entries and keeps what Blueprints stored. Leaving an entry out removes it only with allowRemove, " +
      "because Blueprints that use it break. All or nothing; the result is read back.",
    {
      path: z.string().describe("Enum asset path, e.g. /Game/Data/E_Team"),
      entries: z.array(z.string()).optional().describe("All entries (display names) in order, after renames. Omit entries and rename to just read"),
      rename: z.record(z.string(), z.string()).optional().describe("Old display name -> new display name"),
      allowRemove: z.boolean().optional(),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const d = await uePost("/api/edit-enum", a);
      if (d.error) return text(`Error: ${d.error}`, true);
      const now = `${d.path}: ${d.entries.join(", ")}`;
      if (!a.entries && !a.rename) return text(now);
      if (d.problems?.length) return text([refused(d.problems.map((p: any) => p.message)), now].join("\n"), true);
      const what = [d.added.length ? `would add/added ${d.added.join(", ")}` : "", d.removed.length ? `would remove/removed ${d.removed.join(", ")}` : ""].filter(Boolean).join("; ");
      if (d.dryRun) return text(`Dry run, nothing changed${what ? ` (${what})` : ""}. Now: ${now}`);
      return text(`${d.saved ? "Written and saved" : "<- Written but SAVING FAILED"}; read back: ${now}`, !d.saved);
    },
  );

  const shape = z.object({
    type: z.enum(["sphere", "box", "capsule"]),
    center: vec.optional().describe("In the bone's space, cm"),
    rotation: vec.optional().describe("Pitch, yaw, roll in degrees (box, capsule)"),
    radius: z.number().optional().describe("sphere, capsule"),
    length: z.number().optional().describe("capsule: length of the straight part"),
    size: vec.optional().describe("box: full size x, y, z"),
  });
  const angle = z.union([z.number(), z.enum(["free", "locked"])]);

  server.tool(
    "physics_asset",
    "Physics Assets (ragdoll and collision bodies of a skeletal mesh). read lists bodies with their shapes and constraints with their limits. " +
      "create fits bodies to a skeletal mesh. write changes bodies (physics type, mass, shapes; add or remove a body) and constraint limits. " +
      "All or nothing; the result is read back from the asset. Ragdoll behaviour itself only shows at play time.",
    {
      action: z.enum(["read", "create", "write"]),
      path: z.string().describe("Physics Asset path, e.g. /Game/Characters/PA_Hero"),
      mesh: z.string().optional().describe("create: Skeletal Mesh asset path"),
      shape: z.enum(["capsule", "box", "sphere"]).optional().describe("create: shape of the fitted bodies (default capsule)"),
      minBoneSize: z.number().optional().describe("create: bones shorter than this get no body (default 20 cm)"),
      assignToMesh: z.boolean().optional().describe("create: make it the mesh's physics asset (default false)"),
      bodies: z.array(z.object({
        bone: z.string(),
        remove: z.boolean().optional(),
        physics: z.enum(["Default", "Kinematic", "Simulated"]).optional(),
        massScale: z.number().optional(),
        shapes: z.array(shape).optional().describe("Replaces the body's shapes"),
      })).optional().describe("write: bodies to change; a bone without a body gets one"),
      constraints: z.array(z.object({
        child: z.string().describe("Child bone of the constraint"),
        swing1: angle.optional(), swing2: angle.optional(), twist: angle.optional(),
      })).optional().describe("write: limits as degrees, or free / locked"),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      if (a.action === "create" && !a.mesh) return text("Error: create needs mesh", true);
      if (a.action === "write" && !a.bodies?.length && !a.constraints?.length) return text("Error: write needs bodies or constraints", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const d = await uePost("/api/physics-asset", a);
      if (d.error) return text(`Error: ${d.error}`, true);
      if (a.action === "read") return text(formatPhysicsAsset(d));
      if (d.problems?.length) return text(refused(d.problems.map((p: any) => p.message)), true);
      if (d.dryRun) return text("Dry run: everything checks out. Nothing was changed.");
      const head = !d.saved ? "<- Done but SAVING FAILED (read-only or checked out elsewhere?)"
        : a.action === "create" ? `Created and saved${a.assignToMesh ? (d.assigned ? ", and set as the mesh's physics asset" : " <- but NOT set on the mesh") : ""}; read back:`
        : "Written and saved; read back from the asset:";
      return text([head, formatPhysicsAsset(d)].join("\n"), !d.saved || (a.action === "create" && !!a.assignToMesh && !d.assigned));
    },
  );

  server.tool(
    "import_files",
    "Import files from disk as assets: images (PNG, JPG, EXR, TGA...) become textures, FBX/OBJ/glTF meshes, WAV sounds. Uses Unreal's default " +
      "import settings for each type, with no dialogs. Reports what was made, measured on the new assets (size, vertices, length). " +
      "Follow with mesh_setup, audio_setup or get_mesh_report to tune them.",
    {
      files: z.array(z.object({
        file: z.string().describe("Path of the file on disk"),
        name: z.string().optional().describe("Asset name (default: the file name without extension)"),
      })).min(1),
      folder: z.string().describe("Content folder to import into, e.g. /Game/Imported"),
      replace: z.boolean().optional().describe("Import over assets that exist already (default false: refused)"),
      dryRun: z.boolean().optional().describe("Check files and names, import nothing"),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await runPose("import_files(P['f'], P['d'], P['r'], P['n'])", { f: a.files, d: a.folder, r: a.replace ?? false, n: a.dryRun ?? false }, CONTENT_LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      const out = formatImport(r);
      return text(out.text, out.isError);
    },
  );

  server.tool(
    "data_table",
    "Read or change the rows of a Data Table. write adds rows or changes the named columns of existing rows, removes rows, and can create the table. " +
      "All or nothing: the rows are read back and compared with what was asked; on any difference the table is put back as it was. " +
      "Values use the form the read shows (numbers, text, true/false; structs as objects or Unreal text).",
    {
      action: z.enum(["read", "write"]),
      path: z.string().describe("Data Table asset path, e.g. /Game/Data/DT_Items"),
      rowStruct: z.string().optional().describe("write, new table only: its row struct, a /Script/Module.Name path or a struct asset path"),
      rows: z.array(z.object({
        name: z.string().describe("Row name"),
        values: z.record(z.string(), z.any()).optional().describe("Column name -> value; columns left out keep their value (or the default in a new row)"),
      })).optional().describe("write: rows to add or change"),
      remove: z.array(z.string()).optional().describe("write: row names to remove"),
      replace: z.boolean().optional().describe("write: true = `rows` are all the rows of the table (default false)"),
      dryRun: z.boolean().optional().describe("write: try it, report, and leave the table unchanged"),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      if (a.action === "read") {
        const r = await runPose("table_read(P['p'])", { p: a.path }, CONTENT_LIB);
        return r.ok ? text(formatTable(r)) : text(`Error: ${r.error}`, true);
      }
      if (!a.rows?.length && !a.remove?.length && !a.rowStruct) return text("Error: write needs rows, remove, or rowStruct for a new table", true);
      const r = await runPose("table_write(P['p'], P['s'], P['r'], P['x'], P['a'], P['n'])",
        { p: a.path, s: a.rowStruct ?? null, r: a.rows ?? [], x: a.remove ?? [], a: a.replace ?? false, n: a.dryRun ?? false }, CONTENT_LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      if (r.problems?.length) return text(refused(r.problems), true);
      if (r.dryRun) return text(r.wouldCreate ? `Dry run: would create ${r.wouldCreate}. Nothing was changed.` : "Dry run: the rows were accepted and read back as asked. Nothing was changed.");
      return text([r.saved ? `${r.created ? "Created, written" : "Written"} and saved; read back from the table:` : "<- Written but SAVING FAILED (read-only or checked out elsewhere?)", formatTable(r)].join("\n"), !r.saved);
    },
  );

  server.tool(
    "nav_query",
    "Ask the navigation mesh that AI walks on: is there one, can an AI get from A to B and how far is it, is a point walkable, " +
      "a random reachable point, or request a rebuild. Asks the running game when there is one, otherwise the editor level. " +
      "A line marked '<-' is a negative answer. Positions are world centimetres.",
    {
      action: z.enum(["info", "path", "project", "random", "rebuild"]),
      from: vec.optional().describe("path: start. project: the point to test. random: the origin"),
      to: vec.optional().describe("path: goal"),
      extent: vec.optional().describe("project: how far around the point to search, cm (default 50, 50, 250)"),
      radius: z.number().optional().describe("random: radius in cm (default 1000)"),
      world: z.enum(["auto", "editor", "game"]).optional().describe("auto (default): the running game if there is one"),
    },
    async (a) => {
      if (a.action === "path" && (!a.from || !a.to)) return text("Error: path needs from and to", true);
      if ((a.action === "project" || a.action === "random") && !a.from) return text(`Error: ${a.action} needs from`, true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const pie = a.world === "game" ? true : a.world === "editor" ? false : null;
      const r = await runPose("nav_query(P['a'], P['f'], P['t'], P['e'], P['r'], P['w'])",
        { a: a.action, f: a.from ?? null, t: a.to ?? null, e: a.extent ?? null, r: a.radius ?? null, w: pie }, PLAY_LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      const out = formatNav(r);
      return text(out.text, out.isError);
    },
  );

  server.tool(
    "pie_input",
    "Press an Enhanced Input action in the running game (start_pie first), as if the player did: tap (one frame), hold (every frame until release) " +
      "or release. Triggers and modifiers of the action apply. This reports that the input was sent, not what the game did with it: " +
      "check the effect with pie_get_player_transform, ability_inspect or a capture.",
    {
      action: z.string().describe("Input Action asset path, e.g. /Game/Input/IA_Jump"),
      mode: z.enum(["tap", "hold", "release"]).optional().describe("Default tap"),
      value: vec.optional().describe("Action value as x, y, z (default 1, 0, 0 = pressed; a 2D axis uses x and y)"),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const mode = a.mode ?? "tap";
      const r = await uePost("/api/pie-input", { action: a.action, mode, value: a.value ?? [1, 0, 0] });
      if (r.error) return text(`Error: ${r.error}`, true);
      const head = `${mode === "release" ? "Released" : mode === "hold" ? `Holding (until mode=release) at ${xyz(r.sent)}` : `Tapped at ${xyz(r.sent)}`}: ${r.action} (${r.valueType}). Player pawn ${r.pawn ?? "none"} was at ${xyz(r.pawnLocation)}.`;
      if (mode === "tap") return text(`${head} A tap lasts one frame: check its effect in the game.`);
      // The game takes the value on its next frames; then it is read back from the game.
      await new Promise((res) => setTimeout(res, 400));
      const v = await uePost("/api/pie-input", { action: a.action, mode: "read" });
      const seen: number[] = v.value ?? [];
      const ok = mode === "release" ? seen.every((n) => n === 0) : seen.some((n) => n !== 0);
      return text(`${head} ${ok ? "The game now reads" : "<- but the game reads"} ${xyz(seen)} for it.`, !ok);
    },
  );

  server.tool(
    "ability_inspect",
    "Gameplay Ability System state of a live actor: granted abilities, attribute values, active effects with time left, and owned tags. " +
      "Without `actor` it lists the actors that have an Ability System Component. Reads the running game when there is one (start_pie); " +
      "in the editor level attributes are not initialised yet.",
    {
      actor: z.string().optional().describe("Actor label or name"),
      world: z.enum(["auto", "editor", "game"]).optional().describe("auto (default): the running game if there is one"),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const pie = a.world === "game" ? true : a.world === "editor" ? false : null;
      const r = await runPose("ability_inspect(P['a'], P['w'])", { a: a.actor ?? null, w: pie }, PLAY_LIB);
      return r.ok ? text(formatAbilities(r)) : text(`Error: ${r.error}`, true);
    },
  );
}
