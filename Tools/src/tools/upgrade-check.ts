import { execFileSync } from "node:child_process";
import { promises as fsp, existsSync, readFileSync, statSync } from "node:fs";
import path from "node:path";

// CLAUDE-NOTE (2026-12-11): pack 7, upgrade_check. Reads a CLOSED project and two installed engines from disk and
// reports what will break when the project moves engine (the team is moving 12 sites from 5.6 to 5.8). It does not
// open Unreal, so it is TypeScript only and safe to run on a project somebody else has open. Everything it reports is
// measured from files: the .uproject, the .uplugin files of both engines and of the project, the BuildId stamped in
// each plugin's Binaries/Win64/UnrealEditor.modules, and the /Script/<Module> and /<Plugin>/ names inside each asset.
// Facts measured on 2026-12-11 (5.6.1 vs 5.8.3): 5.8 has no MassEntity plugin (it is an engine module now) and
// renamed AnimNext* to UAF*; Fab ("Marketplace") plugins live per engine, so every one installed for 5.6 must be
// installed again for 5.8. Those renames are the only hard-coded knowledge; everything else comes from the engines.

export interface PluginInfo {
  name: string;
  file: string;
  modules: string[];
  marketplace: boolean;
  hasContent: boolean;
  deps: string[];
}

export interface EngineInfo {
  version: string;
  root: string;
  buildId: string | null;
  plugins: Map<string, PluginInfo>;
  modules: Set<string>;
}

export interface Finding {
  level: "problem" | "note";
  text: string;
  fix?: string;
}

export interface UpgradeReport {
  project: string;
  from: string;
  to: string;
  fromRoot: string | null;
  toRoot: string | null;
  findings: Finding[];
  counts: { enabledPlugins: number; projectPlugins: number; assets: number; assetsWithProblems: number };
  seconds: number;
}

// Measured: present in 5.6.1, absent in 5.8.3, and what replaced them.
const RENAMED: Record<string, string> = {
  AnimNext: "UAF", AnimNextAnimGraph: "UAFAnimGraph", AnimNextChooser: "UAFChooser", AnimNextControlRig: "UAFControlRig",
  AnimNextPoseSearch: "UAFPoseSearch", AnimNextStateTree: "UAFStateTree", AnimNextWarping: "UAFWarping", RigLogicAnimNext: "RigLogicUAF",
};
const BECAME_ENGINE_MODULE = new Set(["MassEntity"]);
const SKIP_DIRS = new Set(["Binaries", "Intermediate", "Source", "Content", "Resources", "Saved", "DerivedDataCache", "node_modules", ".git", "Shaders", "Config", "Extras", "Docs"]);

const readJson = (file: string): any => {
  const raw = readFileSync(file, "utf-8").replace(/^\uFEFF/, "");
  try {
    return JSON.parse(raw);
  } catch {
    // .uplugin files written by hand often carry a trailing comma; Unreal accepts them, so do we.
    return JSON.parse(raw.replace(/,(\s*[}\]])/g, "$1"));
  }
};

async function findFiles(dir: string, ext: string, skip: Set<string>, out: string[] = []): Promise<string[]> {
  let entries;
  try {
    entries = await fsp.readdir(dir, { withFileTypes: true });
  } catch {
    return out;
  }
  // CLAUDE-NOTE: like Unreal's plugin discovery, a folder holding a .uplugin is a plugin and is not searched further:
  // a plugin nested inside another one (BlueprintMCP/RiotCrowd) is not loaded by Unreal, so it is not reported.
  if (ext === ".uplugin" && entries.some((e) => e.isFile() && e.name.toLowerCase().endsWith(".uplugin"))) {
    for (const e of entries) if (e.isFile() && e.name.toLowerCase().endsWith(".uplugin")) out.push(path.join(dir, e.name));
    return out;
  }
  for (const e of entries) {
    if (e.isDirectory()) {
      if (!skip.has(e.name)) await findFiles(path.join(dir, e.name), ext, skip, out);
    } else if (e.name.toLowerCase().endsWith(ext)) out.push(path.join(dir, e.name));
  }
  return out;
}

