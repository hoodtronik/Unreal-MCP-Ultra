import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { ensureUE, ueGet, uePost } from "../ue-bridge.js";
import { formatOutline, OutlineTextError, parseOutline, type OutlineLine } from "../outline-text.js";
import { runPose } from "./posing.js";

// CLAUDE-NOTE (2026-12-10): game systems that Unreal 5.9's own MCP covers, for 5.6 and 5.8: behavior trees as text,
// blackboards, gameplay tags, gameplay effects (GAS) and Enhanced Input. C++: BlueprintMCPHandlers_BehaviorTree.cpp and
// BlueprintMCPHandlers_GameSystems.cpp. Input is Python (../../python/ue_input.py). StateTree and view models (MVVM)
// are in state-tree.ts / the optional BlueprintMCPGameSystems plugin.

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

const problems = (list: any[]) => list.map((p) => `  <- ${p.line ? `line ${p.line}: ` : ""}${p.message}`);

const BT_SYNTAX = `Text format, one node per line, children indented under their parent, run left to right in the order written:
  Selector #BTComposite_Selector_0
    service DefaultFocus(BlackboardKey=Target)
    Sequence
      decorator Blackboard(BlackboardKey=Target, FlowAbortMode=LowerPriority)
      MoveTo(BlackboardKey=Target, AcceptableRadius=100)
    Wait(WaitTime=3)
Class(Property=value, ...) #id. 'decorator' and 'service' lines belong to the node they are indented under. The class is written without BTTask_ / BTComposite_ / BTDecorator_ / BTService_; a Blueprint node by its asset path. behavior_tree_nodes lists classes and properties.
A blackboard key is written by its name (BlackboardKey=Target); a value that may come from a key as a value or key:Name.
The text is the whole tree. A line with the #id it was read with keeps and edits that node; a line without one makes a new node; nodes of the tree that the text leaves out are removed. Values not mentioned go back to default.`;

/** Exported for tests. */
export function behaviorTreeWriteReport(data: any): { text: string; isError: boolean } {
  const out: string[] = [];
  if (data.problems.length) out.push("NOT written. Nothing was changed.", ...problems(data.problems));
  else if (data.dryRun) out.push(`Dry run OK: built on a copy, nothing saved. ${data.created} node(s) would be created, ${data.removed.length} removed.`);
  else out.push(`${data.saved ? "Written and saved" : "<- Written, but SAVING FAILED (read-only or checked out elsewhere?)"}: ${data.path}. ` +
    `${data.created} node(s) created, ${data.removed.length} removed${data.removed.length ? ` (${data.removed.join(", ")})` : ""}.`);
  if (!data.problems.length && data.nodes) out.push("It now reads:", formatBehaviorTree(data));
  return { text: out.join("\n"), isError: !data.success };
}

export function formatBehaviorTree(data: any): string {
  const out = [`// blackboard: ${data.blackboard || "(none)"}`, data.nodes.length ? formatOutline(data.nodes) : "// (empty)"];
  if (data.unconnected) out.push(`// ${data.unconnected} more node(s) in the graph are not connected to the root; they are kept as they are.`);
  return out.join("\n");
}

export function formatBlackboard(data: any): string {
  const rows = data.keys.map((k: any) => {
    const settings = Object.entries<string>(k.settings ?? {}).map(([n, v]) => `${n}=${v}`).join(", ");
    return `  ${k.name}: ${k.type}${settings ? ` (${settings})` : ""}${k.inherited ? "  [from parent]" : ""}${k.instanceSynced ? "  [synced]" : ""}${k.description ? `  // ${k.description}` : ""}`;
  });
  return [`${data.path}${data.parent ? ` (parent ${data.parent})` : ""}: ${data.keys.length} key(s)`, ...rows].join("\n");
}

const tagList = (tags: string[]) => `(GameplayTags=(${tags.map((t) => `(TagName="${t}")`).join(",")}))`;
const scalable = (v: number) => `(MagnitudeCalculationType=ScalableFloat,ScalableFloatMagnitude=(Value=${v}))`;

