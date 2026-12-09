// End-to-end check of the stage-production tools through a real MCP client against a live editor.
//   UE_PORT=<port> node Tools/test/manual/stagepack-e2e.mjs --throwaway
// It CREATES AND SWITCHES LEVELS without saving, so run it only on a throwaway project (hence the flag).
// Content goes to /Game/_MCPLab/SP_<time>. Needs `npm run build` first. Exit 1 on any failed check.
import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { TOOL_REGISTRATIONS } from "../../dist/tool-registry.js";
import { uePost } from "../../dist/ue-bridge.js";

if (!process.argv.includes("--throwaway")) {
  console.error("Refusing: this switches levels without saving. Pass --throwaway on a throwaway project.");
  process.exit(2);
}
const server = new McpServer({ name: "e2e", version: "0" });
for (const { register } of TOOL_REGISTRATIONS) register(server);
const [x, y] = InMemoryTransport.createLinkedPair();
await server.connect(x);
const client = new Client({ name: "e2e", version: "0" });
await client.connect(y);

const R = `/Game/_MCPLab/SP_${Date.now()}`;
let failed = 0, passed = 0;
function check(name, ok, detail) {
  ok ? passed++ : failed++;
  console.log(`${ok ? "ok  " : "FAIL"} ${name}${ok ? "" : `\n${detail}`}`);
}
async function call(name, args) {
  const r = await client.callTool({ name, arguments: args }, undefined, { timeout: 300_000 });
  return { t: r.content.filter((c) => c.type === "text").map((c) => c.text).join("\n"), err: !!r.isError };
}
/** Call a tool; expect success/failure and that the text matches every pattern. */
async function want(label, name, args, isErr, ...pats) {
  const r = await call(name, args);
  check(label, r.err === isErr && pats.every((p) => p.test(r.t)), r.t);
  return r.t;
}
async function py(code) {
  const d = await uePost("/api/run-python", { code: `import unreal, os, stat\nR="${R}"\nE=unreal.EditorAssetLibrary\nG=unreal.get_editor_subsystem\nA=G(unreal.EditorActorSubsystem)\nL=G(unreal.LevelEditorSubsystem)\n${code}` });
  if (d.error || d.success === false) throw new Error(`setup python failed: ${d.error ?? d.result} ${d.output ?? ""}`);
  return (d.output ?? "").trim();
}
const file = (p) => `unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_content_dir())+"${p.replace("/Game/", "")}.uasset"`;

console.log("Engine", await py("print(unreal.SystemLibrary.get_engine_version())"), "content", R);

