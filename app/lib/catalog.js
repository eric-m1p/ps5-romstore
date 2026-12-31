// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {Http} from '@ps5-react/core';
import {CATALOG_BASE, COVER_FALLBACK, COVER_PRIMARY, COVER_SUBDIR} from '../config.js';
import {encodeSegment} from './format.js';

const INDEX_LIMIT = 1024 * 1024;
const PLATFORM_LIMIT = 4 * 1024 * 1024;

export async function fetchIndex() {
  const response = await Http.request(CATALOG_BASE + 'index.json', {maxBytes: INDEX_LIMIT});
  if (!response.ok) throw new Error(`catalog index: HTTP ${response.status}`);
  const data = await response.json();
  if (!data || !Array.isArray(data.platforms)) throw new Error('catalog index: unexpected format');
  return data;
}

// Recompiled PS5 titles that need one of our ROMs (catalog/recomp.json): {apps, byMd5}.
export async function fetchRecomp() {
  const empty = {apps: {}, byMd5: {}};
  try {
    const response = await Http.request(CATALOG_BASE + 'recomp.json', {maxBytes: 256 * 1024});
    if (!response.ok) return empty;
    const data = await response.json();
    const byMd5 = {};
    for (const row of (data && data.links) || []) {
      if (row && row.md5) byMd5[row.md5] = row;
    }
    return {apps: (data && data.apps) || {}, byMd5};
  } catch (error) {
    return empty;
  }
}

export async function fetchPlatform(platform) {
  const response = await Http.request(CATALOG_BASE + platform.file, {maxBytes: PLATFORM_LIMIT});
  if (!response.ok) throw new Error(`${platform.short} catalog: HTTP ${response.status}`);
  const data = await response.json();
  if (!data || !Array.isArray(data.games)) throw new Error(`${platform.short} catalog: unexpected format`);
  return data.games.map(row => ({
    id: platform.id + ':' + row[3],
    md5: row[3],
    title: row[0],
    file: row[1],
    size: row[2],
    region: row[4] || '',
    cover: row[5] || '',
    platform: platform.id,
    item: platform.source.id,
    system: platform.system,
  }));
}

// index.featured rows: [platform, title, file, size, md5, region, cover, system, item]
export function featuredGames(index) {
  const rows = (index && index.featured) || [];
  return rows.map(row => ({
    id: row[0] + ':' + row[4],
    md5: row[4],
    title: row[1],
    file: row[2],
    size: row[3],
    region: row[5] || '',
    cover: row[6] || '',
    platform: row[0],
    system: row[7],
    item: row[8],
  }));
}

// attempt 0: GitHub raw (Fastly CDN); attempt 1: jsDelivr (same repo tree).
export function coverUrl(game, attempt) {
  if (!game.cover) return '';
  const file = encodeSegment(game.cover) + '.png';
  if (attempt === 1) {
    return COVER_FALLBACK + game.system + '@master/Named_Boxarts/' + file;
  }
  return COVER_PRIMARY + game.system + COVER_SUBDIR + file;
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