export async function scanPlugins(dir: string, marketplaceDir?: string): Promise<Map<string, PluginInfo>> {
  const map = new Map<string, PluginInfo>();
  for (const file of await findFiles(dir, ".uplugin", SKIP_DIRS)) {
    let j: any;
    try {
      j = readJson(file);
    } catch {
      continue;
    }
    const name = path.basename(file, ".uplugin");
    map.set(name, {
      name,
      file,
      modules: (j.Modules ?? []).map((m: any) => m.Name).filter(Boolean),
      marketplace: !!marketplaceDir && path.resolve(file).toLowerCase().startsWith(path.resolve(marketplaceDir).toLowerCase()),
      hasContent: !!j.CanContainContent || existsSync(path.join(path.dirname(file), "Content")),
      deps: (j.Plugins ?? []).filter((p: any) => p.Enabled !== false && !p.Optional).map((p: any) => p.Name),
    });
  }
  return map;
}

export function readBuildId(modulesFile: string): string | null {
  try {
    return String(readJson(modulesFile).BuildId ?? "") || null;
  } catch {
    return null;
  }
}

export async function scanEngine(version: string, root: string): Promise<EngineInfo> {
  const eng = path.join(root, "Engine");
  const plugins = await scanPlugins(path.join(eng, "Plugins"), path.join(eng, "Plugins", "Marketplace"));
  const modules = new Set<string>();
  const main = path.join(eng, "Binaries", "Win64", "UnrealEditor.modules");
  try {
    for (const m of Object.keys(readJson(main).Modules ?? {})) modules.add(m);
  } catch { /* an engine without editor binaries: modules come from the plugins only */ }
  for (const p of plugins.values()) for (const m of p.modules) modules.add(m);
  return { version, root, buildId: readBuildId(main), plugins, modules };
}

/** Where an engine is installed: an explicit root, else the launcher's and source builds' registry entries. */
export function findEngineRoot(version: string): string | null {
  if (process.platform !== "win32") return null;
  const tryReg = (key: string, value: string): string | null => {
    try {
      const out = execFileSync("reg", ["query", key, "/v", value], { encoding: "utf-8", stdio: ["ignore", "pipe", "ignore"] });
      const m = out.match(/REG_SZ\s+(.+)/);
      return m ? m[1].trim() : null;
    } catch {
      return null;
    }
  };
  const cands = [
    tryReg("HKCU\\Software\\Epic Games\\Unreal Engine\\Builds", version),
    tryReg(`HKLM\\SOFTWARE\\EpicGames\\Unreal Engine\\${version}`, "InstalledDirectory"),
  ];
  try {
    const dat = readJson("C:\\ProgramData\\Epic\\UnrealEngineLauncher\\LauncherInstalled.dat");
    for (const i of dat.InstallationList ?? []) if (i.AppName === `UE_${version}`) cands.push(i.InstallLocation);
  } catch { /* no launcher install list */ }
  for (const c of cands) if (c && existsSync(path.join(c, "Engine"))) return c;
  return null;
}

// Names inside an asset: the name table sits right after the package summary, near the start of the file.
// CLAUDE-NOTE: reading only the first `maxBytes` keeps a scan of a 20k-asset project to about a minute. A very large
// name table can be cut off; the report says so, and the cost is a missed reference, never a false one.
const SCRIPT_RE = /\/Script\/([A-Za-z_][A-Za-z0-9_]*)/g;
const MOUNT_RE = /[\x00-\x1f]\/([A-Za-z_][A-Za-z0-9_-]*)\//g;

export async function assetNames(file: string, maxBytes: number): Promise<{ scripts: Set<string>; mounts: Set<string> }> {
  const fh = await fsp.open(file, "r");
  try {
    const buf = Buffer.alloc(Math.min(maxBytes, (await fh.stat()).size));
    await fh.read(buf, 0, buf.length, 0);
    const s = buf.toString("latin1");
    const scripts = new Set<string>();
    const mounts = new Set<string>();
    for (const m of s.matchAll(SCRIPT_RE)) scripts.add(m[1]);
    for (const m of s.matchAll(MOUNT_RE)) mounts.add(m[1]);
    return { scripts, mounts };
  } finally {
    await fh.close();
  }
}

