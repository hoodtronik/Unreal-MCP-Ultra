// Pack 8 through a real MCP client against a live editor: python_job, view_stills, metahuman, fab_library, level_timing and
// the hand check of retarget_animations.
//   UE_PORT=<port> node Tools/test/manual/pack8-e2e.mjs
// Works in an empty project. Optional, else skipped:
//   P8_FAB=1              search the Fab library (UE 5.9, Epic's MCP server on, signed in; installs nothing)
//   P8_MAP=<level>        time this saved level (needs UE_PROJECT_DIR, and UE_EDITOR_CMD for an engine in an unusual place)
//   P8_RETARGET=<source mesh>,<target mesh>,<retargeter>,<clip folder>   a retarget known to be good
// Writes to Saved/ and, for the retarget, to /Game/_MCPLab/P8_<time>. Needs `npm run build`. Exit 1 on any failed check.
import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { readFileSync } from "node:fs";
import { TOOL_REGISTRATIONS } from "../../dist/tool-registry.js";
import { decodePng } from "../../dist/png.js";

// CLAUDE-NOTE: see pack7-e2e.mjs for why the port must be named and must not be the default.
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

let failed = 0;
async function call(name, args) {
  const r = await client.callTool({ name, arguments: args }, undefined, { timeout: 600_000 });
  return { t: r.content.filter((c) => c.type === "text").map((c) => c.text).join("\n"), err: !!r.isError, images: r.content.filter((c) => c.type === "image") };
}
function check(label, ok, detail = "") {
  if (!ok) failed++;
  console.log(`${ok ? "ok  " : "FAIL"} ${label}${ok ? "" : `\n${String(detail).slice(0, 2500)}`}`);
}
async function want(label, name, args, isErr, ...pats) {
  const r = await call(name, args);
  check(label, r.err === isErr && pats.every((p) => p.test(r.t)), r.t);
  return r;
}
const skip = (label, how) => console.log(`skip ${label} (${how})`);

// ---------------- python_job ----------------
await want("a plain job returns its output", "python_job", { action: "start", code: "import unreal\nprint('ver', unreal.SystemLibrary.get_engine_version())", waitSeconds: 60 }, false, /done after/, /ver 5\./);
await want("a wrong script is refused before it starts", "python_job", { action: "start", code: "def steps(:\n    pass" }, true, /SyntaxError/);
await want("an error in a step ends the job with its line", "python_job", { action: "start", waitSeconds: 60, code: "def steps():\n    yield 'one'\n    raise ValueError('on purpose')" }, true,
  /failed after .* 1 step/, /line 3, in steps/, /ValueError: on purpose/);
{
  const t = Date.now();
  const r = await want("starting a blocking script answers at once", "python_job", { action: "start", code: "import time\ntime.sleep(8)\nprint('slept')", waitSeconds: 0 }, false, /Next: python_job/);
  check("... in under 3 s", Date.now() - t < 3000, `${Date.now() - t} ms`);
  const id = r.t.match(/job-\d+-\w+/)?.[0];
  await want("status reads it from disk while the editor is frozen", "python_job", { action: "status", id, waitSeconds: 2 }, false, /running|waiting/);
  await want("and its output afterwards", "python_job", { action: "status", id, waitSeconds: 60 }, false, /done after [789] s/, /slept/);
}
{
  const r = await call("python_job", { action: "start", name: "endless", waitSeconds: 3, code: "import time\ndef steps():\n    i = 0\n    while True:\n        time.sleep(0.02)\n        i += 1\n        yield 'round %d' % i" });
  const id = r.t.match(/job-\d+-\w+/)?.[0];
  await want("the editor answers while a stepped job runs", "run_python", { code: "print('here')" }, false, /here/);
  await want("a stepped job can be cancelled", "python_job", { action: "cancel", id, waitSeconds: 30 }, false, /cancelled after/, /round \d+/);
  await want("the list shows it", "python_job", { action: "list" }, false, new RegExp(id), /endless/);
}
await want("awake lifts the background slow-down and puts it back", "python_job", { action: "start", awake: true, frameMs: 0, waitSeconds: 60,
  code: "import time\ndef steps():\n    t = time.time()\n    for i in range(60): yield\n    return 'fast' if time.time() - t < 6 else 'slow'" }, false, /Progress: fast/);

