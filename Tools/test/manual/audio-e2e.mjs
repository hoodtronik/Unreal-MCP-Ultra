// audio_report, audio_setup, metasound_* and sound_render through a real MCP client against a live editor.
//   UE_PORT=<port> node Tools/test/manual/audio-e2e.mjs
// Makes its own WAV files, so every expected number is known. Content: /Game/_MCPLab/AU_<time>. Exit 1 on a failed check.
import { chmodSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { TOOL_REGISTRATIONS } from "../../dist/tool-registry.js";
import { measureLoudness, parseWav } from "../../dist/loudness.js";

const server = new McpServer({ name: "e2e", version: "0" });
for (const { register } of TOOL_REGISTRATIONS) register(server);
const [x, y] = InMemoryTransport.createLinkedPair();
await server.connect(x);
const client = new Client({ name: "e2e", version: "0" });
await client.connect(y);

const R = `/Game/_MCPLab/AU_${Date.now()}`, dir = mkdtempSync(join(tmpdir(), "bpmcp-au-"));
let failed = 0;
async function call(name, args) {
  const r = await client.callTool({ name, arguments: args }, undefined, { timeout: 300_000 });
  return { t: r.content.filter((c) => c.type === "text").map((c) => c.text).join("\n"), err: !!r.isError };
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
const py = async (code) => (await call("run_python", { code })).t;
/** Dominant frequency by counting upward zero crossings. */
const hz = ({ rate, channels: [c] }, from = 0.2, to = 0.9) => {
  let n = 0;
  const a = Math.floor(rate * from), b = Math.floor(rate * to);
  for (let i = a + 1; i < b; i++) if (c[i - 1] < 0 && c[i] >= 0) n++;
  return n / (to - from);
};
const wavOf = (t) => parseWav(readFileSync(/File: (.+)/.exec(t)[1].trim()));

function wav(name, seconds, fn) {
  const n = 48000 * seconds, b = Buffer.alloc(44 + n * 2);
  b.write("RIFF", 0); b.writeUInt32LE(36 + n * 2, 4); b.write("WAVEfmt ", 8); b.writeUInt32LE(16, 16); b.writeUInt16LE(1, 20); b.writeUInt16LE(1, 22);
  b.writeUInt32LE(48000, 24); b.writeUInt32LE(96000, 28); b.writeUInt16LE(2, 32); b.writeUInt16LE(16, 34); b.write("data", 36); b.writeUInt32LE(n * 2, 40);
  for (let i = 0; i < n; i++) b.writeInt16LE(Math.round(Math.max(-1, Math.min(1, fn(i / 48000))) * 32767), 44 + i * 2);
  writeFileSync(join(dir, `${name}.wav`), b);
}
const tone = (g) => (t) => g * Math.sin(2 * Math.PI * 997 * t);
wav("S_Quiet", 3, tone(0.1));   // -23.0 LUFS
wav("S_Loud", 3, tone(0.5));    // -9.0 LUFS
wav("S_Clipped", 3, tone(3));
wav("S_Late", 3, (t) => (t < 1 ? 0 : tone(0.1)(t)));
wav("S_Silent", 1, () => 0);
console.log((await py(`import unreal, glob
for f in glob.glob(r'${dir.replace(/\\/g, "/")}/*.wav'):
    t = unreal.AssetImportTask()
    t.set_editor_properties({'filename': f, 'destination_path': '${R}', 'automated': True, 'save': True})
    unreal.AssetToolsHelpers.get_asset_tools().import_asset_tasks([t])
print(len(unreal.EditorAssetLibrary.list_assets('${R}')))`)).slice(0, 200));

// ---- report ----
await want("report measures the known levels", "audio_report", { paths: [R] }, false,
  /5 sound\(s\)/, /S_Quiet: 3 s, 1 ch.*-23\.\d LUFS, peak -20\.0/, /S_Loud: .*-9\.\d LUFS, peak -6\.0/, /S_Clipped.*\n  <- clipped in \d+/, /S_Late.*\n  <- 1\.00 s silence at the start/, /S_Silent.*\n  <- completely silent/);
await want("report without measuring", "audio_report", { paths: [`${R}/S_Quiet`], measure: false }, false, /^1 sound\(s\)\n(?!.*LUFS)/);
await want("report on a missing path", "audio_report", { paths: ["/Game/Nope"] }, true, /No such asset or folder/);

// ---- setup ----
for (const [c, p] of [[{ kind: "class", path: `${R}/SC_All` }, /Created and saved/], [{ kind: "class", path: `${R}/SC_Music`, parent: `${R}/SC_All` }, /parent .*SC_All/],
  [{ kind: "submix", path: `${R}/SM_Main` }, /SoundSubmix/], [{ kind: "submix", path: `${R}/SM_Child`, parent: `${R}/SM_Main` }, /parent .*SM_Main/],
  [{ kind: "attenuation", path: `${R}/SA_Room`, falloff: 2500, inner: 300 }, /falloff 2500.* inner 300/], [{ kind: "concurrency", path: `${R}/CO_Few`, maxCount: 3 }, /at most 3/]])
  await want(`create ${c.path.split("/").pop()}`, "audio_setup", { create: c }, false, p);
await want("create refuses an existing name", "audio_setup", { create: { kind: "class", path: `${R}/SC_All` } }, true, /Already exists/);
const ALL = { looping: true, pitch: 1.5, priority: 7, soundClass: `${R}/SC_Music`, submix: `${R}/SM_Child`, attenuation: `${R}/SA_Room`, concurrency: [`${R}/CO_Few`], compression: "ADPCM", compressionQuality: 70, loading: "RetainOnLoad" };
await want("dry run", "audio_setup", { paths: [`${R}/S_Quiet`], settings: ALL, dryRun: true }, false, /dry run/, /looping false -> true/);
await want("... changed nothing", "audio_report", { paths: [`${R}/S_Quiet`], measure: false }, false, /^(?!.*looping)[^]*$/);
await want("every setting at once", "audio_setup", { paths: [`${R}/S_Quiet`, `${R}/S_Loud`], settings: ALL }, false, /2 sound\(s\)/, /pitch 1 -> 1\.5/, /compression \w+ -> ADPCM/, /loading \w+ -> RETAIN_ON_LOAD/, /^(?!<-)[^]*$/);
await want("report shows them", "audio_report", { paths: [`${R}/S_Loud`], measure: false }, false, /looping.*class .*SC_Music.*submix .*SM_Child.*attenuation .*SA_Room.*concurrency .*CO_Few/);
await want("clearing references", "audio_setup", { paths: [`${R}/S_Loud`], settings: { soundClass: "", attenuation: "", concurrency: [] } }, false, /soundClass .*SC_Music -> none/, /concurrency .*CO_Few -> none/);
await want("a wrong asset type changes nothing", "audio_setup", { paths: [R], settings: { looping: true, submix: `${R}/SC_All` } }, true, /is a SoundClass/, /No sound was changed/);
await want("a wrong enum lists the choices", "audio_setup", { paths: [`${R}/S_Loud`], settings: { loading: "Sometimes" } }, true, /RETAIN_ON_LOAD/);
await want("match loudness", "audio_setup", { paths: [R], targetLufs: -20 }, false, /S_Quiet: volume 1 -> 1\.4/, /S_Loud: volume 1 -> 0\.28/, /<- .*S_Silent: volume left alone/);
await want("a target that would distort is flagged", "audio_setup", { paths: [`${R}/S_Quiet`], targetLufs: -2, dryRun: true }, false, /will distort|left alone/);
const file = (await py(`import unreal\nprint('F=' + unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_content_dir()) + '${R.slice(6)}/S_Late.uasset')`)).match(/F=(.+?\.uasset)/)[1];
chmodSync(file, 0o444);
await want("a read-only file is skipped, not forced", "audio_setup", { paths: [`${R}/S_Late`], settings: { pitch: 0.5 } }, true, /read-only, check it out first\. SKIPPED/);
chmodSync(file, 0o666);

// ---- MetaSound ----
await want("node search", "metasound_nodes", { query: "sine" }, false, /UE\.Sine\.Audio/, /Frequency: Float = 440/);
await want("node search, nothing", "metasound_nodes", { query: "zzzz" }, false, /No node class/);
const beep = { asset: `${R}/MS_Tone`, inputs: [{ name: "Pitch", type: "Float", default: 500 }], nodes: [{ name: "osc", class: "UE.Sine.Audio" }], wires: ["input.Pitch -> osc.Frequency", "osc.Audio -> output.Audio"] };
let r = await want("build a tone", "metasound_build", { ...beep, seconds: 1 }, false, /Built and saved .*1 node\(s\), 2 wire\(s\)/, /Rendered 1\.00 s, 1 channel/);
check("it really is 500 Hz", Math.abs(hz(wavOf(r.t)) - 500) < 3, hz(wavOf(r.t)));
check("and sounds from the first moment", measureLoudness(wavOf(r.t)).leadSilence < 0.03, measureLoudness(wavOf(r.t)).leadSilence);
r = await want("render with a parameter", "sound_render", { sound: beep.asset, seconds: 1, parameters: { Pitch: 1200 } }, false, /Rendered 1\.00 s/);
check("the parameter is heard: 1200 Hz", Math.abs(hz(wavOf(r.t)) - 1200) < 3, hz(wavOf(r.t)));
await want("it will not overwrite by accident", "metasound_build", beep, true, /Already exists/);
r = await want("overwrite when asked", "metasound_build", { ...beep, overwrite: true, seconds: 1, inputs: [{ ...beep.inputs[0], default: 800 }] }, false, /Built and saved/);
await want("... and is what it holds", "metasound_read", { asset: beep.asset }, false, /"default":800/);
check("the new graph is what plays: 800 Hz", Math.abs(hz(wavOf(r.t)) - 800) < 3, hz(wavOf(r.t)));
// with its editor open, twice, and opened again afterwards
const open = () => py(`import unreal\nunreal.get_editor_subsystem(unreal.AssetEditorSubsystem).open_editor_for_assets([unreal.load_asset('${beep.asset}')])`);
for (const f of [600, 700]) {
  await open();
  r = await want(`overwrite with its editor open (${f} Hz)`, "metasound_build", { ...beep, overwrite: true, seconds: 1, inputs: [{ ...beep.inputs[0], default: f }] }, false, /Built and saved/);
  check("... plays the new graph", Math.abs(hz(wavOf(r.t)) - f) < 3, r.t);
}
await open();
await want("... still the same after opening it", "metasound_read", { asset: beep.asset }, false, /"default":700/, /^(?!.*<-)/);
await want("mistakes are all listed and nothing is made", "metasound_build", {
  asset: `${R}/MS_Bad`, nodes: [{ name: "a", class: "UE.Nope.Audio" }, { name: "b", class: "UE.Sine.Audio", values: { Freq: 1, Frequency: "high" } }], wires: ["b.Out -> output.Audio", "b.Audio -> output.Left"],
}, true, /no node class 'UE\.Nope\.Audio'/, /no input 'Freq'.*Frequency/, /'high' is not a value of type Float/, /b has no output 'Out'/, /silent/);
await want("... really nothing", "metasound_read", { asset: `${R}/MS_Bad` }, true, /not found/);
await want("a type mismatch is refused", "metasound_build", { ...beep, asset: `${R}/MS_Bad`, wires: ["input.OnPlay -> osc.Frequency", "osc.Audio -> output.Audio"] }, true, /Unreal refused it/);
await want("dry run", "metasound_build", { ...beep, asset: `${R}/MS_Dry`, dryRun: true }, false, /Dry run OK/);
await want("... makes nothing", "metasound_read", { asset: `${R}/MS_Dry` }, true, /not found/);
r = await want("wave player, one shot, stereo", "metasound_nodes", { query: "wave player mono" }, false, /UE\.Wave Player\.Mono/);
r = await want("play a wave and end", "metasound_build", {
  asset: `${R}/MS_Wave`, format: "stereo", oneShot: true, seconds: 10, inputs: [{ name: "Wave", type: "WaveAsset", default: `${R}/S_Loud` }],
  nodes: [{ name: "p", class: "UE.Wave Player.Mono" }],
  wires: ["input.OnPlay -> p.Play", "input.Wave -> p.Wave Asset", "p.Out Mono -> output.Left", "p.Out Mono -> output.Right", "p.On Finished -> output.OnFinished"],
}, false, /Built and saved/, /2 channel\(s\), it ended by itself/);
check("it plays the 997 Hz wave for about 3 s", Math.abs(hz(wavOf(r.t)) - 997) < 3 && Math.abs(wavOf(r.t).channels[0].length / 48000 - 3) < 0.2, `${hz(wavOf(r.t))} ${wavOf(r.t).channels[0].length / 48000}`);
// what metasound_read prints builds the same sound
for (const a of ["MS_Tone", "MS_Wave"]) {
  const t = (await call("metasound_read", { asset: `${R}/${a}` })).t;
  const spec = JSON.parse(t.slice(t.indexOf("{")));
  await want(`rebuild ${a} from its own text`, "metasound_build", { ...spec, asset: `${R}/${a}_Copy`, seconds: 1 }, false, /Built and saved/);
  const u = (await call("metasound_read", { asset: `${R}/${a}_Copy` })).t;
  const b = JSON.parse(u.slice(u.indexOf("{")));
  const key = (s) => JSON.stringify([s.format, s.oneShot, s.inputs, s.nodes, [...s.wires].sort()]);
  check("... and it reads the same", key(b) === key(spec), `${key(spec)}\n${key(b)}`);
}
await want("rendering a plain wave is refused clearly", "sound_render", { sound: `${R}/S_Loud` }, true, /does not generate its own audio/);

rmSync(dir, { recursive: true, force: true });
console.log(failed ? `${failed} FAILED` : "all passed");
process.exit(failed ? 1 : 0);
