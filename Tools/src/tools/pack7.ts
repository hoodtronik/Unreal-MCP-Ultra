import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { ensureUE } from "../ue-bridge.js";
import { runPose } from "./posing.js";
import { formatUpgrade, upgradeCheck } from "./upgrade-check.js";

// CLAUDE-NOTE (2026-12-11): pack 7, for the 5.6 -> 5.8 move and LED stage work. upgrade_check reads a closed project
// from disk (upgrade-check.ts, no editor). media_plate, curve_table, morph_targets and seq_events are Python-backed
// (../../python/ue_pack7.py): no C++ route, the same on 5.6 and 5.8, and they need a full editor.

const LIB = "ue_pack7.py";

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}
const refused = (list: string[], what = "NOT done. Nothing was changed.") => [what, ...list.map((p) => `  <- ${p}`)].join("\n");
const n = (v: number) => (Number.isInteger(v) ? String(v) : String(Math.round(v * 1000) / 1000));

// ---------------- media_plate ----------------

export function formatMediaCheck(c: any): string {
  const i = c.info ?? {};
  const lines: string[] = [];
  if (c.kind === "video file") {
    lines.push(`${c.target}: video, ${i.codec ?? "?"}${i.fourcc && i.codec !== i.fourcc ? ` (${i.fourcc})` : ""}, ${i.width ?? "?"}x${i.height ?? "?"}, ` +
      `${i.fps ?? "?"} fps${i.variableRate ? " (variable)" : ""}, ${i.seconds ?? "?"} s, ${i.frames ?? "?"} frames` +
      `${i.transfer ? `, ${i.transfer}${i.primaries ? ` / ${i.primaries}` : ""}` : ""}${i.note ? ` (${i.note})` : ""}`);
  } else {
    lines.push(`${i.folder ?? c.target}: image sequence, ${i.frames ?? "?"} ${String(i.format ?? "").toUpperCase()} frames ${i.first ?? ""} .. ${i.last ?? ""}, ` +
      `${i.width ?? "?"}x${i.height ?? "?"}${i.compression ? `, ${i.compression} compression` : ""}${i.tiled ? ", tiled" : ""}`);
  }
  if (c.plugins?.length) {
    lines.push(`plays with: ${c.plugins.map((p: any) => `${p.name} (${p.enabled ? "on" : p.inEngine ? "off" : "not in this engine"})`).join(" or ")}`);
  }
  for (const p of c.problems ?? []) lines.push(`  <- ${p}`);
  for (const p of c.notes ?? []) lines.push(`  - ${p}`);
  if (!(c.problems ?? []).length) lines.push(`No problems found${c.wantFps ? ` for a ${c.wantFps} fps wall` : " (give fps to check the frame rate)"}.`);
  return lines.join("\n");
}

export function formatMediaCreate(r: any): { text: string; isError: boolean } {
  const check = r.check ? formatMediaCheck(r.check) : "";
  if (r.problems?.length) return { text: [refused(r.problems, "NOT created. Nothing was changed."), "", check].join("\n"), isError: true };
  if (r.dryRun) return { text: ["Dry run: it can be created. Nothing was changed.", "", check].join("\n"), isError: false };
  const rb = r.readback ?? {};
  const lines = ["Created and saved; read back:"];
  let bad = false;
  if (rb.source) {
    lines.push(`  source ${r.made.source} (${rb.source.class}): ${rb.source.url}${rb.source.fps ? `, ${rb.source.fps} fps` : ""}${rb.source.valid ? "" : "  <- Unreal says the source is NOT valid"}`);
    bad ||= !rb.source.valid;
  }
  if (rb.player) {
    lines.push(`  player ${r.made.player} (loop ${rb.player.loop ? "on" : "off"}), texture ${r.made.texture}${rb.player.textureUsesPlayer ? " shows it" : "  <- texture is NOT linked to the player"}`);
    bad ||= !rb.player.textureUsesPlayer;
  }
  if (rb.plate) {
    lines.push(`  Media Plate "${rb.plate.actor}" at (${rb.plate.location.join(", ")}) plays ${rb.plate.source ?? "<- NOTHING"}, loop ${rb.plate.loop ? "on" : "off"}`);
    bad ||= rb.plate.source !== r.made.source;
  }
  lines.push("", check, "", rb.plate ? `Next: media_plate action=status label="${rb.plate.actor}" a few seconds later to see it playing; save the level (save_all).`
    : "Next: use the media texture in a material (it plays when the player opens the source: MediaPlayer.OpenSource).");
  return { text: lines.join("\n"), isError: bad };
}

