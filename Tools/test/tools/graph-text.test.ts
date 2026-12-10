import { describe, it, expect, beforeAll, afterAll } from "vitest";
import { uePost, ueGet, createTestBlueprint, deleteTestBlueprint, uniqueName } from "../helpers.js";
import { formatGraphText, parseGraphText } from "../../src/graph-text.js";

// The text is parsed and printed by the same functions the MCP tools use; only the HTTP layer is the tests' own.
const read = (bp: string, graph = "EventGraph", pins = false) => ueGet("/api/graph-spec", { blueprint: bp, graph, ...(pins ? { pins: "true" } : {}) });
const readText = async (bp: string, graph = "EventGraph", opts = {}) => formatGraphText(await read(bp, graph), opts);
const write = (bp: string, text: string, o: Record<string, any> = {}) =>
  uePost("/api/apply-graph-spec", { blueprint: bp, graph: "EventGraph", ...parseGraphText(text), ...o }, 60_000);
/** Text with the Blueprint's own name removed, to compare graphs of two Blueprints. */
const body = (text: string) => text.split("\n").slice(1).join("\n");
const ok = (d: any) => {
  expect(d.error).toBeUndefined();
  expect(d.problems).toEqual([]);
  expect(d.compileErrors).toEqual([]);
  expect(d).toMatchObject({ success: true, restored: true });
};

