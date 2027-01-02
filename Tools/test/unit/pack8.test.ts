import { describe, it, expect } from "vitest";
import { contactSheet, decodePng, encodePng, lumaDiff, resize, shrink, type Image } from "../../src/png.js";
import { aimAt, stillProblems, viewDiff } from "../../src/tools/view-stills.js";
import { describeJob, type JobFile } from "../../src/tools/python-job.js";
import { formatTiming, readTiming } from "../../src/tools/level-timing.js";
import { describeCharacter } from "../../src/tools/metahuman.js";
import { describeListing, readInstallLog, topFolders } from "../../src/tools/fab-library.js";
import { alignmentIsBetter, handReasons } from "../../src/tools/retarget.js";

/** A picture from a function of (x, y) in 0..1. */
function paint(width: number, height: number, f: (x: number, y: number) => [number, number, number]): Image {
  const data = new Uint8Array(width * height * 3);
  for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) data.set(f((x + 0.5) / width, (y + 0.5) / height), (y * width + x) * 3);
  return { width, height, channels: 3, data };
}

describe("png: writing and scaling", () => {
  const pic = paint(97, 41, (x, y) => [x * 255, y * 255, (x * 10) % 1 * 255]);

  it("reads back exactly what it wrote", () => {
    const back = decodePng(encodePng(pic));
    expect([back.width, back.height, back.channels]).toEqual([97, 41, 3]);
    expect(Buffer.from(back.data).equals(Buffer.from(pic.data))).toBe(true);
    const rgba: Image = { width: 2, height: 1, channels: 4, data: Uint8Array.from([1, 2, 3, 4, 250, 251, 252, 253]) };
    expect([...decodePng(encodePng(rgba)).data]).toEqual([...rgba.data]);
  });

  it("averages when it shrinks and never enlarges", () => {
    const checker = paint(64, 64, (x, y) => ((Math.floor(x * 64) + Math.floor(y * 64)) % 2 ? [255, 255, 255] : [0, 0, 0]));
    expect([...new Set(shrink(checker, 8).data)]).toEqual([128]);
    expect(shrink(pic, 500).width).toBe(97);
    expect([shrink(pic, 48).width, shrink(pic, 48).height]).toEqual([48, 20]);
  });

  it("puts pictures on a sheet in reading order", () => {
    const flat = (v: number) => paint(10, 6, () => [v, v, v]);
    const s = contactSheet([flat(10), flat(20), flat(30)], 2, 2);
    const at = (x: number, y: number) => s.data[(y * s.width + x) * 3];
    expect([s.width, s.height]).toEqual([22, 14]);
    expect([at(5, 3), at(17, 3), at(5, 11), at(17, 11)]).toEqual([10, 20, 30, 24]);
  });
});

describe("view_stills", () => {
  it("aims a camera", () => {
    const r = aimAt({ x: 0, y: 0, z: 100 }, { x: 0, y: 100, z: 200 });
    expect([Math.round(r.yaw), Math.round(r.pitch)]).toEqual([90, 45]);
  });

  // The same scene on canvases of different shape: f is a function of the angle, so a wider picture shows more.
  const scene = (half: number, ratio: number, turn = 0) => paint(Math.round(120 * ratio), 120, (x, y) => {
    const u = (x - 0.5) * 2 * half * ratio + turn, v = (y - 0.5) * 2 * half;
    const l = 110 + 90 * Math.sin(u * 5) * Math.cos(v * 4) + 30 * Math.sin(u * 13);
    return [l, l, l];
  });

  it("knows the same view in another shape from another view", () => {
    expect(viewDiff(scene(0.5, 16 / 9), scene(0.5, 1.5))).toBeLessThan(0.12);
    expect(viewDiff(scene(0.5, 16 / 9), scene(0.5, 1.5, 0.6))).toBeGreaterThan(0.4);
  });

  it("reports wrong size, black, empty and mistaken stills", () => {
    const good = scene(0.5, 1.5), want = { width: good.width, height: good.height };
    expect(stillProblems(good, want, good)).toEqual([]);
    expect(stillProblems(good, { width: 1, height: 1 }, good)[0]).toContain("not 1x1");
    expect(stillProblems(paint(64, 36, () => [0, 0, 1]), { width: 64, height: 36 }, null)[0]).toContain("black");
    expect(stillProblems(paint(64, 36, () => [220, 220, 221]), { width: 64, height: 36 }, null)[0]).toContain("flat colour");
    expect(stillProblems(good, want, scene(0.5, 1.5, 0.6))[0]).toContain("take it again");
  });

  it("resize keeps the overall brightness", () => {
    const a = scene(0.5, 1.5), b = resize(a, 30, 20);
    expect(lumaDiff(resize(a, 1, 1), resize(b, 1, 1), 1)).toBeLessThan(1.5);
  });
});

