import { describe, it, expect, afterAll } from "vitest";
import { uePost, uniqueName } from "../helpers.js";

// Pack 5, the C++ routes: project settings, user-defined enums, physics assets. The Python-backed tools of the pack
// and pie_input need a full editor: Tools/test/manual/pack5-e2e.mjs.
const made: string[] = [];
const fresh = (prefix: string) => {
  const p = `/Game/Test/${uniqueName(prefix)}`;
  made.push(p);
  return p;
};
afterAll(async () => { for (const p of made.reverse()) await uePost("/api/delete-asset", { assetPath: p, force: true }); });
const messages = (d: any) => d.problems.map((p: any) => p.message).join("\n");

describe("project_settings", () => {
  const settings = (body: Record<string, any>) => uePost("/api/project-settings", body, 60_000);

  it("lists sections and reads one", async () => {
    const list = await settings({ action: "list", filter: "GameMaps" });
    expect(list.sections.map((s: any) => s.class)).toContain("GameMapsSettings");
    expect(list.sections[0].savedIn).toMatch(/DefaultEngine\.ini/);
    const read = await settings({ action: "read", class: "GameMapsSettings", filter: "Splitscreen" });
    expect(read.values.bUseSplitscreen).toMatch(/^(True|False)$/);
    expect(Object.keys(read.values)).toContain("TwoPlayerSplitscreenLayout");
  });

  it("writes a value, reads it back from the config file, and puts it back", async () => {
    const before = (await settings({ action: "read", class: "GameMapsSettings", filter: "bUseSplitscreen" })).values.bUseSplitscreen;
    const flipped = before === "True" ? "False" : "True";
    const d = await settings({ action: "write", class: "GameMapsSettings", values: { bUseSplitscreen: before !== "True" } });
    expect(d.problems).toEqual([]);
    expect(d.success).toBe(true);
    expect(d.values).toEqual({ bUseSplitscreen: flipped });
    expect((await settings({ action: "read", class: "GameMapsSettings", filter: "bUseSplitscreen" })).values.bUseSplitscreen).toBe(flipped);
    expect((await settings({ action: "write", class: "GameMapsSettings", values: { bUseSplitscreen: before } })).values.bUseSplitscreen).toBe(before);
  });

  it("changes nothing when one value is wrong, and on a dry run", async () => {
    const before = (await settings({ action: "read", class: "GameMapsSettings", filter: "Splitscreen" })).values;
    const bad = await settings({ action: "write", class: "GameMapsSettings", values: { bUseSplitscreen: before.bUseSplitscreen !== "True", Nope: 1, TwoPlayerSplitscreenLayout: "Sideways" } });
    expect(bad.success).toBe(false);
    expect(messages(bad)).toMatch(/no setting 'Nope'/);
    expect(messages(bad)).toMatch(/'Sideways' is not a value/);
    const dry = await settings({ action: "write", class: "GameMapsSettings", values: { bUseSplitscreen: before.bUseSplitscreen !== "True" }, dryRun: true });
    expect(dry.success).toBe(true);
    expect((await settings({ action: "read", class: "GameMapsSettings", filter: "Splitscreen" })).values).toEqual(before);
  });

  it("reports missing fields and unknown sections", async () => {
    expect((await settings({ action: "read" })).error).toMatch(/class/);
    expect((await settings({ action: "read", class: "NoSuchSettings" })).error).toMatch(/not a settings section/);
    expect((await settings({ action: "write", class: "GameMapsSettings" })).error).toMatch(/values/);
  });
});

describe("edit_enum", () => {
  const edit = (body: Record<string, any>) => uePost("/api/edit-enum", body, 60_000);
  const newEnum = async () => {
    const path = fresh("E_P5");
    expect((await uePost("/api/create-enum", { assetPath: path, values: ["Red", "Blue"] })).success).toBe(true);
    return path;
  };

  it("reads, renames, adds, reorders and removes", async () => {
    const path = await newEnum();
    expect((await edit({ path })).entries).toEqual(["Red", "Blue"]);
    const d = await edit({ path, entries: ["Green", "Crimson", "Blue"], rename: { Red: "Crimson" } });
    expect(d.problems).toEqual([]);
    expect(d.success).toBe(true);
    expect(d.added).toEqual(["Green"]);
    expect((await edit({ path })).entries).toEqual(["Green", "Crimson", "Blue"]);
    const r = await edit({ path, entries: ["Crimson", "Green"], allowRemove: true });
    expect(r.removed).toEqual(["Blue"]);
    expect((await edit({ path })).entries).toEqual(["Crimson", "Green"]);
  });

  it("refuses to drop an entry without allowRemove, duplicates and unknown renames, and changes nothing", async () => {
    const path = await newEnum();
    expect(messages(await edit({ path, entries: ["Red"] }))).toMatch(/leaves out Blue/);
    expect(messages(await edit({ path, entries: ["Red", "Red", "Blue"] }))).toMatch(/twice/);
    expect(messages(await edit({ path, rename: { Pink: "Rose" } }))).toMatch(/no entry 'Pink'/);
    const dry = await edit({ path, entries: ["Red", "Blue", "Gold"], dryRun: true });
    expect(dry.success).toBe(true);
    expect((await edit({ path })).entries).toEqual(["Red", "Blue"]);
  });

  it("reports missing fields and assets that are not enums", async () => {
    expect((await edit({})).error).toMatch(/path/);
    expect((await edit({ path: "/Game/Test/NoSuchEnum" })).error).toMatch(/not a user-defined enum/);
  });
});

