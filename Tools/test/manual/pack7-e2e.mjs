// Pack 7 through a real MCP client against a live editor: upgrade_check, media_plate, curve_table, morph_targets and
// seq_events. Results are checked a second way where Unreal offers one (its own Python API).
//   UE_PORT=<port> node Tools/test/manual/pack7-e2e.mjs
// Optional: P7_MEDIA=<folder with h264_30.mp4 / prores_2997.mov> for the video checks (made with ffmpeg if it is on
// PATH, else those checks are skipped), P7_MORPH_FBX=<skinned FBX with two shape keys "Smile" and "Blink">.
// Content goes to /Game/_MCPLab/P7_<time> and a Media Plate + cube are placed in the open level. Needs `npm run build`
// and the MediaPlate + ImgMedia plugins. Exit 1 on any failed check. Throwaway projects only.
import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { existsSync, mkdirSync, mkdtempSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { execFileSync } from "node:child_process";
import { deflateSync, crc32 } from "node:zlib";
import { TOOL_REGISTRATIONS } from "../../dist/tool-registry.js";

// CLAUDE-NOTE (2026-12-11): this test writes to and saves the project it reaches. Twice a test reached a user's own
// editor on the default port 9847 and saved test assets there, so the port must be named and must not be 9847.
if (!process.env.UE_PORT || process.env.UE_PORT === "9847") {
  console.error("Set UE_PORT to the port of a THROWAWAY editor (not 9847, the default a user's editor takes).");
  process.exit(2);
}

const server = new McpServer({ name: "e2e", version: "0" });
for (const { register } of TOOL_REGISTRATIONS) register(server);
const [x, y] = InMemoryTransport.createLinkedPair();
await server.connect(x);
const client = new Client({ name: "e2e", version: "0" });
await client.connect(y);

const T = Date.now(), R = `/Game/_MCPLab/P7_${T}`;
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

const v58 = /5\.([89]|\d\d)/.test(await py("import unreal\nprint(unreal.SystemLibrary.get_engine_version())"));
console.log(`engine: ${v58 ? "5.8+" : "5.6"}`);

// ---------------- upgrade_check (reads the project files; changes nothing) ----------------
{
  const proj = (await py("import unreal\nprint(unreal.Paths.convert_relative_path_to_full(unreal.Paths.get_project_file_path()))")).match(/\S+\.uproject/)?.[0];
  if (check("found the project file", !!proj, proj)) {
    const r = await call("upgrade_check", { project: proj, to: "5.8", scanAssets: true });
    check("upgrade_check reads the project and both engines", /Upgrade check: /.test(r.t) && /asset file\(s\) read/.test(r.t), r.t);
  }
  await want("upgrade_check on a missing folder is an error", "upgrade_check", { project: "Z:/no/such/project" }, true, /No such project/);
}

// ---------------- media_plate ----------------
const dir = mkdtempSync(join(tmpdir(), "p7-")).replace(/\\/g, "/");
const chunk = (type, data) => {
  const b = Buffer.alloc(12 + data.length);
  b.writeUInt32BE(data.length, 0);
  b.write(type, 4, "latin1");
  data.copy(b, 8);
  b.writeUInt32BE(crc32(Buffer.concat([Buffer.from(type, "latin1"), data])) >>> 0, 8 + data.length);
  return b;
};
const png = (w, h, v) => {
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(w, 0); ihdr.writeUInt32BE(h, 4); ihdr[8] = 8; ihdr[9] = 2;
  const raw = Buffer.alloc((w * 3 + 1) * h, v);
  for (let r = 0; r < h; r++) raw[r * (w * 3 + 1)] = 0;
  return Buffer.concat([Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]), chunk("IHDR", ihdr), chunk("IDAT", deflateSync(raw)), chunk("IEND", Buffer.alloc(0))]);
};
const seq = `${dir}/seq`;
mkdirSync(seq);
for (let i = 1; i <= 12; i++) if (i !== 5) writeFileSync(`${seq}/plate_${String(i).padStart(4, "0")}.png`, png(64, 36, i * 10));
await want("check: a gap in an image sequence is found", "media_plate", { action: "check", file: seq, fps: 30 }, true, /11 PNG frames/, /64x36/, /<- 1 frame number\(s\) missing[^\n]*first: 5/);
await want("check: missing file is an error", "media_plate", { action: "check", file: `${dir}/nope.mp4` }, true);
await want("create needs folder and name", "media_plate", { action: "create", file: seq }, true, /folder and name/);
await want("create: dry run changes nothing", "media_plate", { action: "create", file: seq, folder: R, name: "Seq", fps: 29.97, plate: false, player: true, dryRun: true }, false, /Dry run/);
await want("create: player + texture for an image sequence", "media_plate", { action: "create", file: seq, folder: R, name: "Seq", fps: 29.97, plate: false, player: true }, false,
  /source [^\n]*MS_Seq \(ImgMediaSource\)[^\n]*29\.97 fps/, /texture [^\n]*MT_Seq shows it/);
