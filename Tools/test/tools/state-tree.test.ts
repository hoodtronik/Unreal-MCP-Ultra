import { describe, it, expect, afterAll } from "vitest";
import { uePost, uniqueName } from "../helpers.js";
import { parseOutline } from "../../src/outline-text.js";
import { formatStateTree } from "../../src/tools/state-tree.js";
import { parseWidgetText } from "../../src/widget-text.js";

// The optional BlueprintMCPGameSystems plugin. The suite builds it into the test project when it has been compiled
// for this engine (see bootstrap.ts); without it these tests are skipped.
const probe = await uePost("/api/state-tree-nodes", {}).catch(() => null);
const installed = Array.isArray(probe?.nodes);
const describeInstalled = installed ? describe : describe.skip;

const made: string[] = [];
const fresh = (prefix: string) => {
  const p = `/Game/Test/${uniqueName(prefix)}`;
  made.push(p);
  return p;
};
afterAll(async () => { for (const p of made.reverse()) await uePost("/api/delete-asset", { assetPath: p, force: true }); });

const KEYWORDS = ["task", "if", "on", "evaluator", "global"];
const read = (path: string) => uePost("/api/state-tree", { path });
const readText = async (path: string) => formatStateTree(await read(path));
const write = (path: string, text: string, o: Record<string, any> = {}) =>
  uePost("/api/apply-state-tree", { path, nodes: parseOutline(text, KEYWORDS), ...o }, 60_000);
const ok = (d: any) => {
  expect(d.error).toBeUndefined();
  expect(d.problems).toEqual([]);
  expect(d.success).toBe(true);
};
const messages = (d: any) => d.problems.map((p: any) => `${p.line ?? 0}: ${p.message}`).join("\n");

const TREE = `Root
  Idle
    task Delay(Duration=2)
    on Completed -> Patrol
  Patrol
    if CompareInt(Left=@Parameters.Count, Right=1)
    task Delay(Duration=@Parameters.Wait)
    on Completed(Priority=High) -> Idle
      if CompareInt(Left=@Parameters.Count, Right=2, Operator=Greater)`;
const PARAMETERS = [{ name: "Wait", type: "Float", value: "1.5" }, { name: "Count", type: "Int", value: "1" }];

