// SPDX-License-Identifier: GPL-2.0-only
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';

const [address, originalPath, currentPath] = process.argv.slice(2);
const block = Number.parseInt(address, 16);
const page = 2048;
const pages = 64;
const start = 0x03f00000;
const end = 0x06e00000;

function refuse(reason) {
  console.error(reason);
  process.exit(2);
}

if (!/^0x[0-9a-f]{8}$/i.test(address ?? '') || block < start || block >= end ||
    block % 0x20000 || !originalPath || !currentPath || process.argv.length !== 5) {
  refuse('Usage: node e2631-nand-recovery-plan.mjs 0xADDRESS known-good-before.raw current.raw');
}

const original = readFileSync(originalPath);
const current = readFileSync(currentPath);
const stride = original.length / pages;
if (![page + 64, page + 128].includes(stride) || original.length !== current.length) {
  refuse('Expected two complete E2631 backups with matching raw NAND geometry.');
}

if (original[page] !== 0xff || original[page + 1] !== 0xff ||
    current[page] !== 0 || current[page + 1] !== 0 ||
    !current.subarray(0, page).equals(original.subarray(0, page)) ||
    !current.subarray(page + 2).equals(original.subarray(page + 2))) {
  refuse('The two backups must differ only by a newly written first-page 00 00 marker.');
}

// Any other programmed byte may be live data, ECC or another marker.
// This plan is only for a block that was completely erased in the baseline.
if (!original.every(byte => byte === 0xff)) {
  refuse('This block contains data or other OOB bytes. Preserve the backup and inspect it manually.');
}

const ofs = block.toString(16).padStart(8, '0');
const rawSize = current.length.toString(16);
const hash = data => createHash('sha256').update(data).digest('hex');
console.log(`Block 0x${ofs} in userdata. Use only after matching both backups to this device and offset.`);
console.log(`baseline SHA-256 ${hash(original)}`);
console.log(`current  SHA-256 ${hash(current)}`);
console.log(`Read-only U-Boot verification: nand bad, nand dump.oob ${ofs}, nand dump.oob ${(block + page).toString(16)}`);
console.log('Offline U-Boot recovery plan. Stop after any command fails or the full block does not match.');
console.log(`nand scrub -y ${ofs} 00020000`);
console.log('mw.b 42000000 a5 00010000');
console.log('mw.b 42010000 5a 00010000');
console.log(`nand write 42000000 ${ofs} 00020000`);
console.log(`nand read 42100000 ${ofs} 00020000`);
console.log('cmp.b 42000000 42100000 00020000');
console.log(`nand erase ${ofs} 00020000`);
console.log(`nand read.raw 42100000 ${ofs} 40`);
console.log(`mw.b 42000000 ff ${rawSize}`);
console.log(`cmp.b 42000000 42100000 ${rawSize}`);
console.log('nand bad');
