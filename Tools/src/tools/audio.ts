import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { z } from "zod";
import { measureLoudness, parseWav, type Loudness } from "../loudness.js";
import { ensureUE, ueGet, uePost } from "../ue-bridge.js";
import { runPose } from "./posing.js";

// CLAUDE-NOTE (2026-12-10): sound assets and MetaSounds. Reading and changing assets is Python (ue_audio.py), listing
// and reading MetaSound nodes and rendering them to WAV is C++ (BlueprintMCPHandlers_Audio.cpp), loudness is measured
// here from the WAV files. Laying audio on a sequence is seq_audio (master.ts).

const LIB = ["ue_assetops.py", "ue_audio.py"];

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

const db = (v: number | null) => (v === null ? "silent" : v.toFixed(1));

export function describeLoudness(m: Loudness): string {
  if (m.peakDb === null) return "completely silent";
  return `${m.lufs === null ? "too short or quiet for LUFS" : `${db(m.lufs)} LUFS`}, peak ${db(m.peakDb)} dBFS`;
}

/** What is worth a person's attention in one measured sound. Exported for tests. */
export function soundFlags(row: any, m?: Loudness): string[] {
  const out: string[] = [];
  if (m) {
    if (m.peakDb === null) out.push("completely silent");
    if (m.clips) out.push(`clipped in ${m.clips} place(s)`);
    if (m.leadSilence > 0.1 && m.peakDb !== null) out.push(`${m.leadSilence.toFixed(2)} s silence at the start`);
    if (m.tailSilence > 1) out.push(`${m.tailSilence.toFixed(2)} s silence at the end`);
    if (row.state?.volume > 1 && m.peakDb !== null && m.peakDb + 20 * Math.log10(row.state.volume) > 0) out.push(`its volume ${row.state.volume} pushes the peak over 0 dBFS`);
  }
  if (row.state?.volume === 0) out.push("volume is 0");
  return out;
}

/** Volume multiplier that brings a measured sound to the target, and what it does to the peak. Exported for tests. */
export function volumeForTarget(m: Loudness, target: number): { volume: number; peakDb: number } | null {
  if (m.lufs === null || m.peakDb === null) return null;
  const gain = target - m.lufs;
  return { volume: Number((10 ** (gain / 20)).toFixed(4)), peakDb: m.peakDb + gain };
}

async function report(paths: string[], limit: number, measure: boolean) {
  const dir = measure ? mkdtempSync(join(tmpdir(), "bpmcp-audio-")) : undefined;
  try {
    const r = await runPose("sound_report(P['p'], P['n'], P['d'])", { p: paths, n: limit, d: dir?.replace(/\\/g, "/") ?? null }, LIB);
    const measured: Record<string, Loudness> = {}, unmeasured: string[] = [];
    if (r.ok && dir) {
      for (const row of r.rows) {
        try {
          if (row.wav) measured[row.path] = measureLoudness(parseWav(readFileSync(row.wav)));
          else unmeasured.push(`${row.path} (${row.class === "SoundWave" ? "no original audio to export" : row.class})`);
        } catch (e) {
          unmeasured.push(`${row.path} (${(e as Error).message})`);
        }
      }
    }
    return { r, measured, unmeasured };
  } finally {
    if (dir) rmSync(dir, { recursive: true, force: true });
  }
}

// ---------------- MetaSound text helpers ----------------

export type Pin = [string, string];

/** "osc.Audio -> output.Audio". The pin is everything after the first dot, so pin names may hold dots and spaces. */
export function parseWire(w: string): { from: Pin; to: Pin } {
  const ends = w.split("->").map((e) => /^\s*([^.]+)\.(.+?)\s*$/.exec(e));
  if (ends.length !== 2 || !ends[0] || !ends[1]) throw new Error(`"${w}" is not a wire. Write it as node.Pin -> node.Pin`);
  return { from: [ends[0][1], ends[0][2]], to: [ends[1][1], ends[1][2]] };
}

