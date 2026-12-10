import { describe, it, expect } from "vitest";
import { formatGraphText, parseGraphText, type GraphSpec, type SpecNode, type SpecWire } from "../../src/graph-text.js";

const A = "AAAAAAAA000000000000000000000001", B = "BBBBBBBB000000000000000000000002", C = "AAAAAAAA100000000000000000000003", D = "DDDDDDDD000000000000000000000004";
const node = (id: string, kind: string, target = "", o: Partial<SpecNode> = {}): SpecNode => ({ id, kind, target, x: 0, y: 0, state: "enabled", ...o });
const exec = (from: string, to: string, o: Partial<SpecWire> = {}): SpecWire => ({ from, fromPin: "then", to, toPin: "execute", exec: true, plainFrom: true, plainTo: true, ...o });
const data = (from: string, fromPin: string, to: string, toPin: string): SpecWire => ({ from, fromPin, to, toPin, exec: false, plainFrom: false, plainTo: false });
const spec = (nodes: SpecNode[], wires: SpecWire[] = []): GraphSpec => ({ blueprint: "/Game/BP.BP", graph: "EventGraph", nodes, wires });

describe("parseGraphText", () => {
  it("reads nodes, values, inline wires and arrows", () => {
    const g = parseGraphText(`
      // a comment
      begin = Event ReceiveBeginPlay #3F2A91C4 @-10,20
      conv = Call KismetMathLibrary.Add_DoubleDouble(A=-1.5, B=2)
      print = Call PrintString(InString="a \\"b\\" -> c // d", Duration=conv.ReturnValue) disabled note="hm"  // why
      begin -> print`);
    expect(g.nodes[0]).toMatchObject({ ref: "begin", kind: "Event", target: "ReceiveBeginPlay", id: "3F2A91C4", x: -10, y: 20, line: 3 });
    expect(g.nodes[1].values).toEqual({ A: "-1.5", B: "2" });
    expect(g.nodes[2]).toMatchObject({ values: { InString: 'a "b" -> c // d' }, state: "disabled", note: "hm" });
    expect(g.wires.map(({ line: _, ...w }) => w)).toEqual([
      { from: "begin", fromPin: "", to: "print", toPin: "" },
      { from: "conv", fromPin: "ReturnValue", to: "print", toPin: "Duration" }]);
  });
  it("reads chains, named pins and pins with spaces", () => {
    const g = parseGraphText(`a = Branch\nb = Branch\nc = Branch\na.else->b->c\na."Return Value" -> c.Condition`);
    expect(g.wires.map((w) => [w.from, w.fromPin, w.to, w.toPin])).toEqual([["a", "else", "b", ""], ["b", "", "c", ""], ["a", "Return Value", "c", "Condition"]]);
  });
  it("reads event inputs with container types", () => {
    const g = parseGraphText(`e = CustomEvent Go[Count:int, Who: object:Actor, M: map<name,float>, "two words" : array<Vector>&]`);
    expect(g.nodes[0].params).toEqual([{ name: "Count", type: "int" }, { name: "Who", type: "object:Actor" }, { name: "M", type: "map<name,float>" }, { name: "two words", type: "array<Vector>&" }]);
  });
  it("reads handles, deletes and lists over several lines", () => {
    const g = parseGraphText(`door = #3F2A91C4\ndelete #AAAA1111, #BBBB2222\nx = Call Foo(\n  A=1, // one\n  B=door.Out,\n)`);
    expect(g.nodes[0]).toEqual({ ref: "door", line: 1, id: "3F2A91C4" });
    expect(g.deletes.map((d) => d.id)).toEqual(["AAAA1111", "BBBB2222"]);
    expect(g.nodes[1].values).toEqual({ A: "1" });
    expect(g.wires).toHaveLength(1);
  });
  it.each([
    ["x = Foo Bar", 1, /not a node kind/],
    ["x = Branch\nx = Branch", 2, /used twice/],
    ["x = Call Foo(A=y.Out)", 1, /nothing in the text is called 'y'/],
    ["x = Branch\nx -> y", 2, /nothing in the text is called 'y'/],
    ["x = Call Foo(A=1", 1, /expected/],
    ['x = Comment "open', 1, /not closed/],
    ["x = Call Foo(A=1, A=2)", 1, /given twice/],
    ["x = #3F2A91C4 disabled", 1, /only names an existing node/],
    ["x = Call", 1, /needs a name/],
    ["x = Branch\n\nx", 3, /expected '=' or '->'/],
    ["x = Branch #12", 1, /an id looks like/],
  ])("explains %j", (text, line, message) => {
    expect(() => parseGraphText(text as string)).toThrow(message as RegExp);
    try { parseGraphText(text as string); } catch (e: any) { expect(e.line).toBe(line); }
  });
});

