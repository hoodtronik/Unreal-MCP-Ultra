import { describe, it, expect } from "vitest";
import { formatValue, formatWidgetText, parseWidgetText } from "../../src/widget-text.js";
import { layoutFlags, widgetWriteReport } from "../../src/tools/widget-text.js";

describe("widget text", () => {
  it("parses nesting, classes, values, slots and named slots", () => {
    const { widgets, deletes } = parseWidgetText([
      "// a comment",
      "Root: CanvasPanel",
      '  Title: TextBlock(Text="Hi, (you)", Font=(Size=48,TypefaceFontName="Bo)ld")) slot(LayoutData=(Offsets=(Left=4)), bAutoSize=True)  // note',
      "  Card: /Game/UI/WBP_Card",
      "    Icon: Image in IconSlot",
      "  Title2(Text=\"\")",
      "delete Old",
    ].join("\n"));
    expect(widgets).toEqual([
      { line: 2, name: "Root", class: "CanvasPanel" },
      { line: 3, name: "Title", class: "TextBlock", parent: "Root", props: { Text: "Hi, (you)", Font: '(Size=48,TypefaceFontName="Bo)ld")' }, slot: { LayoutData: "(Offsets=(Left=4))", bAutoSize: "True" } },
      { line: 4, name: "Card", class: "/Game/UI/WBP_Card", parent: "Root" },
      { line: 5, name: "Icon", class: "Image", parent: "Card", in: "IconSlot" },
      { line: 6, name: "Title2", parent: "Root", props: { Text: "" } },
    ]);
    expect(deletes).toEqual([{ line: 7, name: "Old" }]);
  });

  it("accepts a block that is indented as a whole", () => {
    expect(parseWidgetText("    A: Overlay\n      B: Image\n    C: Image").widgets.map((w) => w.parent)).toEqual([undefined, "A", undefined]);
  });

  it("reports the line of a mistake", () => {
    for (const [source, message] of [
      ["A: Overlay\nB: TextBlock(Text=\"x)", /line 2: a " is never closed/],
      ["A: Overlay(X=(1)", /line 1: expected , or \)/],
      ["A: Overlay(X=(1", /line 1: a \( is never closed/],
      ["A: Overlay(X=1, X=2)", /X is given twice/],
      ["A: Overlay(X=)", /X has no value/],
      ["A: Overlay nonsense", /did not expect "nonsense/],
      ["    A: Overlay\n  B: Image\n   C: Image\n\t D: Image", /line 4: the indent mixes/],
    ] as const) expect(() => parseWidgetText(source)).toThrow(message);
  });

  it("prints values so that they parse back unchanged", () => {
    for (const v of ["", "plain", "1.5", "-3", "two words", 'say "hi"', "back\\slash", "a\\n literal", "line\nbreak\ttab", "a,b", "(not closed", "(A=1) tail", '(A="x)\\"y",B=(C=2))', "/Game/T.T", "//", "Texture2D'/Game/T.T'", "é 漢"]) {
      const { widgets } = parseWidgetText(`W: TextBlock(Text=${formatValue(v)}, Z=1)`);
      expect(widgets[0].props).toEqual({ Text: v, Z: "1" });
    }
  });

  it("quotes property names with spaces", () => {
    const t = formatWidgetText([{ name: "A", class: "/Game/W", depth: 0, props: { "In Text": "x y", "Is On?": "True" } }]);
    expect(t).toBe('A: /Game/W("In Text"="x y", "Is On?"=True)');
    expect(parseWidgetText(t).widgets[0].props).toEqual({ "In Text": "x y", "Is On?": "True" });
  });

  it("prints a tree that parses back", () => {
    const t = formatWidgetText([
      { name: "Root", class: "CanvasPanel", depth: 0, props: {} },
      { name: "T", class: "TextBlock", depth: 1, props: { Text: "a b" }, slot: { ZOrder: "2" }, notes: ["Text is bound to GetText"] },
      { name: "N", class: "Image", depth: 1, in: "Body", props: {} },
    ]);
    expect(t).toBe('Root: CanvasPanel\n  T: TextBlock(Text="a b") slot(ZOrder=2)  // Text is bound to GetText\n  N: Image in Body');
    expect(parseWidgetText(t).widgets.map((w) => [w.name, w.parent, w.in])).toEqual([["Root", undefined, undefined], ["T", "Root", undefined], ["N", "Root", "Body"]]);
  });
});

describe("widget reports", () => {
  const base = { problems: [], compileErrors: [], compileErrorsBefore: 0, compileWarnings: [], restored: true, changed: true, saved: true, success: true, dryRun: false, blueprint: "/Game/W" };
  it("never calls a failure a success", () => {
    expect(widgetWriteReport(base, "ok").text).toMatch(/^Written, compiled and saved/);
    expect(widgetWriteReport({ ...base, saved: false, success: false }, "")).toMatchObject({ isError: true, text: expect.stringContaining("SAVING FAILED") });
    expect(widgetWriteReport({ ...base, success: false, problems: [{ line: 3, message: "bad" }] }, "").text).toMatch(/NOT written\. Nothing was changed\.\n {2}<- line 3: bad/);
    expect(widgetWriteReport({ ...base, success: false, restored: false, compileErrors: ["x"] }, "").text).not.toMatch(/Nothing was changed/);
  });
  it("flags layout problems and leaves good layouts alone", () => {
    const w = { name: "T", visible: true, opacity: 1, text: "hello", x: 10, y: 10, w: 100, h: 20, localW: 100, localH: 20, desiredW: 90, desiredH: 20 };
    expect(layoutFlags([w], 200, 100)).toEqual([]);
    expect(layoutFlags([{ ...w, desiredW: 150 }], 200, 100)[0]).toMatch(/needs 150 x 20 but has 100 x 20/);
    expect(layoutFlags([{ ...w, x: 300 }], 200, 100)[0]).toMatch(/completely outside/);
    expect(layoutFlags([{ ...w, x: 150 }], 200, 100)[0]).toMatch(/runs off/);
    expect(layoutFlags([{ ...w, w: 0 }], 200, 100)[0]).toMatch(/no size/);
    expect(layoutFlags([{ ...w, x: 300, visible: false }], 200, 100)).toEqual([]);
  });
});
