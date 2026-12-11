// Pack 6 through a real MCP client against a live editor: edit_struct, texture_pixels, gameplay_ability, gameplay_cue
// and eqs. Results are checked a second way where Unreal offers one (its own Python API, a file on disk).
//   UE_PORT=<port> node Tools/test/manual/pack6-e2e.mjs
// Content goes to /Game/_MCPLab/P6_<time>; three gameplay tags are added and removed again. It opens a new level and
// starts the game. Needs `npm run build` and the GameplayAbilities plugin. Exit 1 on any failed check. Throwaway projects only.
import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { existsSync, mkdtempSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { deflateSync, crc32 } from "node:zlib";
import { TOOL_REGISTRATIONS } from "../../dist/tool-registry.js";

const server = new McpServer({ name: "e2e", version: "0" });
for (const { register } of TOOL_REGISTRATIONS) register(server);
const [x, y] = InMemoryTransport.createLinkedPair();
await server.connect(x);
const client = new Client({ name: "e2e", version: "0" });
await client.connect(y);

const T = Date.now(), R = `/Game/_MCPLab/P6_${T}`;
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
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// ---------------- edit_struct ----------------
const S = `${R}/S_Item`;
await want("create a struct to edit", "create_struct", { assetPath: S, properties: [{ name: "Count", type: "int" }, { name: "Label", type: "string" }, { name: "Speed", type: "float" }] }, false);
await want("drop the member create_struct adds", "remove_struct_property", { assetPath: S, name: "MemberVar_0" }, false);
await want("read the struct", "edit_struct", { path: S }, false, /3 member\(s\)/, /Count: /, /Speed: /);
await want("a bad default is refused, nothing changed", "edit_struct", { path: S, defaults: { Count: "lots" } }, true, /NOT written/, /not a value of Count/);
await want("an order that leaves a member out is refused", "edit_struct", { path: S, order: ["Speed", "Count"] }, true, /leaves out Label/);
await want("dry run changes nothing", "edit_struct", { path: S, rename: { Label: "Name" }, dryRun: true }, false, /Dry run/, /Label: /);
await want("rename, reorder, defaults, tooltip", "edit_struct",
  { path: S, rename: { Label: "Name" }, order: ["Speed", "Name", "Count"], defaults: { Count: 7, Speed: "2.5" }, tooltips: { Name: "Shown in the shop" } },
  false, /Written and saved/, /Speed: double = 2\.5/, /Name: [^\n]*Shown in the shop/, /Count: int = 7/);
{
  const r = await call("edit_struct", { path: S });
  const order = [...r.t.matchAll(/^ {2}(\w+):/gm)].map((m) => m[1]).join(",");
  check("the order reads back as asked", order === "Speed,Name,Count", r.t);
}

// ---------------- texture_pixels ----------------
const dir = mkdtempSync(join(tmpdir(), "p6-")).replace(/\\/g, "/");
const chunk = (type, data) => {
  const body = Buffer.concat([Buffer.from(type), data]);
  const len = Buffer.alloc(4), crc = Buffer.alloc(4);
  len.writeUInt32BE(data.length);
  crc.writeUInt32BE(crc32(body));
  return Buffer.concat([len, body, crc]);
};
const W = 64, H = 32;
const ihdr = Buffer.alloc(13);
ihdr.writeUInt32BE(W, 0); ihdr.writeUInt32BE(H, 4); ihdr.set([8, 2, 0, 0, 0], 8);
// R = 4x, G = 8y, B = 50: every pixel says where it is.
const rows = Buffer.concat(Array.from({ length: H }, (_, yy) => Buffer.concat([Buffer.from([0]), Buffer.from(Array.from({ length: W }, (_, xx) => [xx * 4, yy * 8, 50]).flat())])));
writeFileSync(`${dir}/T_Ramp.png`, Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk("IHDR", ihdr), chunk("IDAT", deflateSync(rows)), chunk("IEND", Buffer.alloc(0))]));
await want("import the ramp", "import_files", { files: [{ file: `${dir}/T_Ramp.png` }], folder: R }, false);
const png = `${dir}/out.png`;
await want("pixels at points, a region, and an export", "texture_pixels", { path: `${R}/T_Ramp`, points: [[10, 5], [63, 31]], region: { x: 0, y: 0, w: 2, h: 2 }, exportPng: png }, false,
  /64x32/, /pixel \(10, 5\) = \(40, 40, 50, 255\)/, /pixel \(63, 31\) = \(252, 248, 50, 255\)/, /region 0,0 2x2: mean \(2, 4, 50, 255\)/);