describe("python_job", () => {
  const j: JobFile = { id: "job-1", name: "import", state: "running", progress: "3 of 9", error: null, steps: 3, stepped: true, started: 100, ended: null, updated: 130, pid: 1 };
  const show = (over: Partial<JobFile>, log = "", alive = true) => describeJob({ ...j, ...over }, log, { now: 160, alive, tail: 2 });

  it("says how far it is and shows the end of the output", () => {
    expect(show({}, "a\r\nb\nc\n")).toBe('Job job-1 "import": running for 60 s, 3 step(s).\nProgress: 3 of 9\nOutput, last 2 of 3 lines:\nb\nc');
    expect(show({ state: "done", ended: 142 })).toContain("done after 42 s, 3 step(s)");
  });

  it("warns that a plain script freezes the editor, and that a dead editor loses the job", () => {
    expect(show({ stepped: false })).toContain("frozen");
    expect(show({}, "", false)).toContain("LOST after 60 s");
    expect(show({ state: "failed", ended: 120 }, "", false)).not.toContain("LOST");
  });
});

describe("level_timing", () => {
  // 8 loading frames of 50 ms, then 12 of 10 and 12 of 14. "GPU/Late" only exists in the header repeated at the end.
  const row = (f: number, gpu: number, late: string) => `,${f},${gpu},3,2,${gpu / 2},${late}`;
  const csv = ["EVENTS,FrameTime,GPUTime,RenderThreadTime,GameThreadTime,GPU/BasePass",
    ...Array(8).fill(row(50, 40, "")), ...Array(12).fill(row(10, 8, "0.5")), ...Array(12).fill(row(14, 12, "4")),
    "EVENTS,FrameTime,GPUTime,RenderThreadTime,GameThreadTime,GPU/BasePass,GPU/Late", "[HasHeaderRowAtEnd],1,[platform],x,y,z,w,v"].join("\n");

  it("skips loading and splits the run", () => {
    const p = readTiming(csv, 2);
    expect(p.map((q) => [q.frames, q.times.FrameTime, q.times.GPUTime])).toEqual([[12, 10, 8], [12, 14, 12]]);
    expect(p[1].passes).toEqual([["BasePass", 6], ["Late", 4]]);
    expect(readTiming("", 1)).toEqual([]);
  });

  it("judges against the budget", () => {
    const t = formatTiming(readTiming(csv, 2), 90, 1);
    expect(t[0]).toContain("1.11 ms to spare");
    expect(t[3]).toContain("OVER by 2.89 ms  <-");
    expect(t[5]).toBe("  GPU passes: BasePass 6.00");
  });
});

describe("metahuman", () => {
  it("turns the engine's reason into the steps left", () => {
    const say = (why: string, textures = false) => describeCharacter({ path: "/Game/A", why, textures });
    expect(say("", true)).toContain("ready to build");
    expect(say("Character is not rigged.")).toContain("still needs rig, textures, build");
    expect(say("Character is not rigged.", true)).toContain("still needs rig, build");
    expect(say("The Character is missing textures, use Download Texture Sources to create them before assembling")).toContain("still needs textures, build");
    expect(say("Face auto rig in progress.")).toContain("in progress");
  });
});