const OUTPUT_ALIAS: Record<string, string> = {
  "UE.OutputFormat.Mono.Audio:0": "Audio", "UE.OutputFormat.Stereo.Audio:0": "Left", "UE.OutputFormat.Stereo.Audio:1": "Right",
  "UE.Source.OneShot.OnFinished": "OnFinished",
};

/**
 * The editor puts an "Input template" node between every graph input and what it feeds, and people add reroutes. Both
 * only pass a value on, so they are shown as the plain wire they stand for.
 */
function withoutPassThrough(d: any): { nodes: any[]; wires: any[] } {
  const pass = new Set(d.nodes.filter((n: any) => /^UE\.(Input\.Template|Reroute\.?)$/.test(n.class)).map((n: any) => n.node));
  const into = new Map(d.wires.filter((w: any) => pass.has(w.to)).map((w: any) => [w.to, w]));
  const wires = d.wires.filter((w: any) => !pass.has(w.to)).flatMap((w: any) => {
    let from = w;
    for (let k = 0; from && pass.has(from.from) && k < 100; k++) from = into.get(from.from);
    return from ? [{ ...w, from: from.from, fromPin: from.fromPin }] : [];
  });
  return { nodes: d.nodes.filter((n: any) => !pass.has(n.node)), wires };
}

/** What differs between the graph asked for and the one read back, whatever the node names. Exported for tests. */
export function metaSoundDiff(want: any, got: any): string[] {
  const out: string[] = [], num = (v: any): any => (typeof v === "number" ? Math.fround(v) : Array.isArray(v) ? v.map(num) : typeof v === "string" && v.startsWith("/") ? v.split(".")[0] : v);
  const classes = (s: any) => new Map<string, string>(s.nodes.map((n: any) => [n.name, n.class]));
  const part = (label: string, f: (s: any) => string[]) => {
    const a = f(want).sort(), b = f(got).sort();
    for (const x of b) { const i = a.indexOf(x); if (i >= 0) a.splice(i, 1); else out.push(`unexpected ${label} ${x}`); }
    out.push(...a.map((x) => `missing ${label} ${x}`));
  };
  part("format", (s) => [`${s.format}${s.oneShot ? ", one shot" : ""}`]);
  part("input", (s) => s.inputs.map((i: any) => JSON.stringify([i.name, i.type, i.type === "Trigger" ? null : num(i.default)])));
  part("node", (s) => s.nodes.map((n: any) => n.class));
  part("value", (s) => s.nodes.flatMap((n: any) => Object.entries(n.values ?? {}).map(([k, v]) => `${n.class}.${k} = ${JSON.stringify(num(v))}`)));
  part("wire", (s) => {
    const c = classes(s);
    return s.wires.map((w: string) => { const { from, to } = parseWire(w); return [from, to].map(([n, p]) => `${c.get(n) ?? n}.${p}`).join(" -> "); });
  });
  return out;
}