check("the exported PNG is on disk", existsSync(png) && statSync(png).size > 100);
await want("uv points", "texture_pixels", { path: `${R}/T_Ramp`, points: [[1, 1]], uv: true }, false, /pixel \(63, 31\)/);
await want("a point outside is reported", "texture_pixels", { path: `${R}/T_Ramp`, points: [[64, 0]] }, true, /outside the 64x32/);
await want("not a texture", "texture_pixels", { path: S }, true, /not a texture/);
{
  // A render target cleared to a known colour, read through the same tool.
  await py(`import unreal\nrt = unreal.AssetToolsHelpers.get_asset_tools().create_asset('RT_Clear', '${R}', unreal.TextureRenderTarget2D, unreal.TextureRenderTargetFactoryNew())\nrt.set_editor_property('size_x', 16)\nrt.set_editor_property('size_y', 16)\nrt.set_editor_property('render_target_format', unreal.TextureRenderTargetFormat.RTF_RGBA16F)\nrt.set_editor_property('clear_color', unreal.LinearColor(0.25, 0.5, 1.0, 1.0))\nw = unreal.EditorLevelLibrary.get_editor_world()\nunreal.RenderingLibrary.clear_render_target2d(w, rt, unreal.LinearColor(0.25, 0.5, 1.0, 1.0))\nunreal.EditorAssetLibrary.save_loaded_asset(rt)`);
  await sleep(1000);
  await want("a render target reads back its clear colour", "texture_pixels", { path: `${R}/RT_Clear`, points: [[3, 3]] }, false, /render target/, /\(0\.25, 0\.5, 1, 1\)/);
}

// ---------------- abilities and cues ----------------
const tags = ["Ability.P6Dash", "Cooldown.P6Dash", "GameplayCue.P6Hit"];
for (const t of tags) await want(`add tag ${t}`, "gameplay_tags", { action: "add", tag: t }, false);
await want("a cost effect", "gameplay_effect", { action: "write", path: `${R}/GE_Cost`, duration: "instant" }, false, /saved/);
await want("a cooldown effect", "gameplay_effect", { action: "write", path: `${R}/GE_Cool`, duration: 2, grantedTags: ["Cooldown.P6Dash"] }, false, /saved/);
// UE 5.8 validates that a cooldown effect grants a tag; 5.6 does not. Ours passes on both.
await want("create an ability", "gameplay_ability",
  { path: `${R}/GA_Dash`, tags: { AbilityTags: ["Ability.P6Dash"], ActivationBlockedTags: ["Ability.P6Dash"] }, cost: `${R}/GE_Cost`, cooldown: `${R}/GE_Cool`, instancing: "perActor" },
  false, /Written and saved/, /AbilityTags: Ability\.P6Dash/, /CostGameplayEffectClass: GE_Cost/, /CooldownGameplayEffectClass: GE_Cool/, /InstancingPolicy: InstancedPerActor/);
{
  const r = await py(`import unreal\ncdo = unreal.get_default_object(unreal.load_object(None, '${R}/GA_Dash.GA_Dash_C'))\nprint('COST', cdo.get_editor_property('cost_gameplay_effect_class').get_name())\nprint('POL', cdo.get_editor_property('instancing_policy'))`);
  check("Unreal reads the ability's cost and policy the same", /COST GE_Cost_C/.test(r) && /INSTANCED_PER_ACTOR/.test(r), r);
}
await want("an unknown tag is refused, nothing changed", "gameplay_ability", { path: `${R}/GA_Dash`, tags: { AbilityTags: ["Nope.NotATag"] } }, true, /NOT written|Nope\.NotATag/);
await want("dry run on a new ability saves nothing", "gameplay_ability", { path: `${R}/GA_Dry`, instancing: "perExecution", dryRun: true }, false, /Dry run OK/);
{
  const r = await py(`import unreal\nprint('EXISTS', unreal.EditorAssetLibrary.does_asset_exist('${R}/GA_Dry'))`);
  check("the dry-run ability was not made", /EXISTS False/.test(r), r);
}
await want("a cue tag outside GameplayCue. is refused", "gameplay_cue", { action: "write", path: `${R}/GC_Bad`, tag: "Ability.P6Dash" }, true, /under GameplayCue/);
await want("create a static cue notify", "gameplay_cue", { action: "write", path: `${R}/GC_Hit`, tag: "GameplayCue.P6Hit" }, false, /Written and saved/, /GameplayCueTag: GameplayCue\.P6Hit/);
await want("create an actor cue notify", "gameplay_cue", { action: "write", path: `${R}/GC_Loop`, tag: "GameplayCue.P6Hit", kind: "actor" }, false, /Written and saved/);
{
  const r = await py(`import unreal\nfor n in ('GC_Hit','GC_Loop'):\n    c = unreal.load_object(None, '${R}/%s.%s_C' % (n, n))\n    print(n, unreal.SystemLibrary.get_class_display_name(c), c.get_super_class().get_name() if hasattr(c,'get_super_class') else '')`);
  check("the cue notifies exist", /GC_Hit/.test(r) && /GC_Loop/.test(r), r);
}
await want("the cue list shows them and the tag", "gameplay_cue", { action: "list" }, false, /GC_Hit/, /GC_Loop/, /GameplayCue\.P6Hit/);
await want("read a cue", "gameplay_cue", { action: "read", path: `${R}/GC_Hit` }, false, /GameplayCueTag: GameplayCue\.P6Hit/);

