// Widget text, animations and previews through a real MCP client against a live editor: pictures (the headless suite
// cannot draw), undo history, open designers, and a round trip over every Widget Blueprint in the enabled plugins.
//   UE_PORT=<port> [SHOTS=<folder>] node Tools/test/manual/widget-text-e2e.mjs
// Start the editor with -EnablePlugins=GeoReferencing,Landmass,ImpostorBaker,PerformanceCaptureWorkflow for more of them.
// Content goes to /Game/_MCPLab/WT_<time>. Needs `npm run build` first. Exit 1 on any failed check.
import { writeFileSync } from "node:fs";
import { inflateSync } from "node:zlib";
import { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import { TOOL_REGISTRATIONS } from "../../dist/tool-registry.js";

const server = new McpServer({ name: "e2e", version: "0" });
for (const { register } of TOOL_REGISTRATIONS) register(server);
const [x, y] = InMemoryTransport.createLinkedPair();
await server.connect(x);
const client = new Client({ name: "e2e", version: "0" });
await client.connect(y);

const T = Date.now(), R = `/Game/_MCPLab/WT_${T}`;
let failed = 0;
async function call(name, args) {
  const r = await client.callTool({ name, arguments: args }, undefined, { timeout: 300_000 });
  return { t: r.content.filter((c) => c.type === "text").map((c) => c.text).join("\n"), err: !!r.isError, img: r.content.find((c) => c.type === "image")?.data };
}
function check(label, ok, detail = "") {
  if (!ok) failed++;
  console.log(`${ok ? "ok  " : "FAIL"} ${label}${ok ? "" : `\n${String(detail).slice(0, 2500)}`}`);
  return ok;
}
async function want(label, name, args, isErr, ...pats) {
  const r = await call(name, args);
  check(label, r.err === isErr && pats.every((p) => p.test(r.t)), r.t);
  return r;
}
const py = async (code) => (await call("run_python", { code })).t;
const layout = async (blueprint) => (await call("read_widget_text", { blueprint })).t.split("\n").filter((l) => !l.startsWith("//")).join("\n");
const create = async (name, parentClass) => { await call("create_widget_blueprint", { name, packagePath: R, ...(parentClass ? { parentClass } : {}) }); return `${R}/${name}`; };

/** Pixels of an 8-bit PNG: (x, y) as fractions -> [r, g, b]. */
function pixels(base64) {
  const b = Buffer.from(base64, "base64"), idat = [];
  let w, h, n;
  for (let i = 8; i < b.length; i += 12 + b.readUInt32BE(i)) {
    const kind = b.toString("latin1", i + 4, i + 8), d = b.subarray(i + 8, i + 8 + b.readUInt32BE(i));
    if (kind === "IHDR") { w = d.readUInt32BE(0); h = d.readUInt32BE(4); n = d[9] === 6 ? 4 : 3; }
    if (kind === "IDAT") idat.push(d);
  }
  const raw = inflateSync(Buffer.concat(idat)), s = w * n, out = Buffer.alloc(s * h);
  for (let r = 0; r < h; r++) {
    const f = raw[r * (s + 1)];
    for (let c = 0; c < s; c++) {
      const a = c >= n ? out[r * s + c - n] : 0, u = r ? out[(r - 1) * s + c] : 0, q = r && c >= n ? out[(r - 1) * s + c - n] : 0;
      const p = a + u - q, pa = Math.abs(p - a), pu = Math.abs(p - u), pq = Math.abs(p - q);
      out[r * s + c] = raw[r * (s + 1) + 1 + c] + [0, a, u, (a + u) >> 1, pa <= pu && pa <= pq ? a : pu <= pq ? u : q][f];
    }
  }
  return (fx, fy) => [...out.subarray((Math.floor(fy * h) * w + Math.floor(fx * w)) * n).subarray(0, 3)];
}
const near = (a, b, tol = 6) => a.every((v, i) => Math.abs(v - b[i]) <= tol);
const save = (name, img) => { if (process.env.SHOTS && img) writeFileSync(`${process.env.SHOTS}/${name}.png`, Buffer.from(img, "base64")); };

// ---- build, look, animate ----
const W = await create(`WBP_Show_${T}`);
const LAYOUT = `Root: CanvasPanel
  Red: Image(ColorAndOpacity=(R=1,G=0,B=0,A=1)) slot(LayoutData=(Offsets=(Left=0,Top=0,Right=400,Bottom=400)))
  Green: Image(ColorAndOpacity=(R=0,G=1,B=0,A=1)) slot(LayoutData=(Offsets=(Left=-400,Top=-200,Right=400,Bottom=200),Anchors=(Minimum=(X=1,Y=1),Maximum=(X=1,Y=1))))
  Title: TextBlock(Text="Week 4: Joy", Font=(Size=64), Justification=Center) slot(LayoutData=(Offsets=(Left=0,Top=100,Right=900,Bottom=120),Anchors=(Minimum=(X=0.5,Y=0),Maximum=(X=0.5,Y=0)),Alignment=(X=0.5,Y=0)))
  Bars: VerticalBox slot(LayoutData=(Offsets=(Left=500,Top=400,Right=600,Bottom=300)))
    Bar1: ProgressBar(Percent=0.75) slot(Padding=(Bottom=20))
    Go: Button
      GoText: TextBlock(Text="Start")`;
await want("write a layout", "write_widget_text", { blueprint: W, text: LAYOUT }, false, /Written, compiled and saved/, /8 widget\(s\) created/);
let p = await want("preview", "widget_preview", { blueprint: W }, false, /No layout problems/, /Red \(Image\): 0, 0, 400 x 400/, /Green \(Image\): 1520, 880, 400 x 200/, /Title \(TextBlock\): 510, 100, 900 x 120/);
save("layout", p.img);
let px = pixels(p.img);
check("red and green are where the numbers say, background elsewhere", near(px(0.1, 0.1), [255, 0, 0]) && near(px(0.9, 0.9), [0, 255, 0]) && near(px(0.05, 0.9), [63, 63, 63], 10), [px(0.1, 0.1), px(0.9, 0.9), px(0.05, 0.9)].join(" | "));
p = await want("another screen size and background", "widget_preview", { blueprint: W, width: 1000, height: 1000, background: [0, 0, 1] }, false, /Green \(Image\): 600, 800, 400 x 200/);
px = pixels(p.img);
check("its background is blue", near(px(0.05, 0.9), [0, 0, 255]), px(0.05, 0.9));
// r.DefaultBackBufferPixelFormat=3 (common in disguise projects) makes Unreal run with a display gamma of 1
const gamma = (v) => call("run_python", { code: `import unreal\nunreal.SystemLibrary.execute_console_command(None, "gamma ${v}")` });
await gamma(1);
p = await call("widget_preview", { blueprint: W });
await gamma(2.2);
check("the project's display gamma does not darken the picture", near(pixels(p.img)(0.05, 0.9), [63, 63, 63], 10), pixels(p.img)(0.05, 0.9));
await want("text that does not fit is flagged", "write_widget_text", { blueprint: W, text: 'Title(Text="A title that is far too long to ever fit in this box at all")' }, false, /Written/);
await want("... in the preview", "widget_preview", { blueprint: W }, false, /<- Title: the text needs/);
await call("write_widget_text", { blueprint: W, text: 'Title(Text="Week 4: Joy")' });

// hidden widgets: in the widget itself, inside a hidden panel, and inside and as a nested User Widget
const H = await create(`WBP_Hidden_${T}`), HIN = await create(`WBP_HiddenIn_${T}`);
const at = (x, more = "") => `slot(LayoutData=(Offsets=(Left=${x},Top=0,Right=200,Bottom=200)${more}))`;
await want("a widget to nest, with a hidden part", "write_widget_text", { blueprint: HIN, text: `Root: CanvasPanel
  Shown: Image(ColorAndOpacity=(R=0,G=1,B=0,A=1)) ${at(0)}
  Covered: Image(ColorAndOpacity=(R=1,G=0,B=0,A=1), Visibility=Collapsed) ${at(0)}` }, false, /Written/);
const nested = `WBP_HiddenIn_${T}_C`;
await want("a layout with hidden widgets", "write_widget_text", { blueprint: H, text: `Root: CanvasPanel
  Below: Image(ColorAndOpacity=(R=0,G=1,B=0,A=1)) ${at(0)}
  Cover: Image(ColorAndOpacity=(R=1,G=0,B=0,A=1), Visibility=Collapsed) ${at(0)}
  Panel: CanvasPanel(Visibility=Hidden) ${at(300)}
    InPanel: Image(ColorAndOpacity=(R=1,G=0,B=0,A=1)) ${at(0)}
  Nest: ${nested} ${at(600)}
  NestGone: ${nested}(Visibility=Collapsed) ${at(900)}
  Off: Button(bIsEnabled=False) ${at(1200)}
  On: Button ${at(1500)}` }, false, /Written/);
p = await want("hidden widgets are reported hidden", "widget_preview", { blueprint: H }, false, /No layout problems/, /Cover \(Image\).* hidden/, /InPanel \(Image\).* hidden/, /NestGone .* hidden/, /Below \(Image\): 0, 0, 200 x 200(?! hidden)/, /Nest \(.*\): 600, 0, 200 x 200(?! hidden)/);
save("hidden", p.img);
px = pixels(p.img);
const spots = [100, 400, 700, 1000, 1300, 1600].map((x) => px(x / 1920, 100 / 1080));
check("... and are not in the picture", near(spots[0], [0, 255, 0]) && near(spots[1], [63, 63, 63], 10) && near(spots[2], [0, 255, 0]) && near(spots[3], [63, 63, 63], 10), spots.join(" | "));
check("a disabled button looks different", !near(spots[4], spots[5], 3), spots.join(" | "));

// remove_widget on something in a named slot, and on the widget that has the slots
const RM = await create(`WBP_Remove_${T}`);
await want("a widget with named slots", "write_widget_text", { blueprint: RM, text: `Root: CanvasPanel
  Area: ExpandableArea
    Head: TextBlock(Text="Head") in Header
    Inside: TextBlock(Text="Body") in Body` }, false, /Written/);
await want("remove what is in a slot", "remove_widget", { blueprint: RM, widget: "Head" }, false, /Head/);
let left = await layout(RM);
check("... only that is gone", !/Head:/.test(left) && /Inside: TextBlock/.test(left), left);
await want("remove the widget with the slots", "remove_widget", { blueprint: RM, widget: "Area" }, false, /Area/);
left = await layout(RM);
check("... and its content goes with it", /Root: CanvasPanel/.test(left) && !/Area|Inside/.test(left), left);
await want("the names are free again", "write_widget_text", { blueprint: RM, text: `Root: CanvasPanel
  Inside: Image
  Head: Image`, mode: "replace" }, false, /Written/);

// wrapped text: the space at a line break is no overflow, a word wider than the box is
const WR = await create(`WBP_Wrap_${T}`);
const wrapped = (text) => `Root: CanvasPanel
  Label: TextBlock(Text="${text}", Font=(Size=84), AutoWrapText=True) slot(LayoutData=(Offsets=(Left=60,Top=50,Right=1800,Bottom=600)))`;
await want("wrapped text", "write_widget_text", { blueprint: WR, text: wrapped("Click Preview Sign on the marker to see your text or image here") }, false, /Written/);
await want("... that fits is not flagged", "widget_preview", { blueprint: WR }, false, /No layout problems/);
await want("a word that cannot wrap", "write_widget_text", { blueprint: WR, text: wrapped("W".repeat(40)), mode: "replace" }, false, /Written/);
await want("... is flagged", "widget_preview", { blueprint: WR }, false, /<- Label: the text needs/);

await want("write an animation", "widget_animation", {
  blueprint: W, action: "write", animation: "Intro",
  tracks: [
    { widget: "Red", property: "RenderOpacity", channels: { Value: [{ time: 0, value: 0, ease: "linear" }, { time: 1, value: 1, ease: "linear" }] } },
    { widget: "Title", property: "RenderTransform", channels: { Y: [{ time: 0, value: 500, ease: "linear" }, { time: 1, value: 0, ease: "linear" }] } },
    { widget: "Green", property: "Slot.LayoutData.Offsets", channels: { Left: [{ time: 0, value: -800, ease: "linear" }, { time: 1, value: -400, ease: "linear" }] } },
    { widget: "Green", property: "ColorAndOpacity", channels: { B: [{ time: 0, value: 1, ease: "hold" }, { time: 0.9, value: 0, ease: "hold" }] } },
  ],
}, false, /Written, compiled and saved/, /Intro: 0s to 1s/);
p = await want("picture at 0 s", "widget_preview", { blueprint: W, animation: "Intro", time: 0 }, false, /Title \(TextBlock\): 510, 600,/, /Green \(Image\): 1120, 880, 400 x 200/);
px = pixels(p.img);
check("red is gone, green is cyan and has moved", near(px(0.02, 0.1), [63, 63, 63], 10) && near(px(0.65, 0.9), [0, 255, 255]), [px(0.02, 0.1), px(0.65, 0.9)].join(" | "));
p = await want("picture at 0.5 s", "widget_preview", { blueprint: W, animation: "Intro", time: 0.5 }, false, /Title \(TextBlock\): 510, 350,/, /Green \(Image\): 1320, 880/, /Red .*opacity 0\.5/);
save("half", p.img);
p = await want("picture at the end", "widget_preview", { blueprint: W, animation: "Intro", time: 1 }, false, /Title \(TextBlock\): 510, 100,/, /Green \(Image\): 1520, 880/);
check("the end looks like the layout", near(pixels(p.img)(0.1, 0.1), [255, 0, 0]) && near(pixels(p.img)(0.9, 0.9), [0, 255, 0]));
await want("previewing changed nothing", "write_widget_text", { blueprint: W, text: await layout(W), mode: "replace" }, false, /No change/);
await want("unknown animation", "widget_preview", { blueprint: W, animation: "Nope" }, true, /Animations: Intro/);

// ---- undo history and an open designer ----
const before = await layout(W);
await want("a failed write is undone", "write_widget_text", { blueprint: W, text: "Root\n  Oops: TextBlock(Font=(Sizee=3))" }, true, /Nothing was changed/, /line 2/);
check("... exactly", (await layout(W)) === before);
await py(`import unreal\nunreal.get_editor_subsystem(unreal.AssetEditorSubsystem).open_editor_for_assets([unreal.load_asset('${W}')])`);
await want("write with the designer open", "write_widget_text", { blueprint: W, text: "Bars\n  Extra: TextBlock(Text=\"more\")\ndelete Red" }, false, /1 widget\(s\) created, 1 deleted \(Red\)/);
await want("... dry run", "write_widget_text", { blueprint: W, text: "delete Bars", dryRun: true }, false, /Dry run OK/);
const changed = await layout(W);
await call("undo", {});
check("the user's Undo takes the whole write back", (await layout(W)) === before, await layout(W));
await call("redo", {});
check("... and Redo brings it again", (await layout(W)) === changed, await layout(W));
await want("still compiles", "validate_blueprint", { blueprint: W }, false);
await want("animation edit with the designer open", "widget_animation", { blueprint: W, action: "remove", animation: "Intro" }, false, /Intro removed/);
await py(`import unreal\nunreal.get_editor_subsystem(unreal.AssetEditorSubsystem).close_all_editors_for_asset(unreal.load_asset('${W}'))`);

// ---- every Widget Blueprint of the enabled plugins ----
const found = await py(`import unreal
r = unreal.AssetRegistryHelpers.get_asset_registry()
r.wait_for_completion()
f = unreal.ARFilter(class_paths=[unreal.TopLevelAssetPath('/Script/UMGEditor', 'WidgetBlueprint')], recursive_classes=True)
for a in r.get_assets(f):
    if not str(a.package_name).startswith('/Game/'): print('WBP=' + str(a.package_name))`);
const paths = [...new Set([...found.matchAll(/WBP=([\w/.-]+)/g)].map((m) => m[1]))];
// What a copy cannot have: function bindings (shown as notes) and the same localization keys.
const plain = (t) => t.replace(/  \/\/ .*$/gm, "").replace(/NSLOCTEXT\("[^"]*", "[^"]*", /g, "NSLOCTEXT(");
let same = 0, copied = 0, empty = 0, n = 0;
for (const path of paths) {
  const t = await layout(path);
  if (!t.trim() || t.startsWith("Error")) { empty++; if (t.startsWith("Error")) console.log(`     ${path}: ${t}`); continue; }
  const r = await call("write_widget_text", { blueprint: path, text: t, mode: "replace", dryRun: true });
  if (/No change/.test(r.t)) same++;
  else check(`${path} reads and writes back unchanged`, false, r.t);
  const c = await create(`WBP_C${n++}_${T}`);
  const w = await call("write_widget_text", { blueprint: c, text: t, mode: "replace" });
  const back = await layout(c);
  if (!w.err && plain(back) === plain(t)) copied++;
  else {
    const a = plain(t).split("\n"), b = plain(back).split("\n"), i = a.findIndex((l, k) => l !== b[k]);
    const at = [...(a[i] ?? "")].findIndex((ch, k) => ch !== b[i]?.[k]);
    check(`copy of ${path}`, false, w.err ? w.t : `line ${i + 1}: ${a[i]?.slice(0, 60)}\n  ...${a[i]?.slice(Math.max(0, at - 80), at + 120)}\n  ...${b[i]?.slice(Math.max(0, at - 80), at + 120)}`);
  }
}
check(`${paths.length} plugin Widget Blueprints: ${same} unchanged by their own text, ${copied} copied exactly, ${empty} empty`, paths.length > 0 && same === paths.length - empty);

console.log(failed ? `${failed} FAILED` : "all passed");
process.exit(failed ? 1 : 0);