check("Unreal sees the media source", /True/.test(await py(`import unreal\nprint(unreal.EditorAssetLibrary.does_asset_exist("${R}/MS_Seq"))`)));
await want("create refuses to overwrite without replace", "media_plate", { action: "create", file: seq, folder: R, name: "Seq", plate: false, player: true }, true, /NOT created/);

let media = process.env.P7_MEDIA;
if (!media) {
  try {
    execFileSync("ffmpeg", ["-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=30", "-t", "2", "-pix_fmt", "yuv420p", "-c:v", "libx264", `${dir}/h264_30.mp4`]);
    execFileSync("ffmpeg", ["-v", "error", "-y", "-f", "lavfi", "-i", "testsrc2=size=1280x720:rate=30000/1001", "-t", "1", "-c:v", "prores_ks", "-profile:v", "3", `${dir}/prores_2997.mov`]);
    media = dir;
  } catch {
    console.log("skip video checks: no ffmpeg on PATH and no P7_MEDIA");
  }
}
if (media) {
  await want("check: H.264 at the wall's rate is clean", "media_plate", { action: "check", file: `${media}/h264_30.mp4`, fps: 30 }, false, /H\.264/, /30 fps/, /No problems found for a 30 fps wall/);
  await want("check: 29.97 ProRes on a 30 wall is flagged", "media_plate", { action: "check", file: `${media}/prores_2997.mov`, fps: 30 }, true, /ProRes/, /29\.97/, /AppleProResMedia/);
  const label = `MediaPlate_P7_${T}`;
  await want("create: a Media Plate playing the clip", "media_plate", { action: "create", file: `${media}/h264_30.mp4`, folder: R, name: "Clip", fps: 30, label }, false,
    new RegExp(`Media Plate "${label}"[^\\n]*plays ${R}/MS_Clip`));
  let s;
  for (let i = 0; i < 10; i++) {
    await sleep(1500);
    s = await call("media_plate", { action: "status", label });
    if (!s.err) break;
  }
  check("status: the plate is playing frames of the clip", !s.err && /playing with/.test(s.t) && /\d+x\d+, 30 fps/.test(s.t), s.t);
}
await want("status of a plate that does not exist", "media_plate", { action: "status", label: `NoPlate_${T}` }, true);

// ---------------- curve_table ----------------
const CT = `${R}/CT_Show`;
await want("make a curve table", "create_curve_table", { assetPath: CT }, false);
if (!v58) {
  await want("5.6: curve_table says it needs 5.8", "curve_table", { action: "read", path: CT }, true, /needs UE 5\.8/);
} else {
await want("write rows with their own key times", "curve_table", { action: "write", path: CT, rows: [{ name: "Damage", keys: [[0, 10], [5, 50], [10, 100]] }, { name: "Range", keys: [[0, 1], [2.5, 0.25]] }] }, false,
  /Written and saved/, /Damage: 0=10, 5=50, 10=100/, /Range: 0=1, 2\.5=0\.25/);
await want("removing a row that does not exist changes nothing", "curve_table", { action: "write", path: CT, remove: ["Nope"] }, true, /NOT done/, /Nope does not exist/);
await want("two keys at the same time are refused", "curve_table", { action: "write", path: CT, rows: [{ name: "Bad", keys: [[1, 1], [1, 2]] }] }, true, /same time/);
await want("replace one row and remove another", "curve_table", { action: "write", path: CT, rows: [{ name: "Range", keys: [[0, 2]] }], remove: ["Damage"] }, false, /Range: 0=2/);
{
  const r = await call("curve_table", { action: "read", path: CT });
  check("read back: Damage is gone", !/Damage/.test(r.t) && /Range: 0=2/.test(r.t), r.t);
  const keys = await py(`import unreal\nt=unreal.load_asset("${CT}")\nprint([(k.get_editor_property("time"),k.get_editor_property("value")) for k in unreal.DataTableFunctionLibrary.get_curve_table_keys(t,"Range")])`);
  check("Unreal's own API agrees", /\(0\.0, 2\.0\)/.test(keys), keys);
}
await want("curve_table on a non-table is an error", "curve_table", { action: "read", path: "/Engine/BasicShapes/Cube" }, true, /not a Curve Table/);
}