// ---------------- EQS ----------------
await want("eqs nodes", "eqs", { action: "nodes", filter: "Grid" }, false, /generator SimpleGrid/);
await want("eqs tests", "eqs", { action: "nodes", filter: "test" }, false, /test Distance/, /test Trace/);
const Q = `${R}/EQS_Near`;
const qtext = `SimpleGrid(GridSize=600, SpaceBetween=(DefaultValue=200), ProjectionData=(TraceMode=None))\n  test Distance(TestPurpose=Score, ScoringEquation=InverseLinear)\n  test Random(TestPurpose=Score)`;
await want("a bad generator is refused", "eqs", { action: "write", path: Q, text: "NotAGenerator\n  test Distance" }, true, /NOT written/, /not a generator/);
await want("dry run of a new query", "eqs", { action: "write", path: Q, text: qtext, dryRun: true }, false, /Dry run OK/, /SimpleGrid/);
{
  const r = await py(`import unreal\nprint('EXISTS', unreal.EditorAssetLibrary.does_asset_exist('${Q}'))`);
  check("the dry run made no query", /EXISTS False/.test(r), r);
}
await want("write the query", "eqs", { action: "write", path: Q, text: qtext }, false, /Written and saved/, /SimpleGrid\(/, /test Distance\(/, /test Random\(TestPurpose=Score\)/);
await want("read it back", "eqs", { action: "read", path: Q }, false, /GridSize=600/, /SpaceBetween=200/, /ScoringEquation=InverseLinear/);
{
  // The editor rebuilds the graph from the options when the query is opened: open it and look at the graph's nodes.
  const r = await py(`import unreal\nq = unreal.load_asset('${Q}')\nunreal.get_editor_subsystem(unreal.AssetEditorSubsystem).open_editor_for_assets([q])\nprint('OPENED', q.get_name())`);
  check("the query opens in its editor", /OPENED EQS_Near/.test(r), r);
  await sleep(2000);
  await want("still reads the same after the editor rebuilt its graph", "eqs", { action: "read", path: Q }, false, /SimpleGrid/, /test Distance/, /test Random\(TestPurpose=Score\)/);
  await py(`import unreal\nunreal.get_editor_subsystem(unreal.AssetEditorSubsystem).close_all_editors_for_asset(unreal.load_asset('${Q}'))`);
}
await want("rewrite with a second option", "eqs", { action: "write", path: Q, text: `${qtext}\nOnCircle(CircleRadius=300)\n  test Distance(TestPurpose=Score)` }, false, /Written and saved/, /OnCircle/);

await py(`import unreal\nunreal.EditorLevelLibrary.new_level('${R}/L_Eqs')\na = unreal.EditorLevelLibrary.spawn_actor_from_class(unreal.Actor, unreal.Vector(1000, 0, 100))\nr = unreal.EditorLevelLibrary.spawn_actor_from_class(unreal.StaticMeshActor, unreal.Vector(0,0,0))\nr.set_actor_label('P6_Ground')\na.set_actor_label('P6_Asker')\nunreal.EditorLevelLibrary.save_current_level()`);
{
  const r = await call("eqs", { action: "run", path: Q, querier: "P6_Asker", world: "editor", max: 3 });
  // Either it runs in the editor world, or it says to use the game; both are honest.
  check("run in the editor level: items near the querier, or a clear 'use the game'", (!r.err && /success, \d+ item/.test(r.t) && /\(1\d{3}|\(\d{3},/.test(r.t)) || /start_pie/.test(r.t), r.t);
  console.log(`     (${r.t.split("\n")[0]})`);
}
{
  // A rewrite after a run: the next run must use the new query, not the copy Unreal prepared the first time.
  const r1 = await call("eqs", { action: "run", path: Q, querier: "P6_Asker", world: "editor", max: 1 });
  await call("eqs", { action: "write", path: Q, text: qtext.replace("GridSize=600", "GridSize=200") });
  const r2 = await call("eqs", { action: "run", path: Q, querier: "P6_Asker", world: "editor", max: 1 });
  check("a rewritten query runs as rewritten (49 items, then 9)", /success, 49 item/.test(r1.t) && /success, 9 item/.test(r2.t), `${r1.t}\n${r2.t}`);
  await call("eqs", { action: "write", path: Q, text: qtext });
}
await want("a querier that is not there", "eqs", { action: "run", path: Q, querier: "Nobody", world: "editor" }, true, /No actor 'Nobody'/);
await call("start_pie", {});
await sleep(6000);
{
  const r = await call("eqs", { action: "run", path: Q, querier: "P6_Asker", world: "game", max: 3, mode: "best" });
  const first = /\(([-\d.]+), ([-\d.]+), ([-\d.]+)\)\s+score/.exec(r.t);
  check("run in the game: the best item is within the grid around the querier", !r.err && /game \(PIE\)/.test(r.t) && first && Math.abs(+first[1] - 1000) <= 700 && Math.abs(+first[2]) <= 700, r.t);
}
await call("stop_pie", {});
await sleep(2000);

// ---------------- clean up ----------------
await py(`import unreal\nunreal.EditorLevelLibrary.new_level('/Temp/P6Untitled')`);
for (const t of tags.reverse()) await call("gameplay_tags", { action: "remove", tag: t });
console.log(failed ? `\n${failed} check(s) FAILED` : "\nall passed");
process.exit(failed ? 1 : 0);
