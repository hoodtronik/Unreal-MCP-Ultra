import { describe, it, expect, beforeAll, afterAll } from "vitest";
import { mkdtempSync, mkdirSync, writeFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { formatUpgrade, upgradeCheck } from "../../src/tools/upgrade-check.js";
import { formatCurves, formatEvents, formatMediaCheck, formatMediaStatus } from "../../src/tools/pack7.js";

// A fake "5.6" and "5.8" engine and a project, laid out like the real ones on disk.
let root: string;
const w = (p: string, body: unknown) => {
  mkdirSync(path.dirname(p), { recursive: true });
  writeFileSync(p, typeof body === "string" || Buffer.isBuffer(body) ? body : JSON.stringify(body));
};
const plugin = (dir: string, name: string, extra: Record<string, unknown> = {}) => w(path.join(dir, name, `${name}.uplugin`), { FileVersion: 3, ...extra });

beforeAll(() => {
  root = mkdtempSync(path.join(tmpdir(), "bpmcp-p7-"));
  const e56 = path.join(root, "UE_5.6", "Engine"), e58 = path.join(root, "UE_5.8", "Engine");
  w(path.join(e56, "Binaries/Win64/UnrealEditor.modules"), { BuildId: "111", Modules: { Engine: "", CoreUObject: "" } });
  w(path.join(e58, "Binaries/Win64/UnrealEditor.modules"), { BuildId: "222", Modules: { Engine: "", CoreUObject: "", MassEntity: "" } });
  for (const e of [e56, e58]) plugin(path.join(e, "Plugins/Media"), "MediaPlate", { Modules: [{ Name: "MediaPlate" }] });
  plugin(path.join(e56, "Plugins/Experimental"), "AnimNext", { Modules: [{ Name: "AnimNext" }] });
  plugin(path.join(e58, "Plugins/Experimental"), "UAF", { Modules: [{ Name: "UAF" }] });
  plugin(path.join(e56, "Plugins/Runtime"), "MassEntity", { Modules: [{ Name: "MassEntity" }] });
  // A Fab plugin installed only for 5.6, with content and a module; trailing comma like many hand-written files.
  w(path.join(e56, "Plugins/Marketplace/Substance/Substance.uplugin"), '{ "FileVersion": 3, "CanContainContent": true, "Modules": [ { "Name": "SubstanceCore" } ], }');

  const proj = path.join(root, "Show");
  w(path.join(proj, "Show.uproject"), {
    EngineAssociation: "5.6",
    Plugins: [
      { Name: "MediaPlate", Enabled: true }, { Name: "Substance", Enabled: true }, { Name: "AnimNext", Enabled: true },
      { Name: "MassEntity", Enabled: true }, { Name: "OldThing", Enabled: false },
    ],
  });
  // Project plugins: prebuilt without source for 5.6; with source; one nested inside another (Unreal ignores it).
  w(path.join(proj, "Plugins/Vendor/Vendor.uplugin"), { Modules: [{ Name: "VendorRuntime" }], EngineVersion: "5.6.0" });
  w(path.join(proj, "Plugins/Vendor/Binaries/Win64/UnrealEditor.modules"), { BuildId: "111", Modules: { VendorRuntime: "" } });
  w(path.join(proj, "Plugins/Ours/Ours.uplugin"), { Modules: [{ Name: "Ours" }], Plugins: [{ Name: "AnimNext", Enabled: true }] });
  mkdirSync(path.join(proj, "Plugins/Ours/Source"), { recursive: true });
  w(path.join(proj, "Plugins/Ours/Nested/Nested.uplugin"), { Modules: [{ Name: "Nested" }] });
  // Assets: names as they sit in a package's name table (length-prefixed strings, here just NUL separated).
  const asset = (rel: string, names: string[]) => w(path.join(proj, "Content", rel), Buffer.from(`\x00${names.join("\x00")}\x00`, "latin1"));
  asset("Floor.uasset", ["/Script/SubstanceCore", "/Substance/Graphs/Base", "/Script/Engine"]);
  asset("Plain.uasset", ["/Script/Engine", "/Game/Plain"]);
  asset("Maps/Stage.umap", ["/Script/VendorRuntime", "/Script/Engine"]);
});

afterAll(() => rmSync(root, { recursive: true, force: true }));

describe("upgrade_check", () => {
  it("finds missing, renamed and Fab plugins, prebuilt plugins and assets that need them", async () => {
    const r = await upgradeCheck({ project: path.join(root, "Show"), fromRoot: path.join(root, "UE_5.6"), toRoot: path.join(root, "UE_5.8") });
    const problems = r.findings.filter((f) => f.level === "problem").map((f) => f.text);
    const notes = r.findings.filter((f) => f.level === "note").map((f) => f.text);
    expect(problems).toContainEqual(expect.stringMatching(/Plugin Substance is a Fab plugin installed only for UE 5\.6/));
    expect(problems).toContainEqual(expect.stringMatching(/Plugin AnimNext was renamed to UAF/));
    expect(problems).toContainEqual(expect.stringMatching(/Plugin MassEntity is part of the engine itself/));
    expect(problems).toContainEqual(expect.stringMatching(/Vendor: prebuilt plugin with no source, built for UE 5\.6/));
    expect(problems).toContainEqual(expect.stringMatching(/Ours: needs plugin AnimNext.*renamed to UAF/));
    expect(problems).toContainEqual(expect.stringMatching(/^1 asset\(s\) use plugin Substance \(Fab\).*Content\/Floor\.uasset/));
    expect(problems.join("\n")).not.toMatch(/MediaPlate|Plain|Stage\.umap|Nested/);
    expect(notes).toContainEqual(expect.stringMatching(/OldThing does not exist in UE 5\.8; the project turns it off/));
    expect(notes).toContainEqual(expect.stringMatching(/Ours: C\+\+ plugin built for another engine/));
    expect(notes).toContainEqual(expect.stringMatching(/Vendor: its \.uplugin says it is for UE 5\.6\.0/));
    expect(r.counts).toMatchObject({ projectPlugins: 2, assets: 3, assetsWithProblems: 1 });
    const out = formatUpgrade(r);
    expect(out.isError).toBe(true);
    expect(out.text).toMatch(/6 PROBLEM\(S\) to fix before opening the project in UE 5\.8/);
    expect(out.text).toMatch(/fix: Replace "AnimNext" with "UAF" in the \.uproject/);
  });

  it("says when the target engine is not installed, and errors on a missing project", async () => {
    const r = await upgradeCheck({ project: path.join(root, "Show"), fromRoot: path.join(root, "UE_5.6"), toRoot: path.join(root, "nowhere"), to: "9.9" });
    expect(formatUpgrade(r).text).toMatch(/UE 9\.9 is not installed/);
    await expect(upgradeCheck({ project: path.join(root, "NoSuch") })).rejects.toThrow(/No such project/);
  });

  it("can skip the asset scan", async () => {
    const r = await upgradeCheck({ project: path.join(root, "Show", "Show.uproject"), fromRoot: path.join(root, "UE_5.6"), toRoot: path.join(root, "UE_5.8"), scanAssets: false });
    expect(r.counts.assets).toBe(0);
    expect(r.findings.some((f) => /asset\(s\)/.test(f.text))).toBe(false);
  });
});

describe("pack 7 reports", () => {
  it("media check: video facts, plugins, problems", () => {
    const t = formatMediaCheck({ target: "C:/a.mov", kind: "video file", wantFps: 30,
      info: { codec: "ProRes 422 HQ", fourcc: "apch", width: 1280, height: 720, fps: 29.97, seconds: 2, frames: 60 },
      plugins: [{ name: "AppleProResMedia", enabled: false, inEngine: true }], problems: ["video runs at 29.97 fps but the wall runs at 30 fps"], notes: [] });
    expect(t).toMatch(/C:\/a\.mov: video, ProRes 422 HQ \(apch\), 1280x720, 29\.97 fps, 2 s, 60 frames/);
    expect(t).toMatch(/plays with: AppleProResMedia \(off\)/);
    expect(t).toMatch(/<- video runs at 29\.97/);
  });

  it("media check: image sequence and a clean result", () => {
    const t = formatMediaCheck({ target: "C:/seq", kind: "image sequence", wantFps: 24, problems: [], notes: [],
      info: { folder: "C:/seq", frames: 5, format: "exr", first: "p.0001.exr", last: "p.0005.exr", width: 320, height: 180, compression: "ZIP" },
      plugins: [{ name: "ImgMedia", enabled: true, inEngine: true }] });
    expect(t).toMatch(/image sequence, 5 EXR frames p\.0001\.exr \.\. p\.0005\.exr, 320x180, ZIP compression/);
    expect(t).toMatch(/No problems found for a 24 fps wall/);
  });

  it("media status: playing and not playing", () => {
    expect(formatMediaStatus({ actor: "MP", type: "ASSET", source: "/Game/MS", playing: true, player: "ElectraPlayer", width: 1920, height: 1080, fps: 30, time: 1.4, seconds: 2, url: "file://x" }))
      .toMatchObject({ isError: false });
    const bad = formatMediaStatus({ actor: "MP", type: "ASSET", source: "/Game/MS", playing: false, width: 0 });
    expect(bad.isError).toBe(true);
    expect(bad.text).toMatch(/<- NOT playing/);
  });

  it("curves and events", () => {
    expect(formatCurves({ path: "/Game/CT", rows: [{ name: "Damage", keys: [[0, 10], [5, 50.5]] }, { name: "Empty", keys: [] }] }))
      .toBe("/Game/CT: 2 row(s)\n  Damage: 0=10, 5=50.5\n  Empty: (no keys)");
    expect(formatEvents({ sequence: "/Game/LS", fps: 30, tracks: [{ binding: "Cube", name: "Events", keys: [{ frame: 30, event: "SetActorHiddenInGame", args: { bNewHidden: "true" } }] }] }))
      .toBe("/Game/LS (30 fps): 1 event track(s)\n  Cube / Events: 1 key(s)\n    frame 30: SetActorHiddenInGame(bNewHidden=true)");
  });
});
