import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { ensureUE, ueGet, uePost } from "../ue-bridge.js";
import { formatWidgetText, parseWidgetText, WidgetTextError, type ParsedWidgets } from "../widget-text.js";

// CLAUDE-NOTE (2026-12-10): UMG layouts as text, widget animations and off-screen previews. Syntax: ../widget-text.ts.
// The guarded edit: BlueprintMCPHandlers_WidgetText.cpp. The preview: end of BlueprintMCPHandlers_Screenshot.cpp.

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

const SYNTAX = `Text format, one widget per line, children indented under their parent:
  Root: CanvasPanel
    Title: TextBlock(Text="Week 4", Justification=Center) slot(LayoutData=(Offsets=(Left=40,Top=20,Right=600,Bottom=80)))
    Card: /Game/UI/WBP_Card
      Icon: Image in IconSlot
Name: Class(Property=value, ...) slot(Property=value, ...). slot(...) is how it sits in its parent panel. Structs are written (X=1,Y=2); quote text. A Widget Blueprint is placed by its asset path. 'in X' fills the named slot X.
An existing widget is found by its name; its class may be left out. 'delete Name' removes a widget and everything in it. // starts a comment.
Canvas slot: LayoutData=(Offsets=(Left=x,Top=y,Right=width,Bottom=height),Anchors=(Minimum=(X=0,Y=0),Maximum=(X=0,Y=0)),Alignment=(X=0,Y=0)). When stretched by anchors, Right/Bottom are margins.`;

/** Report shared by write_widget_text and widget_animation. Exported for tests. */
export function widgetWriteReport(data: any, done: string): { text: string; isError: boolean } {
  const out: string[] = [];
  const failed = data.problems.length > 0 || data.compileErrors.length > data.compileErrorsBefore;
  if (!data.restored) out.push("<- It was undone but the Widget Blueprint does NOT match what it was before. Do not save it; reload it from disk.");
  if (failed) {
    out.push(`NOT written${data.problems.length ? "" : ": the Widget Blueprint would not compile"}.${data.restored ? " Nothing was changed." : ""}`);
    for (const p of data.problems) out.push(`  <- ${p.line ? `line ${p.line}: ` : ""}${p.message}`);
    for (const e of data.compileErrors) out.push(`  <- compile error: ${e}`);
  } else if (!data.changed) out.push("No change: it already matches.");
  else if (data.dryRun) out.push(`Dry run OK: built and compiled for real, then undone. ${done}`);
  else out.push(`${data.saved ? "Written, compiled and saved" : "<- Written and compiled, but SAVING FAILED (read-only or checked out elsewhere?)"}: ${data.blueprint}. ${done}`);
  if (!failed && data.compileErrors.length) out.push("It already had compile errors and still has:", ...data.compileErrors.map((e: string) => `  ${e}`));
  if (data.compileWarnings.length) out.push("Compile warnings:", ...data.compileWarnings.slice(0, 20).map((w: string) => `  ${w}`));
  return { text: out.join("\n"), isError: !data.success };
}

const num = (n: number) => String(Number(n.toFixed(3)));
const px = (v: number) => String(Math.round(v * 10) / 10);

export function formatAnimations(animations: any[]): string {
  return animations.map((a) => {
    const rows = a.tracks.flatMap((t: any) => {
      const channels = Object.entries<any[]>(t.channels).map(([name, keys]) =>
        `    ${name}: ${keys.map((k) => `${num(k.time)}s=${num(k.value)}${k.ease === "smooth" ? "" : ` ${k.ease}`}`).join(", ")}`);
      return [`  ${t.widget}.${t.property}${t.opaque ? " (this kind of track is kept but cannot be shown)" : ""}`, ...channels];
    });
    return [`${a.name}: ${num(a.start)}s to ${num(a.end)}s`, ...rows].join("\n");
  }).join("\n");
}