// ---- assets ----
await py(`
E.duplicate_asset("/Engine/BasicShapes/Sphere", R+"/SM_Ball"); E.duplicate_asset("/Engine/BasicShapes/Cube", R+"/SM_Box")
E.duplicate_asset("/Engine/BasicShapes/BasicShapeMaterial", R+"/M_A")
for n in ("SM_Ball","SM_Box"): unreal.load_asset(R+"/"+n).set_material(0, unreal.load_asset(R+"/M_A"))
E.save_directory(R, False, True)`);
// The asset registry notices saved files a moment later.
const settle = () => new Promise((r) => setTimeout(r, 3000));
await settle();
await want("info lists users and dependencies", "asset_ops", { action: "info", paths: [`${R}/M_A`] }, false, /Material/, /used by \(2\).*SM_Ball/);
await want("info on a missing asset fails", "asset_ops", { action: "info", paths: [`${R}/Nope`] }, true, /not found/i);
await want("duplicate", "asset_ops", { action: "duplicate", items: [{ from: `${R}/SM_Box`, to: `${R}/Sub/SM_Box2` }] }, false, /1 of 1 done and saved/);
await want("duplicate onto an existing asset is refused", "asset_ops", { action: "duplicate", items: [{ from: `${R}/SM_Box`, to: `${R}/Sub/SM_Box2` }] }, true, /already exists/);
await want("writing to /Engine is refused", "asset_ops", { action: "duplicate", items: [{ from: `${R}/SM_Box`, to: "/Engine/X" }] }, true, /Refusing/);
await settle();
await want("move dry run", "asset_ops", { action: "move", dryRun: true, items: [{ from: `${R}/M_A`, to: `${R}/Mats/M_B` }] }, false, /Dry run/, /used by 3/);
check("dry run moved nothing", (await py("print(E.does_asset_exist(R+'/M_A'), E.does_asset_exist(R+'/Mats/M_B'))")) === "True False", "asset moved");
// A read-only user = not checked out in Perforce. Unreal would open a blocking dialog, so the tool must refuse.
await py(`os.chmod(${file(`${R}/SM_Ball`)}, stat.S_IREAD)`);
await want("move refused while a user is read-only", "asset_ops", { action: "move", items: [{ from: `${R}/M_A`, to: `${R}/Mats/M_B` }] }, true, /check out first.*SM_Ball/);
await py(`os.chmod(${file(`${R}/SM_Ball`)}, stat.S_IWRITE|stat.S_IREAD)`);
// A closed level that uses the asset leaves a redirector. SM_Box2's old file is put back too, as if a teammate had submitted it.
await py(`
L.new_level(R+"/L_User"); a=A.spawn_actor_from_object(unreal.load_asset(R+"/SM_Box"), unreal.Vector(0,0,0)); a.static_mesh_component.set_material(0, unreal.load_asset(R+"/M_A")); L.save_current_level()
L.new_level(R+"/L_Empty"); f=${file(`${R}/Sub/SM_Box2`)}; OLD=open(f,"rb").read()`);
await settle();
await want("move leaves a redirector for the closed level", "asset_ops", { action: "move", items: [{ from: `${R}/M_A`, to: `${R}/Mats/M_B` }] }, false, /1 of 1 done and saved/, /left a redirector/);
await py(`
unreal.EditorLoadingAndSavingUtils.unload_packages([unreal.load_asset(R+"/Sub/SM_Box2").get_outermost()])
f=${file(`${R}/Sub/SM_Box2`)}; open(f,"wb").write(OLD); unreal.AssetRegistryHelpers.get_asset_registry().scan_files_synchronous([f], True)`);
await settle();
await want("fix_redirectors dry run", "asset_ops", { action: "fix_redirectors", folder: R, dryRun: true }, false, /would resave 3/, /L_User \(level/);
await want("fix_redirectors keeps a redirector a level needs", "asset_ops", { action: "fix_redirectors", folder: R }, true, /resaved 3/, /KEPT/, /L_User \(level: open and save it\)/);
await py(`L.load_level(R+"/L_User"); E.save_loaded_asset(G(unreal.UnrealEditorSubsystem).get_editor_world(), False)`);
await settle();
await want("fix_redirectors after the level is resaved", "asset_ops", { action: "fix_redirectors", folder: R }, false, /1 of 1 redirector\(s\) removed/);
await want("users point at the new path", "asset_ops", { action: "info", paths: [`${R}/Mats/M_B`] }, false, /used by \(4\)/);
await want("validate_assets", "validate_assets", { folder: R }, false, /Checked 5 of 6/, /0 with missing/);
await want("validate_assets on a missing folder fails", "validate_assets", { folder: `${R}/Nope` }, true, /not found/i);

// ---- meshes ----
await want("mesh report", "get_mesh_report", { folder: R, heavyTris: 100 }, false, /3 of 3 static/, /SM_Ball.*heavy, no Nanite or LODs/);
await want("mesh_setup dry run", "mesh_setup", { folder: R, nanite: true, dryRun: true }, false, /3 mesh\(es\) would change/);
await want("mesh_setup nanite + LODs + convex", "mesh_setup", { paths: [`${R}/SM_Ball`], nanite: true, lods: [[1, 1], [0.5, 0.4], [0.2, 0.1]], convex: { hulls: 4, verts: 16 }, save: true },
  false, /1 of 1 mesh/, /3 LOD\(s\), Nanite on \([1-9]\d* tris\), collision 0 simple \+ [1-9]/);
await want("mesh_setup box + complexity", "mesh_setup", { paths: [`${R}/SM_Box`], collision: "box", collisionComplexity: "simple_as_complex" }, false, /1 simple \+ 0 convex \(simple_as_complex\)/);
await want("mesh_setup remove collision", "mesh_setup", { paths: [`${R}/SM_Box`], collision: "none" }, false, /0 simple \+ 0 convex/);
await want("mesh_setup rejects a material", "mesh_setup", { paths: [`${R}/Mats/M_B`], nanite: true }, true, /Not a StaticMesh/);
await want("mesh_setup with nothing to do", "mesh_setup", { folder: R }, true, /nothing to change/);

// ---- levels ----
await py(`
L.new_level(R+"/L_Piece"); a=A.spawn_actor_from_object(unreal.load_asset(R+"/SM_Box"), unreal.Vector(0,0,50)); L.save_current_level()
bp=unreal.AssetToolsHelpers.get_asset_tools().create_asset("BP_Lamp", R, unreal.Blueprint, unreal.BlueprintFactory()); E.save_loaded_asset(bp)`);
await py(`
L.new_level(R+"/L_Stage", True)
box, ball = unreal.load_asset(R+"/SM_Box"), unreal.load_asset(R+"/SM_Ball")
for i in range(3):
    a=A.spawn_actor_from_object(box, unreal.Vector(i*200,10,20), unreal.Rotator(0,30*i,0)); a.set_actor_label("Crate%d"%i); a.set_folder_path("Set/Crates"); a.tags=["crate"]; a.set_actor_scale3d(unreal.Vector(1,2,1+i))
    a.root_component.set_editor_property("mobility", unreal.ComponentMobility.MOVABLE)
k=A.spawn_actor_from_object(ball, unreal.Vector(0,10,200)); k.set_actor_label("Kid"); k.root_component.set_editor_property("mobility", unreal.ComponentMobility.MOVABLE)
r=unreal.AttachmentRule.KEEP_WORLD; k.attach_to_actor([a for a in A.get_all_level_actors() if a.get_actor_label()=="Crate0"][0],"",r,r,r,False)
L.save_current_level()`);
await want("data layer create (runtime)", "data_layers", { action: "create", asset: `${R}/DL_Show`, type: "runtime" }, false, /DL_Show \(runtime\)/);
await want("data layer create (editor)", "data_layers", { action: "create", asset: `${R}/DL_Work` }, false, /DL_Work \(editor\)/);
await want("data layer duplicate name refused", "data_layers", { action: "create", asset: `${R}/DL_Show`, type: "runtime" }, true, /already has/);
await want("data layer add", "data_layers", { action: "add_actors", layer: "DL_Show", match: { tag: "crate" } }, false, /3 of 3 actor\(s\) added/);
await want("data layer remove", "data_layers", { action: "remove_actors", layer: "DL_Show", match: { labels: ["Crate2"] } }, false, /1 of 1 actor\(s\) removed/, /2 actor\(s\): Crate0, Crate1/);
await want("data layer set", "data_layers", { action: "set", layer: "DL_Show", visible: false, initialState: "activated" }, false, /verified/, /hidden,.*starts activated/);
await want("data layer show again", "data_layers", { action: "set", layer: "DL_Show", visible: true }, false, /verified/);
await want("editor layer has no start state", "data_layers", { action: "set", layer: "DL_Work", initialState: "loaded" }, true, /editor layer/);

const snap = `
for a in sorted(A.get_all_level_actors(), key=lambda a:a.get_actor_label()):
    if a.get_actor_label().startswith("Crate"):
        t=a.get_actor_transform(); r=t.rotation.rotator(); print(a.get_actor_label(), a.get_folder_path(), [str(x) for x in a.tags], [round(v,1) for v in (t.translation.x,t.translation.y,t.translation.z,r.yaw,t.scale3d.y,t.scale3d.z)], [c.get_actor_label() for c in a.get_attached_actors()])`;
const before = await py(snap);
await want("replace dry run", "replace_actors", { match: { folder: "Set" }, asset: `${R}/SM_Ball`, dryRun: true }, false, /3 actor\(s\) would become/);
await want("replace mesh in place", "replace_actors", { match: { mesh: `${R}/SM_Box` }, asset: `${R}/SM_Ball` }, false, /3 of 3 actor\(s\) replaced and verified/, /in place/);
check("in-place swap kept everything", (await py(snap)) === before, await py(snap));
await want("replace with a Blueprint", "replace_actors", { match: { tag: "crate" }, asset: `${R}/BP_Lamp` }, false, /3 of 3 actor\(s\) replaced and verified/, /re-bind/);
check("Blueprint swap kept transform, label, folder, tags, children", (await py(snap)) === before, `${before}\n--\n${await py(snap)}`);
await want("Blueprint swap kept data layers", "data_layers", { action: "list" }, false, /DL_Show.*2 actor\(s\): Crate0, Crate1/);
await want("replace with no match fails", "replace_actors", { match: { labels: ["Ghost"] }, asset: `${R}/SM_Box` }, true, /Ghost/);
await want("replace needs a filter", "replace_actors", { match: {}, asset: `${R}/SM_Box` }, true, /at least one/);
await want("replace over limit refused", "replace_actors", { match: { tag: "crate" }, asset: `${R}/SM_Box`, limit: 2 }, true, /over the limit/);

await py(`L.save_current_level(); L.new_level(R+"/L_Plain")`);
await want("data layers need World Partition", "data_layers", { action: "list" }, true, /World Partition/);
await want("level instance place", "level_instances", { action: "place", level: `${R}/L_Piece`, location: [500, 0, 0], rotation: [0, 90, 0], label: "Piece" }, false, /Placed/, /L_Piece at 500, 0, 0, rotation 0, 90, 0, contents 100 x 100 x 100/);
await want("level instance list", "level_instances", { action: "list" }, false, /1 level instance/);
await want("level instance of itself refused", "level_instances", { action: "place", level: `${R}/L_Plain` }, true, /itself/);
// Placing an instance loads the source level; opening that level afterwards must not hit UE's fatal world-leak check.
await py(`L.save_current_level(); assert L.load_level(R+"/L_Piece")`);
await py(`assert L.load_level(R+"/L_Plain")`);
await want("instance survives reopening", "level_instances", { action: "list" }, false, /L_Piece at 500, 0, 0/);

// ---- sequence checks ----
await py(`
def mk(n,end):
    s=unreal.AssetToolsHelpers.get_asset_tools().create_asset(n,R,unreal.LevelSequence,unreal.LevelSequenceFactoryNew()); s.set_display_rate(unreal.FrameRate(24,1)); s.set_playback_start(0); s.set_playback_end(end); return s
T=unreal.MovieSceneTimeUnit
def cam(s,a,b):
    c=s.add_spawnable_from_class(unreal.CineCameraActor); t=s.find_tracks_by_exact_type(unreal.MovieSceneCameraCutTrack); t=t[0] if t else s.add_track(unreal.MovieSceneCameraCutTrack)
    k=t.add_section(); k.set_range(a,b); k.set_camera_binding_id(s.get_binding_id(c)); return k
good=mk("LS_Good",48); cam(good,0,48)
p=A.spawn_actor_from_object(unreal.load_asset(R+"/SM_Ball"),unreal.Vector(0,0,0)); p.set_actor_label("Prop"); b=good.add_possessable(p); t=b.add_track(unreal.MovieScene3DTransformTrack); k=t.add_section(); k.set_range(0,48)
c=k.get_all_channels()[0]; c.add_key(unreal.FrameNumber(0),0.0); c.add_key(unreal.FrameNumber(40),9.0)
bad=mk("LS_Bad",48); cam(bad,0,20); cam(bad,30,48)
g=A.spawn_actor_from_object(unreal.load_asset(R+"/SM_Ball"),unreal.Vector(0,0,0)); b=bad.add_possessable(g); b.set_display_name("Gone"); t=b.add_track(unreal.MovieScene3DTransformTrack); k=t.add_section(); k.set_range(60,80)
c=k.get_all_channels()[0]; c.add_key(unreal.FrameNumber(5),0.0); c.add_key(unreal.FrameNumber(5250),1.0,0.0,T.TICK_RESOLUTION); A.destroy_actor(g)
bad.add_track(unreal.MovieSceneAudioTrack).add_section().set_range(0,10)
m=mk("LS_Master",48); s=m.add_track(unreal.MovieSceneCinematicShotTrack).add_section(); s.set_range(0,48); s.set_sequence(bad)`);
await want("clean sequence passes", "validate_sequence", { sequence: `${R}/LS_Good` }, false, /0 error\(s\), 0 warning\(s\)/);
await want("bad sequence, every planted mistake found", "validate_sequence", { sequence: `${R}/LS_Bad` }, false, /no camera for frames 20-30/, /'Gone' is not in the open level/,
  /never plays/, /has no sound/, /1 key\(s\) between frames/, /less than half a frame/);
await want("shots are checked through the master", "validate_sequence", { sequence: `${R}/LS_Master` }, false, /2 sequence\(s\)/, /no camera for frames 20-30/);
await want("recurse=false stays in the master", "validate_sequence", { sequence: `${R}/LS_Master`, recurse: false }, false, /1 sequence\(s\)/, /0 error/);
await want("not a sequence", "validate_sequence", { sequence: `${R}/SM_Ball` }, true, /not a LevelSequence/);

// ---- performance ----
const thr = "print(unreal.load_object(None,'/Script/UnrealEd.Default__EditorPerformanceSettings').get_editor_property('bThrottleCPUWhenNotForeground'), unreal.SystemLibrary.get_console_variable_int_value('csv.CompressionMode'))";
const t0 = await py(thr);
console.log(await want("perf_capture", "perf_capture", { seconds: 3 }, false, /budget for 30 fps/, /GameThreadTime: avg/));
check("perf_capture restored editor settings", (await py(thr)) === t0, `${t0} -> ${await py(thr)}`);

// ---- source control (off in a fresh project; also run this with UE's Git provider connected) ----
const scOn = (await py("print(unreal.SourceControl.is_enabled())")) === "True";
if (scOn) await want("source control status", "source_control", { action: "status", paths: [`${R}/SM_Ball`] }, false, /1 file\(s\):/);
else await want("source control off is explained", "source_control", { action: "status", paths: [`${R}/SM_Ball`] }, true, /Source control is off/);
await want("changelists need Perforce", "source_control", { action: "changelists" }, true, /need Perforce/);

console.log(`${passed} passed, ${failed} failed`);
await client.close();
await server.close();
process.exitCode = failed ? 1 : 0;