describeInstalled("state tree as text", () => {
  let tree = "";

  it("lists node types and schemas", async () => {
    const d = await uePost("/api/state-tree-nodes", { filter: "Delay" });
    const delay = d.nodes.find((n: any) => n.class === "Delay");
    expect(delay).toMatchObject({ kind: "task" });
    expect(delay.properties).toContain("Duration");
    expect(d.schemas).toContain("StateTreeComponentSchema");
  });

  it("a new tree needs a schema", async () => {
    const d = await write(fresh("ST_NoSchema"), TREE);
    expect(d.error).toContain("schema");
  });

  it("builds a tree that compiles, and reads it back", async () => {
    tree = fresh("ST_Guard");
    const d = await write(tree, TREE, { schema: "StateTreeComponentSchema", parameters: PARAMETERS });
    ok(d);
    expect(d).toMatchObject({ saved: true, ready: true, schema: "StateTreeComponentSchema" });
    const text = await readText(tree);
    expect(text).toMatch(/parameters: Wait: Float = 1\.5\d*, Count: Int = 1/);
    expect(text).toMatch(/^Root #[0-9a-f]{8}$/m);
    expect(text).toMatch(/^ {4}task Delay\(Duration=2\) #[0-9a-f]{8}$/m);
    expect(text).toMatch(/^ {4}on Completed #[0-9a-f]{8} -> Patrol$/m);
    expect(text).toMatch(/^ {4}if CompareInt\(.*Left=@Parameters\.Count.*\) #/m);
    expect(text).toMatch(/task Delay\(Duration=@Parameters\.Wait\)/);
    expect(text).toMatch(/^ {4}on Completed\(Priority=High\) #[0-9a-f]{8} -> Idle$/m);
    expect(text).toMatch(/^ {6}if CompareInt\(.*Operator=Greater.*\) #/m);
  });

  it("writing what was read changes nothing, and an edit keeps the ids", async () => {
    const before = await readText(tree);
    const body = before.split("\n").filter((l) => !l.startsWith("//")).join("\n");
    const same = await write(tree, body);
    ok(same);
    expect(same).toMatchObject({ created: 0, removed: [] });
    expect(await readText(tree)).toBe(before);

    const edited = await write(tree, body.replace("Duration=2", "Duration=5"));
    ok(edited);
    expect(edited.created).toBe(0);
    expect(await readText(tree)).toBe(before.replace("Duration=2", "Duration=5"));
  });

  it("refuses a bad edit and leaves the tree as it was", async () => {
    const before = await readText(tree);
    const body = before.split("\n").filter((l) => !l.startsWith("//")).join("\n");
    const unknown = await write(tree, `${body}\n  Extra\n    task NoSuchTask(X=1)`);
    expect(unknown.success).toBe(false);
    expect(messages(unknown)).toMatch(/NoSuchTask.*is not a task/);
    const property = await write(tree, body.replace("Duration=5", "Durration=5"));
    expect(messages(property)).toMatch(/no property 'Durration'.*Duration/s);
    const binding = await write(tree, body.replace("@Parameters.Wait", "@Nowhere.Wait"));
    expect(messages(binding)).toMatch(/nothing called 'Nowhere'.*Parameters/s);
    const target = await write(tree, body.replace("-> Patrol", "-> Elsewhere"));
    expect(messages(target)).toMatch(/Elsewhere/);
    expect(await readText(tree)).toBe(before);
  });

  it("a dry run of a new tree makes nothing", async () => {
    const path = fresh("ST_Dry");
    const d = await write(path, TREE, { schema: "StateTreeComponentSchema", parameters: PARAMETERS, dryRun: true });
    ok(d);
    expect(d).toMatchObject({ dryRun: true, saved: false });
    // A dry run of an existing tree reads back with the ids of the asset, not of the copy it was tried on.
    const before = await readText(tree);
    const again = await write(tree, before.split("\n").filter((l) => !l.startsWith("//")).join("\n"), { dryRun: true });
    ok(again);
    expect(formatStateTree(again)).toBe(before);
    expect((await read(path)).error).toContain("no StateTree");
  });

  it("removes what the text leaves out", async () => {
    const d = await write(tree, "Root\n  Only\n    task Delay(Duration=1)\n    on Completed -> Succeeded");
    ok(d);
    expect(d.removed.length).toBeGreaterThan(5);
    const text = await readText(tree);
    expect(text).not.toContain("Patrol");
    expect(text).toMatch(/on Completed #[0-9a-f]{8} -> Succeeded/);
  });

  it("reports missing fields and a missing asset", async () => {
    expect((await uePost("/api/state-tree", {})).error).toContain("path");
    expect((await read("/Game/Test/ST_DoesNotExist")).error).toContain("no StateTree");
    expect((await uePost("/api/apply-state-tree", { path: "/Game/Test/ST_X", nodes: [] })).error).toContain("empty");
  });
});

describeInstalled("widget view models", () => {
  const vm = uniqueName("VM_Player");
  const wbp = uniqueName("WBP_Hud");
  const models = (body: Record<string, any>) => uePost("/api/view-models", { blueprint: wbp, ...body }, 60_000);

  it("sets up a view model class and a widget", async () => {
    const made1 = await uePost("/api/create-blueprint", { blueprintName: vm, packagePath: "/Game/Test", parentClass: "MVVMViewModelBase", blueprintType: "Normal" });
    expect(made1.error).toBeUndefined();
    made.push(`/Game/Test/${vm}`);
    expect((await uePost("/api/add-variable", { blueprint: vm, variableName: "Health", variableType: "float" })).error).toBeUndefined();
    expect((await uePost("/api/create-widget-blueprint", { name: wbp, packagePath: "/Game/Test" })).error).toBeUndefined();
    made.push(`/Game/Test/${wbp}`);
    const layout = await uePost("/api/apply-widget-spec", { blueprint: wbp, mode: "replace", ...parseWidgetText("Root: CanvasPanel\n  HealthBar: ProgressBar") }, 60_000);
    expect(layout.problems ?? []).toEqual([]);
  });

  it("reads a widget with no view models", async () => {
    const d = await models({});
    expect(d).toMatchObject({ success: true, viewModels: [], bindings: [] });
  });

  it("adds a view model and a binding, and reads them back", async () => {
    const d = await models({
      viewModels: [{ name: "Player", class: `/Game/Test/${vm}`, creation: "CreateInstance" }],
      bindings: [{ from: "Player.Health", to: "HealthBar.Percent", mode: "OneTime" }],
    });
    expect(d.problems).toEqual([]);
    expect(d).toMatchObject({ success: true, saved: true });
    const back = await models({});
    expect(back.viewModels).toEqual([expect.objectContaining({ name: "Player", creation: "CreateInstance" })]);
    expect(back.bindings).toEqual([expect.objectContaining({ from: "Player.Health", to: "HealthBar.Percent", mode: "OneTimeToDestination", enabled: true })]);
  });

  it("refuses a bad binding and leaves the widget as it was", async () => {
    const before = await models({});
    const d = await models({ bindings: [{ from: "Player.Mana", to: "HealthBar.Percent" }] });
    expect(d.success).toBe(false);
    expect(d.problems[0].message).toMatch(/no field 'Mana'.*Health/s);
    const model = await models({ viewModels: [{ name: "Other", class: "Actor" }] });
    expect(model.problems[0].message).toContain("not a view model class");
    const after = await models({});
    expect(after.viewModels).toEqual(before.viewModels);
    expect(after.bindings).toEqual(before.bindings);
  });

  it("removes a binding and a view model", async () => {
    const d = await models({ bindings: [{ from: "Player.Health", to: "HealthBar.Percent", remove: true }], viewModels: [{ name: "Player", remove: true }] });
    expect(d.problems).toEqual([]);
    expect(await models({})).toMatchObject({ viewModels: [], bindings: [] });
  });

  it("reports a missing widget", async () => {
    expect((await uePost("/api/view-models", {})).error).toContain("blueprint");
    expect((await uePost("/api/view-models", { blueprint: "WBP_DoesNotExist" })).error).toContain("no Widget Blueprint");
  });
});
