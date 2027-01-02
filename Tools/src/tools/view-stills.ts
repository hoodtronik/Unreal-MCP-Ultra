import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import * as fs from "node:fs";
import * as path from "node:path";
import { z } from "zod";
import { contactSheet, decodePng, encodePng, imageStats, lumaDiff, resize, shrink, type Image } from "../png.js";
import { ensureUE, state, uePost } from "../ue-bridge.js";
import { runPose } from "./posing.js";

// CLAUDE-NOTE (2027-01-02, UE 5.9 live): viewport_capture returns at most the viewport's own size (1349 px wide in one
// session, whatever maxSize said), and capture_view renders through a scene capture, which does not look like the viewport.
// HighResShot has the right look and any size, but an editor in the background does not redraw, so the shot was taken one
// camera later: six views came back shifted by one. Order that works, per view: move the camera, let the editor draw until
// the picture settles, ask for the shot, force one draw (viewport-capture calls FViewport::Draw), wait for the file.
// Every file is then checked: right size, not black or empty, and showing what the viewport showed at that camera.

const LIB = "ue_viewstills.py";
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

function text(t: string) { return { type: "text" as const, text: t }; }

type XYZ = { x: number; y: number; z: number };
const XYZ = z.object({ x: z.number(), y: z.number(), z: z.number() });

/** Pitch and yaw that look from one point at another. Exported for tests. */
export function aimAt(from: XYZ, to: XYZ): { pitch: number; yaw: number; roll: number } {
  const d = { x: to.x - from.x, y: to.y - from.y, z: to.z - from.z };
  const deg = 180 / Math.PI;
  return { pitch: Math.atan2(d.z, Math.hypot(d.x, d.y)) * deg, yaw: Math.atan2(d.y, d.x) * deg, roll: 0 };
}

function centre(img: Image, width: number, height: number): Image {
  const x0 = (img.width - width) >> 1, y0 = (img.height - height) >> 1, data = new Uint8Array(width * height * 3);
  for (let y = 0; y < height; y++) data.set(img.data.subarray(((y + y0) * img.width + x0) * 3, ((y + y0) * img.width + x0 + width) * 3), y * width * 3);
  return { width, height, channels: 3, data };
}

/**
 * How unlike two pictures of one view are although their shapes differ: a wider picture shows more at the sides or less at
 * the top, depending on an editor setting, so the better of the two fits counts. Mean luma difference as a share of the
 * picture's own contrast, so that a night scene is judged like a day scene. Exported for tests.
 * CLAUDE-NOTE (calibrated 2027-01-02, 22 stills of a sunny and a stormy night level, 16:9, 3:1 and upright):
 * the right camera gave 0.02 to 0.16, any other camera of the same level 0.33 or more.
 */
export function viewDiff(a: Image, b: Image): number {
  const N = 16, contrast = Math.max(4, imageStats(b, [0, 0, 1, 1], 1).std);
  const fit = (p: Image, k: "width" | "height") => resize(p, ...(k === "width" ? [N, Math.max(1, Math.round((N * p.height) / p.width))] : [Math.max(1, Math.round((N * p.width) / p.height)), N]) as [number, number]);
  return Math.min(...(["width", "height"] as const).map((k) => {
    const p = fit(a, k), q = fit(b, k), w = Math.min(p.width, q.width), h = Math.min(p.height, q.height);
    return lumaDiff(centre(p, w, h), centre(q, w, h), 1);
  })) / contrast;
}

const MAX_VIEW_DIFF = 0.25;

/** What is wrong with a still, judged from its pixels; empty = nothing. Exported for tests. */
export function stillProblems(img: Image, want: { width: number; height: number }, viewport: Image | null): string[] {
  const bad: string[] = [], look = imageStats(shrink(img, 160), [0, 0, 1, 1], 1);
  if (img.width !== want.width || img.height !== want.height) bad.push(`is ${img.width}x${img.height}, not ${want.width}x${want.height}`);
  if (look.mean < 2) bad.push("is almost black");
  else if (look.std < 2.5) bad.push("shows one flat colour: is the camera inside something, or under the ground?");
  const d = viewport ? viewDiff(img, viewport) : 0;
  if (d > MAX_VIEW_DIFF) bad.push(`does not show what the viewport shows at this camera (difference ${d.toFixed(2)}): take it again`);
  return bad;
}

async function waitForPng(file: string, timeoutMs: number): Promise<Buffer | null> {
  const until = Date.now() + timeoutMs;
  while (Date.now() < until) {
    try {
      const b = fs.readFileSync(file);
      if (b.length > 20 && b.toString("ascii", b.length - 8, b.length - 4) === "IEND") return b; // written to the end
    } catch { /* not there yet, or still being written */ }
    await sleep(150);
  }
  return null;
}

/** Let the editor draw until two looks in a row match, or the time is up (wind and clouds never match). */
async function settle(maxMs: number): Promise<number> {
  const t = Date.now();
  let digest = "", same = 0;
  while (Date.now() - t < maxMs && same < 2) {
    const p = await uePost("/api/viewport-capture", { target: "level", maxSize: 128, ...(digest ? { sinceDigest: digest } : {}) });
    if (p.error) throw new Error(p.error);
    same = digest && p.unchanged ? same + 1 : 0;
    digest = p.digest;
    await sleep(250);
  }
  return Date.now() - t;
}

