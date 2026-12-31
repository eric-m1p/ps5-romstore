// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {useCallback, useEffect, useRef, useState} from 'react';
import {AppRegistry, View, FileSystem, Downloads, Launch} from '@ps5-react/core';
import {useInterfaceSounds} from './sounds.js';
import {ARCHIVE_DOWNLOAD} from './config.js';
import {archivePath, playlistName} from './lib/format.js';
import {fetchIndex, fetchPlatform, fetchRecomp, groupGames, isDownloadable, releaseFor} from './lib/catalog.js';
import {provideRom, recompLinks} from './lib/recomp.js';
import {extractBeside, isArchive} from './lib/extract.js';
import {
  APP_DIR, diskUsage, ensureDir, loadSettings, pathFor, readJson, removeFile, resolveRoot, saveSettings,
  storagePath, writeJson,
} from './lib/storage.js';
import {HomeScreen} from './screens/Home.jsx';
import {BrowseScreen} from './screens/Browse.jsx';
import {SearchScreen} from './screens/Search.jsx';
import {DetailScreen} from './screens/Detail.jsx';
import {DownloadsScreen} from './screens/Downloads.jsx';
import {LibraryScreen} from './screens/Library.jsx';
import {SettingsScreen} from './screens/Settings.jsx';

const ACTIVE_STATES = {
  queued: true, probing: true, downloading: true, verifying: true, merging: true, active: true, extracting: true,
};
const TERMINAL_STATES = {completed: true, failed: true, cancelled: true};

function errorText(error) {
  return String(error && error.message ? error.message : error);
}

function isActive(state) {
  return ACTIVE_STATES[state] === true;
}

function isTerminal(state) {
  return TERMINAL_STATES[state] === true;
}

// Same-platform neighbouring titles with cover art, each shown by its default variant.
function relatedFor(catalog, game) {
  if (!catalog || catalog.status !== 'ready') return [];
  const groups = catalog.groups;
  const own = catalog.groupOf[game.md5];
  const start = own ? groups.indexOf(own) : -1;
  const out = [];
  const consider = group => {
    if (!group || group === own || out.length >= 6 || !group.primary.cover) return;
    out.push(group.primary);
  };
  if (start >= 0) {
    for (let offset = 1; offset < 80 && out.length < 6; offset += 1) {
      consider(groups[start + offset]);
      consider(groups[start - offset]);
    }
  } else {
    for (const group of groups) consider(group);
  }
  return out;
}

// The other releases of the same title (the region dropdown); [game] until the catalog is loaded.
function variantsFor(catalog, game) {
  const group = catalog && catalog.status === 'ready' ? catalog.groupOf[game.md5] : null;
  return group ? group.variants : [game];
}

function recompFor(recomp, platform, game) {
  const link = recomp.byMd5[game.md5];
  return link && link.platform === platform.id ? link : null;
}

// One native download task per game, kept outside React state.
const tasks = {};

// The download queue is saved so it survives an app restart or a power cut: unfinished jobs
// come back queued (their .part files resume) and finished rows stay visible until hidden.
function restoreJobs() {
  const saved = readJson(storagePath('downloads'), null);
  if (!Array.isArray(saved)) return [];
  const out = [];
  for (const entry of saved) {
    if (!entry || typeof entry.md5 !== 'string' || typeof entry.platform !== 'string'
      || typeof entry.file !== 'string' || !Number.isFinite(entry.size)) continue;
    const terminal = entry.state === 'completed' || entry.state === 'failed' || entry.state === 'cancelled';
    out.push({...entry, state: terminal ? entry.state : 'queued', speed: 0});
  }
  return out;
}