/** C++ metasound-spec -> the same shape metasound_build takes, plus what it cannot express. Exported for tests. */
export function metaSoundToSpec(read: any): { spec: any; lost: string[] } {
  const d = { ...read, ...withoutPassThrough(read) };
  const lost: string[] = [], names = new Map<string, string>();
  const pin = new Map<string, string>(); // graph input/output node id -> its name in the spec
  for (const i of d.inputs) pin.set(i.node, i.name === "UE.Source.OnPlay" ? "OnPlay" : i.name);
  for (const o of d.outputs) pin.set(o.node, OUTPUT_ALIAS[o.name] ?? o.name);
  const used = new Set(["input", "output"]);
  const nodes: any[] = [];
  for (const n of d.nodes) {
    if (n.kind === "input" || n.kind === "output") { names.set(n.node, n.kind); continue; }
    const base = (n.class.split(".")[1] ?? n.name).replace(/\W+/g, "") || "node";
    let name = base;
    for (let k = 2; used.has(name); k++) name = `${base}${k}`;
    used.add(name);
    names.set(n.node, name);
    nodes.push({ name, class: n.class, ...(n.major !== 1 ? { major: n.major } : {}), ...(Object.keys(n.values).length ? { values: n.values } : {}) });
    if (n.kind === "other") lost.push(`${name} is a variable or template node`);
  }
  const end = (id: string, p: string) => `${names.get(id) ?? "?"}.${pin.get(id) ?? p}`;
  const stereo = d.outputs.some((o: any) => o.name === "UE.OutputFormat.Stereo.Audio:0"), mono = d.outputs.some((o: any) => o.name === "UE.OutputFormat.Mono.Audio:0");
  if (!stereo && !mono) lost.push("its output format is neither mono nor stereo");
  for (const o of d.outputs) if (!(o.name in OUTPUT_ALIAS)) lost.push(`extra graph output ${o.name}`);
  if (d.pages > 1) lost.push(`it has ${d.pages} pages; only the default one is shown`);
  if (d.preset) lost.push("it is a preset of another MetaSound");
  return {
    lost,
    spec: {
      asset: d.asset.split(".")[0], format: stereo ? "stereo" : "mono", oneShot: d.outputs.some((o: any) => o.name === "UE.Source.OneShot.OnFinished"),
      inputs: d.inputs.filter((i: any) => i.name !== "UE.Source.OnPlay").map((i: any) => ({ name: i.name, type: i.type, default: i.default ?? null })),
      nodes, wires: d.wires.map((w: any) => `${end(w.from, w.fromPin)} -> ${end(w.to, w.toPin)}`),
    },
  };
}

async function renderAndMeasure(sound: string, seconds: number, parameters?: Record<string, unknown>, file?: string) {
  const d = await uePost("/api/render-sound", { sound, seconds, ...(parameters ? { parameters } : {}), ...(file ? { file } : {}) });
  if (d.error) return { lines: [`<- It could not be rendered: ${d.error}`], bad: true };
  const m = measureLoudness(parseWav(readFileSync(d.file)));
  const lines = [`Rendered ${d.seconds.toFixed(2)} s, ${d.channels} channel(s)${d.finished ? ", it ended by itself" : ""}: ${describeLoudness(m)}`, `File: ${d.file}`];
  if (m.peakDb === null) lines.push("<- It makes no sound.");
  if (d.peak > 1.0001) lines.push(`<- It peaks at +${(20 * Math.log10(d.peak)).toFixed(1)} dB over full scale and will distort. Lower its gain.`);
  if (d.invalidSamples) lines.push(`<- ${d.invalidSamples} samples were not valid numbers.`);
  return { lines, bad: m.peakDb === null || d.invalidSamples > 0 };
}

const SETTINGS = {
  looping: z.boolean().optional(),
  volume: z.number().min(0).max(4).optional().describe("Multiplier, 1 = as recorded"),
  pitch: z.number().min(0.125).max(4).optional(),
  priority: z.number().min(0).max(100).optional(),
  soundClass: z.string().optional().describe("Sound Class asset path, \"\" to clear"),
  submix: z.string().optional().describe("Submix asset path, \"\" to clear"),
  attenuation: z.string().optional().describe("Sound Attenuation asset path, \"\" to clear (then it is heard everywhere)"),
  concurrency: z.array(z.string()).optional().describe("Sound Concurrency asset paths, [] to clear"),
  compression: z.string().optional().describe("BinkAudio, ADPCM, PCM, Opus, PlatformSpecific, ..."),
  compressionQuality: z.number().int().min(1).max(100).optional(),
  loading: z.string().optional().describe("Inherited, RetainOnLoad, PrimeOnLoad, LoadOnDemand, ForceInline"),
};

