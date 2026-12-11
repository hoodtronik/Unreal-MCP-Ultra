import { describe, it, expect, afterAll } from "vitest";
import { ueGet, uePost, uniqueName } from "../helpers.js";
import { parseOutline } from "../../src/outline-text.js";
import { abilityRequest } from "../../src/tools/pack6.js";

// Pack 6, the C++ routes: edit_struct, texture_pixels, gameplay_ability, gameplay_cue and eqs. Render targets, the EQS
// editor rebuilding its graph and running a query in the game need a full editor: Tools/test/manual/pack6-e2e.mjs.
const made: string[] = [];
const fresh = (prefix: string) => {
  const p = `/Game/Test/${uniqueName(prefix)}`;
  made.push(p);
  return p;
};
afterAll(async () => { for (const p of made.reverse()) await uePost("/api/delete-asset", { assetPath: p, force: true }); });
const messages = (d: any) => (d.problems ?? []).map((p: any) => p.message).join("\n");
const names = (d: any) => d.members.map((m: any) => m.name);

describe("edit_struct", () => {
  const edit = (body: Record<string, any>) => uePost("/api/edit-struct", body, 60_000);
  const s = fresh("S_Item");

  it("reads members with plain types", async () => {
    expect((await uePost("/api/create-struct", { assetPath: s, properties: [{ name: "Count", type: "int" }, { name: "Label", type: "string" }, { name: "Speed", type: "float" }] })).error).toBeUndefined();
    await uePost("/api/remove-struct-property", { assetPath: s, name: "MemberVar_0" });
    const d = await edit({ path: s });
    expect(names(d)).toEqual(["Count", "Label", "Speed"]);
    expect(d.members.map((m: any) => m.type)).toEqual(["int", "string", expect.stringMatching(/^(float|double)$/)]);
  });

  it("renames, reorders and sets defaults and tooltips in one go", async () => {
    const d = await edit({ path: s, rename: { Label: "Name" }, order: ["Speed", "Name", "Count"], defaults: { Count: 7, Speed: "2.5" }, tooltips: { Name: "Shown in the shop" } });
    expect(messages(d)).toBe("");
    expect(d).toMatchObject({ success: true, saved: true });
    expect(names(d)).toEqual(["Speed", "Name", "Count"]);
    expect(d.members.find((m: any) => m.name === "Count").default).toBe("7");
    expect(Number(d.members.find((m: any) => m.name === "Speed").default)).toBe(2.5);
    expect(d.members.find((m: any) => m.name === "Name").tooltip).toBe("Shown in the shop");
    expect(names(await edit({ path: s }))).toEqual(["Speed", "Name", "Count"]);
  });

  it("changes nothing when one part is wrong, or on a dry run", async () => {
    const before = await edit({ path: s });
    const bad = await edit({ path: s, rename: { Speed: "Pace", Nope: "X" }, defaults: { Count: "lots", Pace: "fast" } });
    expect(bad.success).toBe(false);
    expect(messages(bad)).toMatch(/no member 'Nope'/);
    expect(messages(bad)).toMatch(/'lots' is not a value of Count/);
    expect(messages(bad)).toMatch(/'fast' is not a value of Pace/);
    expect(messages(await edit({ path: s, order: ["Count"] }))).toMatch(/leaves out Speed, Name/);
    expect(messages(await edit({ path: s, rename: { Speed: "Name" } }))).toMatch(/two members would be called 'Name'/);
    expect((await edit({ path: s, rename: { Speed: "Pace" }, dryRun: true })).success).toBe(true);
    expect((await edit({ path: s })).members).toEqual(before.members);
  });

  it("reports missing fields and things that are not structs", async () => {
    expect((await edit({})).error).toMatch(/path/);
    expect((await edit({ path: "/Game/Test/NoSuchStruct" })).error).toMatch(/not a user-defined struct/);
  });
});

