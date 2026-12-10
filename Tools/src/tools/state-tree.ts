import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { ensureUE, uePost } from "../ue-bridge.js";
import { formatOutline, OutlineTextError, parseOutline, type OutlineLine } from "../outline-text.js";

// CLAUDE-NOTE (2026-12-10): StateTree as text and view models (MVVM) of Widget Blueprints, for 5.6 and 5.8. The C++ is
// in the OPTIONAL plugin GameSystemsExt/ (BlueprintMCPGameSystems), not in the core plugin: it needs the StateTree and
// ModelViewViewModel plugins, which a project may not have on. Without it these tools say how to install it.

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

export const NOT_INSTALLED =
  "The optional BlueprintMCPGameSystems plugin is not loaded. Copy the GameSystemsExt folder of BlueprintMCP to <Project>/Plugins/BlueprintMCPGameSystems, " +
  "build it, and restart the editor (it turns on the StateTree, GameplayStateTree and ModelViewViewModel plugins).";

async function post(route: string, body: Record<string, unknown>): Promise<any> {
  let r: any;
  try {
    r = await uePost(route, body);
  } catch {
    return { error: NOT_INSTALLED };
  }
  if (r && typeof r.error === "string" && /not found|404|No handler|unknown endpoint/i.test(r.error) && !/StateTree at|Widget Blueprint/.test(r.error)) {
    return { error: `${r.error} - ${NOT_INSTALLED}` };
  }
  return r;
}

const problems = (list: any[]) => list.map((p) => `  <- ${p.line ? `line ${p.line}: ` : ""}${p.message}`);

const KEYWORDS = ["task", "if", "on", "evaluator", "global"];

const ST_SYNTAX = `Text format, one line per thing, indented = inside:
  evaluator Name(...)                      a tree-wide evaluator (top level only)
  global Name(...)                         a tree-wide task (top level only)
  Root #3fa9c2d1                           a state (any line without a keyword). (Type=..., SelectionBehavior=..., Tag=...)
    if CompareInt(Left=1, Right=2)         a condition to enter the state
    task Delay(Duration=2)                 a task of the state
    on Completed -> Patrol                 a transition: on Completed | Succeeded | Failed | Tick | Event(Event=Some.Tag), then -> a state name or #id, or Succeeded, Failed, Next, NextSelectable, None. (Priority=High, bDelayTransition=true, DelayDuration=1)
      if ...                               a condition of that transition
    Patrol                                 a child state
      task /Game/AI/STT_Shout              a Blueprint task by its asset path
The class is written without StateTree and without Task / Condition / Evaluator (StateTreeDelayTask -> Delay). state_tree_nodes lists them with their properties.
A value that starts with @ is a binding: Duration=@Parameters.Wait, Actor=@Actor (a context object of the schema), or @NodeName.Property / @#id.Property for another node's output.
The text is the whole tree. A line with the #id it was read with keeps that state, node or transition; a line without one makes a new one; what the text leaves out is removed. Values not mentioned go back to default.`;

export function formatStateTree(data: any): string {
  const out = [`// schema: ${data.schema || "(none)"}${data.ready === false ? "   <- NOT ready to run (does not compile)" : ""}`];
  if (data.context?.length) out.push(`// context: ${data.context.map((c: any) => `${c.name} (${c.type})`).join(", ")}`);
  if (data.parameters?.length) out.push(`// parameters: ${data.parameters.map((p: any) => `${p.name}: ${p.type}${p.value !== undefined && p.value !== "" ? ` = ${p.value}` : ""}`).join(", ")}`);
  out.push(data.nodes?.length ? formatOutline(data.nodes) : "// (empty)");
  return out.join("\n");
}

/** Exported for tests. */
export function stateTreeWriteReport(data: any): { text: string; isError: boolean } {
  const out: string[] = [];
  if (data.problems.length) out.push("NOT written. Nothing was changed.", ...problems(data.problems));
  else if (data.dryRun) out.push(`Dry run OK: built and compiled on a copy, nothing saved. ${data.created} thing(s) would be created, ${data.removed.length} removed.`);
  else out.push(`${data.saved ? "Written, compiled and saved" : "<- Written, but SAVING FAILED (read-only or checked out elsewhere?)"}: ${data.path}. ` +
    `${data.created} created, ${data.removed.length} removed${data.removed.length ? ` (${data.removed.join(", ")})` : ""}.`);
  for (const w of data.warnings ?? []) out.push(`  warning: ${w}`);
  if (!data.problems.length && data.nodes) out.push("It now reads:", formatStateTree(data));
  return { text: out.join("\n"), isError: !data.success };
}

export function formatViewModels(data: any): string {
  const out: string[] = [];
  for (const m of data.viewModels ?? []) {
    out.push(`view model ${m.name}: ${m.class} (${m.creation}${m.globalId ? `, id ${m.globalId}` : ""}${m.propertyPath ? `, path ${m.propertyPath}` : ""})`);
  }
  for (const b of data.bindings ?? []) out.push(`binding ${b.from} -> ${b.to}  [${b.mode}${b.enabled ? "" : ", off"}${b.converted ? ", through a conversion function" : ""}]`);
  return out.join("\n") || "No view models and no bindings.";
}