describe("graph text", () => {
  const bp = uniqueName("BP_GraphText"), copy = uniqueName("BP_GraphTextCopy");
  const enumPath = `/Game/Test/${uniqueName("E_GraphText")}`, structPath = `/Game/Test/${uniqueName("S_GraphText")}`;
  const asset = (p: string) => `${p}.${p.split("/").pop()}`;

  beforeAll(async () => {
    expect((await uePost("/api/create-enum", { assetPath: enumPath, values: ["Closed", "Wide Open"] })).error).toBeUndefined();
    expect((await uePost("/api/create-struct", { assetPath: structPath, properties: [{ name: "Health", type: "float" }, { name: "Label", type: "string" }] })).error).toBeUndefined();
    for (const name of [bp, copy]) {
      expect((await createTestBlueprint({ name })).error).toBeUndefined();
      for (const [variableName, variableType, isArray] of [["IsOpen", "bool"], ["Speed", "float"], ["Names", "string", true]] as const) {
        expect((await uePost("/api/add-variable", { blueprint: name, variableName, variableType, isArray: !!isArray })).error).toBeUndefined();
      }
    }
  });
  afterAll(async () => {
    for (const n of [bp, copy]) await deleteTestBlueprint(`/Game/Test/${n}`);
    for (const p of [enumPath, structPath]) await uePost("/api/delete-asset", { assetPath: p, force: true });
  });

  const RICH = () => `
    begin = Event BeginPlay
    open = Get IsOpen
    check = Branch(Condition=open.IsOpen)
    math = Call KismetMathLibrary.Add_DoubleDouble(A=1.5, B=speed.Speed)
    speed = Get Speed
    print = Call PrintString(InString="say \\"hi\\"", Duration=math.ReturnValue, TextColor="(R=1.0,G=0.0,B=0.0,A=1.0)") note="why"
    put = Set Speed(Speed=4)
    begin -> check
    check.true -> print -> put
    ev = CustomEvent OnHit[Damage: float, Who: object:Actor, Mode: enum:${asset(enumPath)}, Tags: array<name>]
    sw = SwitchEnum ${asset(enumPath)}(Selection=ev.Mode)
    as = Cast Pawn(Object=ev.Who)
    seq = Sequence
    names = Get Names
    loop = Macro ForEachLoop(Array=names.Names)
    p2 = Call KismetSystemLibrary.PrintString(InString=loop."Array Element") disabled
    made = Make ${asset(structPath)}(Health=3, Label=x)
    parts = Break ${asset(structPath)}(${structPath.split("/").pop()}=made.${structPath.split("/").pop()})
    p3 = Call PrintString(InString=parts.Label)
    move = Call Actor.SetActorLocation(NewLocation_X=10, NewLocation_Z=parts.Health)
    spawn = Node SpawnActorFromClass(Class=PointLight, SpawnTransform=tf.ReturnValue)
    tf = Call Actor.GetTransform
    box = Comment "a box" size=500,300 @0,2000
    ev -> sw
    sw.Closed -> as -> seq
    sw."Wide Open" -> spawn
    seq.then_0 -> loop
    loop.LoopBody -> p2
    seq.then_2 -> p3 -> move`;

  it("writes a graph with every common kind of node, and compiles it", async () => {
    const d = await write(bp, RICH());
    ok(d);
    expect(d).toMatchObject({ applied: true, saved: true, changed: true });
    const text = await readText(bp);
    expect(text).toContain("Event ReceiveBeginPlay");
    expect(text).toContain("Damage: float, Who: object:Actor");
    expect(text).toContain(".\"Wide Open\" -> ");
    expect(text).toMatch(/Make .*\(Health=3(\.0+)?, Label=x\)/);
    expect(text).toContain("seq.then_2 -> ");
    expect(text).toMatch(/NewLocation_Z=\w+\.Health/);
    expect(text).toContain("note=\"why\"");
    // New nodes are laid out: nothing is stacked on anything else.
    const spec = await read(bp);
    expect(new Set(spec.nodes.map((n: any) => `${n.x},${n.y}`)).size).toBe(spec.nodes.length);
  });

  it("changes nothing when its own text is written back, in both modes", async () => {
    const before = await readText(bp);
    for (const mode of ["patch", "replace"]) {
      const d = await write(bp, before, { mode });
      ok(d);
      expect(d).toMatchObject({ changed: false, created: 0, deleted: [] });
      expect(await readText(bp)).toBe(before);
    }
  });

  it("copies a graph to another Blueprint as text", async () => {
    const d = await write(copy, await readText(bp, "EventGraph", { ids: false }));
    ok(d);
    expect(body(await readText(copy, "EventGraph", { ids: false }))).toBe(body(await readText(bp, "EventGraph", { ids: false })));
  });

  it("a dry run reports the result and leaves the graph as it was", async () => {
    const before = await readText(bp);
    const d = await write(bp, "e = CustomEvent DryOnly\np = Call PrintString\ne -> p", { dryRun: true });
    ok(d);
    expect(d).toMatchObject({ changed: true, applied: false, saved: false, created: 2 });
    expect(await readText(bp)).toBe(before);
  });

  it.each([
    ["an unknown pin", "e = CustomEvent Bad1\np = Call PrintString(Nope=1)\ne -> p", /no such input.*InString/, 2],
    ["an unknown function", "p = Call KismetSystemLibrary.Nope", /has no function 'Nope'/, 1],
    ["an impossible wire", "e = CustomEvent Bad2[Who: object:Actor]\np = Call PrintString(Duration=e.Who)\ne -> p", /cannot wire/, 2],
    ["a bad number", "p = Call PrintString(Duration=soon)", /Duration/, 1],
    ["an asset that does not exist", "s = Call GameplayStatics.PlaySound2D(Sound=\"/Game/No/Such.Such\")", /no asset called/, 1],
    ["two wires from one execution output", "e = CustomEvent Bad3\na = Branch\nb = Branch\ne -> a\ne -> b", /pushed out/, 4],
    ["an unknown id", "x = Branch #ABCDEF0123", /no node #ABCDEF0123/, 1],
    ["an unknown variable", "x = Get Missing", /no variable 'Missing'/, 1],
    ["a node kind it cannot create", "x = Node K2Node_Timeline", /cannot be created from text/, 1],
  ])("rejects %s and undoes everything", async (_what, text, message, line) => {
    const before = await readText(bp);
    const d = await write(bp, `new1 = CustomEvent Extra${line}\n${text}`);
    expect(d).toMatchObject({ success: false, applied: false, saved: false, restored: true });
    expect(d.problems.map((p: any) => p.message).join("\n")).toMatch(message);
    expect(d.problems[0].line).toBe(line + 1);
    expect(await readText(bp)).toBe(before);
  });

  it("undoes a write that does not compile", async () => {
    const before = await readText(bp);
    // A cast with nothing to cast is a compile error, not a wiring error.
    const d = await write(bp, "e = CustomEvent NoCompile\nc = Cast Pawn\ne -> c");
    expect(d.problems).toEqual([]);
    expect(d.compileErrors.length).toBeGreaterThan(0);
    expect(d).toMatchObject({ success: false, applied: false, restored: true });
    expect(await readText(bp)).toBe(before);
  });

  it("patches: inserts between two nodes, changes a value, deletes a node", async () => {
    const id = async (re: RegExp) => re.exec(await readText(bp))![1];
    const begin = await id(/Event ReceiveBeginPlay #(\w+)/), branch = await id(/ = Branch\(.*?\) #(\w+)/), comment = await id(/"a box".*#(\w+)/);
    const set = await id(/ = Set Speed\(.*?\) #(\w+)/);
    const d = await write(bp, `b = #${begin}\nc = #${branch}\nmid = Call PrintString(InString=mid)\nb -> mid -> c\ns = Set Speed(Speed=9) #${set}\ndelete #${comment}`);
    ok(d);
    expect(d).toMatchObject({ created: 1, deleted: ["a box"] });
    const text = await readText(bp);
    expect(text).toMatch(/beginPlay -> \w+ -> branch\b/);
    expect(text).toMatch(/Set Speed\(Speed=9(\.0+)?\)/);
    expect(text).not.toContain("a box");
  });

  it("replace removes what the text leaves out", async () => {
    const d = await write(copy, "e = Event BeginPlay\np = Call PrintString(InString=only)\ne -> p", { mode: "replace" });
    ok(d);
    expect((await read(copy)).nodes).toHaveLength(2);
  });

  it("refuses an empty text instead of wiping the graph", async () => {
    expect((await write(copy, "// nothing", { mode: "replace" })).error).toMatch(/no nodes/);
    expect((await read(copy)).nodes).toHaveLength(2);
  });

  it("keeps working after an undo by hand", async () => {
    const before = await readText(copy);
    ok(await write(copy, "z = CustomEvent Zed"));
    const z = /CustomEvent Zed #(\w+)/.exec(await readText(copy))![1];
    ok(await write(copy, `delete #${z}`));
    expect(await readText(copy)).toBe(before);
  });

  it("writes function graphs: entry, return, inputs and a call to the function", async () => {
    expect((await uePost("/api/create-graph", { blueprint: copy, graphName: "Work", graphType: "function" })).error).toBeUndefined();
    const added = await uePost("/api/add-function-parameter", { blueprint: copy, functionName: "Work", paramName: "Amount", paramType: "float" });
    expect(added.error).toBeUndefined();
    ok(await write(copy, "in = Entry\namount = GetLocal Amount\nset = Set Speed(Speed=amount.Amount)\nout = Return\nin -> set -> out", { graph: "Work" }));
    const text = await readText(copy, "Work");
    expect(text).toMatch(/entry -> setSpeed -> return/);
    expect((await write(copy, text, { graph: "Work", mode: "replace" })).changed).toBe(false);
    ok(await write(copy, "e = CustomEvent Run\nw = Call Self.Work(Amount=2)\ne -> w"));
    expect(await readText(copy)).toMatch(/Call Self\.Work\(Amount=2(\.0+)?\)/);
  });

  // Each of these once failed on a graph that ships with the engine.
  it("copies nodes whose pins depend on their wires or settings", async () => {
    const name = uniqueName("BP_GraphTextOdd");
    expect((await createTestBlueprint({ name })).error).toBeUndefined();
    ok(await write(name, `
      ev = CustomEvent Go[Mode: enum:${asset(enumPath)}, Dir: Vector, Pawn: object:Pawn, Any: object:Actor]
      knot = Reroute
      pick = Node K2Node_Select(Index=ev.Mode, "Wide Open"=open, Closed=shut) {Enum="${asset(enumPath)}"}
      scaled = Call KismetMathLibrary.Multiply_VectorVector(A=ev.Dir, B=2.5) {class=K2Node_PromotableOperator, types="B: float"}
      list = Node K2Node_MakeArray("[0]"=ev.Pawn, "[1]"=ev.Any) {types="object:Actor"}
      count = Call KismetArrayLibrary.Array_Length(TargetArray=list.Array)
      all = Call GameplayStatics.GetAllActorsOfClass(ActorClass=Actor)
      put = Call KismetArrayLibrary.Array_Add(NewItem=ev.Pawn, TargetArray=all.OutActors)
      mat = Node K2Node_Select(Index=valid.ReturnValue, "Option 0"="/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial") {types="object:MaterialInterface"}
      valid = Call KismetSystemLibrary.IsValid(Object=ev.Pawn)
      shown = Call GetObjectName(Object=mat.ReturnValue)
      pp = Make PostProcessSettings(BloomIntensity=3)
      print = Call PrintString(InString=pick.ReturnValue)
      move = Call Actor.SetActorLocation(NewLocation=scaled.ReturnValue)
      ev -> knot -> print -> move -> all -> put`));
    const first = await readText(name, "EventGraph", { ids: false });
    expect(first).toContain("BloomIntensity=3");
    const again = await write(name, first, { mode: "replace", dryRun: true });
    ok(again);
    const same = await write(name, await readText(name), { mode: "replace" });
    ok(same);
    expect(same.changed).toBe(false);
    await deleteTestBlueprint(`/Game/Test/${name}`);
  });

  it("does not place new nodes on top of existing ones", async () => {
    const name = uniqueName("BP_GraphTextLayout");
    expect((await createTestBlueprint({ name })).error).toBeUndefined();
    ok(await write(name, `
      tick = Event ReceiveTick @0,352
      over = Event ReceiveActorBeginOverlap @0,176
      begin = Event BeginPlay @0,0`));
    ok(await write(name, `
      begin = Event BeginPlay
      speed = Call KismetSystemLibrary.GetGameTimeInSeconds
      sum = Call KismetMathLibrary.Add_DoubleDouble(A=speed.ReturnValue, B=2.5)
      fast = Call KismetMathLibrary.Greater_DoubleDouble(A=sum.ReturnValue, B=10)
      check = Branch(Condition=fast.ReturnValue)
      begin -> check`));
    const at = [...(await readText(name)).matchAll(/^(\w+) = .* @(-?\d+),(-?\d+)/gm)].map((m) => ({ n: m[1], x: +m[2], y: +m[3] }));
    expect(at.length).toBe(7);
    for (const a of at) for (const b of at) if (a.n < b.n) expect(Math.abs(a.x - b.x) >= 290 || Math.abs(a.y - b.y) >= 90, `${a.n} ${b.n}`).toBe(true);
    await deleteTestBlueprint(`/Game/Test/${name}`);
  });

  it("lists pins on request", async () => {
    const spec = await read(copy, "EventGraph", true);
    expect(spec.nodes.find((n: any) => n.target.endsWith("PrintString")).inputs).toContain("InString: string");
  });

  it("reports missing fields, Blueprints and graphs", async () => {
    expect((await ueGet("/api/graph-spec", { blueprint: bp })).error).toBeDefined();
    expect((await read("BP_Nonexistent_XYZ_999")).error).toBeDefined();
    expect((await read(bp, "NoSuchGraph")).error).toMatch(/Graphs: .*EventGraph/);
    expect((await uePost("/api/apply-graph-spec", {})).error).toMatch(/Missing/);
    expect((await write("BP_Nonexistent_XYZ_999", "a = Branch")).error).toBeDefined();
    expect((await write(bp, "a = Branch", { mode: "sideways" })).error).toMatch(/mode/);
  });
});
