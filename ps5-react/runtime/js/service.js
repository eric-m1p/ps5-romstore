// Copyright (C) 2026 Overdrive contributors
// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
// `@ps5-react/core` inside the companion service (tools/bundle_service.mjs), adapted from Overdrive's
// headless entry: the native modules, without a renderer, sound or controller. Importing a component
// here fails the build, which is meant: it would never draw. Fonts and Image are inert, for state modules
// that touch them beside their real work.
export {Archives, BackHandler, BrowserCapture, DeviceInfo, Downloads, FileSystem, Fonts, Http, Linking, Notifications,
  Packages, Platform, Power} from './native.js';
export {DownloadFormats} from './download-formats.js';
export const Image = Object.freeze({prefetch() {}, warm() {}});
