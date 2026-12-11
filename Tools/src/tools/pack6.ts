import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { ensureUE, ueGet, uePost } from "../ue-bridge.js";
import { formatOutline, OutlineTextError, parseOutline } from "../outline-text.js";
import { formatEffect } from "./game-systems.js";

// CLAUDE-NOTE (2026-12-11): pack 6, what pack 5 left out of the UE 5.9 comparison: editing user-defined structs, reading
// texture pixels, gameplay abilities and gameplay cues (GAS), and Environment Queries (EQS) as text.
// C++: BlueprintMCPHandlers_Pack6.cpp, and BlueprintMCPHandlers_GameSystems.cpp for abilities and cues (they share the
// gameplay effect editing: a copy is changed and checked first).

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}
const problems = (list: any[]) => list.map((p) => `  <- ${p.line ? `line ${p.line}: ` : ""}${p.message}`);
const num = (v: number) => (Number.isInteger(v) ? String(v) : String(Math.round(v * 10000) / 10000));
const vec = (v: number[]) => `(${v.map(num).join(", ")})`;
const tagList = (tags: string[]) => `(GameplayTags=(${tags.map((t) => `(TagName="${t}")`).join(",")}))`;
/** "/Game/GAS/GE_Cost" -> the class of that Blueprint, as a class property takes it. */
const bpClass = (path: string) => (path.includes(".") ? path : `${path}.${path.split("/").pop()}_C`);

// ---------------- structs ----------------