describe("texture_pixels", () => {
  const pixels = (body: Record<string, any>) => uePost("/api/texture-pixels", body, 60_000);
  const white = "/Engine/EngineResources/WhiteSquareTexture";

  it("reads a texture's source image: points, a region, an export", async () => {
    const d = await pixels({ path: white, points: [[0, 0]], uv: false });
    expect(d.success).toBe(true);
    expect(d.from).toBe("source image");
    expect(d.width).toBeGreaterThan(0);
    expect(d.samples[0].value.slice(0, 3)).toEqual(d.values.startsWith("0-255") ? [255, 255, 255] : [1, 1, 1]);
    expect(d.stats.min).toEqual(d.stats.max);
    const uv = await pixels({ path: white, points: [[1, 1]], uv: true });
    expect(uv.samples[0]).toMatchObject({ x: d.width - 1, y: d.height - 1 });
  });

  it("says what is wrong", async () => {
    const out = await pixels({ path: white, points: [[100000, 0]], region: { x: -1, y: 0, w: 2, h: 2 }, exportPng: "relative.png" });
    expect(out.success).toBe(false);
    expect(messages(out)).toMatch(/outside the/);
    expect(messages(out)).toMatch(/region does not fit/);
    expect((await pixels({ path: white, exportPng: "relative.png" })).problems[0].message).toMatch(/full file path/);
    expect((await pixels({})).error).toMatch(/path/);
    expect((await pixels({ path: "/Engine/EngineMaterials/WorldGridMaterial" })).error).toMatch(/not a texture/);
  });
});

describe("gameplay ability and cue", () => {
  const ability = (a: Record<string, any>) => uePost("/api/gameplay-ability", abilityRequest(a), 120_000);
  const cue = (body: Record<string, any>) => uePost("/api/gameplay-cue", body, 120_000);
  const root = uniqueName("McpGa");
  const ga = fresh("GA_Dash"), ge = fresh("GE_Cost"), gcs = fresh("GC_Hit"), gca = fresh("GC_Loop");

  it("creates an ability with tags, a cost and a policy, and reads it back", async () => {
    for (const t of [`${root}.Dash`, `GameplayCue.${root}.Hit`]) expect((await uePost("/api/gameplay-tags", { action: "add", tag: t })).success).toBe(true);
    expect((await uePost("/api/gameplay-effect", { path: ge, props: { DurationPolicy: "Instant" } })).success).toBe(true);
    const d = await ability({ path: ga, tags: { AbilityTags: [`${root}.Dash`] }, cost: ge, instancing: "perActor" });
    expect(messages(d)).toBe("");
    expect(d).toMatchObject({ success: true, written: true, saved: true });
    const r = await uePost("/api/gameplay-ability", { path: ga });
    expect(r.props.AbilityTags).toContain(`TagName="${root}.Dash"`);
    expect(r.props.CostGameplayEffectClass).toMatch(/GE_Cost\w*_C/);
    expect(r.props.InstancingPolicy).toBe("InstancedPerActor");
  });

  it("refuses an ability edit as a whole", async () => {
    const before = (await uePost("/api/gameplay-ability", { path: ga })).props;
    const d = await ability({ path: ga, tags: { AbilityTags: ["No.Such.Tag.Anywhere"] }, props: { NoSuchProp: "1" } });
    expect(d.success).toBe(false);
    expect(messages(d)).toMatch(/No.Such.Tag.Anywhere/);
    expect((await uePost("/api/gameplay-ability", { path: ga })).props).toEqual(before);
    expect((await uePost("/api/gameplay-ability", { path: ge })).error).toMatch(/not a Gameplay Ability/);
  });

  it("creates static and actor cue notifies for a tag and lists them", async () => {
    const tag = `GameplayCue.${root}.Hit`;
    const s = await cue({ path: gcs, props: { GameplayCueTag: `(TagName="${tag}")` }, requireTags: [tag] });
    expect(messages(s)).toBe("");
    expect(s.saved).toBe(true);
    const a = await cue({ path: gca, parent: "GameplayCueNotify_Actor", props: { GameplayCueTag: `(TagName="${tag}")` }, requireTags: [tag] });
    expect(a.saved).toBe(true);
    expect((await cue({ path: gcs })).props.GameplayCueTag).toContain(tag);
    // A notify keeps its kind when it is changed later without one.
    expect((await cue({ path: gca, props: { bAutoDestroyOnRemove: "True" } })).success).toBe(true);
    const info = await ueGet("/api/gas-info", {});
    expect(info.cues.join("\n")).toMatch(/GC_Hit/);
    expect(info.cues.join("\n")).toMatch(/GC_Loop/);
    expect(info.cueTags).toContain(tag);
  });
});

