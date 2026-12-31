// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Handing a downloaded ROM to a recompiled PS5 title that needs it.
import {FileSystem, Platform} from '@ps5-react/core';
import {discard, place, unpack} from './extract.js';

// The titles this app may hand ROMs to and start, and where each reads its ROM. These live in
// the app, not in the remote catalog: catalog/recomp.json can only pair a catalog game (md5)
// with one of these title IDs and give it a display name. A new recompiled title needs an app
// update. Keep in step with the "links" in catalog/recomp.json.
export const RECOMP_TARGETS = {
  PPSA98511: {platform: 'gba', dir: '/data/ReKHCom', as: '', exts: ['.gba']},
  PPSA98512: {platform: 'gba', dir: '/data/FFTARecomp', as: 'ffta.gba', exts: ['.gba']},
  PPSA99451: {platform: 'snes', dir: '/data/homebrew/PPSA99451/rom', as: 'smw.sfc', exts: ['.sfc', '.smc']},
  PPSA99452: {platform: 'snes', dir: '/data/homebrew/PPSA99452/rom', as: 'tmnt4.sfc', exts: ['.sfc', '.smc']},
};

// {apps, links} from fetchRecomp -> md5 -> {md5, app, platform, dir, as, exts}.
export function recompLinks(data) {
  const byMd5 = {};
  for (const row of (data && data.links) || []) {
    const target = Object.prototype.hasOwnProperty.call(RECOMP_TARGETS, row.app) ? RECOMP_TARGETS[row.app] : null;
    if (target) byMd5[row.md5] = {...target, md5: row.md5, app: row.app};
  }
  return byMd5;
}

// On the console the recompiled title reads its own folder under /data (console filesystem access).
// The desktop preview has no /data, so it stages the same layout inside the app sandbox.
export function recompTargetDir(link) {
  return Platform.OS === 'desktop' ? FileSystem.dataDir + '/recomp' + link.dir : link.dir;
}

// Staging must share a filesystem with the target folder (rename only), so it lives under /data.
function stagingDir(link) {
  const base = Platform.OS === 'desktop' ? FileSystem.dataDir + '/recomp' : '/data/romstore';
  return base + '/.staging/' + link.md5;
}

function hasExt(path, exts) {
  const lower = path.toLowerCase();
  return exts.some(ext => lower.endsWith(ext));
}

// Extracts the ROM from a verified archive into the title's folder under the name it expects,
// replacing an older copy of that file and leaving everything else in the folder alone.
// Resolves with the ROM's path there. Throws with a readable reason on failure.
export async function provideRom(archivePath, link) {
  const staging = stagingDir(link);
  const files = await unpack(archivePath, staging);
  try {
    const rom = files.find(file => hasExt(file, link.exts));
    if (!rom) throw new Error('no ' + link.exts.join('/') + ' file came out of ' + archivePath);
    return place(rom, recompTargetDir(link), link.as || '');
  } finally {
    await discard(staging);
  }
}
