// Game systems through a real MCP client against a live editor: blackboards, behavior trees, gameplay tags, gameplay
// effects, Enhanced Input, and (with the optional BlueprintMCPGameSystems plugin) StateTrees and view models.
// Every result is checked a second way: the assets are read back with Unreal's own Python API, not with our tools.
//   UE_PORT=<port> node Tools/test/manual/game-systems-e2e.mjs
// Content goes to /Game/_MCPLab/GS_<time>; one gameplay tag (MCPLab.E2E.<time>) is added and removed again.
// Needs `npm run build` first and the GameplayAbilities plugin. Exit 1 on any failed check. Throwaway projects only.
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

const T = Date.now(), R = `/Game/_MCPLab/GS_${T}`, TAG = `MCPLab.E2E.T${T}`;
let failed = 0;
async function call(name, args) {
  const r = await client.callTool({ name, arguments: args }, undefined, { timeout: 300_000 });
  return { t: r.content.filter((c) => c.type === "text").map((c) => c.text).join("\n"), err: !!r.isError };
}
function check(label, ok, detail = "") {
  if (!ok) failed++;
  console.log(`${ok ? "ok  " : "FAIL"} ${label}${ok ? "" : `\n${String(detail).slice(0, 2500)}`}`);
  return ok;
}
async function want(label, name, args, isErr, ...pats) {
  const r = await call(name, args);
  check(label, r.err === isErr && pats.every((p) => p.test(r.t)), r.t);
  return r;
}
const py = async (code) => (await call("run_python", { code })).t;
const body = (t) => t.split("\n").filter((l) => !l.startsWith("//") && !/^(Written|It now reads|Dry run)/.test(l)).join("\n");

// ---------------- AI: blackboard and behavior tree ----------------
const BB = `${R}/BB_Guard`, BT = `${R}/BT_Guard`;
await want("blackboard: create with keys", "blackboard", { path: BB, keys: [{ name: "Target", type: "Object", base: "Actor" }, { name: "Alert", type: "Bool" }] }, false, /Target: Object/, /Alert: Bool/);
const TREE = `Selector
  Sequence
    decorator Blackboard(BlackboardKey=Target)
    MoveTo(AcceptableRadius=120, BlackboardKey=Target)
    Wait(WaitTime=2)
  Wait(WaitTime=6)`;
await want("behavior tree: write", "write_behavior_tree", { path: BT, text: TREE, blackboard: BB }, false, /Written and saved/, /MoveTo\(AcceptableRadius=120, BlackboardKey=Target\)/);
const seen = await py(`import unreal
bt = unreal.load_asset('${BT}'); root = bt.get_editor_property('root_node'); kids = root.get_editor_property('children')
seq = kids[0].get_editor_property('child_composite'); move = seq.get_editor_property('children')[0].get_editor_property('child_task')
print(type(root).__name__.replace('BTComposite_', ''), len(kids), '|', bt.get_editor_property('blackboard_asset').get_name(), '|',
      type(seq).__name__.replace('BTComposite_', ''), len(seq.get_editor_property('children')), '|', type(move).__name__.replace('BTTask_', ''))`);
check("behavior tree: Unreal sees the same tree", /Selector 2 \| BB_Guard \| Sequence 2 \| MoveTo/.test(seen), seen);
const btRead = await call("read_behavior_tree", { path: BT });
await want("behavior tree: refuses a key that is not on the blackboard", "write_behavior_tree", { path: BT, text: body(btRead.t).replace("BlackboardKey=Target)", "BlackboardKey=Nobody)") }, true, /NOT written/, /Nobody/);
check("behavior tree: unchanged after the refused write", (await call("read_behavior_tree", { path: BT })).t === btRead.t);
check("behavior tree: opens in its editor and still reads the same",
  /True/.test(await py(`import unreal\nprint(unreal.get_editor_subsystem(unreal.AssetEditorSubsystem).open_editor_for_assets([unreal.load_asset('${BT}')]))`)) &&
  (await call("read_behavior_tree", { path: BT })).t === btRead.t);
await want("behavior tree: edit while its editor is open", "write_behavior_tree", { path: BT, text: body(btRead.t).replace("WaitTime=6", "WaitTime=7") }, false, /0 node\(s\) created/, /WaitTime=7/);
await py(`import unreal\nunreal.get_editor_subsystem(unreal.AssetEditorSubsystem).close_all_editors_for_asset(unreal.load_asset('${BT}'))`);

