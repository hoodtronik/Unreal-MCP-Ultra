import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { ensureUE } from "../ue-bridge.js";
import { runPose } from "./posing.js";

// CLAUDE-NOTE (2026-12-09): stage-production pack, part 2 (levels). Python in Tools/python/ue_levelops.py. Level instances
// can be listed and placed from script on 5.6/5.8, but entering/committing an instance edit is not scriptable there.

const LIB = "ue_levelops.py";

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

const matchArg = z.object({
  labels: z.array(z.string()).min(1).optional().describe("Exact Outliner labels; all must exist."),
  labelContains: z.string().optional(),
  className: z.string().optional().describe("e.g. StaticMeshActor or BP_Lamp"),
  mesh: z.string().optional().describe("Actors whose static mesh is this asset."),
  folder: z.string().optional().describe("Outliner folder, including subfolders."),
  tag: z.string().optional(),
}).strict().describe("Which actors. Filters combine (all must match).");

const layerLine = (l: any) =>
  `  ${l.name} (${l.type}): ${l.visible ? "visible" : "hidden"}, ${l.initially_visible ? "shown" : "hidden"} on load` +
  `${l.initial_state ? `, starts ${l.initial_state}` : ""}, ${l.actors.length} actor(s)${l.actors.length ? `: ${l.actors.slice(0, 30).join(", ")}${l.actors.length > 30 ? ", ..." : ""}` : ""}`;

