// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Unpacking a downloaded archive. The filesystem API has no copy and rename only works within
// one filesystem, so every archive is extracted into a staging folder on the same drive as the
// folder its files end up in, and the files are then renamed into place. The destination folder
// itself is never handed to Archives.extract, so files already there (saves, other ROMs) are kept.
import {Archives, FileSystem} from '@ps5-react/core';

// Uncompressed ceiling per archive; the largest cartridge in these sets is far below this.
const MAX_EXTRACT_BYTES = 512 * 1024 * 1024;

export function isArchive(file) {
  return /\.(zip|7z)$/i.test(String(file));
}

function baseName(path) {
  return path.slice(path.lastIndexOf('/') + 1);
}

// Archives.extract leaves bookkeeping files named ".ps5-react-*" (receipt in the destination,
// stage marker in its parent, see archives.cpp); none of them is archive content.
const ENGINE_PREFIX = '.ps5-react-';

function collectFiles(dir, out, depth) {
  let items = [];
  try {
    items = FileSystem.readDir(dir);
  } catch (error) {
    return;
  }
  for (const item of items) {
    const name = String(item.name);
    const path = dir + '/' + name;
    if (name.startsWith(ENGINE_PREFIX)) continue;
    if (item.isFile) out.push(path);
    else if (item.isDirectory && depth < 3) collectFiles(path, out, depth + 1);
  }
}

async function clear(path) {
  try {
    if (FileSystem.exists(path)) await FileSystem.removeAsync(path);
  } catch (error) {
    // the extraction below reports a real problem with the folder
  }
}

// Extracts archivePath into stagingDir and resolves with the regular files it produced
// (absolute paths inside stagingDir). The caller moves what it wants, then calls discard().
export async function unpack(archivePath, stagingDir) {
  await clear(stagingDir);
  const parent = stagingDir.slice(0, stagingDir.lastIndexOf('/'));
  if (parent && !FileSystem.exists(parent)) FileSystem.mkdir(parent, {recursive: true});
  const task = Archives.extract({sources: [archivePath], destination: stagingDir, maxBytes: MAX_EXTRACT_BYTES});
  await task.done;
  const files = [];
  collectFiles(stagingDir, files, 0);
  if (!files.length) {
    await clear(stagingDir);
    throw new Error('the archive held no files');
  }
  return files;
}

export async function discard(stagingDir) {
  await clear(stagingDir);
  // The engine's stage marker sits next to the staging folder; once the folder is gone it is stale.
  const parent = stagingDir.slice(0, stagingDir.lastIndexOf('/'));
  try {
    if (parent && FileSystem.exists(parent + '/' + ENGINE_PREFIX + 'stage')) {
      FileSystem.remove(parent + '/' + ENGINE_PREFIX + 'stage');
    }
  } catch (error) {
    // harmless leftover
  }
}

// Moves one staged file to targetDir/name, replacing a file of that name. Returns the new path.
export function place(file, targetDir, name) {
  if (!FileSystem.exists(targetDir)) FileSystem.mkdir(targetDir, {recursive: true});
  const target = targetDir + '/' + (name || baseName(file));
  const existing = FileSystem.stat(target);
  if (existing && existing.isDirectory) throw new Error(target + ' is a folder');
  if (existing) FileSystem.remove(target);
  FileSystem.rename(file, target);
  return target;
}

// Auto-extract: every file in the archive lands next to it, flat, in targetDir.
export async function extractBeside(archivePath, targetDir, stagingDir) {
  const files = await unpack(archivePath, stagingDir);
  const placed = [];
  const seen = {};
  try {
    for (const file of files) {
      const name = baseName(file);
      if (seen[name]) continue; // flattened duplicate inside the archive: keep the first
      seen[name] = true;
      placed.push(place(file, targetDir, name));
    }
  } catch (error) {
    for (const path of placed) {
      try { FileSystem.remove(path); } catch (ignored) { /* best effort */ }
    }
    await discard(stagingDir);
    throw error;
  }
  await discard(stagingDir);
  return placed;
}