describe("physics_asset", () => {
  const MESH = "/Engine/Tutorial/SubEditors/TutorialAssets/Character/TutorialTPP";
  const phys = (body: Record<string, any>) => uePost("/api/physics-asset", body, 120_000);
  const body = (d: any, bone: string) => d.bodies.find((b: any) => b.bone === bone);

  it("creates one from a skeletal mesh and changes bodies and constraints", async () => {
    const path = fresh("PA_P5");
    const made = await phys({ action: "create", path, mesh: MESH });
    expect(made.error).toBeUndefined();
    expect(made.success).toBe(true);
    expect(made.bodies.length).toBeGreaterThan(3);
    expect(body(made, "pelvis").shapes[0].type).toBe("capsule");
    expect(made.constraints.find((c: any) => c.child === "spine_01").parent).toBe("pelvis");
    expect((await phys({ action: "create", path, mesh: MESH })).error).toMatch(/exists already/);

    const d = await phys({
      action: "write", path,
      bodies: [{ bone: "pelvis", physics: "Kinematic", massScale: 2, shapes: [{ type: "box", size: [20, 30, 40] }, { type: "sphere", radius: 9, center: [1, 2, 3] }] }, { bone: "spine_03", remove: true }],
      constraints: [{ child: "spine_01", swing1: 15, swing2: "locked", twist: "free" }],
    });
    expect(d.problems).toEqual([]);
    expect(d.success).toBe(true);
    const read = await phys({ action: "read", path });
    expect(read.bodies.length).toBe(made.bodies.length - 1);
    expect(body(read, "pelvis")).toMatchObject({ physics: "Kinematic", massScale: 2 });
    expect(body(read, "pelvis").shapes).toEqual([
      { type: "sphere", center: [1, 2, 3], radius: 9 },
      { type: "box", center: [0, 0, 0], rotation: [0, 0, 0], size: [20, 30, 40] },
    ]);
    expect(read.constraints.find((c: any) => c.child === "spine_01")).toMatchObject({ swing1: 15, swing2: "locked", twist: "free" });

    const back = await phys({ action: "write", path, bodies: [{ bone: "spine_03", shapes: [{ type: "capsule", radius: 12, length: 20 }] }] });
    expect(back.success).toBe(true);
    expect(body(back, "spine_03").shapes[0]).toMatchObject({ type: "capsule", radius: 12, length: 20 });
  });

  it("changes nothing when anything is wrong, and on a dry run", async () => {
    const path = fresh("PA_P5");
    const made = await phys({ action: "create", path, mesh: MESH, shape: "box" });
    expect(body(made, "pelvis").shapes[0].type).toBe("box");
    const bad = await phys({ action: "write", path, bodies: [{ bone: "pelvis", physics: "Kinematic" }, { bone: "nope" }, { bone: "hand_l", physics: "Wobbly" }], constraints: [{ child: "spine_01", swing1: 500 }, { child: "nope" }] });
    expect(bad.success).toBe(false);
    expect(messages(bad)).toMatch(/no such bone/);
    expect(messages(bad)).toMatch(/Default, Kinematic or Simulated/);
    expect(messages(bad)).toMatch(/angle from 0 to 180/);
    expect(messages(bad)).toMatch(/no constraint has that child bone/);
    const dry = await phys({ action: "write", path, bodies: [{ bone: "pelvis", physics: "Kinematic" }], dryRun: true });
    expect(dry.success).toBe(true);
    expect(body(await phys({ action: "read", path }), "pelvis").physics).toBe("Default");
  });

  it("reports missing fields and wrong assets", async () => {
    expect((await phys({ action: "read" })).error).toMatch(/path/);
    expect((await phys({ action: "read", path: "/Game/Test/NoSuchPA" })).error).toMatch(/not a Physics Asset/);
    expect((await phys({ action: "create", path: "/Game/Test/PA_None", mesh: "/Game/Test/NoMesh" })).error).toMatch(/not a Skeletal Mesh/);
    expect((await phys({ action: "write", path: "/Game/Test/NoSuchPA", bodies: [] })).error).toMatch(/not a Physics Asset/);
  });
});

describe("pie_input", () => {
  it("says so when the game is not running", async () => {
    expect((await uePost("/api/pie-input", { action: "/Game/Test/IA_None" })).error).toMatch(/not running/);
    expect((await uePost("/api/pie-input", {})).error).toMatch(/action/);
  });
});
