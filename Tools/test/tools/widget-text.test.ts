import { describe, it, expect, beforeAll, afterAll } from "vitest";
import { uePost, ueGet, uniqueName } from "../helpers.js";
import { formatWidgetText, parseWidgetText } from "../../src/widget-text.js";

const read = (blueprint: string) => ueGet("/api/widget-spec", { blueprint });
const readText = async (blueprint: string) => formatWidgetText((await read(blueprint)).widgets);
const write = (blueprint: string, text: string, o: Record<string, any> = {}) => uePost("/api/apply-widget-spec", { blueprint, ...parseWidgetText(text), ...o }, 60_000);
const animate = (blueprint: string, animation: string, o: Record<string, any>) => uePost("/api/write-widget-animation", { blueprint, animation, ...o }, 60_000);
const ok = (d: any) => {
  expect(d.error).toBeUndefined();
  expect(d.problems).toEqual([]);
  expect(d.compileErrors).toEqual([]);
  expect(d).toMatchObject({ success: true, restored: true });
};

const LAYOUT = `Root: CanvasPanel
  Title: TextBlock(Text="Week 4, \\"Joy\\"", Justification=Center) slot(LayoutData=(Offsets=(Left=40,Top=20,Right=600,Bottom=80)), ZOrder=2)
  Box: SizeBox(WidthOverride=300)
    Rows: VerticalBox
      A: TextBlock(Text=A)
      B: Image(ColorAndOpacity=(R=1,G=0.5,B=0.25,A=1)) slot(Padding=(Left=4,Top=3,Right=2,Bottom=1), HorizontalAlignment=HAlign_Center)
      C: ProgressBar(Percent=0.25)`;