// ---------------- view_stills ----------------
{
  await call("run_python", { code: `import unreal
w = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
for i, (x, y, s) in enumerate([(0, 0, 2), (600, 300, 1), (-500, 700, 3), (200, -800, 1.5)]):
    a = w.spawn_actor_from_class(unreal.StaticMeshActor, unreal.Vector(x, y, 50 * s))
    a.static_mesh_component.set_static_mesh(unreal.load_asset('/Engine/BasicShapes/' + ('Cube', 'Sphere', 'Cone', 'Cylinder')[i]))
    a.set_actor_scale3d(unreal.Vector(s, s, s)); a.set_actor_label('P8_%d' % i)
a = w.spawn_actor_from_class(unreal.StaticMeshActor, unreal.Vector(0, 0, -5)); a.set_actor_label('P8_floor')
a.static_mesh_component.set_static_mesh(unreal.load_asset('/Engine/BasicShapes/Cube')); a.set_actor_scale3d(unreal.Vector(60, 60, 0.1))
s = w.spawn_actor_from_class(unreal.DirectionalLight, unreal.Vector(0, 0, 500), unreal.Rotator(0, -40, 30)); s.set_actor_label('P8_sun')` });
  const at = (name, px, py) => ({ name, location: { x: px, y: py, z: 250 }, lookAt: { x: 0, y: 0, z: 80 }, fov: 70 });
  const camera = { code: "import unreal\np, r = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_level_viewport_camera_info()\nprint('CAM', [round(v, 1) for v in (p.x, p.y, p.z, r.pitch, r.yaw)])" };
  const before = (await call("run_python", camera)).t;
  const r = await want("four stills larger than the viewport", "view_stills", { folder: "MCPTest", width: 2560, height: 1440, settleSeconds: 2,
    views: [at("a", 1500, 0), at("b", 0, 1500), at("c", -1500, 0), at("d", 0, -1500)] }, false, /4 of 4 still/);
  check("... on one sheet", r.images.length === 1, r.images.length);
  const files = [...r.t.matchAll(/\S+\.png/g)].map((m) => decodePng(readFileSync(m[0])));
  check("... of the size asked for", files.length === 4 && files.every((f) => f.width === 2560 && f.height === 1440), files.map((f) => `${f.width}x${f.height}`));
  const after = (await call("run_python", camera)).t;
  check("the viewport camera is back where it was", before.match(/CAM.*/)?.[0] === after.match(/CAM.*/)?.[0], before + after);
  await call("run_python", { code: "import unreal\nw = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)\n[w.destroy_actor(a) for a in w.get_all_level_actors() if a.get_actor_label().startswith('P8_')]" });
}

// ---------------- metahuman ----------------
await want("rigging needs the user's okay", "metahuman", { action: "finish", characters: ["/Game/Nobody"] }, true, /epicServersOk/);
await want("a missing character, or the plugin being off, is said plainly", "metahuman", { action: "status", characters: ["/Game/Nobody"] }, true, /no such asset|plugin is off/);

// ---------------- fab_library ----------------
if (process.env.P8_FAB) {
  await want("the library can be listed", "fab_library", { action: "search", count: 3 }, false, /https:\/\/www\.fab\.com\/listings\//);
  await want("something that costs money is refused with its page", "fab_library", { action: "install", listingId: "4df27ee6-7a06-4e46-9a83-ab867187dd0b" }, true, /not owned and not free|does not install/);
} else skip("fab_library", "set P8_FAB=1");

// ---------------- retarget: hands ----------------
if (process.env.P8_RETARGET) {
  const [sourceMesh, targetMesh, retargeter, folder] = process.env.P8_RETARGET.split(",");
  await want("a folder of clips, hands included", "retarget_animations", { folder, sourceMesh, targetMesh, retargeter, outFolder: `/Game/_MCPLab/P8_${Date.now()}` }, false, /hands: palm/, /verified/);
} else skip("retarget_animations by folder", "set P8_RETARGET");

// ---------------- level_timing ----------------
await want("a level that does not exist is an error", "level_timing", { map: "L_NoSuchLevel_P8", frames: 200, timeoutSeconds: 90 }, true, /Error/);
if (process.env.P8_MAP) await want("a saved level is timed in stereo", "level_timing", { map: process.env.P8_MAP, stereo: true, parts: 2 }, false, /both eyes/, /Part 2: frame [\d.]+ ms/, /GPU passes: \w+/);
else skip("level_timing", "set P8_MAP");

console.log(failed ? `\n${failed} check(s) FAILED` : "\nall checks passed");
process.exit(failed ? 1 : 0);
