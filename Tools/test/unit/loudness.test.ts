import { describe, it, expect } from "vitest";
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { measureLoudness, parseWav, type Loudness } from "../../src/loudness.js";
import { metaSoundToSpec, parseWire, soundFlags, volumeForTarget } from "../../src/tools/audio.js";

const sine = (rate: number, seconds: number, gain: number, hz = 997) => Float32Array.from({ length: rate * seconds }, (_, i) => gain * Math.sin((2 * Math.PI * hz * i) / rate));

describe("loudness", () => {
  it("meets the BS.1770 reference: a 0 dBFS 997 Hz sine in one channel is -3.01 LUFS", () => {
    for (const rate of [44100, 48000, 96000]) {
      expect(measureLoudness({ rate, channels: [sine(rate, 5, 1)] }).lufs).toBeCloseTo(-3.01, 1);
      expect(measureLoudness({ rate, channels: [sine(rate, 5, 0.1), sine(rate, 5, 0.1)] }).lufs).toBeCloseTo(-20, 1);
    }
  });

  it("gates silence out, and finds silence and clipping", () => {
    const x = new Float32Array(48000 * 10);
    x.set(sine(48000, 4, 0.1), 48000 * 2);
    const m = measureLoudness({ rate: 48000, channels: [x] });
    expect(m.lufs).toBeGreaterThan(-23.6);
    expect(m.leadSilence).toBeCloseTo(2, 2);
    expect(m.tailSilence).toBeCloseTo(4, 2);
    expect(m.clips).toBe(0);
    expect(measureLoudness({ rate: 48000, channels: [sine(48000, 1, 2).map((v) => Math.max(-1, Math.min(1, v)))] }).clips).toBeGreaterThan(100);
    expect(measureLoudness({ rate: 48000, channels: [new Float32Array(48000)] })).toMatchObject({ lufs: null, peakDb: null });
  });

  const ffmpeg = spawnSync("ffmpeg", ["-version"]).status === 0;
  it.skipIf(!ffmpeg)("agrees with ffmpeg's ebur128 in every WAV format", () => {
    const dir = mkdtempSync(join(tmpdir(), "bpmcp-lufs-"));
    try {
      for (const [source, codec, rate, ch] of [
        ["anoisesrc=d=6:c=pink:a=0.3:seed=1", "pcm_s16le", 44100, 2],
        ["aevalsrc='0.4*sin(220*2*PI*t)*gt(sin(t),0)|0.2*sin(3000*2*PI*t)':d=8", "pcm_s24le", 48000, 2],
        ["anoisesrc=d=5:c=brown:a=0.5:seed=2", "pcm_f32le", 48000, 1],
        ["anoisesrc=d=5:c=white:a=0.1:seed=3", "pcm_s32le", 22050, 1],
      ] as const) {
        const f = join(dir, `${codec}.wav`);
        expect(spawnSync("ffmpeg", ["-y", "-f", "lavfi", "-i", source, "-ar", `${rate}`, "-ac", `${ch}`, "-c:a", codec, f]).status).toBe(0);
        const log = spawnSync("ffmpeg", ["-nostats", "-i", f, "-af", "ebur128", "-f", "null", "-"]).stderr.toString();
        const theirs = Number(/Integrated loudness:\s+I:\s+(-?[\d.]+) LUFS/.exec(log)![1]);
        expect(Math.abs(measureLoudness(parseWav(readFileSync(f))).lufs! - theirs), `${codec}: ${theirs}`).toBeLessThan(0.15);
      }
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });

  it("refuses what is not a WAV", () => expect(() => parseWav(Buffer.from("hello, this is text"))).toThrow(/not a WAV/));
});

describe("audio helpers", () => {
  const m: Loudness = { seconds: 5, lufs: -20, peakDb: -6, clips: 0, leadSilence: 0, tailSilence: 0 };
  it("computes the volume for a target", () => {
    expect(volumeForTarget(m, -26)).toEqual({ volume: 0.5012, peakDb: -12 });
    expect(volumeForTarget(m, -10)!.peakDb).toBe(4);
    expect(volumeForTarget({ ...m, lufs: null }, -10)).toBeNull();
  });
  it("flags only real problems", () => {
    expect(soundFlags({ state: { volume: 1 } }, m)).toEqual([]);
    expect(soundFlags({ state: { volume: 3 } }, { ...m, clips: 2, leadSilence: 0.5 })).toHaveLength(3);
  });
  it("parses wires with spaces and dots in pin names", () => {
    expect(parseWire("osc.Audio -> output.Out Left")).toEqual({ from: ["osc", "Audio"], to: ["output", "Out Left"] });
    expect(parseWire("a.In 0.5->b.X")).toEqual({ from: ["a", "In 0.5"], to: ["b", "X"] });
    expect(() => parseWire("a -> b.X")).toThrow(/not a wire/);
  });
  it("turns a read MetaSound into a spec and says what is lost", () => {
    const { spec, lost } = metaSoundToSpec({
      asset: "/Game/MS.MS", pages: 1, preset: false,
      inputs: [{ name: "UE.Source.OnPlay", node: "1", type: "Trigger" }, { name: "Pitch", node: "2", type: "Float", default: 220 }],
      outputs: [{ name: "UE.OutputFormat.Mono.Audio:0", node: "3", type: "Audio" }],
      nodes: [{ node: "1", kind: "input" }, { node: "2", kind: "input" }, { node: "3", kind: "output" },
        { node: "4", kind: "node", class: "UE.Sine.Audio", major: 1, values: {} }, { node: "5", kind: "node", class: "UE.Sine.Audio", major: 2, values: { Frequency: 3 } }],
      wires: [{ from: "2", fromPin: "Pitch", to: "4", toPin: "Frequency" }, { from: "4", fromPin: "Audio", to: "3", toPin: "x" }],
    });
    expect(lost).toEqual([]);
    expect(spec).toEqual({
      asset: "/Game/MS", format: "mono", oneShot: false, inputs: [{ name: "Pitch", type: "Float", default: 220 }],
      nodes: [{ name: "Sine", class: "UE.Sine.Audio" }, { name: "Sine2", class: "UE.Sine.Audio", major: 2, values: { Frequency: 3 } }],
      wires: ["input.Pitch -> Sine.Frequency", "Sine.Audio -> output.Audio"],
    });
  });
});
