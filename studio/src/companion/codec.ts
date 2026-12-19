const IMA_INDEX = [-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8];
const IMA_STEP = [
  7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
  118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
  1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
  6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
  32767,
];

const clamp16 = (v: number) => (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
const clampIdx = (v: number) => (v < 0 ? 0 : v > 88 ? 88 : v);

function imaStep(code: number, pred: number, idx: number): [number, number] {
  const step = IMA_STEP[idx];
  let diff = step >> 3;
  if (code & 4) diff += step;
  if (code & 2) diff += step >> 1;
  if (code & 1) diff += step >> 2;
  pred = clamp16(code & 8 ? pred - diff : pred + diff);
  return [pred, clampIdx(idx + IMA_INDEX[code])];
}

/** Push-to-Talk BLE block (matos_mic_ptt.c): [pred i16][idx u8][odd_last u8] + nibbles, low nibble first. */
export function decodePttAdpcmBlock(block: Uint8Array): Int16Array {
  if (block.length < 4) return new Int16Array(0);
  const view = new DataView(block.buffer, block.byteOffset, block.byteLength);
  let pred = view.getInt16(0, true);
  let idx = clampIdx(block[2]);
  const oddLast = block[3];
  const payload = block.subarray(4);
  const nibbles = payload.length * 2 - (oddLast ? 1 : 0);
  const out = new Int16Array(nibbles + 1);
  out[0] = pred;
  for (let n = 0; n < nibbles; n++) {
    const b = payload[n >> 1];
    const code = n & 1 ? (b >> 4) & 0x0f : b & 0x0f;
    [pred, idx] = imaStep(code, pred, idx);
    out[n + 1] = pred;
  }
  return out;
}

/** Walkie-Talkie payload (matos_walkie.c): starts from the header's pred/idx, low nibble first. */
export function decodeWalkieAdpcm(payload: Uint8Array, pred: number, idx: number): Int16Array {
  idx = clampIdx(idx);
  const out = new Int16Array(payload.length * 2);
  let o = 0;
  for (const b of payload) {
    for (const code of [b & 0x0f, (b >> 4) & 0x0f]) {
      [pred, idx] = imaStep(code, pred, idx);
      out[o++] = pred;
    }
  }
  return out;
}

export function encodeWalkieAdpcm(samples: Int16Array, pred: number, idx: number): [Uint8Array<ArrayBuffer>, number, number] {
  const out = new Uint8Array(samples.length >> 1);
  for (let i = 0; i + 1 < samples.length; i += 2) {
    let byte = 0;
    for (const [shift, s] of [
      [0, samples[i]],
      [4, samples[i + 1]],
    ]) {
      let step = IMA_STEP[idx];
      let diff = s - pred;
      let code = 0;
      if (diff < 0) {
        code = 8;
        diff = -diff;
      }
      let vpdiff = step >> 3;
      if (diff >= step) {
        code |= 4;
        diff -= step;
        vpdiff += step;
      }
      step >>= 1;
      if (diff >= step) {
        code |= 2;
        diff -= step;
        vpdiff += step;
      }
      step >>= 1;
      if (diff >= step) {
        code |= 1;
        vpdiff += step;
      }
      pred = clamp16(code & 8 ? pred - vpdiff : pred + vpdiff);
      idx = clampIdx(idx + IMA_INDEX[code]);
      byte |= (code & 0x0f) << shift;
    }
    out[i >> 1] = byte;
  }
  return [out, pred, idx];
}

/** DC-removed level on a log scale: 0 at -52 dBFS, 1 at -6 dBFS. */
export function audioLevel(pcm: Int16Array): number {
  const n = pcm.length;
  if (!n) return 0;
  let mean = 0;
  for (let i = 0; i < n; i++) mean += pcm[i];
  mean /= n;
  let acc = 0;
  for (let i = 0; i < n; i++) acc += (pcm[i] - mean) ** 2;
  const rms = Math.sqrt(acc / n) / 32768;
  if (rms <= 1e-5) return 0;
  const db = 20 * Math.log10(rms);
  return Math.max(0, Math.min(1, (db + 52) / 46));
}

export function pcmToWav(pcm: Int16Array, sampleRate: number): Blob {
  const header = new DataView(new ArrayBuffer(44));
  const dataBytes = pcm.length * 2;
  const writeStr = (off: number, s: string) => {
    for (let i = 0; i < s.length; i++) header.setUint8(off + i, s.charCodeAt(i));
  };
  writeStr(0, "RIFF");
  header.setUint32(4, 36 + dataBytes, true);
  writeStr(8, "WAVE");
  writeStr(12, "fmt ");
  header.setUint32(16, 16, true);
  header.setUint16(20, 1, true);
  header.setUint16(22, 1, true);
  header.setUint32(24, sampleRate, true);
  header.setUint32(28, sampleRate * 2, true);
  header.setUint16(32, 2, true);
  header.setUint16(34, 16, true);
  writeStr(36, "data");
  header.setUint32(40, dataBytes, true);
  return new Blob([header.buffer, pcm.slice().buffer], { type: "audio/wav" });
}

let crcTable: Uint32Array | null = null;

export function crc32(data: Uint8Array): number {
  if (!crcTable) {
    crcTable = new Uint32Array(256);
    for (let n = 0; n < 256; n++) {
      let c = n;
      for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
      crcTable[n] = c >>> 0;
    }
  }
  let crc = 0xffffffff;
  for (let i = 0; i < data.length; i++) crc = crcTable[(crc ^ data[i]) & 0xff] ^ (crc >>> 8);
  return (crc ^ 0xffffffff) >>> 0;
}