/** The friendly arguments of gameplay_effect as the request for the editor. Exported for tests. */
export function effectRequest(a: any): Record<string, unknown> {
  const props: Record<string, string> = { ...(a.props ?? {}) };
  const components: any[] = [...(a.components ?? [])];
  if (a.duration !== undefined) {
    props.DurationPolicy = a.duration === "instant" ? "Instant" : a.duration === "infinite" ? "Infinite" : "HasDuration";
    if (typeof a.duration === "number") props.DurationMagnitude = scalable(a.duration);
  }
  if (a.period !== undefined) props.Period = `(Value=${a.period})`;
  if (a.grantedTags) components.push({ class: "TargetTagsGameplayEffectComponent", props: { InheritableGrantedTagsContainer: `(Added=${tagList(a.grantedTags)})` } });
  if (a.assetTags) components.push({ class: "AssetTagsGameplayEffectComponent", props: { InheritableAssetTags: `(Added=${tagList(a.assetTags)})` } });
  return {
    path: a.path, dryRun: a.dryRun ?? false,
    ...(a.parent ? { parent: a.parent } : {}),
    ...(Object.keys(props).length ? { props } : {}),
    ...(a.modifiers ? { modifiers: a.modifiers } : {}),
    ...(components.length ? { components } : {}),
    requireTags: [...(a.grantedTags ?? []), ...(a.assetTags ?? [])],
  };
}

export function formatEffect(data: any): string {
  const p = { ...(data.props ?? {}) };
  const policy = p.DurationPolicy ?? "Instant";
  const seconds = /Value=([-\d.]+)/.exec(p.DurationMagnitude ?? "")?.[1];
  const period = /Value=([-\d.]+)/.exec(p.Period ?? "")?.[1];
  const out = [`duration: ${policy === "HasDuration" ? `${seconds ?? "?"} s` : policy.toLowerCase()}${period ? `, every ${period} s` : ""}`];
  delete p.DurationPolicy; delete p.Period;
  if (seconds) delete p.DurationMagnitude;
  for (const m of data.modifiers ?? []) out.push(`modifier: ${m.attribute} ${m.op} ${m.value ?? m.magnitude}`);
  for (const c of data.components ?? []) {
    out.push(`component ${c.class}`);
    for (const [k, v] of Object.entries<string>(c.props ?? {})) {
      const added = /Added=\(GameplayTags=\(([^)]*(?:\)[^)]*)*?)\)\)/.exec(v)?.[1];
      const tags = added ? [...added.matchAll(/TagName="([^"]+)"/g)].map((x) => x[1]) : [];
      out.push(`  ${k}: ${tags.length ? tags.join(", ") : v}`);
    }
  }
  for (const [k, v] of Object.entries(p)) out.push(`${k}: ${v}`);
  return out.join("\n");
}

const INPUT_LIB = "ue_input.py";
const subObject = z.object({
  class: z.string().describe("Without the InputTrigger / InputModifier prefix: Hold, Pressed, Released, Tap, Pulse, Down; Negate, DeadZone, Scalar, SwizzleAxis, Smooth"),
  props: z.record(z.string(), z.any()).optional().describe("Its settings in Python naming, e.g. {hold_time_threshold: 0.5} or {order: 'YXZ'}"),
});

export function formatInput(r: any): string {
  const subs = (label: string, list: any[]) => (list?.length ? ` ${label}: ${list.map((s) => s.class + (Object.keys(s.props ?? {}).length ? JSON.stringify(s.props) : "")).join(", ")}` : "");
  const out: string[] = [];
  for (const a of r.actions ?? []) out.push(`action ${a.path}: ${a.valueType}${subs("triggers", a.triggers)}${subs("modifiers", a.modifiers)}`);
  for (const c of r.contexts ?? []) {
    out.push(`context ${c.path}: ${c.mappings.length} mapping(s)`);
    for (const m of c.mappings) out.push(`  ${m.key} -> ${m.action}${subs("triggers", m.triggers)}${subs("modifiers", m.modifiers)}`);
  }
  return out.join("\n") || "No input actions or mapping contexts found.";
}