export function formatMediaStatus(s: any): { text: string; isError: boolean } {
  const bad = !s.playing || s.error || !s.width;
  const lines = [`Media Plate "${s.actor}" (${s.type} ${s.source ?? "no source"}):`,
    `  ${s.playing ? "playing" : "<- NOT playing"}${s.player && s.player !== "None" ? ` with ${s.player}` : ""}${s.error ? "  <- the player reports an ERROR (see get_output_log)" : ""}${s.preparing ? " (still opening)" : ""}`,
    `  ${s.width ? `${s.width}x${s.height}, ${n(s.fps)} fps, at ${n(s.time)} of ${n(s.seconds)} s` : "<- no video frames yet"}${s.url ? `  ${s.url}` : ""}`];
  if (bad && !s.error) lines.push("If it just opened, ask again in a few seconds. An off-screen editor (-RenderOffscreen) still decodes; a missing codec plugin shows as an error.");
  return { text: lines.join("\n"), isError: !!bad };
}

// ---------------- curve tables, morph targets, events ----------------

export function formatCurves(d: any): string {
  return [`${d.path}: ${d.rows.length} row(s)`,
    ...d.rows.map((r: any) => `  ${r.name}: ${r.keys.length ? r.keys.map((k: number[]) => `${n(k[0])}=${n(k[1])}`).join(", ") : "(no keys)"}`)].join("\n");
}

export function formatEvents(d: any): string {
  const lines = [`${d.sequence} (${d.fps} fps): ${d.tracks.length} event track(s)`];
  for (const t of d.tracks) {
    lines.push(`  ${t.binding ?? "(no binding)"} / ${t.name}: ${t.keys.length} key(s)`);
    for (const k of t.keys) {
      const args = Object.entries(k.args ?? {}).map(([a, v]) => `${a}=${v}`).join(", ");
      lines.push(`    frame ${k.frame}: ${k.event ?? "(function name not readable in UE 5.6)"}(${args})`);
    }
  }
  return lines.join("\n");
}