// ---------------- abilities: tags and effects ----------------
await want("gameplay tags: add", "gameplay_tags", { action: "add", tag: TAG, comment: "e2e" }, false, new RegExp(TAG.replace(/\./g, "\\.")));
const GE = `${R}/GE_Burn`;
const attrs = await call("gameplay_effect", { action: "list" });
const attribute = /(\w+\.\w+)/.exec(attrs.t.split("\n").find((l) => /attribute/i.test(l) && /\w+\.\w+/.test(l)) ?? "")?.[1];
check("gameplay effect: list shows attributes", !!attribute, attrs.t);
await want("gameplay effect: create", "gameplay_effect", { action: "write", path: GE, duration: 4, period: 1, grantedTags: [TAG], ...(attribute ? { modifiers: [{ attribute, value: -5 }] } : {}) }, false, /duration: 4 s, every 1 s/, new RegExp(TAG.replace(/\./g, "\\.")));
check("gameplay effect: Unreal sees duration, period, modifier and the tag component",
  new RegExp(`HAS_DURATION 1\\.0 ${attribute ? 1 : 0} (1|-1)`).test(await py(`import unreal
cdo = unreal.get_default_object(unreal.load_asset('${GE}').generated_class())
try:
    comps = len(cdo.get_editor_property('ge_components'))
except Exception:
    comps = -1
print(cdo.get_editor_property('duration_policy').name, cdo.get_editor_property('period').get_editor_property('value'), len(cdo.get_editor_property('modifiers')), comps)`)));
await want("gameplay effect: refuses a tag that does not exist", "gameplay_effect", { action: "write", path: GE, grantedTags: ["No.Such.Tag.Here"] }, true, /No\.Such\.Tag\.Here/);
await want("gameplay tags: remove refuses a tag in use", "gameplay_tags", { action: "remove", tag: TAG }, true, /GE_Burn|use/i);

// ---------------- input ----------------
const IA = `${R}/IA_Jump`, IA2 = `${R}/IA_Move`, IMC = `${R}/IMC_Default`;
await want("input: create actions and a context", "input_setup", {
  action: "write",
  actions: [{ path: IA, valueType: "Boolean", triggers: [{ class: "Hold", props: { hold_time_threshold: 0.5 } }] }, { path: IA2, valueType: "Axis2D" }],
  contexts: [{ path: IMC, mappings: [{ action: IA, key: "SpaceBar" }, { action: IA2, key: "W", modifiers: [{ class: "SwizzleAxis", props: { order: "YXZ" } }] }, { action: IA2, key: "S", modifiers: [{ class: "SwizzleAxis" }, { class: "Negate" }] }] }],
}, false, /IA_Jump: Boolean.*Hold/, /SpaceBar -> .*IA_Jump/, /S -> .*IA_Move.*SwizzleAxis.*Negate/);
check("input: Unreal sees three mappings, the hold time and the value type",
  /3 0\.5 AXIS2D \['SpaceBar', 'W', 'S'\] 2/.test(await py(`import unreal
imc = unreal.load_asset('${IMC}'); ia = unreal.load_asset('${IA}'); ia2 = unreal.load_asset('${IA2}')
try:
    rows = list(imc.get_editor_property('default_key_mappings').get_editor_property('mappings'))
except Exception:
    rows = list(imc.get_editor_property('mappings'))
print(len(rows), round(ia.get_editor_property('triggers')[0].get_editor_property('hold_time_threshold'), 2), ia2.get_editor_property('value_type').name,
      [str(r.get_editor_property('key').get_editor_property('key_name')) for r in rows], len(rows[2].get_editor_property('modifiers')))`)));
await want("input: read", "input_setup", { action: "read", folder: R }, false, /context .*IMC_Default: 3 mapping/, /action .*IA_Move: Axis2D/);
await want("input: refuses a key that does not exist, and changes nothing", "input_setup", { action: "write", contexts: [{ path: IMC, mappings: [{ action: IA, key: "NotAKey" }] }] }, true, /NotAKey/);
await want("input: still three mappings", "input_setup", { action: "read", folder: R }, false, /IMC_Default: 3 mapping/);