/** Layout problems visible in the measured rectangles. Exported for tests. */
export function layoutFlags(widgets: any[], width: number, height: number): string[] {
  const out: string[] = [];
  for (const w of widgets) {
    if (!w.visible || w.opacity === 0) continue;
    const isText = typeof w.text === "string" && w.text.trim() !== "";
    if (w.w < 0.5 || w.h < 0.5) {
      if (w.desiredW > 0.5 && w.desiredH > 0.5) out.push(`${w.name} has no size (${num(w.w)} x ${num(w.h)}), so it cannot be seen`);
      continue;
    }
    if (w.x >= width || w.y >= height || w.x + w.w <= 0 || w.y + w.h <= 0) out.push(`${w.name} is completely outside the screen`);
    else if (isText && (w.x < -1 || w.y < -1 || w.x + w.w > width + 1 || w.y + w.h > height + 1)) out.push(`${w.name} (text) runs off the screen`);
    if (isText && (w.desiredW > w.localW + 1 + (w.wrapSlack ?? 0) || w.desiredH > w.localH + 1)) {
      out.push(`${w.name}: the text needs ${num(w.desiredW)} x ${num(w.desiredH)} but has ${num(w.localW)} x ${num(w.localH)}`);
    }
  }
  return out;
}

export function registerWidgetTextTools(server: McpServer): void {
  server.tool(
    "read_widget_text",
    "Read the whole layout of a Widget Blueprint (UMG) as compact, editable text: the widget tree with every value that differs from its default. Edit it and send it back with write_widget_text. Also lists its animations.",
    { blueprint: z.string().describe("Widget Blueprint name or package path") },
    async ({ blueprint }) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await ueGet("/api/widget-spec", { blueprint });
      if (data.error) return text(`Error: ${data.error}`, true);
      const out = [`// ${data.blueprint} (parent ${data.parent})`, data.widgets.length ? formatWidgetText(data.widgets) : "// (empty)"];
      if (data.inheritedSlots.length) out.push(`// Named slots from the parent, fill with 'Name: Class in Slot': ${data.inheritedSlots.join(", ")}`);
      if (data.animations.length) out.push(`// Animations (see widget_animation): ${data.animations.map((a: any) => a.name).join(", ")}`);
      return text(out.join("\n"));
    },
  );

  server.tool(
    "write_widget_text",
    "Build or change a Widget Blueprint's layout from text, all or nothing: it is applied and compiled in one step, and if anything fails (unknown property, bad value, new compile error) it is all undone and each problem is reported with its line. " +
      "Prefer this over add_widget / set_widget_property / move_widget for more than one widget. Check the result with widget_preview.\n" + SYNTAX,
    {
      blueprint: z.string().describe("Widget Blueprint name or package path. It must exist (create_widget_blueprint)"),
      text: z.string().describe("The layout text"),
      mode: z.enum(["patch", "replace"]).optional().describe(
        "patch (default): add and change only what the text mentions; an existing widget may be written without its parents. " +
        "replace: the text is the whole layout, so widgets it leaves out are REMOVED and values it leaves out go back to default"),
      dryRun: z.boolean().optional().describe("Build and compile for real, then undo and save nothing"),
    },
    async ({ blueprint, text: source, mode, dryRun }) => {
      let parsed: ParsedWidgets;
      try {
        parsed = parseWidgetText(source);
      } catch (e) {
        if (e instanceof WidgetTextError) return text(`NOT written, the text could not be read:\n  <- ${e.message}`, true);
        throw e;
      }
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await uePost("/api/apply-widget-spec", { blueprint, mode: mode ?? "patch", dryRun: dryRun ?? false, ...parsed });
      if (data.error) return text(`Error: ${data.error}`, true);
      const r = widgetWriteReport(data, `${data.created} widget(s) created, ${data.deleted.length} deleted${data.deleted.length ? ` (${data.deleted.join(", ")})` : ""}.`);
      return text(r.text, r.isError);
    },
  );

  server.tool(
    "widget_animation",
    "List, write or remove the animations of a Widget Blueprint (UMG). Writing is all or nothing, like write_widget_text. " +
      "Play it with a PlayAnimation node; see a moment of it with widget_preview(animation, time).",
    {
      blueprint: z.string().describe("Widget Blueprint name or package path"),
      action: z.enum(["list", "write", "remove"]),
      animation: z.string().optional().describe("Animation name (write, remove)"),
      tracks: z.array(z.object({
        widget: z.string().describe("Widget name, or 'self' for the whole Widget Blueprint"),
        property: z.string().describe("RenderOpacity, RenderTransform, ColorAndOpacity, ... or a slot value: Slot.LayoutData.Offsets, Slot.Padding"),
        channels: z.record(z.string(), z.array(z.object({
          time: z.number().min(0).describe("Seconds"),
          value: z.number(),
          ease: z.enum(["smooth", "linear", "hold"]).optional().describe("Default smooth"),
        }))).describe("Keys per channel. Number: Value. RenderTransform: X, Y, Angle, ScaleX, ScaleY, ShearX, ShearY. Colour: R, G, B, A. Margin: Left, Top, Right, Bottom. Channels without keys keep the widget's current value"),
      })).optional(),
      length: z.number().positive().optional().describe("Seconds (default: the last key)"),
      replace: z.boolean().optional().describe("Remove the animation's other tracks (default false: only the tracks given are replaced)"),
      dryRun: z.boolean().optional(),
    },
    async ({ blueprint, action, animation, tracks, length, replace, dryRun }) => {
      if (action !== "list" && !animation) return text("Error: give the animation's name", true);
      if (action === "write" && !tracks?.length && !length) return text("Error: write needs tracks or a length", true);
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = action === "list"
        ? await ueGet("/api/widget-spec", { blueprint })
        : await uePost("/api/write-widget-animation", {
            blueprint, animation, remove: action === "remove", replace: replace ?? false, dryRun: dryRun ?? false, tracks: tracks ?? [], ...(length ? { length } : {}),
          });
      if (data.error) return text(`Error: ${data.error}`, true);
      if (action === "list") return text(data.animations.length ? formatAnimations(data.animations) : "No animations.");
      const r = widgetWriteReport(data, action === "remove" ? `${animation} removed.` : "");
      const now = data.animations.filter((a: any) => a.name.toLowerCase() === animation!.toLowerCase());
      return text(r.text + (now.length && !r.isError && !dryRun ? `\nRead back:\n${formatAnimations(now)}` : ""), r.isError);
    },
  );

  server.tool(
    "widget_preview",
    "See a Widget Blueprint (UMG) as a picture at any screen size, without opening it or pressing Play, plus the measured position and size of every widget. Flags text that does not fit and widgets that are off-screen or have no size. " +
      "Hidden, collapsed and disabled widgets look as they would in the game. PreConstruct runs; Construct, bindings and game logic do not. Needs the full editor.",
    {
      blueprint: z.string().describe("Widget Blueprint name or package path"),
      width: z.number().int().min(16).max(8192).optional().describe("Screen width (default 1920)"),
      height: z.number().int().min(16).max(8192).optional().describe("Screen height (default 1080)"),
      scale: z.number().min(0.02).max(10).optional().describe("DPI scale (default 1)"),
      animation: z.string().optional().describe("Show it at a moment of this animation"),
      time: z.number().min(0).optional().describe("Seconds into the animation (default 0)"),
      background: z.array(z.number()).length(3).optional().describe("Linear RGB 0-1 behind the widget (default dark grey)"),
      maxSize: z.number().int().min(64).max(2048).optional().describe("Longest edge of the returned picture (default 1024)"),
      file: z.string().optional().describe("Also save the full-size PNG to this absolute path"),
    },
    async (args) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      const data = await uePost("/api/widget-preview", args);
      if (data.error) return text(`Error: ${data.error}`, true);
      const flags = layoutFlags(data.widgets, data.width, data.height);
      const shown = data.widgets.slice(0, 80);
      const lines = [
        `${data.blueprint} at ${data.width} x ${data.height}${args.animation ? `, ${args.animation} at ${args.time ?? 0}s` : ""}`,
        ...(flags.length ? flags.map((f) => `<- ${f}`) : ["No layout problems found."]),
        "x, y, width x height:",
        ...shown.map((w: any) => `  ${w.name} (${w.class}): ${px(w.x)}, ${px(w.y)}, ${px(w.w)} x ${px(w.h)}${w.visible ? "" : " hidden"}${w.opacity < 1 ? ` opacity ${num(w.opacity)}` : ""}`),
        ...(data.widgets.length > shown.length ? [`  ... and ${data.widgets.length - shown.length} more`] : []),
        ...(data.file ? [`Saved: ${data.file}`] : []),
      ];
      return { content: [{ type: "text" as const, text: lines.join("\n") }, { type: "image" as const, data: data.image as string, mimeType: "image/png" }] };
    },
  );
}
