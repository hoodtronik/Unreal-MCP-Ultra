// CLAUDE-NOTE (2026-12-09): the text form of a Blueprint graph: one node per line, data wires inline, execution
// wires as arrows. Pure functions, no Unreal: C++ (BlueprintMCPHandlers_GraphText.cpp) reads and applies the JSON
// spec, this file turns that spec into text and back. format -> parse must lose nothing; the unit tests hold that.

export interface SpecNode {
  id?: string; ref?: string; line?: number; kind?: string; target?: string; title?: string; keepOnly?: boolean;
  props?: Record<string, string>; params?: { name: string; type: string }[]; values?: Record<string, string>;
  x?: number; y?: number; w?: number; h?: number; note?: string; state?: string;
  compileError?: string; inputs?: string; outputs?: string;
}
export interface SpecWire {
  from: string; fromPin: string; to: string; toPin: string; line?: number;
  exec?: boolean; plainFrom?: boolean; plainTo?: boolean;
}
export interface GraphSpec { blueprint: string; graph: string; nodes: SpecNode[]; wires: SpecWire[] }
export interface ParsedText { nodes: SpecNode[]; wires: SpecWire[]; deletes: { id: string; line: number }[] }

/** Kinds and whether they name something. Everything else is "Node <class>". */
const KINDS: Record<string, boolean> = {
  Event: true, CustomEvent: true, Call: true, CallParent: true, Get: true, Set: true, GetLocal: true, SetLocal: true,
  Cast: true, Macro: true, Branch: false, Sequence: false, SwitchEnum: true, Make: true, Break: true, Reroute: false,
  Comment: true, Entry: false, Return: false, Node: true,
};

export class GraphTextError extends Error {
  constructor(public line: number, message: string) { super(`line ${line}: ${message}`); }
}

// ---------------- tokens ----------------

type Token = { t: "word" | "str" | "id" | "sym" | "nl"; v: string; line: number };

// A word may hold / . : + - inside, so paths, numbers and Class.Function are one token; "->" and "//" always end it.
const WORD = /(?:(?!->|\/\/)[\p{L}\p{N}_./:+\-$?!%&|])+/uy;

function tokenize(text: string): Token[] {
  const out: Token[] = [];
  let i = 0, line = 1;
  const push = (t: Token["t"], v: string, end: number) => { out.push({ t, v, line }); i = end; };
  while (i < text.length) {
    const c = text[i];
    if (c === "\n") { push("nl", "\n", i + 1); line++; continue; }
    if (/\s/.test(c)) { i++; continue; }
    if (text.startsWith("//", i)) { while (i < text.length && text[i] !== "\n") i++; continue; }
    if (text.startsWith("->", i)) { push("sym", "->", i + 2); continue; }
    if (c === '"') {
      let j = i + 1;
      while (j < text.length && text[j] !== '"' && text[j] !== "\n") j += text[j] === "\\" ? 2 : 1;
      if (text[j] !== '"') throw new GraphTextError(line, "a \" is not closed (write a line break inside text as \\n)");
      let v: string;
      try { v = JSON.parse(text.slice(i, j + 1)); } catch { throw new GraphTextError(line, `bad escape in ${text.slice(i, j + 1)} (a backslash is written \\\\)`); }
      push("str", v, j + 1);
      continue;
    }
    if (c === "#") {
      const m = /^#([0-9a-fA-F]{4,32})(?![\p{L}\p{N}_])/u.exec(text.slice(i, i + 40));
      if (!m) throw new GraphTextError(line, "an id looks like #3F2A91C4");
      push("id", m[1], i + m[0].length);
      continue;
    }
    if ("=(),{}[]@<>".includes(c)) { push("sym", c, i + 1); continue; }
    WORD.lastIndex = i;
    const m = WORD.exec(text);
    if (!m) throw new GraphTextError(line, `unexpected '${c}'`);
    push("word", m[0], i + m[0].length);
  }
  out.push({ t: "nl", v: "\n", line });
  return out;
}

const isName = (s: string) => /^[\p{L}_][\p{L}\p{N}_]*$/u.test(s);
const isNumber = (s: string) => /^[+-]?(\d+\.?\d*|\.\d+)(e[+-]?\d+)?$/i.test(s);

// ---------------- parse ----------------