// ---------------- optional plugin: StateTree and view models ----------------
const nodes = await call("state_tree_nodes", { filter: "Delay" });
if (nodes.err && /not loaded/.test(nodes.t)) {
  console.log("skip StateTree and view models: the optional BlueprintMCPGameSystems plugin is not in this project");
} else {
  check("state tree: node list", /task Delay: .*Duration/.test(nodes.t), nodes.t);
  const ST = `${R}/ST_Guard`;
  const STATES = `Root
  Idle
    task Delay(Duration=@Parameters.Wait)
    on Completed -> Patrol
  Patrol
    if CompareInt(Left=@Parameters.Count, Right=1)
    task Delay(Duration=2)
    on Completed(Priority=High) -> Idle`;
  const made = await want("state tree: write", "write_state_tree", { path: ST, text: STATES, schema: "StateTreeComponentSchema",
    parameters: [{ name: "Wait", type: "Float", value: "1.5" }, { name: "Count", type: "Int", value: "1" }] }, false, /Written, compiled and saved/, /Duration=@Parameters\.Wait/, /on Completed #\w+ -> Patrol/);
  check("state tree: Unreal loads it as a compiled StateTree asset",
    /StateTree True/.test(await py(`import unreal\na = unreal.load_asset('${ST}')\nprint(type(a).__name__, unreal.EditorAssetLibrary.does_asset_exist('${ST}'))`)));
  const stRead = await call("read_state_tree", { path: ST });
  check("state tree: reads ready to run", !/NOT ready/.test(stRead.t) && /schema: StateTreeComponentSchema/.test(stRead.t), stRead.t);
  await want("state tree: refuses a transition to a state that is not there", "write_state_tree", { path: ST, text: body(stRead.t).replace("-> Patrol", "-> Nowhere") }, true, /NOT written/, /Nowhere/);
  await want("state tree: refuses an input typed in where a binding is needed", "write_state_tree", { path: ST, text: body(stRead.t).replace("Left=@Parameters.Count", "Left=1") }, true, /does not compile/);
  check("state tree: unchanged after the refused writes", (await call("read_state_tree", { path: ST })).t === stRead.t);
  check("state tree: opens in its editor and still reads the same",
    /True/.test(await py(`import unreal\nprint(unreal.get_editor_subsystem(unreal.AssetEditorSubsystem).open_editor_for_assets([unreal.load_asset('${ST}')]))`)) &&
    (await call("read_state_tree", { path: ST })).t === stRead.t, made.t);
  await want("state tree: edit while its editor is open keeps the ids", "write_state_tree", { path: ST, text: body(stRead.t).replace("Duration=2", "Duration=3") }, false, /0 created, 0 removed/, /Duration=3/);
  await py(`import unreal\nunreal.get_editor_subsystem(unreal.AssetEditorSubsystem).close_all_editors_for_asset(unreal.load_asset('${ST}'))`);

  await want("view model: a view model class", "create_blueprint", { blueprintName: `VM_Player_${T}`, packagePath: R, parentClass: "MVVMViewModelBase" }, false);
  await want("view model: its Health variable", "add_variable", { blueprint: `${R}/VM_Player_${T}`, variableName: "Health", variableType: "float" }, false);
  await want("view model: a widget", "create_widget_blueprint", { name: `WBP_Hud_${T}`, packagePath: R }, false);
  await want("view model: its layout", "write_widget_text", { blueprint: `${R}/WBP_Hud_${T}`, text: "Root: CanvasPanel\n  HealthBar: ProgressBar", mode: "replace" }, false);
  await want("view model: add with a binding", "widget_viewmodel", { blueprint: `${R}/WBP_Hud_${T}`, viewModels: [{ name: "Player", class: `${R}/VM_Player_${T}`, creation: "CreateInstance" }],
    bindings: [{ from: "Player.Health", to: "HealthBar.Percent", mode: "OneTime" }] }, false, /Written, compiled and saved/, /view model Player: .*VM_Player_\d+ \(CreateInstance\)/, /binding Player\.Health -> HealthBar\.Percent/);
  check("view model: Unreal's own MVVM subsystem finds the view on the widget",
    /MVVMBlueprintView/.test(await py(`import unreal\nprint(type(unreal.get_editor_subsystem(unreal.MVVMEditorSubsystem).get_view(unreal.load_asset('${R}/WBP_Hud_${T}'))).__name__)`)));
  await want("view model: refuses a field that does not exist", "widget_viewmodel", { blueprint: `${R}/WBP_Hud_${T}`, bindings: [{ from: "Player.Mana", to: "HealthBar.Percent" }] }, true, /NOT written/, /no field 'Mana'/);
  await want("view model: read is unchanged", "widget_viewmodel", { blueprint: `${R}/WBP_Hud_${T}` }, false, /binding Player\.Health -> HealthBar\.Percent/);
}

// ---------------- clean up the one project-wide change ----------------
await py(`import unreal\nunreal.EditorAssetLibrary.delete_asset('${GE}')`);
await want("gameplay tags: remove once nothing uses it", "gameplay_tags", { action: "remove", tag: TAG }, false, /removed/i);

console.log(failed ? `${failed} FAILED` : "all passed");
process.exit(failed ? 1 : 0);
