// Pack 5 through a real MCP client against a live editor: import_files, data_table, project_settings, edit_enum,
// physics_asset, nav_query, and with the game running ability_inspect and pie_input.
// Results are checked a second way where Unreal offers one (its own Python API, the .ini file on disk).
//   UE_PORT=<port> node Tools/test/manual/pack5-e2e.mjs
// Content goes to /Game/_MCPLab/P5_<time>. One project setting (GameMapsSettings.bUseSplitscreen) is changed and put
// back. It opens a new level and starts the game. Needs `npm run build` and the GameplayAbilities plugin.
// Exit 1 on any failed check. Throwaway projects only.
import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { mkdtempSync, writeFileSync } from "node:fs";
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

const T = Date.now(), R = `/Game/_MCPLab/P5_${T}`;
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

// ---------------- files to import ----------------
const dir = mkdtempSync(join(tmpdir(), "p5-")).replace(/\\/g, "/");
const chunk = (type, data) => {
  const body = Buffer.concat([Buffer.from(type), data]);
  const len = Buffer.alloc(4), crc = Buffer.alloc(4);
  len.writeUInt32BE(data.length);
  crc.writeUInt32BE(crc32(body));
  return Buffer.concat([len, body, crc]);
};
const ihdr = Buffer.alloc(13);
ihdr.writeUInt32BE(64, 0); ihdr.writeUInt32BE(32, 4); ihdr.set([8, 2, 0, 0, 0], 8);
const rows = Buffer.concat(Array.from({ length: 32 }, () => Buffer.concat([Buffer.from([0]), Buffer.alloc(64 * 3, 120)])));
writeFileSync(`${dir}/T_Swatch.png`, Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk("IHDR", ihdr), chunk("IDAT", deflateSync(rows)), chunk("IEND", Buffer.alloc(0))]));
const pcm = Buffer.alloc(24000 * 2);
for (let i = 0; i < 24000; i++) pcm.writeInt16LE(Math.round(12000 * Math.sin((i * 2 * Math.PI * 440) / 48000)), i * 2);
const head = Buffer.alloc(44);
head.write("RIFF", 0); head.writeUInt32LE(36 + pcm.length, 4); head.write("WAVEfmt ", 8); head.writeUInt32LE(16, 16); head.writeUInt16LE(1, 20); head.writeUInt16LE(1, 22);
head.writeUInt32LE(48000, 24); head.writeUInt32LE(96000, 28); head.writeUInt16LE(2, 32); head.writeUInt16LE(16, 34); head.write("data", 36); head.writeUInt32LE(pcm.length, 40);
writeFileSync(`${dir}/S_Beep.wav`, Buffer.concat([head, pcm]));
writeFileSync(`${dir}/SM_Wedge.obj`, "v 0 0 0\nv 100 0 0\nv 0 100 0\nv 0 0 100\nvt 0 0\nvt 1 0\nvt 0 1\nvt 1 1\nf 1/1 3/3 2/2\nf 1/1 2/2 4/4\nf 1/1 4/4 3/3\nf 2/2 3/3 4/4\n");

const FILES = [{ file: `${dir}/T_Swatch.png` }, { file: `${dir}/S_Beep.wav` }, { file: `${dir}/SM_Wedge.obj`, name: "SM_Wedge" }];
await want("import: refuses when a file is missing, imports nothing", "import_files", { files: [...FILES, { file: `${dir}/nope.png` }], folder: R }, true, /NOT imported/, /nope\.png: no such file/);
check("import: nothing was made by the refused call", /False/.test(await py(`import unreal\nprint(unreal.EditorAssetLibrary.does_asset_exist('${R}/T_Swatch'))`)));
await want("import: dry run", "import_files", { files: FILES, folder: R, dryRun: true }, false, /Dry run/, /T_Swatch/);
await want("import: texture, sound and mesh, measured", "import_files", { files: FILES, folder: R }, false, /T_Swatch \(Texture2D\): 64x32/, /S_Beep \(SoundWave\): 0\.50 s, 1 channels/, /SM_Wedge \(StaticMesh\): \d+ vertices/);
check("import: Unreal's own API sees a 64x32 texture and a mesh on disk",
  /64 32 True/.test(await py(`import unreal\nt=unreal.load_asset('${R}/T_Swatch')\nprint(t.blueprint_get_size_x(), t.blueprint_get_size_y(), unreal.EditorAssetLibrary.does_asset_exist('${R}/SM_Wedge'))`)));
await want("import: refuses to overwrite without replace", "import_files", { files: [FILES[0]], folder: R }, true, /exists already/);
await want("import: replace works", "import_files", { files: [FILES[0]], folder: R, replace: true }, false, /64x32/);

