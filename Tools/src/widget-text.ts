// Widget text: a UMG layout as an indented outline, one widget per line.
//
//   Root: CanvasPanel
//     Title: TextBlock(Text="Week 4", Justification=Center) slot(LayoutData=(Offsets=(Left=40,Top=20)))
//
// CLAUDE-NOTE (2026-12-10): pure text <-> spec, no Unreal calls; the edit itself is in
// BlueprintMCPHandlers_WidgetText.cpp. A value is whatever Unreal's own property text is. Structs "(X=1,Y=2)" are written
// bare, up to their closing bracket, because quoting them would mean escaping the quotes they often contain.

export interface WidgetLine {
  line?: number; name: string; class?: string; parent?: string; in?: string;
  props?: Record<string, string>; slot?: Record<string, string>;
}
export interface SpecWidget {
  name: string; class: string; depth: number; in?: string; props: Record<string, string>; slot?: Record<string, string>; notes?: string[];
}
export interface ParsedWidgets { widgets: WidgetLine[]; deletes: { line: number; name: string }[] }

export class WidgetTextError extends Error {}

export class Reader {
  i = 0;
  constructor(readonly s: string, readonly line: number) {}
  fail(message: string): never { throw new WidgetTextError(`line ${this.line}: ${message}`); }
  space() { while (/\s/.test(this.s[this.i] ?? "")) this.i++; }
  take(token: string) {
    this.space();
    if (!this.s.startsWith(token, this.i)) return false;
    this.i += token.length;
    return true;
  }
  match(re: RegExp) {
    this.space();
    const m = re.exec(this.s.slice(this.i));
    if (!m || m.index !== 0) return undefined;
    this.i += m[0].length;
    return m[0];
  }
  quoted(): string {
    let out = "";
    for (this.i++; this.i < this.s.length; this.i++) {
      const c = this.s[this.i];
      if (c === '"') { this.i++; return out; }
      if (c !== "\\") { out += c; continue; }
      const n = this.s[++this.i];
      out += n === "n" ? "\n" : n === "r" ? "\r" : n === "t" ? "\t" : n === '"' || n === "\\" ? n : `\\${n ?? ""}`;
    }
    this.fail('a " is never closed');
  }
  /** "(...)" up to its own closing bracket; brackets inside quotes do not count. */
  struct(): string {
    const from = this.i;
    let depth = 0, quoted = false;
    for (; this.i < this.s.length; this.i++) {
      const c = this.s[this.i];
      if (quoted) {
        if (c === "\\") this.i++;
        else if (c === '"') quoted = false;
      } else if (c === '"') quoted = true;
      else if (c === "(") depth++;
      else if (c === ")" && --depth === 0) return this.s.slice(from, ++this.i);
    }
    this.fail("a ( is never closed");
  }
  values(): Record<string, string> {
    const out: Record<string, string> = {};
    if (this.take(")")) return out;
    do {
      this.space();
      // Variables of a Widget Blueprint may have spaces in their name: "In Text"=hello
      const name = this.s[this.i] === '"' ? this.quoted() : this.match(/^[A-Za-z_]\w*/) ?? this.fail(`expected Property=value, found "${this.s.slice(this.i, this.i + 20)}"`);
      if (!this.take("=")) this.fail(`expected = after ${name}`);
      if (name in out) this.fail(`${name} is given twice`);
      this.space();
      const c = this.s[this.i];
      out[name] = c === '"' ? this.quoted() : c === "(" ? this.struct() : (this.match(/^[^,()"]+/) ?? this.fail(`${name} has no value (an empty one is "")`)).trim();
    } while (this.take(","));
    if (!this.take(")")) this.fail(`expected , or ) but found "${this.s.slice(this.i, this.i + 20)}". Put text that contains , ( ) or " in quotes`);
    return out;
  }
}

export function parseWidgetText(source: string): ParsedWidgets {
  const out: ParsedWidgets = { widgets: [], deletes: [] };
  const open: { indent: number; name: string }[] = [];
  source.split(/\r?\n/).forEach((raw, index) => {
    if (!raw.trim() || /^\s*\/\//.test(raw)) return;
    const r = new Reader(raw, index + 1);
    const lead = /^\s*/.exec(raw)![0];
    if (lead.includes("\t") && lead.includes(" ")) r.fail("the indent mixes tabs and spaces");
    const indent = lead.length;

    const del = /^\s*delete\s+(\w+)\s*(\/\/.*)?$/.exec(raw);
    if (del) { out.deletes.push({ line: r.line, name: del[1] }); return; }

    const name = r.match(/^\w+/) ?? r.fail("expected a widget, like Title: TextBlock(Text=\"Hello\")");
    const w: WidgetLine = { line: r.line, name };
    if (r.take(":")) w.class = r.match(/^\/[^\s(]+|^\w+/) ?? r.fail(`expected a widget class after ${name}:`);
    if (r.take("(")) w.props = r.values();
    for (;;) {
      if (r.match(/^slot\s*\(/)) {
        if (w.slot) r.fail("slot(...) is given twice");
        w.slot = r.values();
      } else if (r.match(/^in\s/)) w.in = r.match(/^[^\s/(]+/) ?? r.fail("expected the name of a named slot after 'in'");
      else break;
    }
    r.space();
    if (r.i < raw.length && !raw.startsWith("//", r.i)) r.fail(`did not expect "${raw.slice(r.i, r.i + 30)}"`);

    while (open.length && open[open.length - 1].indent >= indent) open.pop();
    if (open.length) w.parent = open[open.length - 1].name;
    else if (indent > 0 && out.widgets.length && indent > minIndent(out, source)) r.fail("this indent does not line up with any line above");
    open.push({ indent, name });
    out.widgets.push(w);
  });
  return out;
}

/** Indent of the first widget, so a whole block may be pasted indented. */
function minIndent(parsed: ParsedWidgets, source: string): number {
  return /^\s*/.exec(source.split(/\r?\n/)[parsed.widgets[0].line! - 1])![0].length;
}

/** True when the reader above takes the bracketed text back unchanged. */
function isStruct(v: string): boolean {
  if (!v.startsWith("(") || /[\r\n]/.test(v)) return false;
  try {
    return new Reader(v, 0).struct() === v;
  } catch {
    return false;
  }
}

const quote = (v: string) => `"${v.replace(/\\/g, "\\\\").replace(/"/g, '\\"').replace(/\n/g, "\\n").replace(/\r/g, "\\r").replace(/\t/g, "\\t")}"`;

export function formatValue(v: string): string {
  return /^[\w.+-][\w.+\-/:]*$/.test(v) || /^@#?[\w.]+$/.test(v) || isStruct(v) ? v : quote(v); // @Source.Path: a binding (outline text)
}

export const formatValues = (v?: Record<string, string>) => Object.entries(v ?? {}).map(([k, x]) => `${/^[A-Za-z_]\w*$/.test(k) ? k : quote(k)}=${formatValue(x)}`).join(", ");

export function formatWidgetText(widgets: SpecWidget[]): string {
  return widgets.map((w) => {
    const props = formatValues(w.props), slot = formatValues(w.slot);
    return `${"  ".repeat(w.depth)}${w.name}: ${w.class}${props ? `(${props})` : ""}${slot ? ` slot(${slot})` : ""}${w.in ? ` in ${w.in}` : ""}` +
      `${w.notes?.length ? `  // ${w.notes.join("; ")}` : ""}`;
  }).join("\n");
}
