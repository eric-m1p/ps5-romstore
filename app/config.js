// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {Platform} from '@ps5-react/core';

// The catalog is static JSON published from this repository's catalog/ folder.
// On the console it is read from GitHub's raw host; the desktop preview reads
// the same files from `npm run catalog:serve` on localhost.
export const CATALOG_OWNER = 'eric-m1p';
export const CATALOG_REPO = 'ps5-romstore';
export const CATALOG_BRANCH = 'main';

const GITHUB_RAW = `https://raw.githubusercontent.com/${CATALOG_OWNER}/${CATALOG_REPO}/${CATALOG_BRANCH}/catalog/`;
export const CATALOG_LOCAL = 'http://127.0.0.1:8765/';
export const CATALOG_BASE = Platform.OS === 'desktop' ? CATALOG_LOCAL : GITHUB_RAW;

// Box art: primary CDN with a mirror fallback.
export const COVER_PRIMARY = 'https://raw.githubusercontent.com/libretro-thumbnails/';
export const COVER_FALLBACK = 'https://cdn.jsdelivr.net/gh/libretro-thumbnails/';
export const COVER_SUBDIR = '/master/Named_Boxarts/';

// Archive downloads.
export const ARCHIVE_DOWNLOAD = 'https://archive.org/download/';
export const ARCHIVE_DETAILS = 'https://archive.org/details/';

export const APP_VERSION = '1.0.0'; // keep in step with app.json "version" (01.000.000)