export function registerViewStillsTools(server: McpServer): void {
  server.tool(
    "view_stills",
    "Sharp stills of one or many viewpoints in one call, at any size (also far larger than the viewport), with exactly the look of the level " +
      "viewport. Saves a PNG per view and returns them together as ONE small contact sheet inline, so reviewing a whole scene costs a single picture. " +
      "Each still is checked: size, not black or empty, really this view. Puts the viewport camera back afterwards. " +
      "For one quick look use viewport_capture; for cameras in a sequence use shot_stills.",
    {
      views: z.array(z.object({
        name: z.string().regex(/^[\w.-]+$/).optional().describe("File name without extension (default view_1, view_2, ...)."),
        location: XYZ,
        lookAt: XYZ.optional().describe("Aim at this point. Wins over rotation."),
        rotation: z.object({ pitch: z.number(), yaw: z.number(), roll: z.number().optional() }).optional(),
        fov: z.number().min(5).max(170).optional().describe("Horizontal field of view in degrees (default: the viewport's)."),
      })).min(1).max(24),
      width: z.number().int().min(64).max(7680).optional().describe("Default 1920."),
      height: z.number().int().min(64).max(7680).optional().describe("Default 1080."),
      folder: z.string().optional().describe("Full path, or a name inside Saved/Screenshots (default 'Stills'). Files of the same name are replaced."),
      settleSeconds: z.number().min(0).max(60).optional().describe("Longest wait per view for streaming, shadows and light to settle (default 4; the first view gets twice that)."),
      frames: z.number().int().min(1).max(64).optional().describe("Frames drawn at full size before the shot, which temporal anti-aliasing needs to get sharp (default 12)."),
      preview: z.number().int().min(0).max(1600).optional().describe("Width of each picture on the contact sheet (default 1024 for one view, 640 for up to four, else 480). 0 = no sheet."),
      gameView: z.boolean().optional().describe("Hide editor icons and outlines (default true)."),
    },
    async (a) => {
      const fail = (t: string) => ({ content: [text(t)], isError: true });
      const err = await ensureUE();
      if (err) return fail(err);
      if (!state.editorMode) return fail("Error: view_stills needs the open editor, not the headless commandlet.");
      const width = a.width ?? 1920, height = a.height ?? 1080;
      const settleMs = (a.settleSeconds ?? 4) * 1000;
      const cellW = a.preview ?? (a.views.length === 1 ? 1024 : a.views.length <= 4 ? 640 : 480);
      const cam = await uePost("/api/get-viewport-camera", {});
      if (cam.error) return fail(`Error: ${cam.error}`);
      const b = await runPose("begin(P['folder'], P['frames'], P['gv'])", { folder: a.folder ?? "Stills", frames: a.frames ?? 12, gv: a.gameView ?? true }, LIB);
      if (!b.ok) return fail(`Error: ${b.error}`);

      const lines: string[] = [], small: Image[] = [];
      let bad = 0;
      try {
        for (const [i, v] of a.views.entries()) {
          const name = v.name ?? `view_${i + 1}`;
          const t = Date.now();
          try {
            const rotation = v.lookAt ? aimAt(v.location, v.lookAt) : { roll: 0, ...(v.rotation ?? cam.rotation) };
            const set = await uePost("/api/set-viewport-camera", { location: v.location, rotation, fov: v.fov ?? cam.fov });
            if (set.error) throw new Error(set.error);
            await settle(i === 0 ? settleMs * 2 : settleMs);
            const file = path.posix.join(b.folder, `${name}.png`);
            const s = await runPose("shoot(P['file'], P['w'], P['h'])", { file, w: width, h: height }, LIB);
            if (!s.ok) throw new Error(s.error);
            const drawn = await uePost("/api/viewport-capture", { target: "level", maxSize: 256 }); // this draw takes the shot
            if (drawn.error) throw new Error(drawn.error);
            const buf = await waitForPng(file, 30000);
            if (!buf) throw new Error("the picture was never written");
            const img = decodePng(buf);
            const problems = stillProblems(img, { width, height }, drawn.imageBase64 ? decodePng(Buffer.from(drawn.imageBase64, "base64")) : null);
            if (cellW) small.push(shrink(img, Math.round(cellW * Math.max(1, height / width))));
            if (problems.length) bad++;
            lines.push(`${i + 1}. ${name}: ${((Date.now() - t) / 1000).toFixed(1)} s, ${file}${problems.length ? `  <- ${problems.join("; ")}` : ""}`);
          } catch (e) {
            bad++;
            lines.push(`${i + 1}. ${name}: FAILED, ${(e as Error).message}`);
          }
        }
      } finally {
        await runPose("end(P['old'])", { old: b.old }, LIB);
        await uePost("/api/set-viewport-camera", { location: cam.location, rotation: cam.rotation, fov: cam.fov });
      }
      lines.unshift(`${a.views.length - bad} of ${a.views.length} still(s) of ${b.level} good, ${width}x${height}.${small.length > 1 ? " On the sheet in this order, left to right, top to bottom:" : ""}`);
      const content: Array<{ type: "text"; text: string } | { type: "image"; data: string; mimeType: string }> = [text(lines.join("\n"))];
      if (small.length) content.push({ type: "image", data: encodePng(contactSheet(small, small.length <= 1 ? 1 : small.length <= 4 ? 2 : 3)).toString("base64"), mimeType: "image/png" });
      return { content, ...(bad ? { isError: true } : {}) };
    },
  );
}
