import { deflateSync, inflateSync } from "node:zlib";

// CLAUDE-NOTE (2026-10-22): a minimal PNG reader (8-bit greyscale / RGB / RGBA, non-interlaced - what Movie Render
// Queue and viewport captures write) so render checks can measure pixels without adding an image dependency. Used to
// prove render passes differ (lit vs unlit vs lighting-only...) and to measure clipping / exposure.

export type Image = { width: number; height: number; channels: number; data: Uint8Array };

function paeth(a: number, b: number, c: number): number {
  const p = a + b - c;
  const pa = Math.abs(p - a), pb = Math.abs(p - b), pc = Math.abs(p - c);
  return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

export function decodePng(buf: Buffer): Image {
  if (buf.readUInt32BE(0) !== 0x89504e47) throw new Error("not a PNG");
  let pos = 8, width = 0, height = 0, depth = 0, color = 0, interlace = 0;
  const idat: Buffer[] = [];
  while (pos < buf.length) {
    const len = buf.readUInt32BE(pos);
    const type = buf.toString("ascii", pos + 4, pos + 8);
    const body = buf.subarray(pos + 8, pos + 8 + len);
    if (type === "IHDR") {
      width = body.readUInt32BE(0); height = body.readUInt32BE(4);
      depth = body[8]; color = body[9]; interlace = body[12];
    } else if (type === "IDAT") idat.push(body);
    else if (type === "IEND") break;
    pos += 12 + len;
  }
  const channels = color === 0 ? 1 : color === 2 ? 3 : color === 4 ? 2 : color === 6 ? 4 : 0;
  if (depth !== 8 || !channels || interlace) throw new Error(`unsupported PNG (depth ${depth}, colour type ${color}, interlace ${interlace})`);
  const raw = inflateSync(Buffer.concat(idat));
  const stride = width * channels;
  const out = new Uint8Array(stride * height);
  for (let y = 0; y < height; y++) {
    const f = raw[y * (stride + 1)];
    const src = y * (stride + 1) + 1;
    for (let x = 0; x < stride; x++) {
      const v = raw[src + x];
      const a = x >= channels ? out[y * stride + x - channels] : 0;
      const b = y > 0 ? out[(y - 1) * stride + x] : 0;
      const c = x >= channels && y > 0 ? out[(y - 1) * stride + x - channels] : 0;
      out[y * stride + x] = (v + (f === 0 ? 0 : f === 1 ? a : f === 2 ? b : f === 3 ? (a + b) >> 1 : paeth(a, b, c))) & 255;
    }
  }
  return { width, height, channels, data: out };
}

export type Stats = { mean: number; std: number; clipped: number; dark: number; colours: number };

/** Luma statistics over a region (fractions 0..1 of the frame), sampled every `step` pixels. */
export function imageStats(img: Image, region: [number, number, number, number] = [0, 0, 1, 1], step = 2): Stats {
  const [x0, y0, x1, y1] = [Math.floor(region[0] * img.width), Math.floor(region[1] * img.height), Math.ceil(region[2] * img.width), Math.ceil(region[3] * img.height)];
  let n = 0, sum = 0, sum2 = 0, clip = 0, dark = 0;
  const seen = new Set<number>();
  for (let y = y0; y < y1; y += step) {
    for (let x = x0; x < x1; x += step) {
      const i = (y * img.width + x) * img.channels;
      const r = img.data[i], g = img.channels >= 3 ? img.data[i + 1] : r, b = img.channels >= 3 ? img.data[i + 2] : r;
      const l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
      sum += l; sum2 += l * l; n++;
      if (l >= 250) clip++;
      if (l <= 5) dark++;
      if (seen.size < 5000) seen.add((r << 16) | (g << 8) | b);
    }
  }
  const mean = sum / Math.max(1, n);
  return { mean: +mean.toFixed(2), std: +Math.sqrt(Math.max(0, sum2 / Math.max(1, n) - mean * mean)).toFixed(2),
    clipped: +(clip / Math.max(1, n)).toFixed(4), dark: +(dark / Math.max(1, n)).toFixed(4), colours: seen.size };
}

/** Mean absolute luma difference between two images of the same size (sampled). */
export function lumaDiff(a: Image, b: Image, step = 2): number {
  if (a.width !== b.width || a.height !== b.height) return Infinity;
  let n = 0, s = 0;
  for (let y = 0; y < a.height; y += step) {
    for (let x = 0; x < a.width; x += step) {
      const ia = (y * a.width + x) * a.channels, ib = (y * b.width + x) * b.channels;
      const la = 0.2126 * a.data[ia] + 0.7152 * a.data[ia + (a.channels >= 3 ? 1 : 0)] + 0.0722 * a.data[ia + (a.channels >= 3 ? 2 : 0)];
      const lb = 0.2126 * b.data[ib] + 0.7152 * b.data[ib + (b.channels >= 3 ? 1 : 0)] + 0.0722 * b.data[ib + (b.channels >= 3 ? 2 : 0)];
      s += Math.abs(la - lb); n++;
    }
  }
  return +(s / Math.max(1, n)).toFixed(2);
}

export type Region = [number, number, number, number];
export type Colour = { r: number; g: number; b: number; chroma: number; luma: number };

/** Mean RGB, luma and chroma (max - min channel) over a region (fractions of the frame). */
export function regionColour(img: Image, region: Region = [0, 0, 1, 1], step = 2): Colour {
  const [x0, y0, x1, y1] = [Math.floor(region[0] * img.width), Math.floor(region[1] * img.height), Math.ceil(region[2] * img.width), Math.ceil(region[3] * img.height)];
  let n = 0, r = 0, g = 0, b = 0, c = 0;
  for (let y = Math.max(0, y0); y < Math.min(img.height, y1); y += step) {
    for (let x = Math.max(0, x0); x < Math.min(img.width, x1); x += step) {
      const i = (y * img.width + x) * img.channels;
      const pr = img.data[i], pg = img.channels >= 3 ? img.data[i + 1] : pr, pb = img.channels >= 3 ? img.data[i + 2] : pr;
      r += pr; g += pg; b += pb; c += Math.max(pr, pg, pb) - Math.min(pr, pg, pb); n++;
    }
  }
  n = Math.max(1, n);
  const f = (v: number) => +(v / n).toFixed(2);
  return { r: f(r), g: f(g), b: f(b), chroma: f(c), luma: +((0.2126 * r + 0.7152 * g + 0.0722 * b) / n).toFixed(2) };
}

/** Focus measure: mean absolute 4-neighbour Laplacian of luma over a region (higher = sharper detail). */
export function sharpness(img: Image, region: Region = [0, 0, 1, 1]): number {
  const L = (x: number, y: number) => {
    const i = (y * img.width + x) * img.channels;
    return img.channels >= 3 ? 0.2126 * img.data[i] + 0.7152 * img.data[i + 1] + 0.0722 * img.data[i + 2] : img.data[i];
  };
  const [x0, y0, x1, y1] = [Math.max(1, Math.floor(region[0] * img.width)), Math.max(1, Math.floor(region[1] * img.height)),
    Math.min(img.width - 1, Math.ceil(region[2] * img.width)), Math.min(img.height - 1, Math.ceil(region[3] * img.height))];
  let n = 0, s = 0;
  for (let y = y0; y < y1; y++) for (let x = x0; x < x1; x++) { s += Math.abs(4 * L(x, y) - L(x - 1, y) - L(x + 1, y) - L(x, y - 1) - L(x, y + 1)); n++; }
  return +(s / Math.max(1, n)).toFixed(3);
}

// CLAUDE-NOTE (2027-01-02): the writing half, for previews and contact sheets of stills that are too big to return whole.
const CRC = new Uint32Array(256).map((_, n) => {
  let c = n;
  for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
  return c >>> 0;
});

function chunk(type: string, body: Buffer): Buffer {
  const out = Buffer.alloc(12 + body.length);
  out.writeUInt32BE(body.length, 0);
  out.write(type, 4, "ascii");
  body.copy(out, 8);
  let c = 0xffffffff;
  for (let i = 4; i < 8 + body.length; i++) c = CRC[(c ^ out[i]) & 255] ^ (c >>> 8);
  out.writeUInt32BE((c ^ 0xffffffff) >>> 0, 8 + body.length);
  return out;
}

export function encodePng(img: Image): Buffer {
  const { width, height, channels, data } = img;
  const stride = width * channels;
  const raw = Buffer.alloc((stride + 1) * height);
  for (let y = 0; y < height; y++) {
    const at = y * (stride + 1);
    raw[at] = 1; // filter "sub": each byte minus the same channel of the pixel before
    for (let x = 0; x < stride; x++) raw[at + 1 + x] = data[y * stride + x] - (x >= channels ? data[y * stride + x - channels] : 0);
  }
  const head = Buffer.alloc(13);
  head.writeUInt32BE(width, 0);
  head.writeUInt32BE(height, 4);
  head[8] = 8;
  head[9] = [0, 0, 4, 2, 6][channels];
  return Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]), chunk("IHDR", head), chunk("IDAT", deflateSync(raw, { level: 7 })), chunk("IEND", Buffer.alloc(0))]);
}

