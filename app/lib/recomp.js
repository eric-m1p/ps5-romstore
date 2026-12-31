// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Handing a downloaded ROM to a recompiled PS5 title that needs it (catalog/recomp.json).
import {Archives, FileSystem, Platform} from '@ps5-react/core';

const ROM_EXT = {
  nes: ['.nes'],
  snes: ['.sfc', '.smc'],
  genesis: ['.md', '.gen', '.bin'],
  gb: ['.gb', '.gbc'],
  gba: ['.gba'],
};

// On the console the recompiled title reads its own folder under /data (console filesystem access).
// The desktop preview has no /data, so it stages the same layout inside the app sandbox.
export function recompTargetDir(link) {
  return Platform.OS === 'desktop' ? FileSystem.dataDir + '/recomp' + link.dir : link.dir;
}

function findProvided(dir, link) {
  const exts = ROM_EXT[link.platform] || [link.ext || ''];
  let files = [];
  try {
    files = FileSystem.readDir(dir);
  } catch (error) {
    return '';
  }
  let found = '';
  for (const item of files) {
    if (!item.isFile) continue;
    const name = String(item.name);
    if (link.as && name === link.as) return dir + '/' + name;
    const lower = name.toLowerCase();
    if (exts.some(ext => ext && lower.endsWith(ext))) found = found || dir + '/' + name;
  }
  return found;
}

// Extracts the ROM from a downloaded archive into the title's folder, under the name it expects.
// Resolves with the ROM's path there. Throws with a readable reason on failure.
export async function provideRom(archivePath, link) {
  const dir = recompTargetDir(link);
  const already = findProvided(dir, link);
  if (already && (link.as ? already.endsWith('/' + link.as) : true)) return already;

  // extract() publishes the destination itself and refuses an existing folder without its receipt,
  // so only the parent is made; an empty leftover destination is removed first.
  const parent = dir.slice(0, dir.lastIndexOf('/'));
  try {
    if (parent && !FileSystem.exists(parent)) FileSystem.mkdir(parent, {recursive: true});
  } catch (error) {
    // extract() reports the real error.
  }
  try {
    if (FileSystem.exists(dir) && FileSystem.readDir(dir).length === 0) FileSystem.remove(dir);
  } catch (error) {
    // leave it; extract() reports it
  }

  const task = Archives.extract({sources: [archivePath], destination: dir});
  await task.done;

  const extracted = findProvided(dir, link);
  if (!extracted) throw new Error('no ROM file came out of ' + archivePath);
  const name = extracted.slice(extracted.lastIndexOf('/') + 1);
  if (!link.as || name === link.as) return extracted;

  const target = dir + '/' + link.as;
  try {
    if (FileSystem.exists(target)) FileSystem.remove(target);
  } catch (error) {
    // rename below reports it
  }
  FileSystem.rename(extracted, target);
  return target;
}