describe("formatGraphText", () => {
  it("prints execution order, short ids and one chain", () => {
    const text = formatGraphText(spec([
      node(B, "Call", "KismetSystemLibrary.PrintString", { x: 300, values: { InString: "hi", Duration: "2.0" } }),
      node(A, "Event", "ReceiveBeginPlay"), node(D, "Branch", "", { x: 600 })], [exec(A, B), exec(B, D)]));
    expect(text).toBe([
      "// /Game/BP.BP  graph EventGraph",
      "beginPlay = Event ReceiveBeginPlay #AAAAAAAA @0,0",
      "printString = Call KismetSystemLibrary.PrintString(InString=hi, Duration=2.0) #BBBBBBBB @300,0",
      "branch = Branch #DDDDDDDD @600,0", "",
      "beginPlay -> printString -> branch"].join("\n"));
  });
  it("lengthens ids that would be ambiguous and survives loops", () => {
    const text = formatGraphText(spec([node(A, "Branch"), node(C, "Branch", "", { x: 5 })], [exec(A, C), exec(C, A)]));
    expect(text).toContain("#AAAAAAAA0 ");
    expect(text).toContain("#AAAAAAAA1 ");
    expect(parseGraphText(text).wires).toHaveLength(2);
  });
  it("leaves out what cannot be copied when ids are off", () => {
    const text = formatGraphText(spec([node(A, "Event", "ReceiveTick"), node(B, "Node", "K2Node_Timeline", { keepOnly: true, title: "Fade" })], [exec(A, B)]), { ids: false });
    expect(text).toContain("left out, cannot be copied as text: Fade");
    expect(text).not.toContain("#");
    expect(parseGraphText(text).nodes).toHaveLength(1);
  });
  it("loses nothing on the way through text", () => {
    const nodes = [
      node(A, "CustomEvent", "My Event", { params: [{ name: "In Put", type: "map<name,object:/Game/X.X_C>" }, { name: "N", type: "int" }], props: { bCallInEditor: "True" }, note: 'say "x"\nline' }),
      node(B, "Call", "/Game/L.L_C.Do It", { x: -5, y: 7, state: "devonly", values: { "My Pin": "a.b", V: "(X=1.0,Y=2.0)", P: "/Game/T.T", E: "", S: "-> \\ // #é", Num: "1.", T: "true" } }),
      node(C, "Cast", "Pawn pure", { y: 50 }), node(D, "Comment", "two\nlines", { w: 300, h: 200, y: 99 })];
    const wires = [exec(A, B, { fromPin: "OutputDelegate x", plainFrom: false, plainTo: false, toPin: "Run 2" }), data(C, "As Pawn", B, "Who"), data(A, "In Put", B, "Arr"), data(C, "bSuccess", B, "Arr")];
    const text = formatGraphText(spec(nodes, wires));
    const g = parseGraphText(text);
    const full = (r: string) => nodes.find((n) => n.id!.startsWith(g.nodes.find((m) => m.ref === r)!.id!))!.id;
    for (const n of nodes) {
      const m = g.nodes.find((x) => n.id!.startsWith(x.id!))!;
      for (const k of ["kind", "target", "params", "props", "note", "values", "x", "y"] as const) expect(m[k], `${n.kind} ${k}`).toEqual(n[k]);
      expect(m.state ?? "enabled").toBe(n.state);
    }
    const flat = (w: SpecWire) => [w.from, w.fromPin, w.to, w.toPin].join("|");
    expect(g.wires.map((w) => flat({ ...w, from: full(w.from)!, to: full(w.to)! })).sort()).toEqual(wires.map(flat).sort());
  });
});
