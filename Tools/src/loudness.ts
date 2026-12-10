// Loudness of a WAV file: integrated LUFS (ITU-R BS.1770-4 / EBU R128), sample peak, clipping and silence.
// No Unreal and no ffmpeg needed. Checked against ffmpeg's ebur128 in Tools/test/unit/loudness.test.ts.

export interface Wav { rate: number; channels: Float32Array[] }

export function parseWav(b: Buffer): Wav {
  if (b.length < 12 || b.toString("latin1", 0, 4) !== "RIFF" || b.toString("latin1", 8, 12) !== "WAVE") throw new Error("not a WAV file");
  let format = 0, count = 0, rate = 0, bits = 0;
  for (let i = 12; i + 8 <= b.length; ) {
    const id = b.toString("latin1", i, i + 4), size = b.readUInt32LE(i + 4), at = i + 8;
    if (id === "fmt ") {
      format = b.readUInt16LE(at);
      count = b.readUInt16LE(at + 2);
      rate = b.readUInt32LE(at + 4);
      bits = b.readUInt16LE(at + 14);
      if (format === 0xfffe && size >= 26) format = b.readUInt16LE(at + 24);
    } else if (id === "data") {
      const bytes = bits / 8;
      const read: ((o: number) => number) | undefined =
        format === 3 && bits === 32 ? (o) => b.readFloatLE(o)
        : format !== 1 ? undefined
        : bits === 16 ? (o) => b.readInt16LE(o) / 32768
        : bits === 24 ? (o) => b.readIntLE(o, 3) / 8388608
        : bits === 32 ? (o) => b.readInt32LE(o) / 2147483648
        : bits === 8 ? (o) => (b[o] - 128) / 128 : undefined;
      if (!read || !count || !rate) throw new Error(`unsupported WAV (format ${format}, ${bits} bit)`);
      const frames = Math.floor(Math.min(size, b.length - at) / (bytes * count));
      const channels = Array.from({ length: count }, () => new Float32Array(frames));
      for (let f = 0, o = at; f < frames; f++) for (let c = 0; c < count; c++, o += bytes) channels[c][f] = read(o);
      return { rate, channels };
    }
    i = at + size + (size & 1);
  }
  throw new Error("the WAV file has no audio data");
}

/** The two K-weighting filters for any sample rate: a high shelf, then a high pass. */
function kWeighting(rate: number): { b: number[]; a: number[] }[] {
  const shelfK = Math.tan((Math.PI * 1681.974450955533) / rate), q = 0.7071752369554196;
  const vh = 10 ** (3.999843853973347 / 20), vb = vh ** 0.4996667741545416;
  const a0 = 1 + shelfK / q + shelfK * shelfK;
  const passK = Math.tan((Math.PI * 38.13547087602444) / rate), pq = 0.5003270373238773;
  const p0 = 1 + passK / pq + passK * passK;
  return [
    { b: [(vh + (vb * shelfK) / q + shelfK * shelfK) / a0, (2 * (shelfK * shelfK - vh)) / a0, (vh - (vb * shelfK) / q + shelfK * shelfK) / a0],
      a: [(2 * (shelfK * shelfK - 1)) / a0, (1 - shelfK / q + shelfK * shelfK) / a0] },
    { b: [1, -2, 1], a: [(2 * (passK * passK - 1)) / p0, (1 - passK / pq + passK * passK) / p0] },
  ];
}

export interface Loudness {
  seconds: number;
  /** null: silent, or shorter than one 0.4 s block. */
  lufs: number | null;
  /** Highest sample in dBFS; null when every sample is zero. */
  peakDb: number | null;
  /** Places where 3 or more samples in a row sit at full scale. */
  clips: number;
  /** Seconds below -60 dBFS at the start and end. */
  leadSilence: number;
  tailSilence: number;
}

const FULL = 0.9999, QUIET = 10 ** (-60 / 20);

export function measureLoudness({ rate, channels }: Wav): Loudness {
  const frames = channels[0].length;
  const hop = Math.round(rate * 0.1), hops = Math.floor(frames / hop);
  const energy = new Float64Array(hops);
  let peak = 0, clips = 0, first = frames, last = -1;
  channels.forEach((x, c) => {
    // Channel weights: surround channels +1.5 dB, the LFE of a 5.1 file not at all.
    const weight = channels.length === 6 ? [1, 1, 1, 0, 1.41, 1.41][c] : 1;
    const filters = kWeighting(rate).map((f) => ({ ...f, z1: 0, z2: 0 }));
    let run = 0;
    for (let i = 0; i < frames; i++) {
      const v = Math.abs(x[i]);
      if (v > peak) peak = v;
      run = v >= FULL ? run + 1 : 0;
      if (run === 3) clips++;
      if (v > QUIET) {
        if (i < first) first = i;
        if (i > last) last = i;
      }
      let s = x[i];
      for (const f of filters) {
        const out = f.b[0] * s + f.z1;
        f.z1 = f.b[1] * s - f.a[0] * out + f.z2;
        f.z2 = f.b[2] * s - f.a[1] * out;
        s = out;
      }
      const h = Math.floor(i / hop);
      if (h < hops) energy[h] += weight * s * s;
    }
  });
  // 0.4 s blocks every 0.1 s, then the absolute gate (-70) and the relative one (-10 LU).
  const blocks: number[] = [];
  for (let h = 0; h + 4 <= hops; h++) blocks.push((energy[h] + energy[h + 1] + energy[h + 2] + energy[h + 3]) / (4 * hop));
  const toLufs = (e: number) => -0.691 + 10 * Math.log10(e);
  const mean = (l: number[]) => l.reduce((a, v) => a + v, 0) / l.length;
  const loud = blocks.filter((e) => e > 0 && toLufs(e) > -70);
  let lufs: number | null = null;
  if (loud.length) {
    const gate = toLufs(mean(loud)) - 10;
    lufs = toLufs(mean(loud.filter((e) => toLufs(e) > gate)));
  }
  return {
    seconds: frames / rate, lufs, peakDb: peak > 0 ? 20 * Math.log10(peak) : null, clips,
    leadSilence: first / rate, tailSilence: last < 0 ? 0 : (frames - 1 - last) / rate,
  };
}