// ---------------- data table ----------------
const DT = `${R}/DT_Tags`;
await want("data table: create with rows", "data_table", { action: "write", path: DT, rowStruct: "/Script/GameplayTags.GameplayTagTableRow",
  rows: [{ name: "A", values: { Tag: "P5.A", DevComment: "first" } }, { name: "B", values: { Tag: "P5.B" } }] }, false, /Created, written and saved/, /A: Tag=P5\.A, DevComment=first/, /2 row/);
await want("data table: refuses an unknown column, changes nothing", "data_table", { action: "write", path: DT, rows: [{ name: "B", values: { DevComment: "x" } }, { name: "C", values: { Nope: 1 } }] }, true, /NOT written/, /no column 'Nope'/);
await want("data table: refuses to remove a row that is not there", "data_table", { action: "write", path: DT, remove: ["Z"] }, true, /row 'Z' does not exist/);
await want("data table: dry run leaves it alone", "data_table", { action: "write", path: DT, rows: [{ name: "B", values: { DevComment: "dry" } }], dryRun: true }, false, /Dry run/);
await want("data table: change one column, remove a row", "data_table", { action: "write", path: DT, rows: [{ name: "B", values: { DevComment: "second" } }], remove: ["A"] }, false, /B: Tag=P5\.B, DevComment=second/, /1 row/);
check("data table: Unreal's own API lists the same rows", /\['B'\]/.test(await py(`import unreal\nprint([str(n) for n in unreal.DataTableFunctionLibrary.get_data_table_row_names(unreal.load_asset('${DT}'))])`)));
await want("data table: read", "data_table", { action: "read", path: DT }, false, /columns: Tag, DevComment/, /B: Tag=P5\.B/);
await want("data table: not a table", "data_table", { action: "read", path: `${R}/T_Swatch` }, true, /not a Data Table/);

// ---------------- project settings ----------------
await want("settings: list by name", "project_settings", { action: "list", filter: "GameMaps" }, false, /GameMapsSettings/, /DefaultEngine\.ini/);
const before = (await want("settings: read", "project_settings", { action: "read", section: "GameMapsSettings", filter: "bUseSplitscreen" }, false, /bUseSplitscreen = (True|False)/)).t;
const was = /bUseSplitscreen = True/.test(before), flip = was ? "False" : "True";
await want("settings: refuses an unknown name and an unreadable value, changes nothing", "project_settings",
  { action: "write", section: "GameMapsSettings", values: { bUseSplitscreen: !was, Nope: 1, TwoPlayerSplitscreenLayout: "Sideways" } }, true, /no setting 'Nope'/, /'Sideways' is not a value/, new RegExp(`bUseSplitscreen = ${was ? "True" : "False"}`));
await want("settings: dry run", "project_settings", { action: "write", section: "GameMapsSettings", values: { bUseSplitscreen: !was }, dryRun: true }, false, /Dry run/, new RegExp(`bUseSplitscreen = ${was ? "True" : "False"}`));
await want("settings: write", "project_settings", { action: "write", section: "GameMapsSettings", values: { bUseSplitscreen: !was } }, false, /read back from the config file/, new RegExp(`bUseSplitscreen = ${flip}`));
check("settings: the .ini file on disk holds the new value",
  new RegExp(`bUseSplitscreen=${flip}`).test(await py(`import unreal\nprint(open(unreal.Paths.project_config_dir() + 'DefaultEngine.ini').read())`)));
await want("settings: put it back", "project_settings", { action: "write", section: "GameMapsSettings", values: { bUseSplitscreen: was } }, false, new RegExp(`bUseSplitscreen = ${was ? "True" : "False"}`));
await want("settings: unknown section", "project_settings", { action: "read", section: "NoSuchSettings" }, true, /not a settings section/);

// ---------------- enum ----------------
const EN = `${R}/E_Team`;
await call("create_enum", { assetPath: EN, values: ["Red", "Blue"] });
await want("enum: read", "edit_enum", { path: EN }, false, /Red, Blue/);
await want("enum: refuses to drop an entry silently", "edit_enum", { path: EN, entries: ["Green", "Crimson"], rename: { Red: "Crimson" } }, true, /leaves out Blue/, /allowRemove/);
await want("enum: after the refusal it is unchanged", "edit_enum", { path: EN }, false, /: Red, Blue$/);
await want("enum: rename, add, reorder", "edit_enum", { path: EN, entries: ["Green", "Crimson", "Blue"], rename: { Red: "Crimson" } }, false, /read back: .*: Green, Crimson, Blue/);
await want("enum: remove with allowRemove", "edit_enum", { path: EN, entries: ["Green", "Crimson"], allowRemove: true }, false, /: Green, Crimson$/);
await want("enum: duplicate name refused", "edit_enum", { path: EN, entries: ["Green", "Green", "Crimson"] }, true, /there twice/);
await want("enum: not an enum", "edit_enum", { path: DT }, true, /not a user-defined enum/);