export function parseGraphText(text: string): ParsedText {
  const toks = tokenize(text);
  const out: ParsedText = { nodes: [], wires: [], deletes: [] };
  // Inline "a.Pin" values: whether they are wires or literals with a dot depends on names defined anywhere in the text.
  const inline: { node: SpecNode; pin: string; ref: string; fromPin: string; line: number }[] = [];
  let p = 0, depth = 0;
  const peek = (k = 0) => toks[Math.min(p + k, toks.length - 1)];
  const skipNl = () => { while (depth > 0 && peek().t === "nl" && p < toks.length - 1) p++; };
  const next = () => { skipNl(); return toks[Math.min(p++, toks.length - 1)]; };
  const show = (t: Token) => (t.t === "nl" ? "the end of the line" : `'${t.v}'`);
  const fail = (t: Token, m: string): never => { throw new GraphTextError(t.line, m); };
  const is = (v: string) => { skipNl(); return peek().t === "sym" && peek().v === v; };
  const eat = (v: string) => (is(v) ? (p++, true) : false);
  const need = (v: string, where: string) => { const t = next(); if (t.t !== "sym" || t.v !== v) fail(t, `expected '${v}' ${where}, found ${show(t)}`); };

  /** Split "ref.Pin" / ref."Pin name" / ref. A pin name may itself contain dots or spaces. */
  const endpoint = (): { ref: string; pin: string; line: number } => {
    const t = next();
    if (t.t !== "word") fail(t, `expected a node name, found ${show(t)}`);
    const dot = t.v.indexOf(".");
    const ref = dot < 0 ? t.v : t.v.slice(0, dot);
    let pin = dot < 0 ? "" : t.v.slice(dot + 1);
    if (dot >= 0 && !pin) { // ref."Pin name"
      const q = next();
      if (q.t !== "str") fail(q, `expected a pin name after '${ref}.', found ${show(q)}`);
      pin = q.v;
    }
    return { ref, pin, line: t.line };
  };

  const entries = (close: string, what: string, each: (key: string, t: Token) => void) => {
    depth++;
    while (!eat(close)) {
      const k = next();
      if (k.t !== "word" && k.t !== "str") fail(k, `expected ${what} or '${close}', found ${show(k)}`);
      each(k.v, k);
      if (!is(close)) need(",", `or '${close}' after ${what} '${k.v}'`);
    }
    depth--;
  };

  const integer = (t: Token): number => {
    if (t.t !== "word" || !isNumber(t.v)) fail(t, `expected a number, found ${show(t)}`);
    return Math.round(Number(t.v));
  };
  const pair = (): [number, number] => { const a = integer(next()); need(",", "between two numbers"); return [a, integer(next())]; };

  const node = (ref: string, line: number) => {
    const n: SpecNode = { ref, line };
    out.nodes.push(n);
    const k = peek();
    if (k.t === "id") {
      p++;
      n.id = k.v;
    } else {
      p++;
      if (k.t !== "word" || !(k.v in KINDS)) {
        fail(k, `${show(k)} is not a node kind. Kinds: ${Object.keys(KINDS).join(", ")}`);
      }
      n.kind = k.v;
      if (KINDS[k.v]) {
        const t = next();
        if (t.t !== "word" && t.t !== "str") fail(t, `${k.v} needs a name, found ${show(t)}`);
        n.target = t.v;
        if (k.v === "Cast" && peek().t === "word" && peek().v === "pure") { p++; n.target += " pure"; }
      } else n.target = "";
    }
    for (;;) {
      const t = peek();
      if (t.t === "nl") return;
      p++;
      if (t.t === "id") {
        if (n.id) fail(t, "two ids on one node");
        n.id = t.v;
      } else if (t.t === "sym" && t.v === "@") {
        [n.x, n.y] = pair();
      } else if (!n.kind) {
        fail(t, `'${ref} = #${n.id}' only names an existing node; to change it, write its kind and name too (found ${show(t)})`);
      } else if (t.t === "sym" && t.v === "(") {
        n.values ??= {};
        entries(")", "an input name", (pin) => {
          need("=", `after input '${pin}'`);
          const v = next();
          if (pin in n.values! || inline.some((w) => w.node === n && w.pin === pin)) fail(v, `input '${pin}' is given twice`);
          if (v.t === "word" && v.v.includes(".") && !isNumber(v.v) && !v.v.includes("/")) {
            p--;
            const e = endpoint();
            inline.push({ node: n, pin, ref: e.ref, fromPin: e.pin, line: e.line });
            return;
          }
          if (v.t !== "word" && v.t !== "str") fail(v, `expected a value for '${pin}', found ${show(v)} (put structs and text in quotes)`);
          n.values![pin] = v.v;
        });
      } else if (t.t === "sym" && t.v === "{") {
        n.props ??= {};
        entries("}", "a property name", (key) => {
          need("=", `after property '${key}'`);
          const v = next();
          if (v.t !== "word" && v.t !== "str") fail(v, `expected a value for '${key}', found ${show(v)}`);
          n.props![key] = v.v;
        });
      } else if (t.t === "sym" && t.v === "[") {
        n.params ??= [];
        depth++;
        while (!eat("]")) {
          const k2 = next();
          let name = k2.v, type = "";
          if (k2.t !== "word" && k2.t !== "str") fail(k2, `expected an input name or ']', found ${show(k2)}`);
          if (k2.t === "word" && name.includes(":")) { // "Count:" or "Count:int" arrive as one word
            type = name.slice(name.indexOf(":") + 1);
            name = name.slice(0, name.indexOf(":"));
          } else {
            const c = next();
            if (c.t !== "word" || !c.v.startsWith(":")) fail(c, `expected ': type' after '${name}'`);
            type = c.v.slice(1);
          }
          let angle = 0;
          while (!is("]") && !(angle === 0 && is(","))) {
            const a = next();
            if (a.t === "nl" || a.t === "id") fail(a, `the type of '${name}' is not finished`);
            if (a.v === "<") angle++;
            if (a.v === ">") angle--;
            type += a.v;
          }
          if (!type) fail(k2, `'${name}' has no type`);
          n.params.push({ name, type });
          if (!is("]")) need(",", "between inputs");
        }
        depth--;
      } else if (t.t === "word" && (t.v === "disabled" || t.v === "devonly" || t.v === "enabled")) {
        n.state = t.v;
      } else if (t.t === "word" && (t.v === "note" || t.v === "size")) {
        need("=", `after ${t.v}`);
        if (t.v === "size") [n.w, n.h] = pair();
        else {
          const v = next();
          if (v.t !== "str") fail(v, "note needs quoted text");
          n.note = v.v;
        }
      } else fail(t, `unexpected ${show(t)}`);
    }
  };

  while (p < toks.length) {
    const t = peek();
    if (t.t === "nl") { p++; continue; }
    if (t.t !== "word") fail(t, `a line starts with a node name or 'delete', found ${show(t)}`);
    if (t.v === "delete" && peek(1).t === "id") {
      p++;
      while (peek().t === "id" || is(",")) { if (peek().t === "id") out.deletes.push({ id: peek().v, line: t.line }); p++; }
      if (peek().t !== "nl") fail(peek(), `unexpected ${show(peek())} after delete`);
      continue;
    }
    if (peek(1).t === "sym" && peek(1).v === "=") {
      if (!isName(t.v)) fail(t, `'${t.v}' cannot be a node name (letters, digits and _ only)`);
      if (out.nodes.some((n) => n.ref === t.v)) fail(t, `the name '${t.v}' is used twice`);
      p += 2;
      node(t.v, t.line);
      continue;
    }
    // a -> b.Pin -> c : in a chain, a middle node is entered by the pin named and left by its first execution output.
    let from = endpoint();
    if (!is("->")) fail(peek(), `expected '=' or '->' after '${t.v}', found ${show(peek())}`);
    while (eat("->")) {
      const to = endpoint();
      out.wires.push({ from: from.ref, fromPin: from.pin, to: to.ref, toPin: to.pin, line: to.line });
      from = { ref: to.ref, pin: "", line: to.line };
    }
    if (peek().t !== "nl") fail(peek(), `unexpected ${show(peek())} after a wire`);
  }

  const refs = new Set(out.nodes.map((n) => n.ref));
  for (const w of inline) {
    if (!refs.has(w.ref)) {
      throw new GraphTextError(w.line, `nothing in the text is called '${w.ref}' (for input '${w.pin}'). If '${w.ref}.${w.fromPin}' is a value, put it in quotes`);
    }
    out.wires.push({ from: w.ref, fromPin: w.fromPin, to: w.node.ref!, toPin: w.pin, line: w.line });
  }
  for (const w of out.wires) {
    for (const r of [w.from, w.to]) if (!refs.has(r)) throw new GraphTextError(w.line!, `nothing in the text is called '${r}'`);
  }
  for (const n of out.nodes) {
    if (n.values && !Object.keys(n.values).length) delete n.values;
    if (n.props && !Object.keys(n.props).length) delete n.props;
  }
  return out;
}

