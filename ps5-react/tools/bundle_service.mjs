// Copyright (C) 2026 Overdrive contributors
// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
// Bundles an app's service.js into one classic script for the headless host (native/service). Adapted from
// Overdrive's bundle-service.mjs.
//   node tools/bundle_service.mjs <embedded-react> <service.js> <out.js>
import {createRequire} from 'node:module';
import {dirname, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';

const [embeddedReact, entry, outfile] = process.argv.slice(2);
const bridge = resolve(embeddedReact, 'bridges/quickjs/js');
const {build} = createRequire(resolve(bridge, 'package.json'))('esbuild');

await build({
  entryPoints: [resolve(entry)],
  outfile: resolve(outfile),
  bundle: true,
  format: 'iife',
  platform: 'neutral',
  target: 'es2020',
  jsx: 'automatic',
  // native.js holds a hook, so React comes along: the app bundle's copy, as in tools/bundle.mjs.
  alias: {
    '@ps5-react/core': resolve(dirname(fileURLToPath(import.meta.url)), '../runtime/js/service.js'),
    react: resolve(bridge, 'node_modules/react'),
  },
  nodePaths: [resolve(bridge, 'node_modules')],
  define: {'process.env.NODE_ENV': '"production"'},
  legalComments: 'none',
  logLevel: 'info',
}).catch(() => process.exit(1));
