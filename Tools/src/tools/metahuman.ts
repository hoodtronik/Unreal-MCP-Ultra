import type { McpServer } from "@modelcontextprotocol/sdk/server/mcp.js";
import { z } from "zod";
import { ensureUE } from "../ue-bridge.js";
import { pyLib, runPose } from "./posing.js";
import { startJob } from "./python-job.js";

// CLAUDE-NOTE (2027-01-02): see Tools/python/ue_metahuman.py for how the engine's three steps depend on each other. They run
// as a python_job because one character can take ten minutes, far longer than one request may last.

const LIB = "ue_metahuman.py";

function text(t: string, isError = false) {
  return { content: [{ type: "text" as const, text: t }], ...(isError ? { isError: true } : {}) };
}

/** What one character still needs. Exported for tests. */
export function describeCharacter(c: { path: string; error?: string; why?: string; textures?: boolean }): string {
  if (c.error) return `- ${c.path}: ${c.error}  <-`;
  if (!c.why) return `- ${c.path}: rigged, has its skin textures: ready to build`;
  const todo = /not rigged/.test(c.why) ? (c.textures ? "rig, build" : "rig, textures, build") : /missing textures/.test(c.why) ? "textures, build" : null;
  return `- ${c.path}: ${todo ? `still needs ${todo}` : c.why}`;
}

export function registerMetaHumanTools(server: McpServer): void {
  server.tool(
    "metahuman",
    "Finish MetaHuman Character assets (UE 5.8+, MetaHuman Character plugin): rig the face, download the skin textures, build the ready-to-use " +
      "Blueprint. status says what each character still needs. finish does the steps in order, one character after another, as a background job, " +
      "skips what is already done and saves each asset. rig and textures run on EPIC'S SERVERS: rig sends the character's face there and needs the user " +
      "signed in to Epic (a browser window may open). Get the user's okay first, above all for a real person's face.",
    {
      action: z.enum(["status", "finish"]),
      characters: z.array(z.string()).min(1).max(100).describe("MetaHuman Character asset paths, or folders holding them."),
      steps: z.array(z.enum(["rig", "textures", "build"])).min(1).optional().describe("finish: default all three. Always run in this order."),
      epicServersOk: z.boolean().optional().describe("finish with rig or textures: true only when the user agreed to use Epic's servers for these characters."),
      again: z.boolean().optional().describe("Redo steps that are already done, e.g. rebuild after changing the skin (default false)."),
      rig: z.enum(["joints_only", "joints_and_blend_shapes"]).optional().describe("Default joints_only: lighter, fine for games."),
      pipeline: z.enum(["optimized", "cinematic", "uefn"]).optional().describe("Default optimized (games); cinematic for film."),
      quality: z.enum(["low", "medium", "high", "cinematic"]).optional().describe("For optimized (default high)."),
      buildPath: z.string().regex(/^\/Game\/.*[^/]$/).optional().describe("Folder for the built characters, default '/Game/MetaHumans'. Each gets <folder>/<name>/BP_<name>; shared parts go to <folder>/Common."),
      stripPrefix: z.string().optional().describe("Leave this off the start of the built names, e.g. 'MH_'."),
      validateWardrobe: z.boolean().optional().describe("Refuse clothes and hair Epic marks as unfit for this pipeline (default false)."),
      waitSeconds: z.number().min(0).max(280).optional().describe("How long to wait before answering (default 60). The job goes on: python_job status."),
    },
    async (a) => {
      const err = await ensureUE();
      if (err) return text(err, true);
      if (a.action === "status") {
        const r = await runPose("status(P['c'])", { c: a.characters }, LIB);
        return r.ok ? text(r.characters.map(describeCharacter).join("\n")) : text(`Error: ${r.error}`, true);
      }
      const steps = (["rig", "textures", "build"] as const).filter((s) => !a.steps || a.steps.includes(s));
      if (!a.epicServersOk && steps.some((s) => s !== "build")) {
        return text("Error: rig and textures use Epic's servers, and rig sends the face there. Ask the user, then pass epicServersOk=true.", true);
      }
      const P = {
        characters: a.characters, steps, again: a.again ?? false, rig: a.rig ?? "joints_only", pipeline: a.pipeline ?? "optimized", quality: a.quality ?? "high",
        buildPath: a.buildPath ?? "/Game/MetaHumans", stripPrefix: a.stripPrefix ?? "", validateWardrobe: a.validateWardrobe ?? false, limit: 1200,
      };
      const code = `import base64, json\nP = json.loads(base64.b64decode("${Buffer.from(JSON.stringify(P), "utf-8").toString("base64")}").decode("utf-8"))\n${pyLib(LIB)}`;
      return startJob(`metahuman ${steps.join("+")}`, code, { frameMs: 0, waitSeconds: a.waitSeconds ?? 60, tail: 60 });
    },
  );
}