/** Smaller copy as RGB, longest edge at most `maxEdge`. Never enlarges. */
export function shrink(img: Image, maxEdge: number): Image {
  const f = Math.max(1, Math.max(img.width, img.height) / maxEdge);
  return resize(img, Math.max(1, Math.round(img.width / f)), Math.max(1, Math.round(img.height / f)));
}

/** Copy of the given size as RGB; each new pixel is the average of the old ones it covers. */
export function resize(img: Image, width: number, height: number): Image {
  const data = new Uint8Array(width * height * 3);
  const g = img.channels >= 3 ? 1 : 0, b = img.channels >= 3 ? 2 : 0;
  for (let y = 0; y < height; y++) {
    const y0 = Math.floor((y * img.height) / height), y1 = Math.max(y0 + 1, Math.floor(((y + 1) * img.height) / height));
    for (let x = 0; x < width; x++) {
      const x0 = Math.floor((x * img.width) / width), x1 = Math.max(x0 + 1, Math.floor(((x + 1) * img.width) / width));
      let s0 = 0, s1 = 0, s2 = 0;
      for (let v = y0; v < y1; v++) {
        for (let u = x0; u < x1; u++) {
          const i = (v * img.width + u) * img.channels;
          s0 += img.data[i]; s1 += img.data[i + g]; s2 += img.data[i + b];
        }
      }
      const n = (y1 - y0) * (x1 - x0), o = (y * width + x) * 3;
      data[o] = Math.round(s0 / n); data[o + 1] = Math.round(s1 / n); data[o + 2] = Math.round(s2 / n);
    }
  }
  return { width, height, channels: 3, data };
}

/** RGB pictures side by side, left to right and top to bottom, on a dark ground. */
export function contactSheet(pics: Image[], columns: number, gap = 6): Image {
  const cw = Math.max(...pics.map((p) => p.width)), ch = Math.max(...pics.map((p) => p.height));
  const cols = Math.min(columns, pics.length), rows = Math.ceil(pics.length / cols);
  const width = cols * cw + (cols - 1) * gap, height = rows * ch + (rows - 1) * gap;
  const data = new Uint8Array(width * height * 3).fill(24);
  pics.forEach((p, k) => {
    const ox = (k % cols) * (cw + gap), oy = Math.floor(k / cols) * (ch + gap);
    for (let y = 0; y < p.height; y++) data.set(p.data.subarray(y * p.width * 3, (y + 1) * p.width * 3), ((oy + y) * width + ox) * 3);
  });
  return { width, height, channels: 3, data };
}