// ---------------- format ----------------

const isWord = (s: string) => { WORD.lastIndex = 0; const m = WORD.exec(s); return !!m && m[0] === s; };
const str = (s: string) => JSON.stringify(s);
const key = (s: string) => (isWord(s) ? s : str(s));
/** A bare value must not read as a wire, so anything with a dot that is not a number is quoted. */
const value = (s: string) => (isNumber(s) || isName(s) ? s : str(s));
const pinRef = (ref: string, pin: string) => `${ref}.${isName(pin) ? pin : str(pin)}`;

function refBase(n: SpecNode): string {
  const last = (n.target ?? "").split(/[.:/]/).pop()!.replace(/^(K2_|K2Node_|Receive)/, "").replace(/_C$| pure$/g, "");
  const raw = ({ Branch: "branch", Sequence: "seq", Reroute: "reroute", Comment: "comment", Entry: "entry", Return: "return" } as Record<string, string>)[n.kind!]
    ?? (({ Get: "get", GetLocal: "get", Set: "set", SetLocal: "set", Cast: "as", Make: "make", Break: "break", SwitchEnum: "switch" } as Record<string, string>)[n.kind!] ?? "") + last;
  const clean = raw.replace(/[^\p{L}\p{N}_]/gu, "");
  const name = clean.charAt(0).toLowerCase() + clean.slice(1);
  return isName(name) && name !== "delete" ? name : `n${name}`;
}