describe("widget text", () => {
  const made: string[] = [];
  const create = async () => {
    const name = uniqueName("WBP_Text");
    const r = await uePost("/api/create-widget-blueprint", { name, packagePath: "/Game/Test" });
    expect(r.error).toBeUndefined();
    made.push(name);
    return name;
  };
  let bp = "";
  beforeAll(async () => { bp = await create(); });
  afterAll(async () => { for (const n of made.reverse()) await uePost("/api/delete-asset", { assetPath: `/Game/Test/${n}`, force: true }); });

  it("writes a layout, reads it back, and writing that again changes nothing", async () => {
    const d = await write(bp, LAYOUT, { mode: "replace" });
    ok(d);
    expect(d).toMatchObject({ created: 7, saved: true });
    const text = await readText(bp);
    expect(text).toContain('Title: TextBlock(Text="Week 4, \\"Joy\\""');
    expect(text).toContain("Offsets=(Left=40,Top=20,Right=600,Bottom=80)");
    expect(text).toContain("WidthOverride=300");
    expect(text).toContain("Percent=0.25");
    const again = await write(bp, text, { mode: "replace" });
    ok(again);
    expect(again.changed).toBe(false);
    const box = (await read(bp)).widgets.find((w: any) => w.name === "Box");
    expect(box.props.bOverride_WidthOverride ?? "True").toBe("True");
  });

  it("copies a layout to another Widget Blueprint", async () => {
    const copy = await create();
    const text = await readText(bp);
    ok(await write(copy, text, { mode: "replace" }));
    expect(await readText(copy)).toBe(text);
  });

  it("patches: changes one value, reorders, inserts, moves, wraps the root and deletes", async () => {
    const names = async () => (await read(bp)).widgets.map((w: any) => `${w.depth}${w.name}`).join(" ");
    ok(await write(bp, 'A(Text="New")'));
    expect((await readText(bp))).toContain("A: TextBlock(Text=New)");
    expect(await names()).toBe("0Root 1Title 1Box 2Rows 3A 3B 3C");
    ok(await write(bp, "Rows\n  A\n  New1: Spacer\n  C"));
    expect(await names()).toBe("0Root 1Title 1Box 2Rows 3A 3New1 3B 3C");
    ok(await write(bp, "Rows\n  C\n  A"));
    expect(await names()).toMatch(/3C 3A/);
    ok(await write(bp, "Root\n  New1\ndelete B"));
    expect(await names()).toBe("0Root 1Title 1Box 2Rows 3C 3A 1New1");
    ok(await write(bp, "Box\n  A\nRoot\n  Rows")); // the Size Box trades its only child
    expect(await names()).toBe("0Root 1Title 1Box 2A 1New1 1Rows 2C");
    ok(await write(bp, "Box\n  Rows\n    C\n    A"));
    expect(await names()).toBe("0Root 1Title 1Box 2Rows 3C 3A 1New1");
    ok(await write(bp, "Outer: Overlay\n  Root"));
    expect(await names()).toBe("0Outer 1Root 2Title 2Box 3Rows 4C 4A 2New1");
    ok(await write(bp, LAYOUT, { mode: "replace" }));
    expect(await names()).toBe("0Root 1Title 1Box 2Rows 3A 3B 3C");
  });

  it("undoes everything when one line is wrong, and says which", async () => {
    const before = await readText(bp);
    for (const [text, line, message] of [
      ["Root\n  X1: TextBlock(Txt=1)", 2, /has no property 'Txt'.*Text/],
      ["Root\n  X1: TextBlock(Justification=Sideways)", 2, /Justification/],
      ["Root\n  X1: TextBlock(Font=(Sizee=3))", 2, /Font/],
      ["Root\n  X1: Nonsense", 2, /not a widget class/],
      ["Root\n  X1", 2, /there is no widget 'X1'/],
      ["Title\n  X1: Image", 2, /cannot hold other widgets/],
      ["Box\n  X1: Image", 2, /holds only one widget/],
      ["X1: Image", 1, /only one widget can be at the top/],
      ["Title: Image", 1, /cannot change class/],
      ["Rows\n  Root", 2, /inside itself/],
      [`Root\n  X1: /Game/Test/${bp}`, 2, /is or contains this Widget Blueprint/],
      ["Root\n  X1: Image in Body", 2, /no named slot 'Body'/],
      ["delete X1", 1, /to delete/],
    ] as const) {
      const d = await write(bp, text);
      expect(d.problems?.[0], `${text} -> ${JSON.stringify(d).slice(0, 600)}`).toMatchObject({ line });
      expect(d.problems[0].message).toMatch(message);
      expect(d).toMatchObject({ success: false, restored: true, saved: false });
      expect(await readText(bp)).toBe(before);
    }
  });

  it("dry run builds and compiles, then restores", async () => {
    const before = await readText(bp);
    const d = await write(bp, "Root\n  Dry: Button\ndelete Box", { dryRun: true });
    ok(d);
    expect(d).toMatchObject({ changed: true, saved: false, created: 1, dryRun: true });
    expect(await readText(bp)).toBe(before);
    ok(await write(bp, "Root\n  Dry: Button")); // the name is free again
    ok(await write(bp, "delete Dry"));
  });

  it("fills the named slot of a placed Widget Blueprint", async () => {
    const card = await create(), page = await create();
    ok(await write(card, "Frame: Border\n  Body: NamedSlot"));
    ok(await write(page, `Root: Overlay\n  Card: /Game/Test/${card}\n    Inside: TextBlock(Text="in the card") in Body`));
    const text = await readText(page);
    expect(text).toContain("Inside: TextBlock(Text=\"in the card\") in Body");
    expect((await write(page, text, { mode: "replace" })).changed).toBe(false);
    const loop = await write(card, `Frame\n  Body\n    Page: /Game/Test/${page}`);
    expect(loop.problems[0].message).toMatch(/is or contains/);
  });

  it("writes, reads, replaces and removes an animation", async () => {
    const d = await animate(bp, "Intro", {
      tracks: [
        { widget: "Title", property: "RenderOpacity", channels: { Value: [{ time: 0, value: 0 }, { time: 0.5, value: 1, ease: "linear" }] } },
        { widget: "Title", property: "RenderTransform", channels: { Y: [{ time: 0, value: 50 }, { time: 1, value: 0 }], Angle: [{ time: 0, value: 5, ease: "hold" }] } },
        { widget: "Title", property: "Slot.LayoutData.Offsets", channels: { Left: [{ time: 0, value: 1 }], Top: [{ time: 0, value: 2 }], Right: [{ time: 0, value: 3 }], Bottom: [{ time: 0, value: 4 }] } },
        { widget: "B", property: "ColorAndOpacity", channels: { R: [{ time: 0, value: 0.1 }], A: [{ time: 0, value: 0.4 }] } },
        { widget: "self", property: "RenderOpacity", channels: { Value: [{ time: 2, value: 1 }] } },
      ],
    });
    ok(d);
    const intro = d.animations.find((a: any) => a.name === "Intro");
    expect(intro.end).toBeCloseTo(2, 3);
    const track = (w: string, p: string) => intro.tracks.find((t: any) => t.widget === w && t.property === p).channels;
    expect(track("Title", "RenderOpacity").Value).toMatchObject([{ time: 0, value: 0, ease: "smooth" }, { time: 0.5, value: 1, ease: "linear" }]);
    expect(track("Title", "RenderTransform")).toMatchObject({ Y: [{ value: 50 }, { time: 1, value: 0 }], Angle: [{ value: 5, ease: "hold" }] });
    expect(track("Title", "Slot.LayoutData.Offsets")).toMatchObject({ Left: [{ value: 1 }], Top: [{ value: 2 }], Right: [{ value: 3 }], Bottom: [{ value: 4 }] });
    expect(track("self", "RenderOpacity").Value).toHaveLength(1);

    const bad = await animate(bp, "Intro", { tracks: [{ widget: "Title", property: "Text", channels: {} }] });
    expect(bad).toMatchObject({ success: false, restored: true });
    expect(bad.problems[0].message).toMatch(/cannot be animated.*RenderOpacity/);
    const none = await animate(bp, "Intro", { tracks: [{ widget: "Nobody", property: "RenderOpacity", channels: {} }] });
    expect(none.problems[0].message).toMatch(/no such widget/);
    const channel = await animate(bp, "Intro", { tracks: [{ widget: "Title", property: "RenderTransform", channels: { Z: [{ time: 0, value: 1 }] } }] });
    expect(channel.problems[0].message).toMatch(/no channel 'Z'.*ScaleX/);

    const one = await animate(bp, "Intro", { replace: true, tracks: [{ widget: "Title", property: "RenderOpacity", channels: { Value: [{ time: 0, value: 1 }, { time: 3, value: 0 }] } }] });
    ok(one);
    expect(one.animations[0].tracks).toHaveLength(1);
    const dry = await animate(bp, "Intro", { remove: true, dryRun: true });
    ok(dry);
    expect(dry.animations).toHaveLength(1);
    const gone = await animate(bp, "Intro", { remove: true });
    ok(gone);
    expect(gone.animations).toEqual([]);
    expect((await animate(bp, "Intro", { remove: true })).problems[0].message).toMatch(/no animation/);
  });

  it("rejects missing fields and unknown Blueprints", async () => {
    expect((await ueGet("/api/widget-spec", {})).error).toMatch(/blueprint/);
    expect((await read("WBP_DoesNotExist")).error).toBeTruthy();
    expect((await write(bp, "")).error).toMatch(/Nothing to write/);
    expect((await write(bp, "Root", { mode: "x" })).error).toMatch(/mode/);
    expect((await write("WBP_DoesNotExist", "Root")).error).toBeTruthy();
    expect((await uePost("/api/write-widget-animation", { blueprint: bp })).error).toMatch(/animation/);
    expect((await uePost("/api/widget-preview", {})).error).toMatch(/blueprint/);
  });
});