export function registerLevelOpsTools(server: McpServer): void {
  server.tool(
    "replace_actors",
    "Swap many placed actors for another mesh or Blueprint, keeping transform, label, Outliner folder, tags, attachments and data " +
      "layers. Static mesh actor to static mesh is done in place, so Sequencer and Blueprint references survive; any other swap makes a " +
      "new actor and those references must be re-bound. One undo step, each result read back. Use dryRun first.",
    {
      match: matchArg,
      asset: z.string().describe("Static mesh, Blueprint or other placeable asset."),
      keepMaterialOverrides: z.boolean().optional().describe("In-place mesh swaps: keep per-actor material overrides (default false)."),
      dryRun: z.boolean().optional(),
      limit: z.number().int().min(1).max(5000).optional().describe("Refuse if more actors match (default 500)."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await runPose("replace_actors(P['m'], P['a'], P['k'], P['d'], P['l'])",
        { m: a.match, a: a.asset, k: a.keepMaterialOverrides ?? false, d: a.dryRun ?? false, l: a.limit ?? 500 }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      const fresh = r.rows.filter((x: any) => !x.in_place).length;
      const note = fresh ? [`${fresh} ${r.dry ? "would be" : "are"} new actor(s): re-bind them in any Sequence or Level Blueprint that used the old ones.`] : [];
      const bad = r.dry ? 0 : r.rows.filter((x: any) => !x.ok).length;
      return text([r.dry ? `Dry run: ${r.rows.length} actor(s) would become ${a.asset}.` : `${r.rows.length - bad} of ${r.rows.length} actor(s) replaced and verified. Level not saved.`,
        ...note, ...r.rows.slice(0, 100).map((x: any) => `  ${x.label} (${x.mesh ?? x.class})${x.in_place ? " in place" : ""}${r.dry || x.ok ? "" : `  <- FAILED ${x.why ?? "readback differs"}`}`),
        ...(r.rows.length > 100 ? [`  ... ${r.rows.length - 100} more`] : [])].join("\n"), bad > 0);
    },
  );

  server.tool(
    "data_layers",
    "Data layers in a World Partition level: list them, create one, add or remove actors, set visibility and start state. Editor layers " +
      "organise and hide while working; runtime layers can be switched during the show. Read back after every change.",
    {
      action: z.enum(["list", "create", "add_actors", "remove_actors", "set"]),
      layer: z.string().optional().describe("Layer name, for add_actors, remove_actors and set."),
      asset: z.string().optional().describe("create: data layer asset path, e.g. /Game/DataLayers/DL_Week1. Created if missing; its name is the layer name."),
      type: z.enum(["editor", "runtime"]).optional().describe("create: default editor."),
      match: matchArg.optional(),
      visible: z.boolean().optional().describe("set: visible in the editor now."),
      initiallyVisible: z.boolean().optional().describe("set: visible when the level opens in the editor."),
      initialState: z.enum(["unloaded", "loaded", "activated"]).optional().describe("set: runtime layers, state when play starts."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      if (a.action === "list") {
        const r = await runPose("layers()", {}, LIB);
        if (!r.ok) return text(`Error: ${r.error}`, true);
        return text([`${r.layers.length} data layer(s):`, ...r.layers.map(layerLine)].join("\n"));
      }
      if (a.action === "create") {
        if (!a.asset) return text("Error: create needs 'asset'.", true);
        const r = await runPose("layer_create(P['a'], P['t'])", { a: a.asset, t: a.type ?? "editor" }, LIB);
        return r.ok ? text(`Created. Level not saved.\n${layerLine(r.layer)}`) : text(`Error: ${r.error}`, true);
      }
      if (!a.layer) return text(`Error: ${a.action} needs 'layer'.`, true);
      if (a.action === "set") {
        if (a.visible === undefined && a.initiallyVisible === undefined && !a.initialState) return text("Error: nothing to set.", true);
        const r = await runPose("layer_set(P['n'], P['v'], P['i'], P['s'])", { n: a.layer, v: a.visible ?? null, i: a.initiallyVisible ?? null, s: a.initialState ?? null }, LIB);
        if (!r.ok) return text(`Error: ${r.error}`, true);
        const l = r.layer;
        const ok = (a.visible === undefined || l.visible === a.visible) && (a.initiallyVisible === undefined || l.initially_visible === a.initiallyVisible) &&
          (!a.initialState || l.initial_state === a.initialState);
        return text(`${ok ? "Set and verified." : "NOT APPLIED  <-"}\n${layerLine(l)}`, !ok);
      }
      if (!a.match) return text(`Error: ${a.action} needs 'match'.`, true);
      const r = await runPose("layer_members(P['n'], P['m'], P['a'])", { n: a.layer, m: a.match, a: a.action === "add_actors" }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      return text([`${r.changed - r.failed.length} of ${r.changed} actor(s) ${a.action === "add_actors" ? "added" : "removed"}. Level not saved.`,
        ...(r.failed.length ? [`  <- FAILED: ${r.failed.join(", ")}`] : []), layerLine(r.layer)].join("\n"), r.failed.length > 0);
    },
  );

  server.tool(
    "level_instances",
    "Level instances (a whole level placed as one actor, such as a set piece reused across stages): list them, or place an existing " +
      "level at a position. The placed content is loaded and measured. Edit an instance's contents by opening its source level.",
    {
      action: z.enum(["list", "place"]),
      level: z.string().optional().describe("place: level asset path."),
      location: z.tuple([z.number(), z.number(), z.number()]).optional().describe("cm, default origin."),
      rotation: z.tuple([z.number(), z.number(), z.number()]).optional().describe("[pitch, yaw, roll] degrees."),
      label: z.string().optional(),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const line = (x: any) => `  ${x.label} (${x.class}): ${x.level ?? "NO LEVEL  <-"} at ${x.location.join(", ")}, rotation ${x.rotation.join(", ")}, ${x.size ? `contents ${x.size.join(" x ")} cm` : x.loaded ? "no meshes inside" : "not loaded"}`;
      if (a.action === "list") {
        const r = await runPose("instances()", {}, LIB);
        return r.ok ? text([`${r.instances.length} level instance(s):`, ...r.instances.map(line)].join("\n")) : text(`Error: ${r.error}`, true);
      }
      if (!a.level) return text("Error: place needs 'level'.", true);
      const r = await runPose("instance_place(P['l'], P['p'], P['r'], P['n'])", { l: a.level, p: a.location ?? [0, 0, 0], r: a.rotation ?? [0, 0, 0], n: a.label ?? null }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      // The instance streams in on later editor ticks, so the content is measured in separate requests.
      let row: any;
      for (let i = 0; i < 20; i++) {
        const s = await runPose("instances()", {}, LIB);
        row = s.ok ? s.instances.find((x: any) => x.label === r.label) : undefined;
        if (row?.loaded) break;
        await new Promise((res) => setTimeout(res, 250));
      }
      if (!row || !row.level) return text(`Placed '${r.label}' but it has no level on readback  <-`, true);
      return text(`${row.loaded ? "Placed and loaded" : "Placed, but the contents have not loaded  <-"}. Level not saved.\n${line(row)}`, !row.loaded);
    },
  );
}