export function registerStateTreeTools(server: McpServer): void {
  server.tool(
    "read_state_tree",
    "Read a StateTree as compact, editable text: states, tasks, enter conditions, transitions, evaluators, global tasks and bindings, with the values that differ from default. Edit it and send it back with write_state_tree. (Needs the optional BlueprintMCPGameSystems plugin.)",
    { path: z.string().describe("StateTree asset path, e.g. /Game/AI/ST_Guard") },
    async ({ path }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await post("/api/state-tree", { path });
      if (data.error) return text(`Error: ${data.error}`, true);
      return text(`// ${data.path}\n${formatStateTree(data)}`);
    },
  );

  server.tool(
    "write_state_tree",
    "Build or change a StateTree from text, all or nothing: it is first built and compiled on a copy, and the asset is only changed and saved when that had no problem (unknown node or property, bad value, a binding to something that does not exist, a compile error). " +
      "Creates the asset if it does not exist (then schema is needed). (Needs the optional BlueprintMCPGameSystems plugin.)\n" + ST_SYNTAX,
    {
      path: z.string().describe("StateTree asset path, e.g. /Game/AI/ST_Guard"),
      text: z.string().describe("The whole tree as text"),
      schema: z.string().optional().describe("For a new tree: what it runs on, e.g. StateTreeComponentSchema (an actor component) or StateTreeAIComponentSchema (an AI controller). state_tree_nodes lists the schemas"),
      parameters: z.array(z.object({
        name: z.string(),
        type: z.string().optional().describe("Bool, Int, Int64, Float, Double, Name, String, Text, a struct (Vector, GameplayTag), an enum, a class for an object reference (Actor), or Class:Actor. Needed for a new parameter"),
        value: z.string().optional().describe("Default value as text"),
      })).optional().describe("The tree's parameters. When given it is the whole list: parameters not in it are removed. Leave out to keep them as they are"),
      dryRun: z.boolean().optional().describe("Build and compile on the copy only and report; change and save nothing"),
    },
    async ({ path, text: source, schema, parameters, dryRun }) => {
      let nodes: OutlineLine[];
      try {
        nodes = parseOutline(source, KEYWORDS);
      } catch (e) {
        if (e instanceof OutlineTextError) return text(`NOT written, the text could not be read:\n  <- ${e.message}`, true);
        throw e;
      }
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await post("/api/apply-state-tree", { path, nodes, dryRun: dryRun ?? false, ...(schema ? { schema } : {}), ...(parameters ? { parameters } : {}) });
      if (data.error) return text(`Error: ${data.error}`, true);
      const r = stateTreeWriteReport(data);
      return text(r.text, r.isError);
    },
  );

  server.tool(
    "state_tree_nodes",
    "List the tasks, conditions and evaluators a StateTree can use, with the properties each takes (its data first, then its settings), as written in write_state_tree. Also lists the schemas. (Needs the optional BlueprintMCPGameSystems plugin.)",
    {
      filter: z.string().optional().describe("Part of a name"),
      schema: z.string().optional().describe("Only what this schema allows, e.g. StateTreeComponentSchema"),
    },
    async ({ filter, schema }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await post("/api/state-tree-nodes", { ...(filter ? { filter } : {}), ...(schema ? { schema } : {}) });
      if (data.error) return text(`Error: ${data.error}`, true);
      const rows = data.nodes.map((n: any) => `${n.kind} ${n.class}: ${n.properties}${n.settings ? `  | settings: ${n.settings}` : ""}`);
      return text([...(rows.length ? rows : ["Nothing matches."]), `schemas: ${data.schemas}`].join("\n"));
    },
  );

  server.tool(
    "widget_viewmodel",
    "View models (MVVM) of a Widget Blueprint. With only the blueprint it reads: the view models and the bindings between their fields and widget properties. " +
      "viewModels adds or changes view models, bindings adds, changes or removes bindings. All or nothing: on any problem or compile error the Blueprint is put back as it was. (Needs the optional BlueprintMCPGameSystems plugin.)",
    {
      blueprint: z.string().describe("Widget Blueprint name or asset path"),
      viewModels: z.array(z.object({
        name: z.string().describe("Its name in this widget"),
        class: z.string().optional().describe("View model class (derives from MVVMViewModelBase): a class name or a Blueprint asset path. Needed for a new one"),
        creation: z.enum(["Manual", "CreateInstance", "GlobalViewModelCollection", "PropertyPath", "Resolver"]).optional().describe("How the widget gets it. CreateInstance makes its own; Manual means your code sets it"),
        globalId: z.string().optional().describe("For GlobalViewModelCollection: the name it is registered under"),
        propertyPath: z.string().optional().describe("For PropertyPath: where to read it from"),
        remove: z.boolean().optional(),
      })).optional(),
      bindings: z.array(z.object({
        from: z.string().describe("Source as Name.Field, e.g. Player.Health (Name = a view model, a widget, or self)"),
        to: z.string().describe("Destination as Name.Field, e.g. HealthBar.Percent"),
        mode: z.enum(["OneWay", "TwoWay", "OneTime", "OneWayToSource", "OneTimeToSource"]).optional().describe("Default OneWay: the widget follows the view model"),
        enabled: z.boolean().optional(),
        remove: z.boolean().optional(),
      })).optional(),
      dryRun: z.boolean().optional().describe("Try it, compile, report, and put everything back"),
    },
    async ({ blueprint, viewModels, bindings, dryRun }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await post("/api/view-models", { blueprint, ...(viewModels ? { viewModels } : {}), ...(bindings ? { bindings } : {}), dryRun: dryRun ?? false });
      if (data.error) return text(`Error: ${data.error}`, true);
      const write = !!(viewModels?.length || bindings?.length);
      const out: string[] = [];
      if (data.problems.length) out.push(write ? "NOT written. The Blueprint is as it was." : "Problems:", ...problems(data.problems));
      else if (write) out.push(data.dryRun ? "Dry run OK: it compiled; everything was put back." : data.saved ? "Written, compiled and saved." : "<- Written, but SAVING FAILED (read-only or checked out elsewhere?)");
      out.push(`${data.blueprint}:`, formatViewModels(data));
      return text(out.join("\n"), !data.success);
    },
  );
}