describe("fab_library", () => {
  const id = "11111111-2222-3333-4444-555555555555", other = "99999999-2222-3333-4444-555555555555";
  const line = (s: string) => `[2027.01.02-13.40.48:729][948]LogFab: ${s}`;

  it("describes what can and cannot be installed", () => {
    expect(describeListing({ listingId: id, title: "Barn", seller: "Ann", owned: true, fabUrl: "https://x/1", installOptions: [{ assetFormat: "unreal-engine", distributionMethod: "asset_pack", engineVersion: "UE_5.8" }] }))
      .toBe(`- Barn by Ann (owned): installs as unreal-engine asset_pack UE_5.8\n  ${id}  https://x/1`);
    expect(describeListing({ listingId: id, title: "Town", free: false, notInstallableReason: "a complete project" })).toContain("(not owned, costs money): does not install from here: a complete project");
  });

  it("takes only this pack's files from the log, and sees that it ended", () => {
    const log = [line("Fab workflow registered for asset " + other), line("Found E:/P/Content/Old/a.uasset"), line(`Display: Fab workflow completed for asset ${other}`),
      line("Fab workflow registered for asset " + id), line("Found E:/P/Content/Barn/a.uasset"), line("Found E:/P/Content/Barn/b.uasset"), line(`Display: Fab workflow completed for asset ${id}`)].join("\r\n");
    expect(readInstallLog(log, id)).toEqual({ seen: true, end: "completed", files: ["E:/P/Content/Barn/a.uasset", "E:/P/Content/Barn/b.uasset"], errors: [] });
    expect(readInstallLog(log, other).files).toEqual(["E:/P/Content/Old/a.uasset"]);
    expect(readInstallLog(log, "nobody")).toMatchObject({ seen: false, end: null });
    expect(readInstallLog([line(`Fab workflow cancelled for asset ${id}`), line("Error: Invalid Manifest")].join("\n"), id).end).toBe("cancelled");
  });

  it("groups files by the folder they arrived in", () => {
    expect([...topFolders(["E:/P/Content/Barn/a.uasset", "E:\\P\\Content\\Barn\\x\\b.uasset", "E:/P/Plugins/Tool/t.uplugin"]).entries()].map(([k, v]) => [k, v.length]))
      .toEqual([["E:/P/Content/Barn", 2], ["E:/P/Plugins/Tool", 1]]);
  });
});

describe("retarget: hands", () => {
  it("passes the calibrated good retarget and fails the bad ones", () => {
    expect(handReasons({ ok: true, palm: 14.1, point: 3.1, curl: 8.7 })).toEqual([]);
    expect(handReasons({ ok: true, palm: 58.3, point: 58.5, curl: 7.7 })).toHaveLength(1);
    expect(handReasons({ ok: true, palm: 136.9, point: 138.8, curl: 18.3 })).toHaveLength(2);
    expect(handReasons({ ok: false, error: "no finger bones to compare" })).toEqual([]);
  });

  it("keeps an aligned pose only when nothing got worse", () => {
    const before = { abs: 0.58, feet: 4.37, hands: 58.5 };
    expect(alignmentIsBetter(before, { abs: 0.47, feet: 4.15, hands: 14.1 })).toBe(true);
    expect(alignmentIsBetter(before, { abs: 0.9, feet: 4.3, hands: 14.1 })).toBe(true);
    expect(alignmentIsBetter(before, { abs: 0.3, feet: 5.2, hands: 14.1 })).toBe(false);
    expect(alignmentIsBetter(before, { abs: 0.3, feet: 4.1, hands: 80 })).toBe(false);
    expect(alignmentIsBetter({ abs: 14, feet: 3.6, hands: 0 }, { abs: 1, feet: 2.1, hands: 0 })).toBe(true);
  });
});
