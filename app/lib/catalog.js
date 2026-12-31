// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {Http} from '@ps5-react/core';
import {CATALOG_BASE, COVER_FALLBACK, COVER_PRIMARY, COVER_SUBDIR} from '../config.js';
import {encodeSegment} from './format.js';

const INDEX_LIMIT = 1024 * 1024;
const PLATFORM_LIMIT = 4 * 1024 * 1024;

// The catalog is remote and the app has console-wide filesystem access, so every value that
// reaches a path, a URL or a hash check is validated here; rows that fail are dropped.
// SAFE_FILE must stay in step with SAFE_NAME in catalog/build_catalog.py.
const SAFE_ID = /^[a-z0-9][a-z0-9_-]{0,23}$/;
const SAFE_FILE = /^(?!\.)[^/\\\u0000-\u001f\u007f]{1,200}\.(zip|7z|chd)$/i;
const SAFE_ITEM = /^[A-Za-z0-9][A-Za-z0-9._-]{0,99}$/;
const SAFE_SYSTEM = /^[A-Za-z0-9][A-Za-z0-9_.-]{0,99}$/;
const MD5 = /^[0-9a-f]{32}$/;
const SHA1 = /^[0-9a-f]{40}$/;
const MAX_ARCHIVE_BYTES = 4 * 1024 * 1024 * 1024;

export function isSafeId(value) {
  return typeof value === 'string' && SAFE_ID.test(value);
}

// One path segment: no '/' or '\\', no control characters, not hidden. "..." inside a name
// (e.g. "Shin Megami Tensei if... (Japan).zip") is fine: it can never be a ".." segment.
export function isSafeFile(value) {
  return typeof value === 'string' && SAFE_FILE.test(value);
}

function validSize(value) {
  return Number.isSafeInteger(value) && value > 0 && value <= MAX_ARCHIVE_BYTES;
}

// One catalog file is usable only if all of these hold (also used on featured rows and favorites).
export function isValidGame(game) {
  return !!game && isSafeId(game.platform) && isSafeFile(game.file) && validSize(game.size)
    && typeof game.md5 === 'string' && MD5.test(game.md5)
    && typeof game.sha1 === 'string' && SHA1.test(game.sha1)
    && typeof game.item === 'string' && SAFE_ITEM.test(game.item)
    && typeof game.system === 'string' && SAFE_SYSTEM.test(game.system)
    && typeof game.title === 'string' && game.title.length > 0 && game.title.length <= 300;
}

// A release is one file, or (multi-disc) a list of discs that must each be valid.
const MAX_DISCS = 8;
export function isDownloadable(game) {
  if (!game) return false;
  if (!game.discs) return isValidGame(game);
  return Array.isArray(game.discs) && game.discs.length > 1 && game.discs.length <= MAX_DISCS
    && game.discs.every(isValidGame);
}

function validPlatform(platform) {
  return !!platform && isSafeId(platform.id) && platform.file === platform.id + '.json'
    && typeof platform.system === 'string' && SAFE_SYSTEM.test(platform.system)
    && !!platform.source && typeof platform.source.id === 'string' && SAFE_ITEM.test(platform.source.id);
}

function text(value) {
  return typeof value === 'string' ? value : '';
}

export async function fetchIndex() {
  const response = await Http.request(CATALOG_BASE + 'index.json', {maxBytes: INDEX_LIMIT});
  if (!response.ok) throw new Error(`catalog index: HTTP ${response.status}`);
  const data = await response.json();
  if (!data || !Array.isArray(data.platforms)) throw new Error('catalog index: unexpected format');
  const platforms = data.platforms.filter(validPlatform);
  if (platforms.length !== data.platforms.length) {
    console.warn(`RomStore: dropped ${data.platforms.length - platforms.length} invalid platform entries`);
  }
  if (!platforms.length) throw new Error('catalog index: no valid platforms');
  return {...data, platforms};
}

// Recompiled PS5 titles that need one of our ROMs (catalog/recomp.json): {apps, links}.
// Only the md5 -> title ID pairing and display names are read from it; folders, file names and
// accepted titles come from RECOMP_TARGETS in recomp.js.
export async function fetchRecomp() {
  const empty = {apps: {}, links: []};
  try {
    const response = await Http.request(CATALOG_BASE + 'recomp.json', {maxBytes: 256 * 1024});
    if (!response.ok) return empty;
    const data = await response.json();
    const links = [];
    for (const row of (data && data.links) || []) {
      if (row && typeof row.md5 === 'string' && MD5.test(row.md5) && typeof row.app === 'string') {
        links.push({md5: row.md5, app: row.app});
      }
    }
    return {apps: (data && data.apps) || {}, links};
  } catch (error) {
    return empty;
  }
}

