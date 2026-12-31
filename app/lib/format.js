// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later

export function formatBytes(bytes) {
  const n = Number(bytes);
  if (!n || n < 0 || n !== n) return '0 B';
  if (n < 1024) return `${Math.round(n)} B`;
  const units = ['KB', 'MB', 'GB', 'TB'];
  let value = n / 1024;
  let unit = 0;
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024;
    unit += 1;
  }
  const rounded = value >= 100 ? Math.round(value) : Math.round(value * 10) / 10;
  return `${rounded} ${units[unit]}`;
}

export function formatCount(count) {
  const text = String(Math.round(Number(count) || 0));
  let out = '';
  for (let index = 0; index < text.length; index += 1) {
    if (index > 0 && (text.length - index) % 3 === 0) out += ',';
    out += text[index];
  }
  return out;
}

export function formatSpeed(bytesPerSecond) {
  const value = Number(bytesPerSecond) || 0;
  if (value < 1024) return '0 KB/s';
  return `${formatBytes(value)}/s`;
}

// Percent-encode one path segment (UTF-8, RFC 3986 unreserved kept).
export function encodeSegment(text) {
  const raw = String(text);
  let out = '';
  for (let index = 0; index < raw.length; index += 1) {
    const code = raw.charCodeAt(index);
    if (code < 128) {
      const ch = raw[index];
      if (/[A-Za-z0-9\-_.!~*'()]/.test(ch)) out += ch;
      else out += percent(code);
    } else if (code < 0x800) {
      out += percent(0xc0 | (code >> 6)) + percent(0x80 | (code & 0x3f));
    } else {
      out += percent(0xe0 | (code >> 12)) + percent(0x80 | ((code >> 6) & 0x3f)) + percent(0x80 | (code & 0x3f));
    }
  }
  return out;
}

function percent(byte) {
  const hex = '0123456789ABCDEF';
  return '%' + hex[(byte >> 4) & 15] + hex[byte & 15];
}

export function archivePath(name) {
  return String(name).split('/').map(encodeSegment).join('/');
}

// "Final Fantasy VII (USA) (Disc 1).chd" -> "Final Fantasy VII (USA).m3u" (also "Title - CD1.chd").
export function playlistName(file) {
  let stem = String(file).replace(/\.(chd|cue|bin|iso|zip|7z)$/i, '');
  stem = stem.replace(/\s*\(Disc \d+\).*$/i, '').replace(/\s+-\s+CD\d+$/i, '').trim();
  return (stem || 'playlist') + '.m3u';
}

export function fileStem(filename) {
  return String(filename).replace(/\.(zip|7z)$/i, '');
}

export function clamp01(value) {
  const n = Number(value) || 0;
  return n < 0 ? 0 : n > 1 ? 1 : n;
}
