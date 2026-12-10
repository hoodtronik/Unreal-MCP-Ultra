import { describe, it, expect } from "vitest";
import { formatAbilities, formatImport, formatNav, formatPhysicsAsset, formatSettings, formatTable } from "../../src/tools/content-play.js";

describe("pack 5 reports", () => {
  it("import: a refusal, a dry run, a file Unreal made nothing from", () => {
    expect(formatImport({ problems: ["x.png: no such file"] })).toEqual({ text: "NOT imported. Nothing was changed.\n  <- x.png: no such file", isError: true });
    expect(formatImport({ problems: [], plan: [{ file: "a.png", bytes: 10, dest: "/Game/I/a" }] }).text).toMatch(/Dry run.*\n  a\.png \(10 bytes\) -> \/Game\/I\/a/);
    const r = formatImport({ problems: [], imported: [
      { file: "a.png", assets: [{ path: "/Game/I/a", class: "Texture2D", detail: "64x32" }], onDisk: true },
      { file: "b.xyz", assets: [], onDisk: false },
    ] });
    expect(r.isError).toBe(true);
    expect(r.text).toMatch(/\/Game\/I\/a \(Texture2D\): 64x32/);
    expect(r.text).toMatch(/<- b\.xyz: Unreal made no asset/);
  });

  it("table: rows with their columns, structs as JSON", () => {
    expect(formatTable({ path: "/Game/DT", rowStruct: "/Script/X.Row", columns: ["Cost", "Color"], rows: [{ Name: "A", Cost: 3, Color: { R: 1 } }] }))
      .toBe('/Game/DT  row struct /Script/X.Row\ncolumns: Cost, Color\n1 row(s)\n  A: Cost=3, Color={"R":1}');
  });

  it("nav: negative answers are errors and marked", () => {
    const info = { navMeshes: ["RecastNavMesh-Default"], bounds: [{ name: "B", center: [0, 0, 0], size: [100, 100, 50] }], building: false };
    expect(formatNav({ world: "editor level", info, path: { found: false } })).toMatchObject({ isError: true });
    const ok = formatNav({ world: "editor level", info, path: { found: true, partial: false, length: 250.44, points: [[0, 0, 0], [100, 0, 0]], straight: 100 } });
    expect(ok.isError).toBe(false);
    expect(ok.text).toMatch(/Path found: 250\.44 cm in 2 points \(straight line 100 cm\)\n  \(0, 0, 0\) -> \(100, 0, 0\)/);
    expect(formatNav({ world: "editor level", info, path: { found: true, partial: true, length: 5, points: [[0, 0, 0]], straight: 9 } }).isError).toBe(true);
    expect(formatNav({ world: "editor level", info, project: { point: [1, 2, 3], extent: [50, 50, 250], onNavMesh: null } }).text).toMatch(/<- \(1, 2, 3\) is NOT on the nav mesh/);
    const none = formatNav({ world: "editor level", info: { navMeshes: [], bounds: [], building: false }, noNavMesh: true });
    expect(none.isError).toBe(true);
    expect(none.text).toMatch(/<- NO nav mesh/);
    expect(none.text).toMatch(/no Nav Mesh Bounds Volume/);
  });

  it("abilities: the list, and one actor", () => {
    expect(formatAbilities({ world: "game (PIE)", actors: [] })).toMatch(/No actor/);
    const t = formatAbilities({ world: "game (PIE)", actor: "Hero", class: "BP_Hero_C", abilities: ["GA_Dash_C"],
      attributes: [{ name: "Set.Health", value: 80, base: 100 }, { name: "Set.Mana", value: 5, base: 5 }],
      effects: [{ effect: "GE_Burn_C", stacks: 2, remaining: 3.5, duration: 5 }, { effect: "GE_Aura_C", stacks: 1, remaining: -1, duration: -1 }], tags: ["State.Burning"] });
    expect(t).toMatch(/Set\.Health = 80 \(base 100\)\n  Set\.Mana = 5\n/);
    expect(t).toMatch(/GE_Burn_C x2: 3\.5 s left of 5 s\n  GE_Aura_C: no time limit/);
    expect(t).toMatch(/tags: State\.Burning/);
  });

  it("physics asset and settings", () => {
    const t = formatPhysicsAsset({ path: "/Game/PA", mesh: "/Game/SK", bodies: [
      { bone: "pelvis", physics: "Kinematic", massScale: 2, shapes: [{ type: "capsule", radius: 13.92167, length: 15.204 }, { type: "box", size: [1, 2, 3] }], otherShapes: 1 },
      { bone: "hand_l", physics: "Default", massScale: 1, shapes: [], otherShapes: 0 },
    ], constraints: [{ child: "spine_01", parent: "pelvis", swing1: 15, swing2: "locked", twist: "free" }] });
    expect(t).toMatch(/pelvis: Kinematic, mass x2; capsule r=13\.92 length=15\.2, box 1x2x3, 1 other/);
    expect(t).toMatch(/hand_l: Default; <- no shape/);
    expect(t).toMatch(/spine_01 -> pelvis: 15°, locked, free/);
    expect(formatSettings({ sections: [] })).toMatch(/No settings section/);
    expect(formatSettings({ class: "GameMapsSettings", savedIn: "project Config/DefaultEngine.ini", values: { bUseSplitscreen: "True" } }))
      .toBe("GameMapsSettings  (saved in project Config/DefaultEngine.ini)\n  bUseSplitscreen = True");
  });
});