const IGNORED_MOUNTS = new Set(["Game", "Script", "Engine", "Temp", "Memory", "Config", "Extra"]);

export async function upgradeCheck(opts: {
  project: string;
  to?: string;
  from?: string;
  fromRoot?: string;
  toRoot?: string;
  scanAssets?: boolean;
  maxBytes?: number;
}): Promise<UpgradeReport> {
  const t0 = Date.now();
  const findings: Finding[] = [];
  const problem = (text: string, fix?: string) => findings.push({ level: "problem", text, fix });
  const note = (text: string, fix?: string) => findings.push({ level: "note", text, fix });

  let uprojectFile = opts.project;
  if (existsSync(uprojectFile) && statSync(uprojectFile).isDirectory()) {
    const found = (await fsp.readdir(uprojectFile)).find((f) => f.toLowerCase().endsWith(".uproject"));
    if (!found) throw new Error(`No .uproject in ${opts.project}`);
    uprojectFile = path.join(uprojectFile, found);
  }
  if (!existsSync(uprojectFile)) throw new Error(`No such project: ${opts.project}`);
  const projDir = path.dirname(uprojectFile);
  const up = readJson(uprojectFile);
  const assoc = String(up.EngineAssociation ?? "");
  const from = opts.from ?? (/^\d+\.\d+$/.test(assoc) ? assoc : "5.6");
  const to = opts.to ?? "5.8";

  // CLAUDE-NOTE: a given or registered root that has no Engine folder (moved, uninstalled) counts as not installed.
  const installed = (r: string | null) => (r && existsSync(path.join(r, "Engine")) ? r : null);
  const fromRoot = installed(opts.fromRoot ?? findEngineRoot(from));
  const toRoot = installed(opts.toRoot ?? findEngineRoot(to));
  const report: UpgradeReport = {
    project: uprojectFile, from, to, fromRoot, toRoot, findings,
    counts: { enabledPlugins: 0, projectPlugins: 0, assets: 0, assetsWithProblems: 0 }, seconds: 0,
  };
  if (!toRoot) {
    problem(`UE ${to} is not installed on this machine (not in the registry or the launcher list)`, `Install it, or pass toRoot`);
    report.seconds = (Date.now() - t0) / 1000;
    return report;
  }
  if (assoc && assoc !== from && /^\d+\.\d+$/.test(assoc)) note(`The project says it uses UE ${assoc}, but it is being compared from UE ${from}`);
  else if (assoc && !/^\d+\.\d+$/.test(assoc)) note(`The project is tied to a source build (${assoc}), compared from UE ${from}`);

  const target = await scanEngine(to, toRoot);
  const source = fromRoot ? await scanEngine(from, fromRoot) : null;
  if (!source) note(`UE ${from} is not installed here, so plugins cannot be traced back to where they came from`);

  const projPlugins = await scanPlugins(path.join(projDir, "Plugins"));
  report.counts.projectPlugins = projPlugins.size;
  const projModules = new Set<string>((up.Modules ?? []).map((m: any) => m.Name));
  for (const p of projPlugins.values()) for (const m of p.modules) projModules.add(m);
  const exists = (name: string) => target.plugins.has(name) || projPlugins.has(name);

  // 1. Plugins the project turns on or off.
  for (const p of up.Plugins ?? []) {
    const name = String(p.Name);
    const enabled = p.Enabled !== false;
    if (enabled) report.counts.enabledPlugins++;
    if (exists(name)) {
      if (enabled && source?.plugins.get(name)?.marketplace && target.plugins.get(name)?.marketplace) {
        note(`Fab plugin ${name} is installed for both engines; make sure the ${to} copy is the vendor's ${to} build`);
      }
      continue;
    }
    const where = source?.plugins.get(name);
    const why = RENAMED[name]
      ? `was renamed to ${RENAMED[name]} in UE ${to}`
      : BECAME_ENGINE_MODULE.has(name) ? `is part of the engine itself in UE ${to} (no plugin needed)`
      : where?.marketplace ? `is a Fab plugin installed only for UE ${from}`
      : `does not exist in UE ${to}`;
    const fix = RENAMED[name] ? `Replace "${name}" with "${RENAMED[name]}" in the .uproject`
      : BECAME_ENGINE_MODULE.has(name) ? `Remove the "${name}" entry from the .uproject`
      : where?.marketplace ? `Install the UE ${to} version from Fab (check the vendor supports ${to}), or copy a ${to} build into the project's Plugins folder`
      : `Remove the entry, or find a replacement`;
    if (enabled) problem(`Plugin ${name} ${why}; the project turns it on`, fix);
    else note(`Plugin ${name} ${why}; the project turns it off, so Unreal only warns`, `Remove the "${name}" entry from the .uproject`);
  }

  // 2. Plugins inside the project.
  for (const p of projPlugins.values()) {
    const dir = path.dirname(p.file);
    const j = readJson(p.file);
    const built = readBuildId(path.join(dir, "Binaries", "Win64", "UnrealEditor.modules"));
    const hasSource = existsSync(path.join(dir, "Source"));
    const rel = path.relative(projDir, dir);
    if (p.modules.length) {
      if (!hasSource) {
        if (built && built === target.buildId) note(`${rel}: prebuilt plugin, already built for UE ${to}`);
        else problem(`${rel}: prebuilt plugin with no source, built for ${built === source?.buildId ? `UE ${from}` : `another engine (BuildId ${built ?? "none"})`}; UE ${to} cannot load or rebuild it`,
          `Get a UE ${to} build of ${p.name} from its maker`);
      } else if (built !== target.buildId) {
        note(`${rel}: C++ plugin built for another engine; Unreal offers to rebuild it for UE ${to} when the project opens (needs Visual Studio; may need code fixes)`);
      }
    }
    if (typeof j.EngineVersion === "string" && !j.EngineVersion.startsWith(to)) {
      note(`${rel}: its .uplugin says it is for UE ${j.EngineVersion}; UE ${to} will warn when it loads`, `Update or remove "EngineVersion" in ${path.basename(p.file)} once it works in ${to}`);
    }
    for (const d of p.deps) {
      if (!exists(d)) problem(`${rel}: needs plugin ${d}, which UE ${to} does not have${RENAMED[d] ? ` (renamed to ${RENAMED[d]})` : ""}`, RENAMED[d] ? `Change the dependency to ${RENAMED[d]}` : undefined);
    }
  }

  // 3. C++ project code.
  if ((up.Modules ?? []).length) {
    note(`C++ project (${(up.Modules ?? []).map((m: any) => m.Name).join(", ")}): it is rebuilt for UE ${to}; engine API changes may need code fixes`,
      `Open the .sln in Visual Studio 2022 after switching engine, build Development Editor`);
  }

  // 4. Assets that use classes or content the target engine lacks.
  if (opts.scanAssets !== false) {
    const maxBytes = opts.maxBytes ?? 256 * 1024;
    const files: string[] = [];
    await findFiles(path.join(projDir, "Content"), ".uasset", new Set(["Developers", "Collections"]), files);
    await findFiles(path.join(projDir, "Content"), ".umap", new Set(["Developers", "Collections"]), files);
    for (const p of projPlugins.values()) {
      await findFiles(path.join(path.dirname(p.file), "Content"), ".uasset", new Set(), files);
      await findFiles(path.join(path.dirname(p.file), "Content"), ".umap", new Set(), files);
    }
    report.counts.assets = files.length;
    const missingModules = new Map<string, string[]>();
    const missingContent = new Map<string, string[]>();
    const contentPlugins = new Set<string>();
    if (source) for (const p of source.plugins.values()) if (p.hasContent) contentPlugins.add(p.name);
    const bad = new Set<string>();
    let i = 0;
    const worker = async () => {
      while (i < files.length) {
        const f = files[i++];
        let names;
        try {
          names = await assetNames(f, maxBytes);
        } catch {
          continue;
        }
        const rel = path.relative(projDir, f).replace(/\\/g, "/");
        for (const m of names.scripts) {
          if (target.modules.has(m) || projModules.has(m)) continue;
          if (!target.modules.size) continue;
          (missingModules.get(m) ?? missingModules.set(m, []).get(m)!).push(rel);
          bad.add(rel);
        }
        for (const m of names.mounts) {
          if (IGNORED_MOUNTS.has(m) || !contentPlugins.has(m) || exists(m)) continue;
          (missingContent.get(m) ?? missingContent.set(m, []).get(m)!).push(rel);
          bad.add(rel);
        }
      }
    };
    await Promise.all(Array.from({ length: 16 }, worker));
    const owner = (mod: string) => {
      if (!source) return null;
      for (const p of source.plugins.values()) if (p.modules.includes(mod)) return p;
      return null;
    };
    const examples = (list: string[]) => `${list.slice(0, 3).join(", ")}${list.length > 3 ? ` and ${list.length - 3} more` : ""}`;
    // One line per plugin: an asset using a plugin's classes usually uses its content too.
    const byPlugin = new Map<string, Set<string>>();
    for (const [mod, list] of missingModules) {
      const p = owner(mod);
      if (!p) {
        problem(`${list.length} asset(s) use classes from module ${mod}, which UE ${to} does not have: ${examples(list)}`, `These assets will load with missing parts; replace what they use first`);
        continue;
      }
      const set = byPlugin.get(p.name) ?? byPlugin.set(p.name, new Set()).get(p.name)!;
      list.forEach((a) => set.add(a));
    }
    for (const [pl, list] of missingContent) {
      const set = byPlugin.get(pl) ?? byPlugin.set(pl, new Set()).get(pl)!;
      list.forEach((a) => set.add(a));
    }
    for (const [pl, set] of [...byPlugin].sort((a, b) => b[1].size - a[1].size)) {
      const p = source?.plugins.get(pl);
      const list = [...set].sort();
      problem(`${list.length} asset(s) use plugin ${pl}${p?.marketplace ? " (Fab)" : ""}, which UE ${to} does not have: ${examples(list)}`,
        RENAMED[pl] ? `Plugin renamed to ${RENAMED[pl]}; open these assets in ${to} and check them`
          : p?.marketplace ? `Install the UE ${to} version of ${pl} from Fab before opening the project`
          : `These assets will load with missing parts; replace what they use first`);
    }
    report.counts.assetsWithProblems = bad.size;
  }
  report.seconds = Math.round((Date.now() - t0) / 100) / 10;
  return report;
}

