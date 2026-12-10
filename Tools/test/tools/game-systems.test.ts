import { describe, it, expect, afterAll } from "vitest";
import { uePost, ueGet, uniqueName } from "../helpers.js";
import { formatOutline, parseOutline } from "../../src/outline-text.js";
import { effectRequest } from "../../src/tools/game-systems.js";

const made: string[] = [];
const fresh = (prefix: string) => {
  const p = `/Game/Test/${uniqueName(prefix)}`;
  made.push(p);
  return p;
};
afterAll(async () => { for (const p of made.reverse()) await uePost("/api/delete-asset", { assetPath: p, force: true }); });

const readTree = (path: string) => ueGet("/api/behavior-tree", { path });
const treeText = async (path: string) => formatOutline((await readTree(path)).nodes);
const writeTree = (path: string, text: string, o: Record<string, any> = {}) =>
  uePost("/api/apply-behavior-tree", { path, nodes: parseOutline(text, ["decorator", "service"]), ...o }, 60_000);
const board = (body: Record<string, any>) => uePost("/api/blackboard", body, 60_000);
const ok = (d: any) => {
  expect(d.error).toBeUndefined();
  expect(d.problems).toEqual([]);
  expect(d.success).toBe(true);
};
const messages = (d: any) => d.problems.map((p: any) => `${p.line ?? 0}: ${p.message}`).join("\n");

const TREE = `Selector
  service DefaultFocus(BlackboardKey=Target)
  Sequence
    decorator Blackboard(BlackboardKey=Target, FlowAbortMode=LowerPriority)
    MoveTo(AcceptableRadius=100, BlackboardKey=Target)
    Wait(WaitTime=1.5)
  Wait(WaitTime=3)`;