export function registerAudioTools(server: McpServer): void {
  server.tool(
    "audio_report",
    "Audit sound assets in folders: length, channels, size, looping, class, submix, attenuation, and the MEASURED loudness (LUFS, peak) of the audio itself. Flags clipping, silence and sounds far louder or quieter than the rest. Changes nothing.",
    {
      paths: z.array(z.string()).min(1).describe("Sound assets and/or folders (/Game/Audio)"),
      measure: z.boolean().optional().describe("Measure loudness (default true). false is much faster for big folders"),
      limit: z.number().int().min(1).max(1000).optional().describe("Most sounds to look at (default 100)"),
    },
    async ({ paths, measure, limit }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const { r, measured, unmeasured } = await report(paths, limit ?? 100, measure ?? true);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      if (!r.total) return text("No sounds there.");
      const levels = Object.values(measured).map((m) => m.lufs).filter((l): l is number => l !== null).sort((a, b) => a - b);
      const median = levels.length ? levels[Math.floor(levels.length / 2)] : null;
      const lines = [`${r.total} sound(s)${r.total > r.rows.length ? `, showing the first ${r.rows.length}` : ""}${median === null ? "" : `. Loudness ${db(levels[0])} to ${db(levels[levels.length - 1])} LUFS, median ${db(median)}`}`];
      for (const row of r.rows) {
        const m = measured[row.path], s = row.state;
        const flags = soundFlags(row, m);
        if (m?.lufs != null && median !== null && levels.length > 2 && Math.abs(m.lufs - median) > 6) flags.push(`${Math.abs(m.lufs - median).toFixed(1)} LU ${m.lufs > median ? "louder" : "quieter"} than the median`);
        const bits = [
          `${row.class === "SoundWave" ? "" : `${row.class}, `}${row.duration >= 10000 ? "endless" : `${row.duration} s`}${row.channels ? `, ${row.channels} ch` : ""}, ${(row.bytes / 1048576).toFixed(1)} MB`,
          m && describeLoudness(m), s.looping && "looping", s.volume != null && s.volume !== 1 && `volume ${s.volume}`,
          s.soundClass && `class ${s.soundClass}`, s.submix && `submix ${s.submix}`, s.attenuation && `attenuation ${s.attenuation}`,
          s.concurrency?.length && `concurrency ${s.concurrency.join(" ")}`, row.read_only && "read-only",
        ].filter(Boolean);
        lines.push(`${row.path}: ${bits.join(", ")}`, ...flags.map((f) => `  <- ${f}`));
      }
      if (unmeasured.length) lines.push(`Not measured: ${unmeasured.join(", ")}`);
      return text(lines.join("\n"));
    },
  );

  server.tool(
    "audio_setup",
    "Change settings on many sound assets at once, or match their loudness to a target. Every value is checked before anything changes and read back afterwards. Read-only (not checked out) files are skipped and listed. " +
      "Can also create the Sound Class, Submix, Attenuation or Concurrency asset to assign.",
    {
      paths: z.array(z.string()).optional().describe("Sound assets and/or folders"),
      settings: z.object(SETTINGS).strict().optional(),
      targetLufs: z.number().min(-60).max(0).optional().describe("Set each sound's volume so it plays at this loudness, e.g. -23 (broadcast), -16 (speech/web). The audio itself is not changed"),
      create: z.object({
        kind: z.enum(["class", "submix", "attenuation", "concurrency"]),
        path: z.string().describe("New asset, /Game/Audio/SC_Music"),
        parent: z.string().optional().describe("Parent class or submix"),
        falloff: z.number().positive().optional().describe("Attenuation: cm over which it fades out"),
        inner: z.number().positive().optional().describe("Attenuation: cm around the sound at full volume"),
        maxCount: z.number().int().positive().optional().describe("Concurrency: how many may play at once"),
      }).optional(),
      save: z.boolean().optional().describe("Default true"),
      dryRun: z.boolean().optional(),
    },
    async ({ paths, settings, targetLufs, create, save, dryRun }) => {
      const wanted = Object.fromEntries(Object.entries(settings ?? {}).filter(([, v]) => v !== undefined));
      const change = Object.keys(wanted).length > 0 || targetLufs !== undefined;
      if (!create && !change) return text("Error: give settings, targetLufs or create", true);
      if (change && !paths?.length) return text("Error: give the paths of the sounds to change", true);
      if (targetLufs !== undefined && wanted.volume !== undefined) return text("Error: targetLufs sets the volume, so do not give a volume too", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const lines: string[] = [];
      let bad = false;
      if (create && dryRun) lines.push(`Would create ${create.path}`);
      else if (create) {
        const c = await runPose("sound_create(P['k'], P['p'], P['u'], P['f'], P['i'], P['m'])",
          { k: create.kind, p: create.path, u: create.parent ?? null, f: create.falloff ?? null, i: create.inner ?? null, m: create.maxCount ?? null }, LIB);
        if (!c.ok) return text(`Error: ${c.error}`, true);
        const extra = [c.parent && `parent ${c.parent}`, c.falloff != null && `falloff ${c.falloff} cm, inner ${c.inner} cm`, c.max_count != null && `at most ${c.max_count} at once`].filter(Boolean);
        lines.push(`${c.saved ? "Created and saved" : "<- Created but NOT saved"}: ${c.path} (${c.class}${extra.length ? `, ${extra.join(", ")}` : ""})`);
        bad ||= !c.saved;
      }
      if (change) {
        const per: Record<string, any> = {}, notes: string[] = [];
        let targets = paths!;
        if (targetLufs !== undefined) {
          const { r, measured, unmeasured } = await report(paths!, 1000, true);
          if (!r.ok) return text([...lines, `Error: ${r.error}`].join("\n"), true);
          if (r.total > r.rows.length) return text([...lines, `Error: ${r.total} sounds is too many for one loudness pass (1000). Use smaller folders`].join("\n"), true);
          const found: string[] = [];
          for (const [p, m] of Object.entries(measured)) {
            const v = volumeForTarget(m, targetLufs);
            if (!v || v.volume > 4) { notes.push(`<- ${p}: volume left alone (${v ? `it would need ${v.volume}x` : describeLoudness(m)})`); continue; }
            found.push(p);
            per[p] = { volume: v.volume };
            if (v.peakDb > 0) notes.push(`<- ${p}: at ${targetLufs} LUFS its peak reaches +${v.peakDb.toFixed(1)} dBFS and will distort. Use a lower target or limit the source`);
          }
          notes.push(...unmeasured.map((u) => `<- not measured, volume left alone: ${u}`));
          // Without other settings there is nothing to do for the sounds that could not be measured.
          if (!Object.keys(wanted).length) targets = found;
        }
        if (targets.length) {
          const r = await runPose("sound_setup(P['p'], P['s'], P['a'], P['v'], P['d'])", { p: targets, s: wanted, a: per, v: save ?? true, d: dryRun ?? false }, LIB);
          if (!r.ok) return text([...lines, `Error: ${r.error}. No sound was changed.`].join("\n"), true);
          const show = (v: any) => (v === null || v === "" ? "none" : Array.isArray(v) ? v.join(" ") || "none" : String(v));
          lines.push(`${r.rows.length} sound(s)${dryRun ? " (dry run, nothing changed)" : ""}:`);
          for (const row of r.rows) {
            const ask = { ...wanted, ...per[row.path] } as Record<string, any>;
            const what = Object.keys(row.before).map((k) => `${k} ${show(row.before[k])} -> ${show(dryRun ? ask[k] : row.after[k])}`).join(", ");
            if (row.read_only) { lines.push(`<- ${row.path}: read-only, check it out first${dryRun ? "" : ". SKIPPED"}`); bad ||= !dryRun; continue; }
            const state = dryRun ? "" : row.wrong.length ? `<- NOT applied (${row.wrong.join(", ")}): ` : save === false ? "not saved: " : row.saved ? "" : "<- changed but NOT SAVED: ";
            bad ||= !dryRun && (row.wrong.length > 0 || (save !== false && !row.saved));
            lines.push(`${state}${row.path}: ${what}`);
          }
        } else lines.push("No sounds to change.");
        lines.push(...notes);
      }
      return text(lines.join("\n"), bad);
    },
  );

  server.tool(
    "metasound_nodes",
    "Search the MetaSound node classes this editor has (oscillators, filters, envelopes, wave players, triggers, maths...). Gives the class name and exact pin names metasound_build needs.",
    {
      query: z.string().describe("Words that must all match the name, title, category or keywords: 'sine', 'wave player mono', 'envelope'"),
      limit: z.number().int().min(1).max(200).optional().describe("Default 12"),
    },
    async ({ query, limit }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const d = await ueGet("/api/metasound-nodes", { query, pins: "true" });
      if (d.error) return text(`Error: ${d.error}`, true);
      if (!d.nodes.length) return text(`No node class matches "${query}".`);
      const shown = d.nodes.slice(0, limit ?? 12);
      const pin = (p: any) => `${p.name}: ${p.type}${p.default !== undefined && p.default !== null && p.type !== "Trigger" && p.type !== "Audio" ? ` = ${JSON.stringify(p.default)}` : ""}`;
      return text([
        `${d.nodes.length} match(es)${shown.length < d.nodes.length ? `, showing ${shown.length}` : ""}`,
        ...shown.map((n: any) => [
          `${n.class}${n.major !== 1 ? ` (major ${n.major})` : ""}  [${n.category}] ${n.title}`,
          ...(n.description ? [`  ${n.description.split("\n")[0]}`] : []),
          `  in:  ${n.inputs.map(pin).join(", ") || "-"}`, `  out: ${n.outputs.map(pin).join(", ") || "-"}`,
        ].join("\n")),
      ].join("\n"));
    },
  );

  server.tool(
    "metasound_read",
    "Read a MetaSound as the same JSON metasound_build takes: inputs, nodes with their values, and wires.",
    { asset: z.string().describe("MetaSound asset path") },
    async ({ asset }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const d = await ueGet("/api/metasound-spec", { asset });
      if (d.error) return text(`Error: ${d.error}`, true);
      const { spec, lost } = metaSoundToSpec(d);
      const list = (l: any[]) => (l.length ? `[\n${l.map((x) => `    ${JSON.stringify(x)}`).join(",\n")}\n  ]` : "[]");
      return text([
        `${d.class} ${spec.asset}`, ...lost.map((l) => `<- metasound_build cannot recreate this one: ${l}`),
        `{\n  "asset": ${JSON.stringify(spec.asset)}, "format": "${spec.format}", "oneShot": ${spec.oneShot},\n  "inputs": ${list(spec.inputs)},\n  "nodes": ${list(spec.nodes)},\n  "wires": ${list(spec.wires)}\n}`,
      ].join("\n"));
    },
  );

  server.tool(
    "metasound_build",
    "Build a MetaSound Source (procedural sound) from a list of nodes and wires, all or nothing, then render it to a WAV and measure it, so you know it really makes sound. Find nodes and pin names with metasound_nodes.\n" +
      'Example, a 1 s beep: nodes [{"name":"osc","class":"UE.Sine.Audio","values":{"Frequency":440}}], wires ["osc.Audio -> output.Audio"].\n' +
      "Built-in ends: input.OnPlay (trigger), output.Audio (mono) or output.Left / output.Right (stereo), output.OnFinished (oneShot: trigger it to end the sound). Your own inputs are input.<name>.",
    {
      asset: z.string().describe("Asset path, /Game/Audio/MS_Beep"),
      format: z.enum(["mono", "stereo"]).optional().describe("Default mono"),
      oneShot: z.boolean().optional().describe("true: it ends when output.OnFinished is triggered. false (default): it plays until stopped"),
      inputs: z.array(z.object({
        name: z.string(), type: z.string().describe("Float, Int32, Bool, Trigger, String, Time, Audio, WaveAsset, or any of these + ':Array'"),
        default: z.any().describe("Default value. WaveAsset: a Sound Wave path. Trigger: true or false"),
      })).optional().describe("Parameters that Blueprints and Sequencer can set while it plays"),
      nodes: z.array(z.object({
        name: z.string().regex(/^\w+$/).describe("Your name for it, used in wires"), class: z.string(), major: z.number().int().optional().describe("Major version when not 1"),
        values: z.record(z.string(), z.any()).optional().describe("Values for unwired input pins"),
      })).min(1),
      wires: z.array(z.string()).min(1).describe('"node.Pin -> node.Pin", exact pin names, spaces allowed'),
      overwrite: z.boolean().optional().describe("Replace the graph of an existing MetaSound Source; what uses it keeps working. Not undoable, and its editor is closed"),
      dryRun: z.boolean().optional().describe("Check nodes, values and wires, create nothing"),
      seconds: z.number().positive().max(600).optional().describe("Seconds to render for the check (default 3)"),
    },
    async (a) => {
      let wires;
      try {
        wires = a.wires.map(parseWire);
      } catch (e) {
        return text(`NOT built: ${(e as Error).message}`, true);
      }
      const err = await ensureUE();
      if (err) return text(err, true);
      const spec = { asset: a.asset, format: a.format ?? "mono", oneShot: a.oneShot ?? false, inputs: (a.inputs ?? []).map((i) => ({ ...i, default: i.default ?? null })), nodes: a.nodes, wires, overwrite: a.overwrite ?? false };
      const r = await runPose("metasound_build(P['s'], P['d'])", { s: spec, d: a.dryRun ?? false }, LIB);
      if (!r.ok) return text(`Error: ${r.error}`, true);
      if (r.problems.length) return text(["NOT built, nothing was changed:", ...r.problems.map((p: string) => `  <- ${p}`)].join("\n"), true);
      if (a.dryRun) return text("Dry run OK: every node, value and wire was accepted. Nothing was created.");
      // Read the saved asset back: what counts is what it holds, not what the builder said.
      const back = await ueGet("/api/metasound-spec", { asset: r.path });
      const wrong = back.error ? [back.error] : metaSoundDiff({ ...spec, wires: a.wires }, metaSoundToSpec(back).spec);
      const ok = r.saved && !wrong.length;
      const sound = await renderAndMeasure(r.path, a.seconds ?? 3);
      return text([
        ok ? `Built and saved ${r.path}: ${a.nodes.length} node(s), ${a.wires.length} wire(s).`
          : `<- ${r.path}: ${r.saved ? "" : "NOT SAVED. "}${wrong.length ? `it does not hold what was asked: ${wrong.join("; ")}` : ""}`,
        ...sound.lines,
      ].join("\n"), !ok || sound.bad);
    },
  );

  server.tool(
    "sound_render",
    "Render a MetaSound Source to a WAV file without playing it, optionally with parameter values, and measure its loudness. Faster than real time. (For Sound Waves use audio_report.)",
    {
      sound: z.string().describe("MetaSound Source path"),
      seconds: z.number().positive().max(600).optional().describe("Default 5"),
      parameters: z.record(z.string(), z.union([z.number(), z.boolean(), z.string()])).optional().describe("Values for its inputs"),
      file: z.string().optional().describe("Absolute .wav path (default: the project's Saved/BlueprintMCP/Audio)"),
    },
    async ({ sound, seconds, parameters, file }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const r = await renderAndMeasure(sound, seconds ?? 5, parameters, file);
      return text(r.lines.join("\n"), r.bad);
    },
  );
}
