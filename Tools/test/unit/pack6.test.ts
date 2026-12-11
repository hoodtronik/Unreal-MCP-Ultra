import { describe, it, expect } from "vitest";
import { abilityRequest, formatEqsRun, formatGasProps, formatPixels, formatStruct } from "../../src/tools/pack6.js";

describe("pack 6 reports and requests", () => {
  it("struct: members with type, default and tooltip", () => {
    expect(formatStruct({ path: "/Game/S", members: [{ name: "Count", type: "int", default: "7" }, { name: "Name", type: "string", default: "", tooltip: "shop" }] }))
      .toBe("/Game/S: 2 member(s)\n  Count: int = 7\n  Name: string  // shop");
  });

  it("pixels: samples, region and export", () => {
    const t = formatPixels({ path: "/Game/T", width: 4, height: 2, format: "BGRA8", from: "source image", srgb: true, values: "0-255 as stored",
      samples: [{ x: 1, y: 0, value: [4, 0, 50, 255] }], stats: { region: "0,0 4x2", mean: [6, 4, 50, 255], min: [0, 0, 50, 255], max: [12, 8, 50, 255] }, exported: "C:/x.png" });
    expect(t).toMatch(/4x2 BGRA8 \(source image, sRGB\)/);
    expect(t).toMatch(/pixel \(1, 0\) = \(4, 0, 50, 255\)/);
    expect(t).toMatch(/region 0,0 4x2: mean \(6, 4, 50, 255\), min \(0, 0, 50, 255\), max \(12, 8, 50, 255\)/);
    expect(t).toMatch(/written to C:\/x\.png/);
  });

  it("ability: friendly arguments become property text", () => {
    const r: any = abilityRequest({ path: "/Game/GA", tags: { AbilityTags: ["A.B"] }, cost: "/Game/GE_Cost", cooldown: "", instancing: "perExecution", netExecution: "serverOnly" });
    expect(r.props).toEqual({
      AbilityTags: '(GameplayTags=((TagName="A.B")))', CostGameplayEffectClass: "/Game/GE_Cost.GE_Cost_C", CooldownGameplayEffectClass: "None",
      InstancingPolicy: "InstancedPerExecution", NetExecutionPolicy: "ServerOnly",
    });
    expect(r.requireTags).toEqual(["A.B"]);
    expect(abilityRequest({ path: "/Game/GA" })).toEqual({ path: "/Game/GA", dryRun: false, requireTags: [] });
  });

  it("gas props: tag lists, single tags and classes made short", () => {
    expect(formatGasProps({ AbilityTags: '(GameplayTags=((TagName="A.B"),(TagName="A.C")))', GameplayCueTag: '(TagName="GameplayCue.Hit")',
      CostGameplayEffectClass: "/Script/Engine.BlueprintGeneratedClass'/Game/GE_Cost.GE_Cost_C'", InstancingPolicy: "InstancedPerActor" }))
      .toEqual(["AbilityTags: A.B, A.C", "GameplayCueTag: GameplayCue.Hit", "CostGameplayEffectClass: GE_Cost", "InstancingPolicy: InstancedPerActor"]);
  });

  it("eqs run: items with scores, and a failed run explained", () => {
    expect(formatEqsRun({ path: "/Game/Q", querier: "Bot", world: "editor level", status: "success", found: 2, ms: 0.4, items: [{ location: [1, 2, 3], score: 0.5, actor: "Cover" }] }))
      .toBe("/Game/Q for Bot in the editor level: success, 2 item(s), 0.4 ms\n  (1, 2, 3)  score 0.5  Cover");
    expect(formatEqsRun({ path: "/Game/Q", querier: "Bot", world: "game (PIE)", status: "Failed", found: 0, ms: 0.1, items: [] })).toMatch(/<- no item passed.*nav mesh/);
  });
});