/** Execution order: follow each start node's arrows, with the data nodes a node reads listed just before it. */
function order(spec: GraphSpec): SpecNode[] {
  const byId = new Map(spec.nodes.map((n) => [n.id!, n]));
  const outs = new Map<string, SpecWire[]>(), ins = new Map<string, SpecWire[]>();
  for (const w of spec.wires) (w.exec ? outs : ins).set(w.exec ? w.from : w.to, [...((w.exec ? outs : ins).get(w.exec ? w.from : w.to) ?? []), w]);
  const execIn = new Set(spec.wires.filter((w) => w.exec).map((w) => w.to));
  const hasExec = new Set(spec.wires.filter((w) => w.exec).flatMap((w) => [w.from, w.to]));
  const done = new Set<string>(), list: SpecNode[] = [];
  const byPos = [...spec.nodes].sort((a, b) => a.y! - b.y! || a.x! - b.x!);
  const visit = (start: string) => {
    const stack: { id: string; emit: boolean }[] = [{ id: start, emit: false }];
    while (stack.length) {
      const { id, emit } = stack.pop()!;
      if (emit) { list.push(byId.get(id)!); continue; }
      if (done.has(id) || !byId.has(id)) continue;
      done.add(id);
      for (const w of [...(outs.get(id) ?? [])].reverse()) stack.push({ id: w.to, emit: false });
      stack.push({ id, emit: true });
      for (const w of [...(ins.get(id) ?? [])].reverse()) if (!hasExec.has(w.from)) stack.push({ id: w.from, emit: false });
    }
  };
  for (const n of byPos) if (hasExec.has(n.id!) && !execIn.has(n.id!)) visit(n.id!);
  for (const n of byPos) if (hasExec.has(n.id!)) visit(n.id!);
  const feeds = new Set(spec.wires.map((w) => w.from));
  for (const n of byPos) if (!feeds.has(n.id!)) visit(n.id!);
  for (const n of byPos) visit(n.id!);
  return list;
}

/**
 * Text for a graph. ids:false leaves out ids (and nodes that cannot be created from text), for pasting into another
 * graph; layout:false leaves out positions.
 */
