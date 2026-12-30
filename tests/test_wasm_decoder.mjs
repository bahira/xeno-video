#!/usr/bin/env node
// Verifies the pure freestanding zero-import wasm32 decoder + XVL1 GF(2) healer
// against real .xv2 streams encoded by xeno_video_cli (I-LZT, P-LZT, P-SCRL, skip).
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

const wasmPath = process.argv[2];
const cliPath = process.argv[3];
assert.ok(wasmPath && cliPath, "usage: test_wasm_decoder.mjs <decoder.wasm> <xeno_video_cli>");

const wasmBytes = fs.readFileSync(wasmPath);
const mod = await WebAssembly.compile(wasmBytes);
const imports = WebAssembly.Module.imports(mod);
assert.equal(imports.length, 0, `expected zero WASM imports, got ${JSON.stringify(imports)}`);
const inst = await WebAssembly.instantiate(mod, {});
const ex = inst.exports;
assert.equal(ex.xv_wasm_abi_version(), 210);

const W = 128, H = 96, N = 5;
const rawSize = W * H * 3;
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "xv-wasm-"));
try {
  const frames = [];
  const f0 = Buffer.alloc(rawSize);
  for (let y = 0; y < H; y++) {
    for (let x = 0; x < W; x++) {
      const o = (y * W + x) * 3;
      const band = (y >> 3) * 31;
      f0[o] = (band ^ (x * 7)) & 0xFF;
      f0[o + 1] = ((band + x * 5) ^ ((y & 3) * 19)) & 0xFF;
      f0[o + 2] = (band * 3 + x) & 0xFF;
    }
  }
  frames.push(f0);
  // Frame 1: exact skip
  frames.push(Buffer.from(f0));
  // Frame 2: small UI rect (triggers P-LZT)
  const f2 = Buffer.from(f0);
  for (let y = 10; y < 22; y++) for (let x = 10; x < 30; x++) {
    const o = (y * W + x) * 3; f2[o] = 20; f2[o + 1] = 220; f2[o + 2] = 180;
  }
  frames.push(f2);
  // Frame 3: vertical scroll up dy=12 (triggers P-SCRL)
  const dy = 12, stride = W * 3;
  const f3 = Buffer.alloc(rawSize);
  f2.copy(f3, 0, dy * stride, H * stride);
  for (let y = H - dy; y < H; y++) for (let x = 0; x < W; x++) {
    const o = (y * W + x) * 3; f3[o] = 12; f3[o + 1] = 24; f3[o + 2] = 48;
  }
  frames.push(f3);
  // Frame 4: vertical scroll down dy=-8 (triggers P-SCRL)
  const f4 = Buffer.alloc(rawSize);
  f3.copy(f4, 8 * stride, 0, (H - 8) * stride);
  for (let y = 0; y < 8; y++) for (let x = 0; x < W; x++) {
    const o = (y * W + x) * 3; f4[o] = 32; f4[o + 1] = 16; f4[o + 2] = 64;
  }
  frames.push(f4);

  const rawPath = path.join(tmp, "in.rgb");
  const xv2Path = path.join(tmp, "out.xv2");
  fs.writeFileSync(rawPath, Buffer.concat(frames));
  const encOut = execFileSync(cliPath, ["encode", xv2Path, String(W), String(H), "15", "30", rawPath], { encoding: "utf8" });

  const xv2 = fs.readFileSync(xv2Path);
  assert.equal(xv2.subarray(0, 4).toString("latin1"), "XV2\x01");
  const needMem = 16 * 1024 * 1024;
  if (ex.memory.buffer.byteLength < needMem) {
    ex.memory.grow(Math.ceil((needMem - ex.memory.buffer.byteLength) / 65536));
  }
  const heapBase = Math.max(ex.__heap_base?.value ?? 131072, 131072);
  let ptr = heapBase;
  const alloc = (n) => { const p = ptr; ptr = (ptr + n + 15) & ~15; return p; };

  const inPtr = alloc(rawSize * 2 + 4096);
  const prevPtr = alloc(rawSize);
  const outPtr = alloc(rawSize);
  const scratchCap = rawSize * 2 + 256;
  const scratchPtr = alloc(scratchCap);
  const offsPtr = alloc(16);

  let pos = 28;
  const seen = {};
  let healed4 = false;
  for (let i = 0; i < N; i++) {
    const magic = xv2.readUInt32LE(pos);
    const tileLen = xv2.readUInt32LE(pos + 4);
    const storedCrc = xv2.readUInt32LE(pos + 8);
    assert.equal(magic, 0x314C5658); // 'XVL1'
    pos += 12;
    const pkt = Buffer.from(xv2.subarray(pos, pos + tileLen));
    pos += tileLen;
    seen[pkt[0]] = (seen[pkt[0]] || 0) + 1;

    let mem = new Uint8Array(ex.memory.buffer);
    mem.set(pkt, inPtr);
    const crc = ex.xv_wasm_crc32c(inPtr, tileLen) >>> 0;
    assert.equal(crc, storedCrc >>> 0, `CRC32C mismatch on frame ${i}`);

    // Inject 4-byte scattered corruption on frame 0 and heal it in pure WASM!
    if (i === 0 && tileLen > 40) {
      const badOffs = [3, 9, 17, 29];
      for (const o of badOffs) mem[inPtr + o] ^= 0x5A;
      assert.notEqual(ex.xv_wasm_crc32c(inPtr, tileLen) >>> 0, storedCrc >>> 0);
      new Uint32Array(ex.memory.buffer, offsPtr, 4).set(badOffs);
      const hrc = ex.xv_wasm_heal_at(inPtr, tileLen, storedCrc, offsPtr, 4);
      assert.equal(hrc, 0, "xv_wasm_heal_at failed");
      assert.equal(ex.xv_wasm_crc32c(inPtr, tileLen) >>> 0, storedCrc >>> 0);
      healed4 = true;
    }

    const rc = ex.xv_wasm_decode_frame(
      inPtr, tileLen, W, H,
      i === 0 ? 0 : prevPtr,
      outPtr, scratchPtr, scratchCap
    );
    assert.equal(rc, 0, `xv_wasm_decode_frame failed (${rc}) on frame ${i} type=${pkt[0]}`);
    mem = new Uint8Array(ex.memory.buffer);
    const got = Buffer.from(mem.subarray(outPtr, outPtr + rawSize));
    assert.equal(Buffer.compare(got, frames[i]), 0, `pixel mismatch on frame ${i} type=${pkt[0]}`);
    mem.copyWithin(prevPtr, outPtr, outPtr + rawSize);
  }
  assert.ok(healed4, "4-byte WASM GF(2) heal did not run");
  assert.ok((seen[9] || 0) >= 1 && (seen[7] || 0) >= 1 && (seen[3] || 0) >= 1, `missing expected v2 types: ${JSON.stringify(seen)}`);
  console.log(
    `[PASS] wasm32 zero-import (${wasmBytes.length} B): ${N}/${N} frames bit-exact + 4B GF(2) heal, types=${JSON.stringify(seen)} | ${encOut.trim()}`
  );
} finally {
  fs.rmSync(tmp, { recursive: true, force: true });
}