export function registerPack7Tools(server: McpServer): void {
  server.tool(
    "upgrade_check",
    "Before moving a project to a new engine (e.g. UE 5.6 -> 5.8): reads the CLOSED project from disk and both installed engines, and lists " +
      "what will break. Plugins the project turns on that the new engine lacks (Fab plugins are installed per engine; some engine plugins were " +
      "renamed), plugins in the project's Plugins folder that are prebuilt without source, C++ code to rebuild, and assets that use classes or " +
      "content of a missing plugin (read from each asset file). Does not open Unreal and changes nothing, so it is safe on a project someone has open.",
    {
      project: z.string().describe("Project folder or .uproject file"),
      to: z.string().optional().describe("Target engine version (default 5.8)"),
      from: z.string().optional().describe("Engine it uses now (default: the .uproject's EngineAssociation)"),
      fromRoot: z.string().optional().describe("Install folder of the current engine, if it is not registered"),
      toRoot: z.string().optional().describe("Install folder of the target engine, if it is not registered"),
      scanAssets: z.boolean().optional().describe("Read the asset files too (default true; about 1 s per 2,000 assets)"),
    },
    async (a) => {
      try {
        const out = formatUpgrade(await upgradeCheck(a));
        return text(out.text, out.isError);
      } catch (e: any) {
        return text(`Error: ${e.message ?? e}`, true);
      }
    },
  );

  server.tool(
    "media_plate",
    "LED-wall video plates. check measures a video file (MP4/MOV: codec, size, frame rate, length, HDR) or an image sequence (frames, gaps, " +
      "cut-off frames, size, EXR compression) from the file itself, against the wall's frame rate and size, and says which codec plugin plays " +
      "it and whether that plugin is on. create makes a media source for it and either a Media Plate actor in the level (default when the Media " +
      "Plate plugin is on) or a Media Player + Media Texture for a material. status reads what a placed Media Plate is doing now (playing, size, " +
      "frame rate, time).",
    {
      action: z.enum(["check", "create", "status"]),
      file: z.string().optional().describe("check/create: video file, image-sequence folder, or one frame of the sequence"),
      fps: z.number().optional().describe("Frame rate of the wall/show; on create of an image sequence it sets the playback rate (29.97 and 59.94 exact)"),
      size: z.array(z.number()).length(2).optional().describe("check: the wall's canvas in pixels [width, height]"),
      sequence: z.string().optional().describe("check: a Level Sequence whose frame rate the media must match (instead of fps)"),
      folder: z.string().optional().describe("create: content folder for the new assets, e.g. /Game/Plates"),
      name: z.string().optional().describe("create: base name; makes MS_<name> (and MP_/MT_<name> for a player)"),
      plate: z.boolean().optional().describe("create: place a Media Plate actor (default: yes if the Media Plate plugin is on)"),
      player: z.boolean().optional().describe("create: make a Media Player + Media Texture for materials (default: when there is no plate)"),
      loop: z.boolean().optional().describe("create: loop playback (default true)"),
      location: z.array(z.number()).length(3).optional().describe("create: where to place the plate (default 0,0,200)"),
      label: z.string().optional().describe("create: plate actor label (default MediaPlate_<name>); status: the plate to read"),
      replace: z.boolean().optional().describe("create: overwrite assets of the same name (default false: refused)"),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      if (a.action !== "status" && !a.file) return text("Error: check and create need file", true);
      if (a.action === "create" && (!a.folder || !a.name)) return text("Error: create needs folder and name", true);
      if (a.action === "status" && !a.label) return text("Error: status needs label (the Media Plate actor)", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const call = a.action === "check" ? "media_check(P['f'], P['fps'], P['size'], P['seq'])"
        : a.action === "status" ? "media_status(P['label'])"
        : "media_create(P['f'], P['folder'], P['name'], P['fps'], P['loop'], P['plate'], P['player'], P['loc'], P['label'], P['replace'], P['dry'])";
      const r = await runPose(call, {
        f: a.file ?? null, fps: a.fps ?? null, size: a.size ?? null, seq: a.sequence ?? null, folder: a.folder ?? null, name: a.name ?? null,
        loop: a.loop ?? true, plate: a.plate ?? null, player: a.player ?? null, loc: a.location ?? null, label: a.label ?? null,
        replace: a.replace ?? false, dry: a.dryRun ?? false,
      }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      if (a.action === "check") return text(formatMediaCheck(r), (r.problems ?? []).length > 0);
      const out = a.action === "status" ? formatMediaStatus(r) : formatMediaCreate(r);
      return text(out.text, out.isError);
    },
  );

  server.tool(
    "curve_table",
    "Read or change the rows of a Curve Table (named curves of time -> value, e.g. damage falloff, light intensity over a show). write sets " +
      "whole rows (each row its own key times; keys are linear) and removes rows; it is read back and on any difference the table is put back. " +
      "Make the table with create_curve_table.",
    {
      action: z.enum(["read", "write"]),
      path: z.string().describe("Curve Table asset path"),
      rows: z.array(z.object({
        name: z.string(),
        keys: z.array(z.array(z.number()).length(2)).describe("[[time, value], ...]"),
      })).optional().describe("write: rows to set (an existing row is replaced)"),
      remove: z.array(z.string()).optional().describe("write: row names to remove"),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      if (a.action === "write" && !a.rows?.length && !a.remove?.length) return text("Error: write needs rows or remove", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await runPose(a.action === "read" ? "curve_read(P['p'])" : "curve_write(P['p'], P['rows'], P['remove'], P['dry'])",
        { p: a.path, rows: a.rows ?? [], remove: a.remove ?? [], dry: a.dryRun ?? false }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      if (a.action === "read") return text(formatCurves(r));
      if (r.problems?.length) return text(refused(r.problems), true);
      if (r.dryRun) return text("Dry run: everything checks out. Nothing was changed.");
      return text([r.saved ? "Written and saved; read back:" : "<- Written but SAVING FAILED; read back:", formatCurves(r)].join("\n"), !r.saved);
    },
  );

  server.tool(
    "morph_targets",
    "Morph targets (blend shapes) of a Skeletal Mesh: list their names, rename or remove them. Changes are read back from the mesh and saved.",
    {
      action: z.enum(["list", "write"]),
      path: z.string().describe("Skeletal Mesh asset path"),
      filter: z.string().optional().describe("list: only names containing this"),
      rename: z.record(z.string(), z.string()).optional().describe("write: { oldName: newName }"),
      remove: z.array(z.string()).optional().describe("write: names to remove"),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      if (a.action === "write" && !Object.keys(a.rename ?? {}).length && !a.remove?.length) return text("Error: write needs rename or remove", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await runPose("morph_targets(P['p'], P['a'], P['f'], P['rn'], P['rm'], P['dry'])",
        { p: a.path, a: a.action, f: a.filter ?? null, rn: a.rename ?? {}, rm: a.remove ?? [], dry: a.dryRun ?? false }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      if (a.action === "list") {
        return text(`${r.path}: ${r.total} morph target(s)${a.filter ? `, ${r.names.length} matching "${a.filter}"` : ""}\n${r.names.map((x: string) => `  ${x}`).join("\n") || "  (none)"}`);
      }
      if (r.problems?.length) return text(refused(r.problems), true);
      if (r.dryRun) return text("Dry run: everything checks out. Nothing was changed.");
      return text(`${r.saved ? "Done and saved" : "<- Done but SAVING FAILED"}; the mesh now has ${r.total} morph target(s):\n${r.names.map((x: string) => `  ${x}`).join("\n")}`, !r.saved);
    },
  );

  server.tool(
    "seq_events",
    "Event keys in a Level Sequence: at a frame, call a function on a bound actor (e.g. SetActorHiddenInGame with bNewHidden=true, or a custom " +
      "event of the actor's Blueprint). read lists event tracks and keys with their arguments. add puts keys on the binding's event track (made " +
      "if missing) and compiles the sequence's director. Use the function's C++ / Blueprint name, not its spaced display name.",
    {
      action: z.enum(["read", "add"]),
      sequence: z.string().describe("Level Sequence asset path"),
      binding: z.string().optional().describe("add: name of the actor binding in the sequence (bind it first with seq_bind)"),
      keys: z.array(z.object({
        frame: z.number().int().describe("Frame at the sequence's display rate"),
        function: z.string().describe("Function to call on the bound actor, e.g. SetActorHiddenInGame"),
        args: z.record(z.string(), z.union([z.string(), z.number(), z.boolean()])).optional().describe("Argument values by parameter name, as Unreal text"),
        inEditor: z.boolean().optional().describe("Also fire while scrubbing in the editor (default false)"),
      })).optional(),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      if (a.action === "add" && (!a.binding || !a.keys?.length)) return text("Error: add needs binding and keys", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const keys = (a.keys ?? []).map((k) => ({ ...k, args: Object.fromEntries(Object.entries(k.args ?? {}).map(([x, v]) => [x, String(v)])) }));
      const r = await runPose(a.action === "read" ? "events_read(P['s'])" : "events_add(P['s'], P['b'], P['k'], P['dry'])",
        { s: a.sequence, b: a.binding ?? null, k: keys, dry: a.dryRun ?? false }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      if (a.action === "read") return text(formatEvents(r));
      if (r.dryRun && !r.problems?.length) return text("Dry run: everything checks out. Nothing was changed.");
      if (!r.added?.length) return text(refused(r.problems ?? ["no key was added"]), true);
      const lines = [`${r.added.length} key(s) added at frame(s) ${r.added.join(", ")}${r.saved ? ", saved" : "  <- SAVING FAILED"}; read back:`, formatEvents(r.read)];
      if (r.problems?.length) lines.splice(1, 0, ...r.problems.map((p: string) => `  <- ${p}`));
      return text(lines.join("\n"), !r.saved || !!r.problems?.length);
    },
  );
}
