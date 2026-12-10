// read_graph_text / write_graph_text through a real MCP client against a live editor: the undo history, open Blueprint
// editors and Widget Blueprints, none of which the headless suite has.
//   UE_PORT=<port> node Tools/test/manual/graph-text-e2e.mjs
// Content goes to /Game/_MCPLab/GT_<time>. Needs `npm run build` first. Exit 1 on any failed check.
import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { TOOL_REGISTRATIONS } from "../../dist/tool-registry.js";

const server = new McpServer({ name: "e2e", version: "0" });
for (const { register } of TOOL_REGISTRATIONS) register(server);
const [x, y] = InMemoryTransport.createLinkedPair();
await server.connect(x);
const client = new Client({ name: "e2e", version: "0" });
await client.connect(y);

// Unique asset names too: create_blueprint refuses a name that exists in any folder.
const T = Date.now(), R = `/Game/_MCPLab/GT_${T}`;
let failed = 0;
async function call(name, args) {
  const r = await client.callTool({ name, arguments: args }, undefined, { timeout: 300_000 });
  return { t: r.content.filter((c) => c.type === "text").map((c) => c.text).join("\n"), err: !!r.isError };
}
function check(label, ok, detail) {
  if (!ok) failed++;
  console.log(`${ok ? "ok  " : "FAIL"} ${label}${ok ? "" : `\n${detail}`}`);
}
async function want(label, name, args, isErr, ...pats) {
  const r = await call(name, args);
  if (/^Error|not reachable|could not/i.test(r.t) && !isErr) r.err = true; // older tools report errors as plain text
  check(label, r.err === isErr && pats.every((p) => p.test(r.t)), r.t);
  return r;
}
const read = async (blueprint) => (await call("read_graph_text", { blueprint })).t;

const GRAPH = `begin = Event BeginPlay
speed = Get Speed
sum = Call KismetMathLibrary.Add_DoubleDouble(A=speed.Speed, B=2.5)
fast = Call KismetMathLibrary.Greater_DoubleDouble(A=sum.ReturnValue, B=10)
check = Branch(Condition=fast.ReturnValue)
yes = Call PrintString(InString="fast")
no = Call PrintString(InString="slow")
begin -> check -> yes
check.else -> no`;

const bp = `${R}/BP_Door_${T}`;
await want("create Blueprint", "create_blueprint", { blueprintName: `BP_Door_${T}`, packagePath: R, parentClass: "Actor" }, false);
await want("add variable", "add_variable", { blueprint: bp, variableName: "Speed", variableType: "float" }, false);
await want("open its editor", "open_asset_editor", { assetPath: bp }, false);
await want("dry run", "write_graph_text", { blueprint: bp, text: GRAPH, dryRun: true }, false, /Dry run OK/);
check("dry run left nothing", !/PrintString/.test(await read(bp)), "");
await want("write while open", "write_graph_text", { blueprint: bp, text: GRAPH }, false, /Written, compiled and saved/);
const full = await read(bp);
check("read back", /check -> yes|branch -> printString/.test(full) && /B=2\.5/.test(full), full);
console.log((await call("screenshot_graph", { blueprint: bp, graph: "EventGraph" })).t); // look at it

// A refused write must not eat the undo step before it.
await want("a bad write is refused", "write_graph_text", { blueprint: bp, text: "a = Call PrintString(Nope=1)" }, true, /NOT written/, /line 1/);
check("and changes nothing", (await read(bp)) === full, await read(bp));
await want("undo", "undo", {}, false);
check("undo takes back the good write", !/PrintString/.test(await read(bp)), await read(bp));
await want("redo", "redo", {}, false);
check("redo brings it back", (await read(bp)) === full, await read(bp));
await want("writing its own text is no change", "write_graph_text", { blueprint: bp, text: full, mode: "replace" }, false, /No change/);

const wbp = `${R}/WBP_Menu_${T}`;
await want("create Widget Blueprint", "create_widget_blueprint", { name: `WBP_Menu_${T}`, packagePath: R }, false);
const W = `c = Event Construct\np = Call PrintString(InString="menu")\nc -> p`;
for (let i = 0; i < 3; i++) await want(`widget dry run ${i + 1}`, "write_graph_text", { blueprint: wbp, text: W, dryRun: true }, false, /Dry run OK/);
await want("widget write", "write_graph_text", { blueprint: wbp, text: W }, false, /Written, compiled and saved/);
await want("widget bad write", "write_graph_text", { blueprint: wbp, text: "q = Get Missing" }, true, /NOT written/);
// Loading a level collects garbage and is where a class kept alive by the undo buffer ends in a fatal "World Leak".
await want("new level afterwards", "run_python", { code: `import unreal\nunreal.get_editor_subsystem(unreal.LevelEditorSubsystem).new_level("${R}/L_After")\nunreal.SystemLibrary.collect_garbage()` }, false);
await want("editor still alive", "read_graph_text", { blueprint: wbp }, false, /menu/);

// UE 5.6 asserts in DestroyPreview when a script quits the editor with a Blueprint window open (also without any write).
await call("run_python", { code: `import unreal
unreal.get_editor_subsystem(unreal.AssetEditorSubsystem).close_all_editors_for_asset(unreal.load_asset("${bp}"))` });
console.log(failed ? `${failed} FAILED` : "all passed");
process.exit(failed ? 1 : 0);