export function registerGameSystemsTools(server: McpServer): void {
  server.tool(
    "read_behavior_tree",
    "Read a Behavior Tree as compact, editable text: every composite, task, decorator and service with the values that differ from default. Edit it and send it back with write_behavior_tree.",
    { path: z.string().describe("Behavior Tree asset path, e.g. /Game/AI/BT_Guard") },
    async ({ path }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await ueGet("/api/behavior-tree", { path });
      if (data.error) return text(`Error: ${data.error}`, true);
      return text(`// ${data.path}\n${formatBehaviorTree(data)}`);
    },
  );

  server.tool(
    "write_behavior_tree",
    "Build or change a Behavior Tree from text, all or nothing: it is first built on a copy, and the asset is only changed and saved when there was no problem (unknown class or property, bad value, a blackboard key that does not exist or has the wrong type). " +
      "Creates the asset if it does not exist. Make the blackboard first (blackboard tool).\n" + BT_SYNTAX,
    {
      path: z.string().describe("Behavior Tree asset path, e.g. /Game/AI/BT_Guard"),
      text: z.string().describe("The whole tree as text"),
      blackboard: z.string().optional().describe("Blackboard asset path to use. Leave out to keep the one it has"),
      dryRun: z.boolean().optional().describe("Build it on the copy only and report; change and save nothing"),
    },
    async ({ path, text: source, blackboard, dryRun }) => {
      let nodes: OutlineLine[];
      try {
        nodes = parseOutline(source, ["decorator", "service"]);
      } catch (e) {
        if (e instanceof OutlineTextError) return text(`NOT written, the text could not be read:\n  <- ${e.message}`, true);
        throw e;
      }
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await uePost("/api/apply-behavior-tree", { path, nodes, dryRun: dryRun ?? false, ...(blackboard !== undefined ? { blackboard } : {}) });
      if (data.error) return text(`Error: ${data.error}`, true);
      const r = behaviorTreeWriteReport(data);
      return text(r.text, r.isError);
    },
  );

  server.tool(
    "behavior_tree_nodes",
    "List the node classes a Behavior Tree can use (composites, tasks, decorators, services, including Blueprint ones) with the properties each takes, as written in write_behavior_tree.",
    { filter: z.string().optional().describe("Part of a class name, or a kind: composite, task, decorator, service") },
    async ({ filter }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await ueGet("/api/behavior-tree-nodes", filter ? { filter } : {});
      if (data.error) return text(`Error: ${data.error}`, true);
      return text(data.nodes.map((n: any) => `${n.kind} ${n.class}: ${n.properties}`).join("\n") || "Nothing matches.");
    },
  );

  server.tool(
    "blackboard",
    "Read, create or change a Blackboard (the memory of a Behavior Tree). With only a path it reads. keys adds keys or changes existing ones by name, remove takes keys out, parent sets the blackboard it inherits from. " +
      "Checked as a whole before anything changes; creates the asset if it does not exist.",
    {
      path: z.string().describe("Blackboard asset path, e.g. /Game/AI/BB_Guard"),
      keys: z.array(z.object({
        name: z.string(),
        type: z.string().optional().describe("Bool, Int, Float, String, Name, Vector, Rotator, Enum, Object or Class. Needed for a new key"),
        base: z.string().optional().describe("Object / Class keys: the class they hold (Actor, Pawn, an asset path). Enum keys: the enum (ECollisionChannel or an asset path)"),
        description: z.string().optional(),
        category: z.string().optional(),
        instanceSynced: z.boolean().optional().describe("One value shared by every AI that uses this blackboard"),
        settings: z.record(z.string(), z.string()).optional().describe("Other settings of the key type, by property name"),
      })).optional(),
      remove: z.array(z.string()).optional().describe("Names of keys to remove"),
      parent: z.string().optional().describe("Parent blackboard asset path; \"\" for none"),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await uePost("/api/blackboard", a);
      if (data.error) return text(`Error: ${data.error}`, true);
      if (data.problems.length) return text(["NOT written. Nothing was changed.", ...problems(data.problems)].join("\n"), true);
      const out = [formatBlackboard(data)];
      if (data.written) out.unshift(data.saved ? "Written and saved." : "<- Written, but SAVING FAILED (read-only or checked out elsewhere?)");
      if (data.written && a.remove?.length && data.usedBy.length) out.push(`Used by (check these still find their keys, read_behavior_tree marks missing ones): ${data.usedBy.join(", ")}`);
      return text(out.join("\n"), !data.success);
    },
  );

  server.tool(
    "gameplay_tags",
    "List, add, remove or rename gameplay tags of the project (the tag list in Project Settings). remove refuses a tag that assets still use; rename leaves a redirect so assets that use the old name keep working.",
    {
      action: z.enum(["list", "add", "remove", "rename"]),
      tag: z.string().optional().describe("The tag, e.g. State.Burning (add, remove, rename)"),
      to: z.string().optional().describe("rename: the new name"),
      comment: z.string().optional().describe("add: a note shown beside the tag"),
      source: z.string().optional().describe("add: the tag .ini file to add it to (default: DefaultGameplayTags.ini)"),
      filter: z.string().optional().describe("list: only tags that contain this"),
    },
    async (a) => {
      if (a.action !== "list" && !a.tag) return text("Error: give the tag", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await uePost("/api/gameplay-tags", a);
      if (data.error) return text(`Error: ${data.error}`, true);
      if (a.action === "list") {
        return text(data.tags.length ? data.tags.map((t: any) => `${t.tag}${t.explicit ? "" : "  (implied by longer tags)"}${t.source ? `  [${t.source}]` : ""}${t.comment ? `  // ${t.comment}` : ""}`).join("\n") : "No gameplay tags.");
      }
      if (data.existed) return text(`${a.tag} already exists (${data.tag.source}).`);
      return text(a.action === "add" ? `Added ${a.tag} to ${data.tag.source}.` : a.action === "remove" ? `Removed ${a.tag}.` : `Renamed ${a.tag} to ${a.to}; the old name redirects to it.`);
    },
  );

  server.tool(
    "gameplay_effect",
    "Gameplay Ability System: read, create or change a Gameplay Effect (what it does to attributes, for how long, the tags it grants), or list the project's effects, abilities, attributes and effect components. " +
      "Writing is all or nothing: tried on a copy and checked with the effect's own validation first. Creates the effect if it does not exist. Needs the Gameplay Abilities plugin. " +
      "Abilities themselves are Blueprints: create_blueprint(parentClass=GameplayAbility), then write_graph_text. Attribute sets are C++ only.",
    {
      action: z.enum(["read", "write", "list"]),
      path: z.string().optional().describe("Gameplay Effect asset path, e.g. /Game/GAS/GE_Burn (read, write)"),
      parent: z.string().optional().describe("New effect only: another effect to derive from"),
      duration: z.union([z.enum(["instant", "infinite"]), z.number().positive()]).optional().describe("instant, infinite, or seconds"),
      period: z.number().min(0).optional().describe("Seconds between applications while it lasts (0: not periodic)"),
      modifiers: z.array(z.object({
        attribute: z.string().describe("Set.Attribute, e.g. HealthSet.Health (see action=list)"),
        op: z.enum(["AddBase", "MultiplyAdditive", "DivideAdditive", "MultiplyCompound", "AddFinal", "Override"]).optional().describe("Default AddBase"),
        value: z.number().optional(),
        magnitude: z.string().optional().describe("Instead of value: the whole magnitude as Unreal property text, for attribute-based or set-by-caller magnitudes"),
      })).optional().describe("Replaces the effect's modifier list"),
      grantedTags: z.array(z.string()).optional().describe("Tags the target has while the effect is on it (not for instant effects)"),
      assetTags: z.array(z.string()).optional().describe("Tags that describe the effect itself"),
      components: z.array(z.object({
        class: z.string().describe("Effect component class, see action=list"),
        props: z.record(z.string(), z.string()).optional().describe("Its values as Unreal property text"),
        remove: z.boolean().optional(),
      })).optional().describe("Other effect components to add, change (found by class) or remove"),
      props: z.record(z.string(), z.string()).optional().describe("Other properties of the effect as Unreal property text, e.g. {StackingType: \"AggregateByTarget\", StackLimitCount: \"3\"}"),
      dryRun: z.boolean().optional(),
    },
    async (a) => {
      if (a.action !== "list" && !a.path) return text("Error: give the path", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      if (a.action === "list") {
        const d = await ueGet("/api/gas-info", {});
        if (d.error) return text(`Error: ${d.error}`, true);
        const list = (l: string[]) => (l.length ? l.join(", ") : "(none)");
        return text([`Effects: ${list(d.effects)}`, `Abilities: ${list(d.abilities)}`, `Attributes: ${list(d.attributes)}`, "Effect components:",
          ...d.components.map((c: any) => `  ${c.class}: ${c.properties}`), `Effect properties: ${d.effectProperties}`].join("\n"));
      }
      const data = await uePost("/api/gameplay-effect", a.action === "read" ? { path: a.path } : effectRequest(a));
      if (data.error) return text(`Error: ${data.error}`, true);
      if (data.problems.length) return text(["NOT written. Nothing was changed.", ...problems(data.problems)].join("\n"), true);
      const out: string[] = [];
      if (a.action === "write") {
        if (!data.written && !data.dryRun) return text("Error: nothing to write. Give duration, period, modifiers, tags, components or props.", true);
        out.push(data.dryRun ? "Dry run OK: tried on a copy, nothing saved." : data.saved ? `Written, compiled and saved: ${data.path}.` : "<- Written, but SAVING FAILED (read-only or checked out elsewhere?)");
      } else out.push(`// ${data.path}`);
      if (data.props) out.push(formatEffect(data));
      for (const w of data.warnings) out.push(`warning: ${w}`);
      return text(out.join("\n"), !data.success);
    },
  );

  server.tool(
    "input_setup",
    "Enhanced Input: read, create or change Input Actions and Input Mapping Contexts (which key drives which action, with triggers and modifiers). " +
      "Everything is read back from the saved assets and reported. Use the actions in a Blueprint with an EnhancedInputAction event node.",
    {
      action: z.enum(["read", "write"]),
      folder: z.string().optional().describe("read: folder to list, recursive (default /Game)"),
      actions: z.array(z.object({
        path: z.string().describe("Input Action asset path, e.g. /Game/Input/IA_Jump"),
        valueType: z.enum(["Boolean", "Axis1D", "Axis2D", "Axis3D"]).optional().describe("Default Boolean for a new action"),
        triggers: z.array(subObject).optional().describe("Replaces the action's triggers"),
        modifiers: z.array(subObject).optional().describe("Replaces the action's modifiers"),
      })).optional().describe("write: actions to create or change"),
      contexts: z.array(z.object({
        path: z.string().describe("Input Mapping Context asset path, e.g. /Game/Input/IMC_Default"),
        mappings: z.array(z.object({
          action: z.string().describe("Input Action asset path"),
          key: z.string().describe("Unreal key name: W, SpaceBar, LeftMouseButton, Gamepad_FaceButton_Bottom, Gamepad_Left2D, Mouse2D"),
          triggers: z.array(subObject).optional(),
          modifiers: z.array(subObject).optional(),
        })),
        replace: z.boolean().optional().describe("true: these are all its mappings. false (default): each one is added, or replaces the mapping of the same action and key"),
      })).optional().describe("write: mapping contexts to create or change"),
    },
    async (a) => {
      if (a.action === "write" && !a.actions?.length && !a.contexts?.length) return text("Error: write needs actions or contexts", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = a.action === "read"
        ? await runPose("input_read(P['f'])", { f: a.folder ?? "/Game" }, INPUT_LIB)
        : await runPose("input_write(P['a'], P['c'])", { a: a.actions ?? [], c: a.contexts ?? [] }, INPUT_LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      if (r.problems?.length) return text(["NOT written. Nothing was changed.", ...r.problems.map((p: string) => `  <- ${p}`)].join("\n"), true);
      const out = [formatInput(r)];
      if (a.action === "write") out.unshift(r.unsaved.length ? `<- SAVING FAILED for ${r.unsaved.join(", ")} (read-only or checked out elsewhere?)` : "Written and saved; read back from the assets:");
      return text(out.join("\n"), a.action === "write" && r.unsaved.length > 0);
    },
  );
}