// ---------------- morph_targets ----------------
const fbx = process.env.P7_MORPH_FBX;
if (fbx && existsSync(fbx)) {
  const imp = await py(`import unreal
t=unreal.AssetImportTask(); t.filename=r"${fbx}"; t.destination_path="${R}"; t.destination_name="SK_Morph"; t.automated=True; t.save=True
o=unreal.FbxImportUI(); o.import_mesh=True; o.import_as_skeletal=True; o.mesh_type_to_import=unreal.FBXImportType.FBXIT_SKELETAL_MESH
o.import_materials=False; o.import_textures=False; o.import_animations=False
o.skeletal_mesh_import_data.set_editor_property("import_morph_targets", True); t.options=o
unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([t]); print(t.imported_object_paths)`);
  const SK = `${R}/SK_Morph`;
  check("imported the morph test mesh", /SK_Morph/.test(imp), imp);
  await want("list morph targets", "morph_targets", { action: "list", path: SK }, false, /2 morph target\(s\)/, /Smile/, /Blink/);
  if (v58) await want("an unknown name changes nothing", "morph_targets", { action: "write", path: SK, rename: { Nope: "X" } }, true, /no morph target Nope/);
  if (!v58) await want("5.6: renaming says it needs 5.8", "morph_targets", { action: "write", path: SK, remove: ["Blink"] }, true, /needs UE 5\.8/);
  else await want("rename one, remove the other", "morph_targets", { action: "write", path: SK, rename: { Smile: "MouthSmile" }, remove: ["Blink"] }, false, /1 morph target/, /MouthSmile/);
  const names = await py(`import unreal\nprint(list(unreal.load_asset("${SK}").get_all_morph_target_names()))`);
  check("Unreal's own API agrees", v58 ? /MouthSmile/.test(names) && !/Blink|'Smile'/.test(names) : /'Smile'/.test(names) && /Blink/.test(names), names);
} else {
  console.log("skip morph checks: set P7_MORPH_FBX to a skinned FBX with shape keys Smile and Blink");
}
await want("morph_targets on a non-mesh is an error", "morph_targets", { action: "list", path: "/Engine/BasicShapes/Cube" }, true);

// ---------------- seq_events ----------------
const LS = `${R}/LS_Events`, cube = `P7Cube_${T}`;
const made = await py(`import unreal
seq=unreal.AssetToolsHelpers.get_asset_tools().create_asset("LS_Events","${R}",unreal.LevelSequence,unreal.LevelSequenceFactoryNew())
seq.set_playback_end(150)
a=unreal.get_editor_subsystem(unreal.EditorActorSubsystem).spawn_actor_from_class(unreal.StaticMeshActor, unreal.Vector(0,300,100))
a.set_actor_label("${cube}")
a.static_mesh_component.set_static_mesh(unreal.load_asset("/Engine/BasicShapes/Cube"))
b=seq.add_possessable(a); b.set_name("${cube}")
unreal.EditorAssetLibrary.save_loaded_asset(seq); print("made", b.get_name())`);
check("made a sequence with the cube bound", /made/.test(made), made);
await want("add needs binding and keys", "seq_events", { action: "add", sequence: LS }, true, /binding and keys/);
await want("unknown binding is refused", "seq_events", { action: "add", sequence: LS, binding: "Nobody", keys: [{ frame: 1, function: "SetActorHiddenInGame" }] }, true, /no binding Nobody/);
await want("unknown function is refused", "seq_events", { action: "add", sequence: LS, binding: cube, keys: [{ frame: 1, function: "NoSuchThing" }] }, true, /no function NoSuchThing/);
await want("hide at 30, show at 90", "seq_events", { action: "add", sequence: LS, binding: cube, keys: [
  { frame: 30, function: "SetActorHiddenInGame", args: { bNewHidden: true } },
  { frame: 90, function: "SetActorHiddenInGame", args: { bNewHidden: false } }] }, false,
  /2 key\(s\) added at frame\(s\) 30, 90, saved/, v58 ? /frame 30: SetActorHiddenInGame\(bNewHidden=true\)/ : /frame 30: \(function name not readable in UE 5\.6\)\(bNewHidden=true\)/, /frame 90: [^\n]*\(bNewHidden=false\)/);
await want("read the event keys", "seq_events", { action: "read", sequence: LS }, false, new RegExp(`${cube} / [^\\n]*2 key\\(s\\)`));
{
  const fn = await py(`import unreal\nseq=unreal.load_asset("${LS}")\nk=seq.get_bindings()[0].get_tracks()[0].get_sections()[0].get_all_channels()[0].get_keys()[0]\nprint(k.get_value().export_text())`);
  check("the event points at a compiled director function", /Function="[^"]*DirectorBP_C:SequenceEvent__ENTRYPOINT/.test(fn), fn);
}

console.log(failed ? `\n${failed} check(s) FAILED` : "\nall passed");
await client.close();
process.exit(failed ? 1 : 0);
