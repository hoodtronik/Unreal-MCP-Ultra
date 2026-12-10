import { describe, it, expect } from "vitest";
import { formatOutline, parseOutline } from "../../src/outline-text.js";
import { behaviorTreeWriteReport, effectRequest, formatEffect, formatInput } from "../../src/tools/game-systems.js";

const KEYS = ["decorator", "service"];

describe("outline text", () => {
  it("parses nesting, kinds, values, ids and targets", () => {
    expect(parseOutline([
      "// a tree",
      "Selector(NodeName=\"Root, top\") #BTComposite_Selector_0",
      "  service DefaultFocus(BlackboardKey=Target)",
      "  Sequence",
      "    decorator Blackboard(BlackboardKey=Target, FlowAbortMode=LowerPriority) #BTDecorator_Blackboard_3  // note",
      "    /Game/AI/BTT_Shout(Volume=2)",
      "  Wait(WaitTime=3) -> Done",
    ].join("\n"), KEYS)).toEqual([
      { line: 2, parent: -1, kind: "node", class: "Selector", props: { NodeName: "Root, top" }, id: "BTComposite_Selector_0" },
      { line: 3, parent: 0, kind: "service", class: "DefaultFocus", props: { BlackboardKey: "Target" } },
      { line: 4, parent: 0, kind: "node", class: "Sequence" },
      { line: 5, parent: 2, kind: "decorator", class: "Blackboard", props: { BlackboardKey: "Target", FlowAbortMode: "LowerPriority" }, id: "BTDecorator_Blackboard_3" },
      { line: 6, parent: 2, kind: "node", class: "/Game/AI/BTT_Shout", props: { Volume: "2" } },
      { line: 7, parent: 0, kind: "node", class: "Wait", props: { WaitTime: "3" }, target: "Done" },
    ]);
  });

  it("takes a keyword as a class name when nothing follows it", () => {
    expect(parseOutline("service\n  decorator(X=1)\n  service #a", KEYS).map((n) => [n.kind, n.class])).toEqual([["node", "service"], ["node", "decorator"], ["node", "service"]]);
  });

  it("reports the line of a mistake", () => {
    expect(() => parseOutline("Selector\n  Wait(WaitTime=", KEYS)).toThrow(/line 2/);
    expect(() => parseOutline("Selector junk", KEYS)).toThrow(/line 1: did not expect "junk/);
    expect(() => parseOutline("Selector #", KEYS)).toThrow(/expected an id/);
  });

  it("prints what it parses", () => {
    const text = [
      'Selector(NodeName="Root, top") #BTComposite_Selector_0',
      "  service DefaultFocus(BlackboardKey=Target) #s1",
      "  Sequence #BTComposite_Sequence_1",
      "    decorator Blackboard(BlackboardKey=Target) #d1",
      "    /Game/AI/BTT_Shout(Volume=2) #t1",
    ].join("\n");
    const lines = parseOutline(text, KEYS);
    const depth = (i: number): number => (lines[i].parent < 0 ? 0 : depth(lines[i].parent) + 1);
    expect(formatOutline(lines.map((l, i) => ({ ...l, depth: depth(i) })))).toBe(text);
    expect(formatOutline([{ depth: 1, kind: "node", class: "Wait", id: "x", notes: ["PROBLEM a", "b"] }])).toBe("  Wait #x  // PROBLEM a; b");
  });
});

describe("game systems reports", () => {
  it("reports a refused behavior tree with its lines", () => {
    const r = behaviorTreeWriteReport({ success: false, dryRun: false, saved: false, created: 0, removed: [], problems: [{ line: 3, message: "no such class" }, { message: "whole" }] });
    expect(r.isError).toBe(true);
    expect(r.text).toContain("NOT written");
    expect(r.text).toContain("<- line 3: no such class");
    expect(r.text).toContain("<- whole");
  });

  it("flags a save that failed", () => {
    const r = behaviorTreeWriteReport({ success: false, dryRun: false, saved: false, created: 1, removed: [], problems: [], path: "/Game/BT", blackboard: "", nodes: [], unconnected: 0 });
    expect(r.isError).toBe(true);
    expect(r.text).toContain("SAVING FAILED");
  });

  it("turns the friendly effect arguments into properties and components", () => {
    expect(effectRequest({ path: "/Game/GE", duration: 5, period: 1, grantedTags: ["A.B", "C"], assetTags: ["D"], modifiers: [{ attribute: "S.Health", value: -1 }], props: { StackLimitCount: "3" } })).toEqual({
      path: "/Game/GE", dryRun: false,
      props: { StackLimitCount: "3", DurationPolicy: "HasDuration", DurationMagnitude: "(MagnitudeCalculationType=ScalableFloat,ScalableFloatMagnitude=(Value=5))", Period: "(Value=1)" },
      modifiers: [{ attribute: "S.Health", value: -1 }],
      components: [
        { class: "TargetTagsGameplayEffectComponent", props: { InheritableGrantedTagsContainer: '(Added=(GameplayTags=((TagName="A.B"),(TagName="C"))))' } },
        { class: "AssetTagsGameplayEffectComponent", props: { InheritableAssetTags: '(Added=(GameplayTags=((TagName="D"))))' } },
      ],
      requireTags: ["A.B", "C", "D"],
    });
    expect(effectRequest({ path: "/Game/GE", duration: "infinite" })).toEqual({ path: "/Game/GE", dryRun: false, props: { DurationPolicy: "Infinite" }, requireTags: [] });
  });

  it("prints an effect", () => {
    const t = formatEffect({
      props: { DurationPolicy: "HasDuration", DurationMagnitude: "(ScalableFloatMagnitude=(Value=5))", Period: "(Value=1)", StackLimitCount: "3" },
      modifiers: [{ attribute: "S.Health", op: "AddBase", value: -10 }],
      components: [{ class: "TargetTagsGameplayEffectComponent", props: { InheritableGrantedTagsContainer: '(CombinedTags=(GameplayTags=((TagName="A.B"))),Added=(GameplayTags=((TagName="A.B"),(TagName="C"))))' } }],
    });
    expect(t).toBe("duration: 5 s, every 1 s\nmodifier: S.Health AddBase -10\ncomponent TargetTagsGameplayEffectComponent\n  InheritableGrantedTagsContainer: A.B, C\nStackLimitCount: 3");
    expect(formatEffect({ props: {}, modifiers: [], components: [] })).toBe("duration: instant");
  });

  it("prints input assets", () => {
    expect(formatInput({ actions: [{ path: "/Game/IA", valueType: "Axis2D", triggers: [], modifiers: [] }],
      contexts: [{ path: "/Game/IMC", mappings: [{ key: "W", action: "/Game/IA", triggers: [{ class: "Hold", props: { hold_time_threshold: 0.5 } }], modifiers: [{ class: "Negate", props: {} }] }] }] }))
      .toBe('action /Game/IA: Axis2D\ncontext /Game/IMC: 1 mapping(s)\n  W -> /Game/IA triggers: Hold{"hold_time_threshold":0.5} modifiers: Negate');
  });
});
