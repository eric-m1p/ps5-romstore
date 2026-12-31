// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
// Driven by tools/test_service.py through files, as an app drives its own service.
import {Archives, BackHandler, DeviceInfo, Downloads, FileSystem, Fonts, Http, Packages, Platform, Power} from '@ps5-react/core';

const folder = '/data/ps5-react/PPSA99999/service';
const save = (name, value) => {
  FileSystem.writeFile(`${folder}/${name}.tmp`, JSON.stringify(value));
  FileSystem.rename(`${folder}/${name}.tmp`, `${folder}/${name}.json`);
};
const attempt = action => { try { return action(); } catch (error) { return `error: ${error.message}`; } };

if (FileSystem.exists('/data/break')) throw new Error('told to break');
Fonts.setLanguage('pt-BR');
Power.keepAwake(true);
save('hello', {
  os: Platform.OS, headless: Platform.isHeadless, identity: globalThis.__ps5ReactServiceIdentity, device: DeviceInfo.get(),
  renderer: ['image', 'sound', 'shader'].filter(name => name in globalThis.__ps5ReactNative),
  locale: JSON.parse(FileSystem.readFile('/app0/i18n/locales/pt-BR.json')).hello,
  locales: FileSystem.readDir('/app0/i18n/locales').map(entry => entry.name).sort(),
  folder: FileSystem.stat('/app0/i18n')?.isDirectory, catalog: FileSystem.exists('/app0/catalog.json'),
  escape: attempt(() => FileSystem.readFile('/app0/../owner.lock')), mounts: FileSystem.mounts().map(mount => mount.path),
  free: FileSystem.diskUsage('/data').free > 0,
});

// Neither may end the service.
setTimeout(() => { throw new Error('timer boom https://example.com/file?sig=secret'); }, 1);
void Promise.reject(new Error('rejection boom token=abc123'));
let ticks = 0;
const once = setInterval(() => { ticks += 10; clearInterval(once); }, 1);
setInterval(step => { ticks += step; save('beat', {ticks}); }, 50, 1);

let link = null, ended = null;
const commands = {
  async download({url, destination}) { return (await Downloads.enqueue({url, destination, rangeBytes: 1024 * 1024, connections: 4}).done).written; },
  start({url, destination}) { Downloads.enqueue({url, destination, rangeBytes: 1024 * 1024, connections: 4}); return true; },
  async extract({sources, destination}) { return (await Archives.extract({sources, destination}).done).entries; },
  async request({url}) { return (await Http.request(url)).text(); },
  installsLinks() { return Packages.installsLinks; },
  async probe({url, headers}) {
    try { return await Packages.probeLink({url, headers}); } catch (error) { return {code: error.code, httpStatus: error.httpStatus, message: error.message}; }
  },
  install({url, headers, probe, token = Packages.linkToken(), resume, tuning}) {
    link = Packages.installLink({url, headers, name: 'Test game', token, probe, resume, ...tuning});
    ended = null;
    link.done.then(result => { ended = {state: result.state}; },
      error => { ended = {state: error.name === 'AbortError' ? 'cancelled' : 'failed', code: error.code, result: error.result, submitted: error.submitted,
        handed: error.handed, consoleCancelled: error.consoleCancelled, message: error.message}; });
    return token;
  },
  state() { return {...link.snapshot, ended}; },
  setSource(source) { link.setSource(source); return true; },
  cancelInstall() { link.cancel(); return true; },
  rate({bytes}) { Downloads.setRateLimit(bytes); return true; },
  async startService() { return Packages.startService(); },
  stop() { BackHandler.exitApp(); return true; },
};
setInterval(() => {
  if (!FileSystem.exists(`${folder}/command.json`)) return;
  const {id, name, args} = JSON.parse(FileSystem.readFile(`${folder}/command.json`));
  FileSystem.remove(`${folder}/command.json`);
  void (async () => commands[name](args))().then(value => save(id, {value}), error => save(id, {error: error.message}));
}, 20);
