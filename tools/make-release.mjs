#!/usr/bin/env node
// Assemble the RELEASE tree (what the orphan `release` branch holds) from a finished build.
//   node tools/make-release.mjs <build dir> <out dir> <source commit>
// The release branch holds built files only: engine.nes, engine.layout.json, release.json,
// plus release/README.md, LICENSE and licenses/llvm-mos-sdk-LICENSE. No timestamps, no paths, no run id:
// the same source commit + toolchain gives the same bytes.
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { execFileSync } from 'node:child_process';
const [buildDir, outDir, commit] = process.argv.slice(2);
if (!buildDir || !outDir || !/^[0-9a-f]{40}$/.test(commit || '')) {
    console.error('usage: make-release.mjs <build dir> <out dir> <40-hex source commit>');
    process.exit(2);
}
const here = path.dirname(path.dirname(new URL(import.meta.url).pathname));
const env = Object.fromEntries(fs.readFileSync(path.join(here, 'toolchain.env'), 'utf8').split('\n')
    .filter((l) => /^[A-Z0-9_]+=/.test(l)).map((l) => l.split('=')));
const layout = JSON.parse(fs.readFileSync(path.join(buildDir, 'engine.layout.json'), 'utf8'));
fs.mkdirSync(outDir, { recursive: true });
const files = {};
for (const f of ['engine.nes', 'engine.layout.json']) {
    const b = fs.readFileSync(path.join(buildDir, f));
    fs.writeFileSync(path.join(outDir, f), b);
    files[f] = { size: b.length, sha256: crypto.createHash('sha256').update(b).digest('hex') };
}
if (files['engine.nes'].sha256 !== layout.image.sha256) throw new Error('make-release: engine.layout.json image.sha256 != engine.nes');
for (const f of ['README.md']) fs.copyFileSync(path.join(here, 'release', f), path.join(outDir, f));
fs.copyFileSync(path.join(here, 'LICENSE'), path.join(outDir, 'LICENSE'));
fs.mkdirSync(path.join(outDir, 'licenses'), { recursive: true });
fs.copyFileSync(path.join(here, 'licenses', 'llvm-mos-sdk-LICENSE'), path.join(outDir, 'licenses', 'llvm-mos-sdk-LICENSE'));
const release = {
    $comment: 'The release manifest of PeerInfinity/ap-nes-maze-engine. Written by tools/make-release.mjs in CI after the differential passed; nothing here is hand-edited. `source.commit` is the engine commit every built file came from.',
    engine: layout.engine,
    engine_version: layout.engine_version,
    spec: layout.spec,
    data_format_version: layout.data_format_version,
    source: { repo: 'PeerInfinity/ap-nes-maze-engine', commit },
    toolchain: { llvm_mos_sdk: env.LLVM_MOS_VERSION, llvm_mos_sdk_tarball_sha256: env.LLVM_MOS_SHA256 },
    files,
};
fs.writeFileSync(path.join(outDir, 'release.json'), JSON.stringify(release, null, 2) + '\n');
console.log(`release: ${commit} engine.nes ${files['engine.nes'].sha256}`);