export function formatGraphText(spec: GraphSpec, opts: { ids?: boolean; layout?: boolean } = {}): string {
  const ids = opts.ids ?? true, layout = opts.layout ?? true;
  const nodes = order(spec);
  const skipped = ids ? [] : nodes.filter((n) => n.keepOnly);
  const kept = nodes.filter((n) => !skipped.includes(n));
  const wires = spec.wires.filter((w) => !skipped.some((s) => s.id === w.from || s.id === w.to));

  const refs = new Map<string, string>(), used = new Set<string>();
  for (const n of kept) {
    const base = refBase(n);
    let ref = base;
    for (let i = 2; used.has(ref.toLowerCase()); i++) ref = `${base}_${i}`;
    used.add(ref.toLowerCase());
    refs.set(n.id!, ref);
  }
  const shortId = (id: string) => {
    let len = 8;
    while (len < 32 && spec.nodes.some((o) => o.id !== id && o.id!.startsWith(id.slice(0, len)))) len++;
    return id.slice(0, len);
  };

  const lines = [`// ${spec.blueprint}  graph ${spec.graph}`];
  for (const s of skipped) lines.push(`// left out, cannot be copied as text: ${s.title}`);
  const extra: SpecWire[] = [];
  for (const n of kept) {
    const ref = refs.get(n.id!)!;
    let line = `${ref} = ${n.kind}`;
    const pure = n.kind === "Cast" && n.target!.endsWith(" pure");
    if (KINDS[n.kind!]) line += ` ${n.kind === "Comment" ? str(n.target!) : key(pure ? n.target!.slice(0, -5) : n.target!)}${pure ? " pure" : ""}`;
    if (n.params?.length && n.kind === "CustomEvent") {
      line += `[${n.params.map((a) => `${isName(a.name) ? a.name : str(a.name)} : ${a.type}`.replace(/^([\p{L}\p{N}_]+) : /u, "$1: ")).join(", ")}]`;
    }
    const args: string[] = [], seen = new Set<string>();
    for (const w of wires.filter((w) => !w.exec && w.to === n.id)) {
      if (seen.has(w.toPin)) { extra.push(w); continue; } // one input fed by several wires
      seen.add(w.toPin);
      args.push(`${key(w.toPin)}=${pinRef(refs.get(w.from)!, w.fromPin)}`);
    }
    for (const [k, v] of Object.entries(n.values ?? {})) args.push(`${key(k)}=${value(v)}`);
    if (args.length) line += `(${args.join(", ")})`;
    const props = Object.entries(n.props ?? {});
    if (props.length) line += ` {${props.map(([k, v]) => `${key(k)}=${value(v)}`).join(", ")}}`;
    if (n.state && n.state !== "enabled") line += ` ${n.state}`;
    if (n.note) line += ` note=${str(n.note)}`;
    if (layout && n.kind === "Comment") line += ` size=${n.w},${n.h}`;
    if (ids) line += ` #${shortId(n.id!)}`;
    if (layout) line += ` @${n.x},${n.y}`;
    if (n.compileError) line += `  // <- compile error: ${n.compileError.replace(/\s+/g, " ")}`;
    lines.push(line);
    if (n.inputs !== undefined) lines.push(`//   in: ${n.inputs}`, `//   out: ${n.outputs}`);
  }

  // Arrows: join plain ones into chains, so a straight run of nodes reads as one line.
  const index = new Map(kept.map((n, i) => [n.id!, i]));
  const exec = wires.filter((w) => w.exec).sort((a, b) => index.get(a.from)! - index.get(b.from)!);
  const plainNext = new Map<string, SpecWire>();
  for (const w of exec) if (w.plainFrom) plainNext.set(w.from, w);
  const printed = new Set<SpecWire>();
  const arrows: string[] = [];
  const entered = new Set(exec.filter((w) => w.plainFrom).map((w) => w.to));
  const chain = (w: SpecWire) => {
    let text = w.plainFrom ? refs.get(w.from)! : pinRef(refs.get(w.from)!, w.fromPin);
    for (let cur: SpecWire | undefined = w; cur && !printed.has(cur); cur = plainNext.get(cur.to)) {
      printed.add(cur);
      text += ` -> ${cur.plainTo ? refs.get(cur.to)! : pinRef(refs.get(cur.to)!, cur.toPin)}`;
    }
    arrows.push(text);
  };
  for (const w of exec) if (!printed.has(w) && (!w.plainFrom || !entered.has(w.from))) chain(w);
  for (const w of exec) if (!printed.has(w)) chain(w);
  for (const w of extra) arrows.push(`${pinRef(refs.get(w.from)!, w.fromPin)} -> ${pinRef(refs.get(w.to)!, w.toPin)}`);
  if (arrows.length) lines.push("", ...arrows);
  return lines.join("\n");
}