function App() {
  useInterfaceSounds();
  const [index, setIndex] = useState({status: 'loading', data: null, error: ''});
  const [catalogs, setCatalogs] = useState({});
  const [route, setRoute] = useState({name: 'home'});
  const [jobs, setJobs] = useState(restoreJobs);
  const [installed, setInstalled] = useState({});
  const [favorites, setFavorites] = useState({});
  const [root] = useState(() => resolveRoot());
  const [storage, setStorage] = useState({free: 0, total: 0, error: ''});
  const [autoSpecs, setAutoSpecs] = useState([]);
  const autoChecked = useRef(false);
  const [recomp, setRecomp] = useState({apps: {}, byMd5: {}});
  const [provides, setProvides] = useState({});
  const [settings, setSettings] = useState(() => loadSettings());
  const settingsRef = useRef(settings);
  const catalogsRef = useRef({});

  const jobsRef = useRef(jobs);
  const installedRef = useRef({});
  const favoritesRef = useRef({});
  const activeRef = useRef(null);
  const indexRef = useRef(null);
  const recompRef = useRef({apps: {}, byMd5: {}});
  const pendingProvideRef = useRef({});
  const provideRef = useRef(null);

  const refreshStorage = useCallback(() => {
    setStorage(diskUsage(root));
  }, [root]);

  const loadIndex = useCallback(async () => {
    setIndex({status: 'loading', data: null, error: ''});
    try {
      const data = await fetchIndex();
      indexRef.current = data;
      setIndex({status: 'ready', data, error: ''});
    } catch (error) {
      setIndex({status: 'error', data: null, error: errorText(error)});
    }
  }, []);

  // Boot: storage root, installed/favorites indexes, catalog and disk space.
  useEffect(() => {
    ensureDir(root);
    const savedInstalled = readJson(storagePath('installed'), {});
    installedRef.current = savedInstalled;
    setInstalled(savedInstalled);
    const savedFavorites = readJson(storagePath('favorites'), {});
    favoritesRef.current = savedFavorites;
    setFavorites(savedFavorites);
    refreshStorage();
    loadIndex();
    fetchRecomp().then(data => {
      const value = {apps: data.apps, byMd5: recompLinks(data)};
      recompRef.current = value;
      setRecomp(value);
    });
  }, [loadIndex, refreshStorage, root]);

  const loadPlatformCatalog = useCallback(async platform => {
    setCatalogs(previous => ({...previous, [platform.id]: {status: 'loading', games: null, error: ''}}));
    try {
      const games = await fetchPlatform(platform);
      const {groups, groupOf, releaseOf} = groupGames(games);
      setCatalogs(previous => ({...previous, [platform.id]: {status: 'ready', games, groups, groupOf, releaseOf, error: ''}}));
    } catch (error) {
      setCatalogs(previous => ({
        ...previous, [platform.id]: {status: 'error', games: null, error: errorText(error)},
      }));
    }
  }, []);

  useEffect(() => { catalogsRef.current = catalogs; }, [catalogs]);

  const routePlatform = route.platform || null;
  const routePlatformId = routePlatform ? routePlatform.id : '';

  // Load a platform catalog the first time it is opened.
  useEffect(() => {
    if (!routePlatform || (route.name !== 'browse' && route.name !== 'detail' && route.name !== 'search')) return;
    if (catalogs[routePlatformId]) return;
    loadPlatformCatalog(routePlatform);
  }, [route.name, routePlatformId, catalogs, routePlatform, loadPlatformCatalog]);

  const setJob = useCallback((md5, patch) => {
    const current = jobsRef.current;
    const next = current.map(job => (job.md5 === md5 ? {...job, ...patch} : job));
    jobsRef.current = next;
    setJobs(next);
  }, []);

  const setProvide = useCallback((md5, patch) => {
    setProvides(previous => ({...previous, [md5]: {...(previous[md5] || {}), ...patch}}));
  }, []);

  const finishJob = useCallback((job, state, error) => {
    delete tasks[job.md5];
    activeRef.current = null;
    setJob(job.md5, {state, error: error || '', speed: 0});
    // A "Download & play" waiting on this download would otherwise stay disabled forever.
    if (pendingProvideRef.current[job.md5]) {
      delete pendingProvideRef.current[job.md5];
      setProvide(job.md5, {state: 'error', error: state === 'cancelled' ? 'download stopped' : 'download failed'});
    }
    refreshStorage();
  }, [refreshStorage, setJob, setProvide]);

  // files: {path (what the Library shows: the ROM, or the archive when it was kept as is),
  // archive (the verified archive if it is still on disk, else ''), extracted (paths unpacked from it)}.
  const recordInstalled = useCallback((job, files) => {
    const entry = {
      md5: job.md5, sha1: job.sha1, item: job.item, title: job.title, platform: job.platform, file: job.file,
      size: job.size, path: files.path, archive: files.archive || '', extracted: files.extracted || [],
      discs: job.discs ? job.discs.length : 0, verified: true, at: Date.now(),
    };
    const next = {...installedRef.current};
    next[entry.md5] = entry;
    installedRef.current = next;
    writeJson(storagePath('installed'), next);
    setInstalled(next);
    // A "Download & play" press left a recompiled title waiting for this ROM.
    const waiting = pendingProvideRef.current[entry.md5];
    if (waiting) {
      delete pendingProvideRef.current[entry.md5];
      if (provideRef.current) provideRef.current(entry, waiting);
    }
  }, []);

  const pumpRef = useRef(null);

  // After a verified download: optionally unpack next to it. The archive is removed once unpacked,
  // except for titles a recompiled game needs: that archive moves to <root>/.archives/<platform>/,
  // out of emulators' sight, because handing the ROM over re-extracts it (no copy across drives).
  const settle = useCallback(async (job, destination, discPaths) => {
    if (discPaths.length > 1) {
      // Multi-disc: an .m3u beside the discs lets emulators swap discs; the Library shows it.
      const playlist = root + '/' + job.platform + '/' + playlistName(job.file);
      const text = discPaths.map(path => path.slice(path.lastIndexOf('/') + 1)).join('\n') + '\n';
      FileSystem.writeFile(playlist, text, {sync: true});
      return {path: playlist, archive: '', extracted: discPaths.concat([playlist])};
    }
    if (!settingsRef.current.autoExtract || !isArchive(job.file)) {
      return {path: destination, archive: destination, extracted: []};
    }
    setJob(job.md5, {state: 'extracting', speed: 0});
    const folder = root + '/' + job.platform;
    let extracted;
    try {
      extracted = await extractBeside(destination, folder, folder + '/.extract-' + job.md5);
    } catch (error) {
      console.warn('RomStore: extraction failed, keeping the archive:', errorText(error));
      return {path: destination, archive: destination, extracted: [], note: 'kept as archive: ' + errorText(error)};
    }
    let archive = '';
    if (recompRef.current.byMd5[job.md5]) {
      const kept = root + '/.archives/' + job.platform;
      try {
        ensureDir(kept);
        FileSystem.rename(destination, kept + '/' + job.file);
        archive = kept + '/' + job.file;
        removeFile(destination + '.complete');
      } catch (error) {
        archive = destination; // could not move it: leave it where it is
      }
    } else {
      removeFile(destination);
      removeFile(destination + '.complete');
    }
    return {path: extracted[0], archive, extracted};
  }, [root, setJob]);

  // Downloads one release: its single file, or every disc of a multi-disc release in turn, each
  // checked against its SHA-1 before it is published. recoverCompleted leaves a receipt beside each
  // finished file, so a retry re-verifies discs already on disk instead of downloading them again.
  const runJob = useCallback(async job => {
    const discs = job.discs && job.discs.length ? job.discs : [job];
    const paths = [];
    try {
      for (const disc of discs) paths.push(pathFor(root, job.platform, disc.file));
    } catch (error) {
      finishJob(job, 'failed', errorText(error));
      pumpRef.current();
      return;
    }
    ensureDir(root + '/' + job.platform);
    setJob(job.md5, {state: 'probing', error: '', speed: 0});
    let done = 0;
    for (let index = 0; index < discs.length; index += 1) {
      const disc = discs[index];
      const destination = paths[index];
      // A file without this app's completion receipt is not trusted by its name: it is replaced.
      let receipt = false;
      try {
        receipt = FileSystem.exists(destination + '.complete');
        if (!receipt && FileSystem.exists(destination)) FileSystem.remove(destination);
      } catch (error) {
        // the download reports a destination it cannot publish to
      }
      const url = ARCHIVE_DOWNLOAD + archivePath(disc.item) + '/' + archivePath(disc.file);
      let task;
      try {
        // storageRoot keeps every write inside the ROM folder; pieces carries the catalog SHA-1.
        task = Downloads.enqueue({
          url, destination, expectedBytes: disc.size, rejectHtml: true, storageRoot: root, recoverCompleted: true,
          pieces: [{url, offset: 0, size: disc.size, sha1: disc.sha1}],
        });
      } catch (error) {
        finishJob(job, 'failed', errorText(error));
        pumpRef.current();
        return;
      }
      tasks[job.md5] = task;
      const label = discs.length > 1 ? `Disc ${index + 1} of ${discs.length}` : '';
      let lastFlush = 0;
      let lastState = '';
      task.subscribe(snapshot => {
        const now = Date.now();
        const state = snapshot.state;
        const changed = state !== lastState || isTerminal(state);
        if (!changed && now - lastFlush < 400) return;
        lastFlush = now;
        lastState = state;
        if (isTerminal(state)) return; // handled by task.done
        setJob(job.md5, {
          state, step: label,
          written: done + (snapshot.written || 0),
          total: job.size,
          speed: snapshot.bytesPerSecond || 0,
        });
      });
      try {
        await task.done;
      } catch (error) {
        const cancelled = String(error && error.name) === 'AbortError';
        if (!cancelled) {
          console.warn('RomStore download failed:', errorText(error));
          // A receipt that no longer verifies: clear it so the next retry downloads afresh.
          if (receipt) {
            removeFile(destination);
            removeFile(destination + '.complete');
          }
        }
        finishJob(job, cancelled ? 'cancelled' : 'failed',
          cancelled ? '' : (label ? label + ': ' : '') + errorText(error));
        pumpRef.current();
        return;
      }
      done += disc.size;
    }
    delete tasks[job.md5];
    const files = await settle(job, paths[0], paths);
    recordInstalled(job, files);
    setJob(job.md5, {state: 'completed', step: '', written: job.size, total: job.size, speed: 0, error: files.note || ''});
    activeRef.current = null;
    refreshStorage();
    pumpRef.current();
  }, [finishJob, recordInstalled, refreshStorage, root, setJob, settle]);

  const pump = useCallback(() => {
    if (activeRef.current) return;
    const next = jobsRef.current.find(job => job.state === 'queued');
    if (!next) return;
    activeRef.current = next.md5;
    runJob(next);
  }, [runJob]);

  useEffect(() => { pumpRef.current = pump; }, [pump]);

  // Write the queue when a job is added, removed or changes state (not on progress ticks).
  const savedSignature = useRef('');
  useEffect(() => {
    const signature = jobs.map(job => job.md5 + ':' + job.state + ':' + (job.step || '')).join('|');
    if (signature === savedSignature.current) return;
    savedSignature.current = signature;
    writeJson(storagePath('downloads'), jobs.map(job => {
      const {speed, ...rest} = job;
      return rest;
    }));
  }, [jobs]);

  // A queue restored from disk starts on boot: queued jobs resume, partial files continue.
  const resumedRef = useRef(false);
  useEffect(() => {
    if (resumedRef.current) return;
    resumedRef.current = true;
    if (jobsRef.current.some(job => job.state === 'queued')) {
      refreshStorage();
      if (pumpRef.current) pumpRef.current();
    }
  }, [refreshStorage]);

  const startDownload = useCallback((platform, requested) => {
    // The whole release from the loaded catalog (all discs); a saved favorite or featured row may
    // be one disc or lack fields older versions did not store.
    let game = releaseFor(catalogsRef.current[platform.id], requested);
    if (!isDownloadable(game) || game.platform !== platform.id) game = null;
    const key = game ? game.md5 : requested.md5; // a release is keyed by its first disc
    if (installedRef.current[key]) return;
    const existing = jobsRef.current.find(job => job.md5 === key);
    if (existing && isActive(existing.state)) return;
    const discs = game && game.discs
      ? game.discs.map(disc => ({file: disc.file, size: disc.size, sha1: disc.sha1, item: disc.item, md5: disc.md5}))
      : null;
    const job = {
      md5: key, title: String(requested.title || ''), platform: platform.id, platformShort: platform.short,
      file: game ? game.file : '', size: game ? game.size : 0, item: game ? game.item : '', sha1: game ? game.sha1 : '',
      discs, step: '',
      state: game ? 'queued' : 'failed', written: 0, total: game ? game.size : 0, speed: 0,
      error: game ? '' : 'catalog entry is out of date: open the title from its platform and try again',
    };
    if (!game && pendingProvideRef.current[key]) {
      delete pendingProvideRef.current[key];
      setProvide(key, {state: 'error', error: job.error});
    }
    const next = jobsRef.current.filter(entry => entry.md5 !== key).concat([job]);
    jobsRef.current = next;
    setJobs(next);
    pumpRef.current();
  }, [setProvide]);

  // Unattended queue test: autotest.json in the app data directory may hold one
  // spec ({"platform":"nes","md5":"..."}) or a list / {"games":[...]}. Every
  // matching title is queued once on boot; the queue downloads in the background.
  useEffect(() => {
    if (index.status !== 'ready' || autoChecked.current) return;
    autoChecked.current = true;
    if (!settingsRef.current.devHooks) return; // Settings > Developer test hook, off by default
    const raw = readJson(APP_DIR + '/autotest.json', null);
    let specs = [];
    if (Array.isArray(raw)) specs = raw;
    else if (raw && Array.isArray(raw.games)) specs = raw.games;
    else if (raw && raw.md5 && raw.platform) specs = [raw];
    const valid = specs.filter(spec => spec && spec.md5 && spec.platform);
    if (valid.length) setAutoSpecs(valid);
  }, [index.status]);

  useEffect(() => {
    if (!autoSpecs.length) return;
    const data = index.data;
    const platforms = (data && data.platforms) || [];
    const remaining = [];
    let waiting = false;
    for (const spec of autoSpecs) {
      let platform = null;
      for (const entry of platforms) {
        if (entry.id === spec.platform) platform = entry;
      }
      if (!platform) continue;
      const ready = catalogs[platform.id];
      if (!ready) {
        if (!waiting) {
          loadPlatformCatalog(platform);
          waiting = true;
        }
        remaining.push(spec);
        continue;
      }
      if (ready.status !== 'ready') {
        waiting = true;
        remaining.push(spec);
        continue;
      }
      const game = ready.releaseOf[spec.md5] || null;
      if (game) {
        // With "provide": true the ROM is handed to its recompiled title as soon as it lands.
        const link = spec.provide ? recompRef.current.byMd5[spec.md5] : null;
        if (link) pendingProvideRef.current[spec.md5] = link;
        startDownload(platform, game);
      }
    }
    if (remaining.length !== autoSpecs.length) setAutoSpecs(remaining);
  }, [autoSpecs, catalogs, index, loadPlatformCatalog, startDownload]);

  const cancelJob = useCallback(md5 => {
    const task = tasks[md5];
    if (task) task.cancel();
  }, []);

  const retryJob = useCallback(md5 => {
    const job = jobsRef.current.find(entry => entry.md5 === md5);
    if (!job) return;
    setJob(md5, {state: 'queued', error: '', speed: 0});
    pumpRef.current();
  }, [setJob]);

  const dismissJob = useCallback(md5 => {
    const next = jobsRef.current.filter(job => job.md5 !== md5);
    jobsRef.current = next;
    setJobs(next);
  }, []);

  const removeInstalled = useCallback(md5 => {
    const entry = installedRef.current[md5];
    if (!entry) return;
    const paths = [entry.path, entry.archive].concat(entry.extracted || []);
    const done = {};
    for (const path of paths) {
      if (!path || done[path]) continue;
      done[path] = true;
      removeFile(path);
      removeFile(path + '.complete');
    }
    const next = {...installedRef.current};
    delete next[md5];
    installedRef.current = next;
    writeJson(storagePath('installed'), next);
    setInstalled(next);
    dismissJob(md5);
    refreshStorage();
  }, [dismissJob, refreshStorage]);

  // Copy the ROM into a recompiled title's folder and start that title (Launch.title).
  const runProvide = useCallback(async (entry, link) => {
    const app = recompRef.current.apps[link.app] || {};
    const appName = app.name || link.app;
    setProvide(entry.md5, {state: 'providing', error: '', app: appName});
    try {
      const target = await provideRom(entry.archive, link);
      setProvide(entry.md5, {state: 'starting', error: '', app: appName, target});
      const launchError = Launch.title(link.app);
      if (launchError) {
        setProvide(entry.md5, {state: 'error', error: launchError, app: appName, target});
        return;
      }
      setProvide(entry.md5, {state: 'started', error: '', app: appName, target});
    } catch (error) {
      setProvide(entry.md5, {state: 'error', error: errorText(error), app: appName});
    }
  }, [setProvide]);
  provideRef.current = runProvide;

  const provideToRecomp = useCallback((platform, game) => {
    const link = recompRef.current.byMd5[game.md5];
    if (!link || link.platform !== platform.id) return;
    const app = recompRef.current.apps[link.app] || {};
    const entry = installedRef.current[game.md5];
    if (entry && entry.verified && entry.archive && FileSystem.exists(entry.archive)) {
      runProvide(entry, link);
      return;
    }
    // Downloaded before downloads were verified, or the archive is gone: fetch a verified copy first.
    if (entry) removeInstalled(game.md5);
    pendingProvideRef.current[game.md5] = link;
    setProvide(game.md5, {state: 'queued', error: '', app: app.name || link.app});
    startDownload(platform, game);
  }, [removeInstalled, runProvide, setProvide, startDownload]);

  const changeSetting = useCallback((name, value) => {
    const next = {...settingsRef.current, [name]: value};
    settingsRef.current = next;
    saveSettings(next);
    setSettings(next);
  }, []);

  const toggleFavorite = useCallback(game => {
    const next = {...favoritesRef.current};
    if (next[game.md5]) delete next[game.md5];
    else next[game.md5] = {...game};
    favoritesRef.current = next;
    writeJson(storagePath('favorites'), next);
    setFavorites(next);
  }, []);

  const openPlatform = useCallback(platform => setRoute({name: 'browse', platform}), []);
  const openGame = useCallback((platform, game) => setRoute({name: 'detail', platform, game}), []);
  const openAnyGame = useCallback(game => {
    const data = indexRef.current;
    const platforms = (data && data.platforms) || [];
    let platform = null;
    for (const entry of platforms) {
      if (entry.id === game.platform) { platform = entry; break; }
    }
    if (!platform) return;
    setRoute({name: 'detail', platform, game});
  }, []);
  const openUtility = useCallback(name => setRoute({name}), []);
  const goHome = useCallback(() => setRoute({name: 'home'}), []);

  const installedList = [];
  for (const key in installed) {
    if (Object.prototype.hasOwnProperty.call(installed, key)) installedList.push(installed[key]);
  }
  const activeCount = jobs.filter(job => isActive(job.state)).length;

  let screen;
  if (route.name === 'browse') {
    const platform = route.platform;
    screen = (
      <BrowseScreen platform={platform} catalog={catalogs[platform.id] || {status: 'loading', games: null, error: ''}}
        installed={installed}
        onOpen={game => openGame(platform, game)}
        onSearch={() => setRoute({name: 'search', platform})}
        onRetry={() => {
          setCatalogs(previous => {
            const next = {...previous};
            delete next[platform.id];
            return next;
          });
          loadPlatformCatalog(platform);
        }}
        onBack={goHome} />
    );
  } else if (route.name === 'search') {
    const platform = route.platform;
    screen = (
      <SearchScreen platform={platform} catalog={catalogs[platform.id] || {status: 'loading', games: null, error: ''}}
        installed={installed}
        onOpen={game => openGame(platform, game)}
        onBack={() => setRoute({name: 'browse', platform})} />
    );
  } else if (route.name === 'detail') {
    const platform = route.platform;
    const game = releaseFor(catalogs[platform.id], route.game);
    const job = jobs.find(entry => entry.md5 === game.md5) || null;
    const entry = installed[game.md5] || null;
    screen = (
      <DetailScreen key={game.id} platform={platform} game={game} job={job} installed={entry}
        installedMap={installed} favorite={!!favorites[game.md5]}
        variants={variantsFor(catalogs[platform.id], game)}
        onSelectVariant={variant => setRoute({name: 'detail', platform, game: variant})}
        related={relatedFor(catalogs[platform.id], game)}
        recompLink={recompFor(recomp, platform, game)}
        recompApp={recompFor(recomp, platform, game) ? (recomp.apps[recomp.byMd5[game.md5].app] || {}) : null}
        provide={provides[game.md5] || null}
        onProvide={() => provideToRecomp(platform, game)}
        onDownload={() => startDownload(platform, game)}
        onCancel={() => cancelJob(game.md5)}
        onRetry={() => retryJob(game.md5)}
        onRemove={() => removeInstalled(game.md5)}
        onToggleFavorite={() => toggleFavorite(game)}
        onOpenRelated={item => openGame(platform, item)}
        onBack={() => setRoute({name: 'browse', platform})} />
    );
  } else if (route.name === 'downloads') {
    screen = (
      <DownloadsScreen jobs={jobs} onCancel={cancelJob} onRetry={retryJob} onDismiss={dismissJob} onBack={goHome} />
    );
  } else if (route.name === 'library') {
    screen = <LibraryScreen entries={installedList} onRemove={removeInstalled} onBack={goHome} />;
  } else if (route.name === 'settings') {
    screen = (
      <SettingsScreen root={root} storage={storage} index={index} settings={settings}
        onChangeSetting={changeSetting} onReload={loadIndex} onBack={goHome} />
    );
  } else {
    screen = (
      <HomeScreen index={index} installed={installed} favorites={favorites}
        downloadsDetail={activeCount ? `${activeCount} active` : 'Idle'}
        onOpenPlatform={openPlatform} onOpenGame={openAnyGame} onOpenUtility={openUtility} onRetry={loadIndex} />
    );
  }

  return (
    <View className="w-screen h-screen bg-ink">
      {screen}
    </View>
  );
}

AppRegistry.registerComponent('romstore', () => App);