describe("eqs", () => {
  const eqs = (body: Record<string, any>) => uePost("/api/env-query", body, 60_000);
  const q = fresh("EQS_Near");
  const text = "SimpleGrid(GridSize=600, SpaceBetween=(DefaultValue=200), ProjectionData=(TraceMode=None))\n  test Distance(TestPurpose=Score, ScoringEquation=InverseLinear)\n  test Random(TestPurpose=Score)";

  it("lists generators and tests with their values", async () => {
    const d = await eqs({ action: "nodes" });
    const grid = d.nodes.find((n: any) => n.class === "SimpleGrid");
    expect(grid.kind).toBe("generator");
    expect(grid.properties).toMatch(/values: .*GridSize/);
    expect(d.nodes.find((n: any) => n.class === "Distance").kind).toBe("test");
  });

  it("writes a query from text, creating it, and reads it back", async () => {
    const dry = await eqs({ action: "write", path: q, nodes: parseOutline(text, ["test"]), dryRun: true });
    expect(dry.success).toBe(true);
    expect((await eqs({ action: "read", path: q })).error).toMatch(/not an Environment Query/);
    const d = await eqs({ action: "write", path: q, nodes: parseOutline(text, ["test"]) });
    expect(messages(d)).toBe("");
    expect(d).toMatchObject({ success: true, saved: true });
    const r = await eqs({ action: "read", path: q });
    expect(r.nodes.map((n: any) => `${n.depth}${n.kind}:${n.class}`)).toEqual(["0node:SimpleGrid", "1test:Distance", "1test:Random"]);
    expect(r.nodes[0].props).toMatchObject({ GridSize: "600", SpaceBetween: "200" });
    expect(r.nodes[1].props).toMatchObject({ TestPurpose: "Score", ScoringEquation: "InverseLinear" });
  });

  it("refuses a bad outline as a whole", async () => {
    const before = await eqs({ action: "read", path: q });
    const d = await eqs({ action: "write", path: q, nodes: parseOutline("NotAGenerator\n  test Nope\nSimpleGrid(GridSize=lots, Bogus=1)", ["test"]) });
    expect(d.success).toBe(false);
    expect(messages(d)).toMatch(/'NotAGenerator' is not a generator/);
    expect(messages(d)).toMatch(/GridSize: 'lots' is not a float/);
    expect(messages(d)).toMatch(/no property 'Bogus'/);
    expect(messages(await eqs({ action: "write", path: q, nodes: parseOutline("test Distance", ["test"]) }))).toMatch(/top line is a generator/);
    expect((await eqs({ action: "read", path: q })).nodes).toEqual(before.nodes);
  });

  it("says what is missing", async () => {
    expect((await eqs({ action: "read" })).error).toMatch(/path/);
    expect((await eqs({ action: "write", path: q })).error).toMatch(/nodes/);
    expect((await eqs({ action: "run", path: q })).error).toMatch(/querier/);
    expect((await eqs({ action: "run", path: q, querier: "Nobody" })).error).toMatch(/No actor 'Nobody'|No world/);
    expect((await eqs({ action: "paint", path: q })).error).toMatch(/action must be/);
  });
});
