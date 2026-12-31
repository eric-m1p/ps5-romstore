// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
import assert from 'node:assert/strict';
import test from 'node:test';
import {Packages} from './native.js';

test('installLink exists only in the service, takes a new link and says how it ended', async () => {
  let tick, snapshots = [];
  const calls = [];
  const originalInterval = globalThis.setInterval, originalClear = globalThis.clearInterval;
  globalThis.setInterval = callback => { tick = callback; return 1; };
  globalThis.clearInterval = () => {};
  globalThis.__ps5ReactNative = {};
  try {
    assert.equal(Packages.installsLinks, false);
    globalThis.__ps5ReactNative = {links: {probe: (...args) => { calls.push(['probe', ...args]); return 1; }, install: options => { calls.push(['install', options]); return 2; },
      setSource: (...args) => calls.push(['source', ...args]), cancel: id => calls.push(['cancel', id]), token: () => 'ab', poll: () => snapshots}};
    assert.equal(Packages.installsLinks, true);
    const looking = Packages.probeLink({url: 'https://a.example/x', headers: {Cookie: 'a=b'}});
    const probe = {size: 10, etag: 'e', lastModified: '', headDigest: 'd', contentId: 'c', platform: 'ps4', update: false};
    snapshots = [{id: 1, state: 'completed', probe}]; tick();
    assert.deepEqual(await looking, probe);
    const refused = Packages.probeLink({url: 'https://a.example/x'});
    snapshots = [{id: 1, state: 'failed', code: 'http', httpStatus: 403, error: 'HTTP 403'}]; tick();
    await assert.rejects(refused, {code: 'http', httpStatus: 403});
    const task = Packages.installLink({url: 'https://a.example/x', name: 'Game', token: 'ab', probe, windowBytes: 5});
    assert.deepEqual(calls.at(-1)[1], {windowBytes: 5, url: 'https://a.example/x', name: 'Game', token: 'ab', size: 10, etag: 'e', lastModified: '',
      headDigest: 'd', contentId: 'c', update: false, resume: false});
    task.setSource({url: 'https://b.example/x', headers: {A: 'b'}});
    assert.deepEqual(calls.at(-1), ['source', 2, 'https://b.example/x', {headers: {A: 'b'}}]);
    snapshots = [{id: 2, state: 'installing', submitted: true, written: 3}]; tick();
    assert.equal(task.snapshot.written, 3);
    task.cancel();
    assert.deepEqual(calls.at(-1), ['cancel', 2]);
    snapshots = [{id: 2, state: 'cancelled', submitted: true, consoleCancelled: false}]; tick();
    await assert.rejects(task.done, {name: 'AbortError', submitted: true, consoleCancelled: false});
  } finally {
    globalThis.setInterval = originalInterval; globalThis.clearInterval = originalClear;
    delete globalThis.__ps5ReactNative;
  }
});