// ---------------- physics asset ----------------
const MESH = "/Engine/Tutorial/SubEditors/TutorialAssets/Character/TutorialTPP", PA = `${R}/PA_Tutorial`;
await want("physics: create from a skeletal mesh", "physics_asset", { action: "create", path: PA, mesh: MESH }, false, /Created and saved/, /pelvis: Default; capsule/, /spine_01 -> pelvis/);
check("physics: Unreal's own API loads a PhysicsAsset with that constraint",
  /PhysicsAsset True/.test(await py(`import unreal\np=unreal.load_asset('${PA}')\nprint(type(p).__name__, p.get_constraint_by_bone_names('spine_01','pelvis') is not None)`)));
await want("physics: create refuses an existing asset", "physics_asset", { action: "create", path: PA, mesh: MESH }, true, /exists already/);
await want("physics: refuses a bone that is not there and a bad limit, changes nothing", "physics_asset",
  { action: "write", path: PA, bodies: [{ bone: "pelvis", physics: "Kinematic" }, { bone: "nope" }], constraints: [{ child: "spine_01", swing1: 500 }] }, true, /no such bone/, /angle from 0 to 180/);
await want("physics: unchanged after the refusal", "physics_asset", { action: "read", path: PA }, false, /pelvis: Default; capsule/);
await want("physics: change a body and a constraint", "physics_asset", { action: "write", path: PA,
  bodies: [{ bone: "pelvis", physics: "Kinematic", massScale: 2, shapes: [{ type: "box", size: [20, 30, 40] }, { type: "sphere", radius: 9, center: [1, 2, 3] }] }],
  constraints: [{ child: "spine_01", swing1: 15, swing2: "locked", twist: "free" }] }, false, /Written and saved/, /pelvis: Kinematic, mass x2; sphere r=9, box 20x30x40/, /spine_01 -> pelvis: 15°, locked, free/);
const nBodies = Number(/(\d+) bodies/.exec((await call("physics_asset", { action: "read", path: PA })).t)?.[1]);
await want("physics: remove a body", "physics_asset", { action: "write", path: PA, bodies: [{ bone: "spine_03", remove: true }] }, false, new RegExp(`${nBodies - 1} bodies`));
await want("physics: add a body back with a capsule", "physics_asset", { action: "write", path: PA, bodies: [{ bone: "spine_03", shapes: [{ type: "capsule", radius: 12, length: 20 }] }] }, false, new RegExp(`${nBodies} bodies`), /spine_03: Default; capsule r=12 length=20/);