describe("blackboard", () => {
  const bb = fresh("BB_Keys");

  it("creates a blackboard with keys and reads it back", async () => {
    const d = await board({ path: bb, keys: [
      { name: "Target", type: "Object", base: "Actor", description: "who to chase" },
      { name: "Alert", type: "Bool", instanceSynced: true },
      { name: "Dist", type: "Float", category: "Senses" },
      { name: "Channel", type: "Enum", base: "ECollisionChannel" },
    ] });
    ok(d);
    expect(d).toMatchObject({ written: true, saved: true });
    const read = await board({ path: bb });
    ok(read);
    expect(read.written).toBe(false);
    expect(read.keys.map((k: any) => `${k.name}:${k.type}`)).toEqual(["SelfActor:Object", "Target:Object", "Alert:Bool", "Dist:Float", "Channel:Enum"]); // SelfActor comes with every blackboard
    read.keys.shift();
    expect(read.keys[0]).toMatchObject({ description: "who to chase", inherited: false });
    expect(read.keys[0].settings.BaseClass).toContain("Actor");
    expect(read.keys[1].instanceSynced).toBe(true);
    expect(read.keys[2].category).toBe("Senses");
    expect(read.keys[3].settings.EnumName).toBe("ECollisionChannel");
  });

  it("changes a key, removes one and inherits from a parent", async () => {
    const parent = fresh("BB_Parent");
    ok(await board({ path: parent, keys: [{ name: "Home", type: "Vector" }] }));
    const d = await board({ path: bb, parent, remove: ["Channel"], keys: [{ name: "Dist", type: "Int" }, { name: "Alert", description: "seen someone" }] });
    ok(d);
    expect(d.parent).toBe(parent);
    expect(d.keys.map((k: any) => `${k.name}:${k.type}:${k.inherited}`)).toEqual(["SelfActor:Object:true", "Home:Vector:true", "Target:Object:false", "Alert:Bool:false", "Dist:Int:false"]);
    expect(d.keys[3]).toMatchObject({ description: "seen someone", instanceSynced: true });
    ok(await board({ path: bb, parent: "", keys: [{ name: "Dist", type: "Float" }] }));
  });

  it("refuses a bad edit as a whole", async () => {
    const before = (await board({ path: bb })).keys;
    const d = await board({ path: bb, remove: ["Nope"], keys: [{ name: "New1", type: "Bool" }, { name: "New2" }, { name: "New3", type: "Colour" }, { name: "Target", base: "NoSuchClassAtAll" }] });
    expect(d.success).toBe(false);
    expect(messages(d)).toMatch(/no key 'Nope'/);
    expect(messages(d)).toMatch(/New2: a new key needs a type/);
    expect(messages(d)).toMatch(/'Colour' is not a key type/);
    expect(messages(d)).toMatch(/no class 'NoSuchClassAtAll'/);
    expect((await board({ path: bb })).keys).toEqual(before);
    const fail = fresh("BB_Never");
    expect((await board({ path: fail, keys: [{ name: "X" }] })).success).toBe(false);
    expect((await board({ path: fail })).error).toMatch(/no Blackboard/);
  });

  it("reports missing fields", async () => {
    expect((await board({})).error).toMatch(/path/);
    expect((await board({ path: "/Game/Test/NoSuchBoard" })).error).toMatch(/no Blackboard/);
    expect((await board({ path: "not a path", keys: [{ name: "A", type: "Bool" }] })).error).toMatch(/not an asset path/);
  });

  describe("behavior tree", () => {
    const bt = fresh("BT_Text");

    it("builds a tree from text, reads it back, and writing that again changes nothing", async () => {
      const d = await writeTree(bt, TREE, { blackboard: bb });
      ok(d);
      expect(d).toMatchObject({ created: 7, saved: true, blackboard: bb, unconnected: 0 });
      const text = await treeText(bt);
      expect(text.replace(/ #\w+/g, "")).toBe(TREE);
      const again = await writeTree(bt, text);
      ok(again);
      expect(again).toMatchObject({ created: 0, removed: [] });
      expect(await treeText(bt)).toBe(text);
      expect(d.nodes.every((n: any) => !n.notes?.some((x: string) => x.startsWith("PROBLEM")))).toBe(true);
    });

    it("edits in place, reorders, adds and removes, keeping the ids", async () => {
      const lines = (await treeText(bt)).split("\n");
      const id = (i: number) => / #(\w+)/.exec(lines[i])![1];
      // swap the two children of the root, change a value, add a task, drop the inner Wait
      const edited = [lines[0], lines[1], lines[6].replace("WaitTime=3", "WaitTime=4"), lines[2], lines[3], lines[4], "    RunEQSQuery", "    Wait(WaitTime=0.25)"]
        .filter((l) => !l.includes("RunEQSQuery")).join("\n");
      const d = await writeTree(bt, edited);
      ok(d);
      expect(d.created).toBe(1);
      expect(d.removed).toEqual([id(5)]);
      const now = (await treeText(bt)).split("\n");
      expect(now[2]).toBe(`  Wait(WaitTime=4) #${id(6)}`);
      expect(now[3]).toBe(lines[2]);
      expect(now[5]).toBe(lines[4]);
      expect(now[6]).toMatch(/^    Wait\(WaitTime=0\.25\) #BTTask_Wait_\d+$/);
      // a value that is left out goes back to its default
      ok(await writeTree(bt, now.map((l) => l.replace("(WaitTime=4)", "")).join("\n")));
      expect((await treeText(bt)).split("\n")[2]).toBe(`  Wait #${id(6)}`);
    });

    it("keeps the comparison of a Blackboard decorator and the parallel's two branches", async () => {
      const p = fresh("BT_More");
      const text = `SimpleParallel(FinishMode=WaitForBackground)
  decorator Blackboard(FloatValue=500, ArithmeticOperation=Greater, BlackboardKey=Dist)
  decorator Cooldown(CoolDownTime=2)
  Wait(WaitTime=1)
  Sequence
    Wait(WaitTime=2)
    RunBehavior`;
      const d = await writeTree(p, text, { blackboard: bb });
      ok(d);
      expect((await treeText(p)).replace(/ #\w+/g, "")).toBe(text);
      const three = await writeTree(p, `${text}\n  Wait`);
      expect(messages(three)).toMatch(/exactly two children/);
    });

    it("refuses a bad tree as a whole and says where", async () => {
      const before = await treeText(bt);
      const d = await writeTree(bt, `Selector
  NoSuchTask
  Wait(WaitTimes=3)
  decorator Wait
  Wait #BTTask_Nope_9`);
      expect(d.success).toBe(false);
      expect(d.saved).toBe(false);
      expect(messages(d)).toMatch(/2: 'NoSuchTask' is not a task or composite/);
      expect(messages(d)).toMatch(/4: 'Wait' is not a decorator/);
      expect(messages(d)).toMatch(/5: there is no #BTTask_Nope_9/);
      const values = await writeTree(bt, "Selector\n  Wait(WaitTimes=3)\n  Wait(WaitTime=soon)\n  MoveTo(BlackboardKey=Nobody)\n  MoveTo(BlackboardKey=Alert)\n  Wait\n    Wait");
      expect(messages(values)).toMatch(/2: .*no property 'WaitTimes'.*WaitTime/s);
      expect(values.success).toBe(false);
      const keys = await writeTree(bt, "Selector\n  MoveTo(BlackboardKey=Nobody)\n  MoveTo(BlackboardKey=Alert)");
      expect(messages(keys)).toMatch(/2: BlackboardKey: .*no key 'Nobody'/);
      expect(messages(keys)).toMatch(/3: BlackboardKey: the key 'Alert' is of type Bool/);
      expect(messages(await writeTree(bt, "Selector\n  Wait\n    Wait"))).toMatch(/3: a task cannot have other nodes under it/);
      expect(messages(await writeTree(bt, "Selector\n  Wait\nSequence"))).toMatch(/3: a tree has one top node/);
      expect(await treeText(bt)).toBe(before);
    });

    it("dry run builds nothing, also for a tree that does not exist yet", async () => {
      const p = fresh("BT_Dry");
      const d = await writeTree(p, TREE, { blackboard: bb, dryRun: true });
      ok(d);
      expect(d).toMatchObject({ dryRun: true, saved: false, created: 7 });
      expect(d.nodes.length).toBe(7);
      expect((await readTree(p)).error).toMatch(/no Behavior Tree/);
      const before = await treeText(bt);
      ok(await writeTree(bt, "Sequence\n  Wait", { dryRun: true }));
      expect(await treeText(bt)).toBe(before);
    });

    it("lists the node classes", async () => {
      const d = await ueGet("/api/behavior-tree-nodes", { filter: "Wait" });
      const wait = d.nodes.find((n: any) => n.class === "Wait");
      expect(wait).toMatchObject({ kind: "task" });
      expect(wait.properties).toContain("WaitTime");
      const all = await ueGet("/api/behavior-tree-nodes", {});
      expect(new Set(all.nodes.map((n: any) => n.kind))).toEqual(new Set(["composite", "task", "decorator", "service"]));
    });

    it("reports missing fields and assets", async () => {
      expect((await readTree("/Game/Test/NoSuchTree")).error).toMatch(/no Behavior Tree/);
      expect((await ueGet("/api/behavior-tree", {})).error).toMatch(/path/);
      expect((await uePost("/api/apply-behavior-tree", { nodes: [] })).error).toMatch(/path/);
      expect((await uePost("/api/apply-behavior-tree", { path: bt })).error).toMatch(/no nodes/);
      expect((await writeTree(bt, "Wait", { blackboard: "/Game/Test/NoSuchBoard" })).error).toMatch(/no Blackboard/);
    });
  });
});

describe("gameplay tags", () => {
  const tags = (body: Record<string, any>) => uePost("/api/gameplay-tags", body, 60_000);
  const root = uniqueName("McpTag");

  it("adds, lists, renames and removes a tag", async () => {
    const add = await tags({ action: "add", tag: `${root}.State.Burning`, comment: "on fire" });
    expect(add).toMatchObject({ success: true, changed: true });
    expect(add.tag).toMatchObject({ tag: `${root}.State.Burning`, explicit: true, comment: "on fire" });
    expect(await tags({ action: "add", tag: `${root}.State.Burning` })).toMatchObject({ success: true, changed: false, existed: true });
    const list = await tags({ action: "list", filter: root });
    expect(list.tags.map((t: any) => `${t.tag}:${t.explicit}`)).toEqual([`${root}:false`, `${root}.State:false`, `${root}.State.Burning:true`]);
    expect(await tags({ action: "rename", tag: `${root}.State.Burning`, to: `${root}.State.Wet` })).toMatchObject({ success: true, changed: true });
    expect((await tags({ action: "list", filter: `${root}.State.Wet` })).tags.length).toBe(1);
    expect(await tags({ action: "remove", tag: `${root}.State.Wet` })).toMatchObject({ success: true, changed: true });
    expect((await tags({ action: "list", filter: `${root}.State.Wet` })).tags).toEqual([]);
  });

  it("says why it cannot", async () => {
    expect((await tags({ action: "add", tag: "Bad Tag," })).error).toMatch(/not a valid tag/);
    expect((await tags({ action: "remove", tag: `${root}.Never` })).error).toMatch(/no tag/);
    expect((await tags({ action: "rename", tag: `${root}.Never`, to: "X" })).error).toMatch(/no tag/);
    expect((await tags({ action: "add" })).error).toMatch(/tag/);
    expect((await tags({ action: "paint", tag: "A" })).error).toMatch(/Unknown action/);
  });
});

describe("gameplay effect", () => {
  const effect = (a: Record<string, any>) => uePost("/api/gameplay-effect", effectRequest(a), 120_000);
  const read = (path: string) => uePost("/api/gameplay-effect", { path });
  const tag = `${uniqueName("McpGe")}.Burning`;
  const ge = fresh("GE_Burn");

  it("lists attributes and components", async () => {
    const d = await ueGet("/api/gas-info", {});
    expect(d.error).toBeUndefined();
    expect(d.attributes).toContain("AbilitySystemTestAttributeSet.Health");
    expect(d.components.map((c: any) => c.class)).toContain("TargetTagsGameplayEffectComponent");
    expect(d.effectProperties).toContain("DurationPolicy");
  });

  it("creates an effect and reads it back from the compiled Blueprint", async () => {
    expect((await uePost("/api/gameplay-tags", { action: "add", tag })).success).toBe(true);
    const d = await effect({ path: ge, duration: 5, period: 1, grantedTags: [tag],
      modifiers: [{ attribute: "AbilitySystemTestAttributeSet.Health", value: -10 }, { attribute: "AbilitySystemTestAttributeSet.Mana", op: "MultiplyAdditive", value: 0.5 }] });
    ok(d);
    expect(d).toMatchObject({ written: true, saved: true });
    const r = await read(ge);
    ok(r);
    expect(r.props.DurationPolicy).toBe("HasDuration");
    expect(r.props.DurationMagnitude).toMatch(/Value=5\b/);
    expect(r.props.Period).toMatch(/Value=1\b/);
    expect(r.modifiers).toEqual([
      { attribute: "AbilitySystemTestAttributeSet.Health", op: "AddBase", value: -10 },
      { attribute: "AbilitySystemTestAttributeSet.Mana", op: "MultiplyAdditive", value: 0.5 },
    ]);
    expect(r.components.length).toBe(1);
    expect(r.components[0].class).toBe("TargetTagsGameplayEffectComponent");
    expect(r.components[0].props.InheritableGrantedTagsContainer).toContain(`TagName="${tag}"`);
  });

  it("changes one thing and leaves the rest", async () => {
    ok(await effect({ path: ge, duration: "infinite", props: { StackingType: "AggregateByTarget", StackLimitCount: "3" } }));
    const r = await read(ge);
    expect(r.props).toMatchObject({ DurationPolicy: "Infinite", StackingType: "AggregateByTarget", StackLimitCount: "3" });
    expect(r.modifiers.length).toBe(2);
    expect(r.components.length).toBe(1);
    ok(await effect({ path: ge, components: [{ class: "TargetTagsGameplayEffectComponent", remove: true }], modifiers: [] }));
    const after = await read(ge);
    expect(after.modifiers).toEqual([]);
    expect(after.components).toEqual([]);
  });

  it("refuses a bad edit as a whole", async () => {
    const before = await read(ge);
    const d = await effect({ path: ge, duration: 2, grantedTags: ["No.Such.Tag.Anywhere"], modifiers: [{ attribute: "AbilitySystemTestAttributeSet.Helth", value: 1 }] });
    expect(d.success).toBe(false);
    expect(messages(d)).toMatch(/no gameplay tag 'No.Such.Tag.Anywhere'/);
    const attr = await effect({ path: ge, duration: 2, modifiers: [{ attribute: "AbilitySystemTestAttributeSet.Helth", value: 1 }, { attribute: "Health", value: 1 }], props: { NoSuchProp: "1" },
      components: [{ class: "NoSuchComponent" }] });
    expect(messages(attr)).toMatch(/no attribute 'Helth'.*Health/);
    expect(messages(attr)).toMatch(/'Health' is not Set.Attribute/);
    expect(messages(attr)).toMatch(/no property 'NoSuchProp'/);
    expect(messages(attr)).toMatch(/'NoSuchComponent' is not a gameplay effect component/);
    const after = await read(ge);
    expect(after.props).toEqual(before.props);
    expect(after.modifiers).toEqual(before.modifiers);
    const never = fresh("GE_Never");
    expect((await effect({ path: never, modifiers: [{ attribute: "Nope.Nope", value: 1 }] })).success).toBe(false);
    expect((await read(never)).error).toMatch(/no Gameplay Effect/);
  });

  it("dry run saves nothing; missing fields are reported", async () => {
    const p = fresh("GE_Dry");
    const d = await effect({ path: p, duration: 3, dryRun: true });
    ok(d);
    expect(d).toMatchObject({ dryRun: true, saved: false, written: false });
    expect(d.props.DurationPolicy).toBe("HasDuration");
    expect((await read(p)).error).toMatch(/no Gameplay Effect/);
    expect((await uePost("/api/gameplay-effect", {})).error).toMatch(/path/);
  });
});