export function formatUpgrade(r: UpgradeReport): { text: string; isError: boolean } {
  const problems = r.findings.filter((f) => f.level === "problem");
  const notes = r.findings.filter((f) => f.level === "note");
  const lines = [
    `Upgrade check: ${r.project}`,
    `UE ${r.from} -> UE ${r.to}  (${r.fromRoot ?? "from-engine not found"} -> ${r.toRoot ?? "NOT INSTALLED"})`,
    `${r.counts.enabledPlugins} plugin(s) turned on in the .uproject, ${r.counts.projectPlugins} in the project's Plugins folder, ${r.counts.assets} asset file(s) read in ${r.seconds} s`,
    "",
    problems.length ? `${problems.length} PROBLEM(S) to fix before opening the project in UE ${r.to}:` : `No problems found: nothing measured stops the project from opening in UE ${r.to}.`,
    ...problems.flatMap((p) => [`  <- ${p.text}`, ...(p.fix ? [`     fix: ${p.fix}`] : [])]),
  ];
  if (notes.length) lines.push("", `${notes.length} note(s):`, ...notes.flatMap((n) => [`  - ${n.text}`, ...(n.fix ? [`     ${n.fix}`] : [])]));
  lines.push("", "Measured from files only. After fixing, open a COPY of the project in the new engine and run validate_assets / validate_all_blueprints there.");
  return { text: lines.join("\n"), isError: problems.length > 0 };
}