export function formatStruct(d: any): string {
  return [`${d.path}: ${d.members.length} member(s)`,
    ...d.members.map((m: any) => `  ${m.name}: ${m.type}${m.default !== "" ? ` = ${m.default}` : ""}${m.tooltip ? `  // ${m.tooltip}` : ""}`)].join("\n");
}

// ---------------- texture pixels ----------------

export function formatPixels(d: any): string {
  const val = (v: number[]) => vec(v);
  const out = [`${d.path}: ${d.width}x${d.height} ${d.format} (${d.from}${d.srgb ? ", sRGB" : ""}), values ${d.values}, as R, G, B, A`];
  for (const s of d.samples ?? []) out.push(`  pixel (${s.x}, ${s.y}) = ${val(s.value)}`);
  if (d.stats?.mean) out.push(`region ${d.stats.region}: mean ${val(d.stats.mean)}, min ${val(d.stats.min)}, max ${val(d.stats.max)}`);
  if (d.exported) out.push(`written to ${d.exported}`);
  return out.join("\n");
}

// ---------------- abilities and cues ----------------

/** The friendly arguments of gameplay_ability as the request for the editor. Exported for tests. */
export const ABILITY_TAG_LISTS = ["AbilityTags", "CancelAbilitiesWithTag", "BlockAbilitiesWithTag", "ActivationOwnedTags", "ActivationRequiredTags",
  "ActivationBlockedTags", "SourceRequiredTags", "SourceBlockedTags", "TargetRequiredTags", "TargetBlockedTags"];

export function abilityRequest(a: any): Record<string, unknown> {
  const props: Record<string, string> = { ...(a.props ?? {}) };
  const required: string[] = [];
  for (const [name, tags] of Object.entries<string[]>(a.tags ?? {})) { props[name] = tagList(tags); required.push(...tags); }
  if (a.cost !== undefined) props.CostGameplayEffectClass = a.cost ? bpClass(a.cost) : "None";
  if (a.cooldown !== undefined) props.CooldownGameplayEffectClass = a.cooldown ? bpClass(a.cooldown) : "None";
  if (a.instancing) props.InstancingPolicy = { perActor: "InstancedPerActor", perExecution: "InstancedPerExecution", none: "NonInstanced" }[a.instancing as string]!;
  if (a.netExecution) props.NetExecutionPolicy = { localPredicted: "LocalPredicted", localOnly: "LocalOnly", serverInitiated: "ServerInitiated", serverOnly: "ServerOnly" }[a.netExecution as string]!;
  return { path: a.path, dryRun: a.dryRun ?? false, ...(a.parent ? { parent: a.parent } : {}), ...(Object.keys(props).length ? { props } : {}), requireTags: required };
}

/** Tag containers as plain lists, class paths short. Exported for tests. */
export function formatGasProps(props: Record<string, string>): string[] {
  return Object.entries(props ?? {}).map(([k, v]) => {
    const tags = /^\(GameplayTags=/.test(v) ? [...v.matchAll(/TagName="([^"]+)"/g)].map((x) => x[1]) : null;
    const single = /^\(TagName="([^"]+)"\)$/.exec(v)?.[1];
    const cls = /^\S*\/(\w+)\.\1_C'?"?$/.exec(v.replace(/^[^']*'/, ""))?.[1];
    return `${k}: ${tags ? (tags.join(", ") || "(none)") : single ?? (cls ? `${cls}` : v)}`;
  });
}

function gasReport(d: any, dryRun: boolean | undefined, kind: string): { text: string; isError: boolean } {
  if (d.problems?.length) return { text: ["NOT written. Nothing was changed.", ...problems(d.problems)].join("\n"), isError: true };
  const body = kind === "effect" ? formatEffect(d) : formatGasProps(d.props).join("\n") || "(everything at its default)";
  const head = !d.written ? (dryRun ? "Dry run OK: checked on a copy, nothing saved. It would read:" : `// ${d.path}`)
    : d.saved ? "Written and saved; read back:" : "<- Written, but SAVING FAILED (read-only or checked out elsewhere?). It reads:";
  const warn = (d.warnings ?? []).map((w: string) => `warning: ${w}`);
  return { text: [head, body, ...warn].join("\n"), isError: !d.success };
}

// ---------------- environment queries ----------------

export const EQS_SYNTAX = `Text format: one generator per line, its tests indented under it with 'test'. Options are tried top to bottom until one finds items.
  SimpleGrid(GridSize=1000, SpaceBetween=150)
    test Pathfinding(TestPurpose=Filter)
    test Distance(TestPurpose=Score, ScoringEquation=InverseLinear)
  ActorsOfClass(SearchedActorClass=/Script/Engine.PlayerStart, SearchRadius=5000)
    test Trace(BoolValue=False)
Class names without EnvQueryGenerator_ / EnvQueryTest_; a Blueprint generator or test by its asset path. eqs(action="nodes") lists them with their settings.
A new test filters AND scores, with a filter range of 0 to 0 that keeps almost nothing: give TestPurpose=Score (or the range) as the editor would.
Generators project their points onto the nav mesh unless ProjectionData=(TraceMode=None).
Values as Unreal writes them. Settings a query parameter could replace (GridSize, FloatValueMin...) take a plain value; binding them to query parameters is not written by text.`;

export function formatEqsRun(d: any): string {
  const out = [`${d.path} for ${d.querier} in the ${d.world}: ${d.status}, ${d.found} item(s), ${d.ms} ms`];
  for (const it of d.items ?? []) out.push(`  ${vec(it.location)}  score ${num(it.score)}${it.actor ? `  ${it.actor}` : ""}`);
  if (d.status === "success" && !d.found) out.push("<- nothing passed the tests");
  if (d.status === "Failed") out.push("<- no item passed. Generators project their points onto the nav mesh by default: build one (nav_query action=rebuild) or set ProjectionData=(TraceMode=None)");
  return out.join("\n");
}

export function registerPack6Tools(server: McpServer): void {
  server.tool(
    "edit_struct",
    "Read or change the members of a user-defined struct (made with create_struct): rename members (Blueprints that use them keep working), " +
      "put them in a new order, set default values and tooltips. All or nothing: every value is checked against the member's type first, and the result " +
      "is read back. Types are not changed here on purpose (that rebuilds every Blueprint that uses the struct): remove_struct_property and add_struct_property do that.",
    {
      path: z.string().describe("Struct asset path, e.g. /Game/Data/S_Item"),
      rename: z.record(z.string(), z.string()).optional().describe("Old member name -> new name"),
      order: z.array(z.string()).optional().describe("Every member, in the new order (names after renames)"),
      defaults: z.record(z.string(), z.union([z.string(), z.number(), z.boolean()])).optional().describe("Member -> default value, written the way edit_struct reads it, e.g. (X=1,Y=0,Z=0)"),
      tooltips: z.record(z.string(), z.string()).optional(),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const d = await uePost("/api/edit-struct", a);
      if (d.error) return text(`Error: ${d.error}`, true);
      const write = a.rename || a.order || a.defaults || a.tooltips;
      if (!write) return text(formatStruct(d));
      if (d.problems?.length) return text(["NOT written. Nothing was changed.", ...problems(d.problems), formatStruct(d)].join("\n"), true);
      if (a.dryRun) return text(`Dry run: everything checks out. Nothing was changed.\n${formatStruct(d)}`);
      return text(`${d.saved ? "Written and saved; read back:" : "<- Written, but SAVING FAILED"}\n${formatStruct(d)}`, !d.saved);
    },
  );

  server.tool(
    "texture_pixels",
    "Read pixel values of a texture (its imported source image, before compression) or of a render target: values at points, min/max/mean of a region " +
      "(the whole image by default), and optionally write the image to a PNG (or .exr) file to look at. 8-bit images give 0-255 as stored; others linear floats.",
    {
      path: z.string().describe("Texture or render target asset path"),
      points: z.array(z.array(z.number()).length(2)).optional().describe("[[x, y], ...] in pixels, or 0-1 with uv=true"),
      uv: z.boolean().optional(),
      region: z.object({ x: z.number().int(), y: z.number().int(), w: z.number().int().optional(), h: z.number().int().optional() }).optional(),
      exportPng: z.string().optional().describe("Full file path to write the image to (.png, or .exr for floats)"),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const d = await uePost("/api/texture-pixels", a);
      if (d.error) return text(`Error: ${d.error}`, true);
      if (d.problems?.length) return text(["Not read:", ...problems(d.problems)].join("\n"), true);
      return text(formatPixels(d));
    },
  );

  server.tool(
    "gameplay_ability",
    "Gameplay Ability System: read, create or change a Gameplay Ability's settings: its tags (what it is, what it blocks, cancels and needs), cost and " +
      "cooldown effects, instancing and network policy. What it DOES is its graph: write that with write_graph_text (event ActivateAbility, then CommitAbility " +
      "and EndAbility). Tried on a copy and checked with the ability's own validation first. Needs the Gameplay Abilities plugin.",
    {
      path: z.string().describe("Ability Blueprint path, e.g. /Game/GAS/GA_Dash"),
      parent: z.string().optional().describe("New ability only: a parent ability class or Blueprint (default GameplayAbility)"),
      tags: z.record(z.string(), z.array(z.string())).optional().describe("Tag lists to set, each replacing that list: " + ABILITY_TAG_LISTS.join(", ") +
        ". The tags must exist: gameplay_tags adds them"),
      cost: z.string().optional().describe("Gameplay Effect Blueprint paid on commit, or \"\" for none"),
      cooldown: z.string().optional().describe("Gameplay Effect Blueprint that is the cooldown, or \"\" for none. It must grant a tag (gameplay_effect grantedTags); UE 5.8 refuses one that does not"),
      instancing: z.enum(["perActor", "perExecution", "none"]).optional(),
      netExecution: z.enum(["localPredicted", "localOnly", "serverInitiated", "serverOnly"]).optional(),
      props: z.record(z.string(), z.string()).optional().describe("Any other setting by property name, as Unreal writes it"),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const wrong = Object.keys(a.tags ?? {}).filter((k) => !ABILITY_TAG_LISTS.includes(k));
      if (wrong.length) return text(`Error: ${wrong.join(", ")} is not a tag list of an ability. They are: ${ABILITY_TAG_LISTS.join(", ")}`, true);
      const d = await uePost("/api/gameplay-ability", abilityRequest(a));
      if (d.error) return text(`Error: ${d.error}`, true);
      const r = gasReport(d, a.dryRun, "ability");
      return text(r.text, r.isError);
    },
  );

  server.tool(
    "gameplay_cue",
    "Gameplay cues (GAS): the visual and sound side of effects. list shows cue notifies and GameplayCue.* tags; read shows a cue notify; write creates or " +
      "changes one for a tag. Static notifies (no actor) suit one-off hits, actor notifies looping effects. What it plays is its graph (OnExecute / OnActive / " +
      "OnRemove events, write_graph_text). An effect triggers it through its GameplayCues setting: gameplay_effect props GameplayCues=((GameplayCueTags=(GameplayTags=((TagName=\"GameplayCue.Hit\")))))",
    {
      action: z.enum(["list", "read", "write"]),
      path: z.string().optional().describe("Cue notify Blueprint path, e.g. /Game/GAS/GC_Hit (read, write)"),
      tag: z.string().optional().describe("write: the cue's tag, under GameplayCue. (gameplay_tags adds it)"),
      kind: z.enum(["static", "actor"]).optional().describe("write, new notify: static (default) or actor"),
      props: z.record(z.string(), z.string()).optional().describe("Other settings by property name"),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      if (a.action === "list") {
        const d = await ueGet("/api/gas-info", {});
        if (d.error) return text(`Error: ${d.error}`, true);
        return text([`cue notifies (${d.cues.length}):`, ...d.cues.map((c: string) => `  ${c}`), `GameplayCue tags (${d.cueTags.length}):`, ...d.cueTags.map((t: string) => `  ${t}`)].join("\n"));
      }
      if (!a.path) return text("Error: path is required", true);
      if (a.tag && !/^GameplayCue\./.test(a.tag)) return text("Error: a cue's tag must be under GameplayCue., e.g. GameplayCue.Hit", true);
      const props: Record<string, string> = { ...(a.props ?? {}) };
      if (a.tag) props.GameplayCueTag = `(TagName="${a.tag}")`;
      if (a.action === "write" && !Object.keys(props).length) return text("Error: write needs a tag or props", true);
      const body = a.action === "read" ? { path: a.path } : {
        path: a.path, dryRun: a.dryRun ?? false, props, requireTags: a.tag ? [a.tag] : [],
        ...(a.kind ? { parent: a.kind === "actor" ? "GameplayCueNotify_Actor" : "GameplayCueNotify_Static" } : {}),
      };
      const d = await uePost("/api/gameplay-cue", body);
      if (d.error) return text(`Error: ${d.error}`, true);
      const r = gasReport(d, a.dryRun, "cue");
      return text(r.text, r.isError);
    },
  );

  server.tool(
    "eqs",
    "Environment Queries (EQS, AI): nodes lists generators and tests with their settings; read shows a query as text; write replaces it with text " +
      "(all or nothing, built on a copy first; creates the query); run asks it for an actor in the editor level or the running game and lists the best " +
      "items with scores. A write rebuilds the query's editor graph, so node positions are lost.\n" + EQS_SYNTAX,
    {
      action: z.enum(["nodes", "read", "write", "run"]),
      path: z.string().optional().describe("Environment Query asset path, e.g. /Game/AI/EQS_FindCover"),
      text: z.string().optional().describe("write: the whole query as text"),
      filter: z.string().optional().describe("nodes: part of a class name, or generator / test"),
      querier: z.string().optional().describe("run: the actor (label or name) the query is asked for"),
      world: z.enum(["auto", "editor", "game"]).optional().describe("run: auto = the running game if there is one"),
      mode: z.enum(["all", "best"]).optional().describe("run: all matching items (default), or only the best one"),
      max: z.number().int().positive().optional().describe("run: items to list (default 10)"),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      if (a.action !== "nodes" && !a.path) return text("Error: path is required", true);
      if (a.action === "write") {
        if (!a.text) return text("Error: write needs text", true);
        let nodes;
        try { nodes = parseOutline(a.text, ["test"]); } catch (e) {
          if (e instanceof OutlineTextError) return text(`NOT written: ${e.message}`, true);
          throw e;
        }
        const d = await uePost("/api/env-query", { action: "write", path: a.path, nodes, dryRun: a.dryRun ?? false });
        if (d.error) return text(`Error: ${d.error}`, true);
        if (d.problems.length) return text(["NOT written. Nothing was changed.", ...problems(d.problems)].join("\n"), true);
        const head = a.dryRun ? "Dry run OK: built on a copy, nothing saved. It would read:" : d.saved ? "Written and saved; read back:" : "<- Written, but SAVING FAILED. It reads:";
        return text(`${head}\n${formatOutline(d.nodes)}`, !d.success);
      }
      const d = await uePost("/api/env-query", a);
      if (d.error) return text(`Error: ${d.error}`, true);
      if (a.action === "nodes") return text(d.nodes.map((n: any) => `${n.kind} ${n.class}: ${n.properties}`).join("\n") || "No match.");
      if (a.action === "read") return text(`// ${d.path}\n${d.nodes.length ? formatOutline(d.nodes) : "// (empty)"}`);
      return text(formatEqsRun(d), d.status !== "success");
    },
  );
}