// ---------------- a level with a floor, a wall, navigation and an actor with abilities ----------------
await py(`import unreal
les=unreal.get_editor_subsystem(unreal.LevelEditorSubsystem); eas=unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
les.new_level('${R}/L_Nav')
cube=unreal.load_asset('/Engine/BasicShapes/Cube')
f=eas.spawn_actor_from_object(cube, unreal.Vector(0,0,-50)); f.set_actor_scale3d(unreal.Vector(30,30,1)); f.set_actor_label('Floor')
w=eas.spawn_actor_from_object(cube, unreal.Vector(0,0,100)); w.set_actor_scale3d(unreal.Vector(0.5,16,3)); w.set_actor_label('Wall')
n=eas.spawn_actor_from_class(unreal.NavMeshBoundsVolume, unreal.Vector(0,0,0)); n.set_actor_scale3d(unreal.Vector(20,20,5)); n.set_actor_label('NavBounds')
p=eas.spawn_actor_from_class(unreal.AbilitySystemTestPawn, unreal.Vector(-600,0,100)); p.set_actor_label('GasPawn')
eas.spawn_actor_from_class(unreal.PlayerStart, unreal.Vector(-800,-800,100))
unreal.EditorLoadingAndSavingUtils.save_dirty_packages(True, True)`);
let info = { t: "" };
for (let i = 0; i < 20 && !/nav mesh RecastNavMesh/.test(info.t) || /still building/.test(info.t); i++) { await sleep(1500); info = await call("nav_query", { action: "info" }); }
// The nav mesh is built in the background; on some engines the first tiles arrive seconds after the build flag clears.
for (let i = 0; i < 30 && (await call("nav_query", { action: "project", from: [-600, 0, 20] })).err; i++) {
  if (i === 8) await call("nav_query", { action: "rebuild" });
  await sleep(1500);
}
check("nav: the level has a nav mesh and its bounds", /nav mesh RecastNavMesh/.test(info.t) && /bounds NavBounds: center \(0, 0, 0\), size \(4000, 4000, 1000\)/.test(info.t), info.t);
const path = await want("nav: a path goes round the wall", "nav_query", { action: "path", from: [-600, 0, 0], to: [600, 0, 0] }, false, /Path found: [\d.]+ cm in \d+ points \(straight line 1200 cm\)/);
check("nav: the path is longer than the straight line through the wall", Number(/Path found: ([\d.]+)/.exec(path.t)?.[1]) > 1500, path.t);
await want("nav: no path to a point off the mesh", "nav_query", { action: "path", from: [-600, 0, 0], to: [9000, 0, 0] }, true, /NO path|PARTIAL/);
await want("nav: a point on the floor is walkable", "nav_query", { action: "project", from: [-600, 0, 20] }, false, /is on the nav mesh at \(-600, 0, /);
await want("nav: a point outside is not", "nav_query", { action: "project", from: [9000, 0, 0] }, true, /NOT on the nav mesh/);
await want("nav: random reachable point", "nav_query", { action: "random", from: [-600, 0, 0], radius: 400 }, false, /Reachable point within 400 cm/);

await want("abilities: lists actors with an Ability System Component", "ability_inspect", {}, false, /GasPawn \(AbilitySystemTestPawn\)/);
await want("abilities: asking for the game while it does not run", "ability_inspect", { actor: "GasPawn", world: "game" }, true, /not running/);
await want("input: refused while the game does not run", "pie_input", { action: `${R}/IA_Move` }, true, /not running/);
await want("input: an action to press", "input_setup", { action: "write", actions: [{ path: `${R}/IA_Move`, valueType: "Axis2D" }] }, false, /IA_Move/);

await want("abilities: a 30 second effect to apply", "gameplay_effect", { action: "write", path: `${R}/GE_Slow`, duration: 30 }, false, /30 s/);

// ---------------- the running game ----------------
await call("start_pie", {});
let running = false;
for (let i = 0; i < 30 && !running; i++) { await sleep(1000); running = /True/.test(await py("import unreal\nprint(len(unreal.EditorLevelLibrary.get_pie_worlds(False)) > 0)")); }
if (check("the game started", running)) {
  await sleep(1500);
  await want("abilities: attributes of the live actor", "ability_inspect", { actor: "GasPawn" }, false, /in the game \(PIE\)/, /AbilitySystemTestAttributeSet\.Health = 100/, /abilities \(0\)/);
  await py(`import unreal
w=unreal.EditorLevelLibrary.get_pie_worlds(False)[0]
a=[x for x in unreal.GameplayStatics.get_all_actors_of_class(w, unreal.AbilitySystemTestPawn)][0]
asc=unreal.AbilitySystemLibrary.get_ability_system_component(a)
asc.apply_gameplay_effect_to_self(unreal.load_asset('${R}/GE_Slow').generated_class(), 1.0, asc.make_effect_context())`);
  await want("abilities: an effect applied by Unreal's own API shows up", "ability_inspect", { actor: "GasPawn" }, false, /active effects \(1\)/, /GE_Slow_C: \d+(\.\d+)? s left of 30 s/);
  await want("abilities: unknown actor", "ability_inspect", { actor: "Nobody" }, true, /No actor 'Nobody'/, /GasPawn/);
  await want("nav: asks the running game", "nav_query", { action: "path", from: [-600, 0, 0], to: [600, 0, 0], world: "game" }, false, /Navigation in the game \(PIE\)/, /Path found/);
  await want("input: tap", "pie_input", { action: `${R}/IA_Move`, value: [1, 0.5, 0] }, false, /Tapped at \(1, 0\.5, 0\): IA_Move \(Axis2D\)/);
  await want("input: hold is read back from the game", "pie_input", { action: `${R}/IA_Move`, mode: "hold", value: [1, 0.5, 0] }, false, /The game now reads \(1, 0\.5, 0\)/);
  await want("input: release is read back from the game", "pie_input", { action: `${R}/IA_Move`, mode: "release" }, false, /The game now reads \(0, 0, 0\)/);
  await want("input: not an action", "pie_input", { action: DT }, true, /not an Input Action/);
  await call("stop_pie", {});
  await sleep(2500);
}

console.log(failed ? `${failed} FAILED` : "all passed");
process.exit(failed ? 1 : 0);