export async function fetchPlatform(platform) {
  const response = await Http.request(CATALOG_BASE + platform.file, {maxBytes: PLATFORM_LIMIT});
  if (!response.ok) throw new Error(`${platform.short} catalog: HTTP ${response.status}`);
  const data = await response.json();
  if (!data || !Array.isArray(data.games)) throw new Error(`${platform.short} catalog: unexpected format`);
  const games = [];
  for (const row of data.games) {
    if (!Array.isArray(row)) continue;
    const game = {
      id: platform.id + ':' + row[3],
      md5: row[3],
      title: row[0],
      file: row[1],
      size: row[2],
      region: text(row[4]),
      cover: text(row[5]),
      sha1: row[6],
      // Title group and its dropdown label (catalog schema 3); older catalogs: one group per file.
      group: Number.isSafeInteger(row[7]) && row[7] >= 0 ? row[7] : 'md5:' + row[3],
      variant: typeof row[8] === 'string' && row[8].length <= 160 ? row[8] : text(row[4]) || 'Other',
      platform: platform.id,
      // Multi-item platforms (schema 3 row[9]) name the Internet Archive item per row.
      item: typeof row[9] === 'string' && SAFE_ITEM.test(row[9]) ? row[9] : platform.source.id,
      // Disc number of a multi-disc release (row[10]); 0 for single-file releases.
      disc: Number.isSafeInteger(row[10]) && row[10] > 0 && row[10] <= MAX_DISCS ? row[10] : 0,
      system: platform.system,
    };
    if (isValidGame(game)) games.push(game);
  }
  if (games.length !== data.games.length) {
    console.warn(`RomStore: ${platform.id}: dropped ${data.games.length - games.length} invalid rows`);
  }
  if (!games.length && data.games.length) {
    throw new Error(`${platform.short} catalog: no valid entries (catalog older than this app?)`);
  }
  return games;
}

// Dropdown order, best first: USA, World, Europe, Japan, then the rest; a plain release before
// one with extras (Virtual Console, Unl, …). The first variant is the one a title opens with.
function variantRank(game) {
  const label = String(game.variant || game.region || '');
  const cut = label.indexOf(' · ');
  const region = cut === -1 ? label : label.slice(0, cut);
  const first = region.split(', ')[0];
  const order = {USA: 0, World: 1, Europe: 2, Japan: 3};
  const regionRank = Object.prototype.hasOwnProperty.call(order, first) ? order[first]
    : region.indexOf('USA') !== -1 ? 0.5 : 4;
  return regionRank * 2 + (cut === -1 ? 0 : 1);
}

export function compareVariants(a, b) {
  const diff = variantRank(a) - variantRank(b);
  if (diff) return diff;
  const left = String(a.variant).toLowerCase();
  const right = String(b.variant).toLowerCase();
  return left < right ? -1 : left > right ? 1 : 0;
}

export function hasUSA(game) {
  return String(game.region || '').indexOf('USA') !== -1;
}

// Discs sharing a title and variant label are one release: the first disc's fields, every disc
// in `discs`, their total size. Single-file releases are the catalog row itself.
function makeRelease(rows) {
  const discs = rows.filter(row => row.disc > 0).sort((a, b) => a.disc - b.disc);
  if (discs.length < 2) return rows[0];
  let size = 0;
  for (const disc of discs) size += disc.size;
  return {...discs[0], discs, size, disc: 0};
}

// games -> {groups: [{id, title, variants, primary, usa}] in catalog order,
//           groupOf: md5 of any file -> group, releaseOf: md5 of any file -> release}.
export function groupGames(games) {
  const byId = {};
  const groups = [];
  for (const game of games) {
    let group = byId[game.group];
    if (!group) {
      group = {id: game.platform + ':g' + game.group, title: game.title, rows: {}, order: [], variants: [], primary: null};
      byId[game.group] = group;
      groups.push(group);
    }
    if (!group.rows[game.variant]) {
      group.rows[game.variant] = [];
      group.order.push(game.variant);
    }
    group.rows[game.variant].push(game);
  }
  const groupOf = {};
  const releaseOf = {};
  for (const group of groups) {
    for (const label of group.order) {
      const release = makeRelease(group.rows[label]);
      group.variants.push(release);
      for (const file of release.discs || [release]) {
        groupOf[file.md5] = group;
        releaseOf[file.md5] = release;
      }
    }
    delete group.rows;
    delete group.order;
    group.variants.sort(compareVariants);
    group.primary = group.variants[0];
    group.usa = group.variants.some(hasUSA);
  }
  return {groups, groupOf, releaseOf};
}

// The whole release a file or a saved game object belongs to, once its catalog is loaded.
export function releaseFor(catalog, game) {
  if (!catalog || catalog.status !== 'ready' || !game) return game;
  return catalog.releaseOf[game.md5] || game;
}

// index.featured rows: [platform, title, file, size, md5, region, cover, system, item, sha1]
export function featuredGames(index) {
  const rows = (index && index.featured) || [];
  const out = [];
  for (const row of rows) {
    if (!Array.isArray(row)) continue;
    const game = {
      id: row[0] + ':' + row[4],
      md5: row[4],
      title: row[1],
      file: row[2],
      size: row[3],
      region: text(row[5]),
      cover: text(row[6]),
      platform: row[0],
      system: row[7],
      item: row[8],
      sha1: row[9],
    };
    if (isValidGame(game)) out.push(game);
  }
  return out;
}

// attempt 0: GitHub raw (Fastly CDN); attempt 1: jsDelivr (same repo tree).
export function coverUrl(game, attempt) {
  if (!game.cover) return '';
  const file = encodeSegment(game.cover) + '.png';
  const system = encodeSegment(game.system);
  if (attempt === 1) {
    return COVER_FALLBACK + system + '@master/Named_Boxarts/' + file;
  }
  return COVER_PRIMARY + system + COVER_SUBDIR + file;
}

export function matchesFilter(game, filter) {
  if (!filter || filter === 'all') return true;
  return String(game.region || '').indexOf(filter) !== -1;
}

export function filtersFor(games) {
  const counts = {};
  for (const game of games) {
    const region = game.region || '';
    if (!region) continue;
    for (const part of region.split(', ')) counts[part] = (counts[part] || 0) + 1;
  }
  const list = ['USA', 'Europe', 'Japan', 'World'].filter(name => (counts[name] || 0) > 0);
  return ['all'].concat(list);
}
