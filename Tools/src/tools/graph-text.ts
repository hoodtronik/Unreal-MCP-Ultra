import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { formatGraphText, GraphTextError, parseGraphText, type GraphSpec, type ParsedText } from "../graph-text.js";
import { ensureUE, ueGet, uePost } from "../ue-bridge.js";

// CLAUDE-NOTE (2026-12-09): whole-graph read/write as text. Syntax lives in ../graph-text.ts; the edit itself (one
// transaction, compile, undo on any failure) in BlueprintMCPHandlers_GraphText.cpp.

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

const SYNTAX = `Text format, one node per line:
  begin = Event BeginPlay
  hit = CustomEvent OnHit[Damage: float, Who: object:Actor]
  add = Call KismetMathLibrary.Add_DoubleDouble(A=hit.Damage, B=2.5)
  print = Call PrintString(InString="hello", Duration=add.ReturnValue)
  check = Branch(Condition=getIsOpen.IsOpen)
  getIsOpen = Get IsOpen
  begin -> check
  check.then -> print
Inputs go in ( ): name.Pin is a data wire from that node, anything else a value; quote text, structs ("(X=1,Y=2,Z=3)") and asset paths. name."Pin name" for pins with spaces. Arrows are execution wires: a -> b uses the first execution pins, a.else -> b names one, chains are fine.
Kinds: Event, CustomEvent, Call (Class.Function, Self.Function, or a bare name if unambiguous), CallParent, Get/Set (Var or Class.Var), GetLocal/SetLocal, Cast (Class, add 'pure' for no execution pins), Macro (ForEachLoop, IsValid, Self.MyMacro), Branch, Sequence, SwitchEnum, Make/Break (struct), Reroute, Comment "text", Entry, Return, and Node K2Node_Anything for every other node class.
After the inputs, optional: {Property=value} node settings, disabled, devonly, note="...", size=w,h (comments), #id, @x,y. // starts a comment.
An #id ties a line to an existing node. 'door = #3F2A91C4' just names an existing node so you can wire to it; 'delete #3F2A91C4' removes one.`;

const line = (p: { line?: number; message: string }) => `  <- ${p.line ? `line ${p.line}: ` : ""}${p.message}`;

/** Report for write_graph_text. Exported for tests. */
export function writeReport(data: any, parsed: ParsedText): { text: string; isError: boolean } {
  const out: string[] = [];
  const count = [`${data.created} node(s) created`, `${data.deleted.length} deleted`, `${data.wires} wire(s) checked`].join(", ");
  if (!data.restored) {
    out.push("<- The write was undone but the graph does NOT match what it was before. Do not save this Blueprint; reload it from disk.");
  }
  const failed = data.problems.length > 0 || data.compileErrors.length > data.compileErrorsBefore;
  if (failed) {
    out.push(data.problems.length ? "NOT written: the text has problems. Nothing was changed." : "NOT written: the Blueprint would not compile. Nothing was changed.");
    if (!data.restored) out[out.length - 1] = "NOT written.";
    out.push(...data.problems.map(line), ...data.compileErrors.map((e: string) => `  <- compile error: ${e}`));
  } else if (!data.changed) {
    out.push("No change: the graph already matches the text.");
  } else if (data.dryRun) {
    out.push(`Dry run OK: it was built and compiled for real, then undone. ${count}.`);
  } else {
    out.push(`${data.saved ? "Written, compiled and saved" : "<- Written and compiled, but SAVING FAILED (read-only or checked out elsewhere?)"}: ${data.blueprint} ${data.graph}. ${count}.`);
    for (const n of parsed.nodes) if (!n.id && data.ids?.[n.ref!]) out.push(`  ${n.ref} = #${data.ids[n.ref!].slice(0, 8)}`);
  }
  if (!failed && data.deleted.length) out.push(`Deleted: ${data.deleted.join(", ")}`);
  if (!failed && data.inserted.length) out.push(`The editor added conversion node(s): ${data.inserted.join(", ")}`);
  if (!failed && data.compileErrors.length) out.push(`This Blueprint already had compile errors and still has:`, ...data.compileErrors.map((e: string) => `  ${e}`));
  if (data.compileWarnings.length) out.push("Compile warnings:", ...data.compileWarnings.slice(0, 20).map((w: string) => `  ${w}`));
  return { text: out.join("\n"), isError: !data.success };
}

export function registerGraphTextTools(server: McpServer): void {
  server.tool(
    "read_graph_text",
    "Read a whole Blueprint graph (event graph, function or macro) as compact, editable text: one line per node with its wires and values. Edit the text and send it back with write_graph_text. " +
      "Far shorter than get_blueprint_graph, and unlike describe_graph it loses nothing. " +
      "Timelines, collapsed graphs and anim nodes are listed and can be wired, but not created from text.",
    {
      blueprint: z.string().describe("Blueprint name or package path"),
      graph: z.string().optional().describe("Graph name (default EventGraph)"),
      ids: z.boolean().optional().describe("Include node #ids (default true). false gives text for writing into ANOTHER graph or Blueprint"),
      layout: z.boolean().optional().describe("Include @x,y positions (default true). false is shorter; new nodes are then placed automatically"),
      pins: z.boolean().optional().describe("Also list every node's inputs and outputs with types, to see what can be wired (default false)"),
    },
    async ({ blueprint, graph, ids, layout, pins }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await ueGet("/api/graph-spec", { blueprint, graph: graph ?? "EventGraph", ...(pins ? { pins: "true" } : {}) });
      if (data.error) return text(`Error: ${data.error}`, true);
      const spec = data as GraphSpec;
      return text(formatGraphText(spec, { ids, layout }) + (spec.nodes.length ? "" : "\n// (empty graph)"));
    },
  );

  server.tool(
    "write_graph_text",
    "Create or change Blueprint graph nodes, wires and values from text, all or nothing: everything is applied, checked and compiled in one step, and if anything fails (unknown pin, bad value, new compile error) it is all undone and each problem is reported with its line. " +
      "Prefer this over build_graph / add_node / connect_pins for anything beyond one node.\n" + SYNTAX,
    {
      blueprint: z.string().describe("Blueprint name or package path"),
      graph: z.string().optional().describe("Graph name (default EventGraph). It must exist; create_graph makes functions and macros"),
      text: z.string().describe("The graph text"),
      mode: z.enum(["patch", "replace"]).optional().describe(
        "patch (default): add and change only what the text mentions; wiring an execution output or a data input again replaces its old wire. " +
        "replace: the text is the whole graph, so nodes, wires and values it leaves out are REMOVED. Use replace only with text from read_graph_text that still has its #ids"),
      dryRun: z.boolean().optional().describe("Build and compile for real, then undo and save nothing"),
    },
    async ({ blueprint, graph, text: source, mode, dryRun }) => {
      let parsed: ParsedText;
      try {
        parsed = parseGraphText(source);
      } catch (e) {
        if (e instanceof GraphTextError) return text(`NOT written, the text could not be read:\n  <- ${e.message}`, true);
        throw e;
      }
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await uePost("/api/apply-graph-spec", { blueprint, graph: graph ?? "EventGraph", mode: mode ?? "patch", dryRun: dryRun ?? false, ...parsed });
      if (data.error) return text(`Error: ${data.error}`, true);
      const r = writeReport(data, parsed);
      return text(r.text, r.isError);
    },
  );
}
