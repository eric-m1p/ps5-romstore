// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {useCallback, useEffect, useRef, useState} from 'react';
import {AppRegistry, View, FileSystem, Downloads, Launch} from '@ps5-react/core';
import {useInterfaceSounds} from './sounds.js';
import {ARCHIVE_DOWNLOAD} from './config.js';
import {archivePath} from './lib/format.js';
import {fetchIndex, fetchPlatform, fetchRecomp} from './lib/catalog.js';
import {provideRom} from './lib/recomp.js';
import {
  APP_DIR, diskUsage, ensureDir, pathFor, readJson, removeFile, resolveRoot, storagePath, writeJson,
} from './lib/storage.js';
import {HomeScreen} from './screens/Home.jsx';
import {BrowseScreen} from './screens/Browse.jsx';
import {SearchScreen} from './screens/Search.jsx';
import {DetailScreen} from './screens/Detail.jsx';
import {DownloadsScreen} from './screens/Downloads.jsx';
import {LibraryScreen} from './screens/Library.jsx';
import {SettingsScreen} from './screens/Settings.jsx';

const ACTIVE_STATES = {queued: true, probing: true, downloading: true, verifying: true, merging: true, active: true};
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

// Same-platform neighbours with cover art, around the current title.
function relatedFor(catalog, game) {
  if (!catalog || catalog.status !== 'ready') return [];
  const games = catalog.games;
  const out = [];
  const seen = {};
  seen[game.md5] = true;
  seen[game.title.toLowerCase()] = true;
  const consider = entry => {
    if (!entry || out.length >= 6 || seen[entry.md5] || !entry.cover) return;
    const titleKey = entry.title.toLowerCase();
    if (seen[titleKey]) return;
    seen[entry.md5] = true;
    seen[titleKey] = true;
    out.push(entry);
  };
  let start = -1;
  for (let index = 0; index < games.length; index += 1) {
    if (games[index].md5 === game.md5) { start = index; break; }
  }
  if (start >= 0) {
    for (let offset = 1; offset < 80 && out.length < 6; offset += 1) {
      consider(games[start + offset]);
      consider(games[start - offset]);
    }
  } else {
    for (const entry of games) consider(entry);
  }
  return out;
}

// One native download task per game, kept outside React state.
const tasks = {};

function App() {
  useInterfaceSounds();
  const [index, setIndex] = useState({status: 'loading', data: null, error: ''});
  const [catalogs, setCatalogs] = useState({});
  const [route, setRoute] = useState({name: 'home'});
  const [jobs, setJobs] = useState([]);
  const [installed, setInstalled] = useState({});
  const [favorites, setFavorites] = useState({});
  const [root] = useState(() => resolveRoot());
  const [storage, setStorage] = useState({free: 0, total: 0, error: ''});
  const [autoSpecs, setAutoSpecs] = useState([]);
  const autoChecked = useRef(false);
  const [recomp, setRecomp] = useState({apps: {}, byMd5: {}});
  const [provides, setProvides] = useState({});

  const jobsRef = useRef([]);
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
      recompRef.current = data;
      setRecomp(data);
    });
  }, [loadIndex, refreshStorage, root]);

  const loadPlatformCatalog = useCallback(async platform => {
    setCatalogs(previous => ({...previous, [platform.id]: {status: 'loading', games: null, error: ''}}));
    try {
      const games = await fetchPlatform(platform);
      setCatalogs(previous => ({...previous, [platform.id]: {status: 'ready', games, error: ''}}));
    } catch (error) {
      setCatalogs(previous => ({
        ...previous, [platform.id]: {status: 'error', games: null, error: errorText(error)},
      }));
    }
  }, []);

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

  const finishJob = useCallback((job, state, error) => {
    delete tasks[job.md5];
    activeRef.current = null;
    setJob(job.md5, {state, error: error || '', speed: 0});
    refreshStorage();
  }, [refreshStorage, setJob]);

  const recordInstalled = useCallback((job, destination) => {
    const entry = {
      md5: job.md5, title: job.title, platform: job.platform, file: job.file,
      size: job.size, path: destination, at: Date.now(),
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

  const runJob = useCallback(async job => {
    const destination = pathFor(root, job.platform, job.file);
    ensureDir(root + '/' + job.platform);
    try {
      if (FileSystem.exists(destination)) {
        recordInstalled(job, destination);
        delete tasks[job.md5];
        activeRef.current = null;
        setJob(job.md5, {state: 'completed', written: job.size, total: job.size, speed: 0});
        refreshStorage();
        pumpRef.current();
        return;
      }
    } catch (error) {
      // A stat failure leaves the download to report the real error.
    }
    const url = ARCHIVE_DOWNLOAD + archivePath(job.item) + '/' + archivePath(job.file);
    setJob(job.md5, {state: 'probing', error: '', speed: 0});
    let task;
    try {
      task = Downloads.enqueue({
        url, destination, expectedBytes: job.size, rejectHtml: true,
      });
    } catch (error) {
      finishJob(job, 'failed', errorText(error));
      pumpRef.current();
      return;
    }
    tasks[job.md5] = task;
    let lastFlush = 0;
    let lastState = job.state;
    task.subscribe(snapshot => {
      const now = Date.now();
      const state = snapshot.state;
      const changed = state !== lastState || isTerminal(state);
      if (!changed && now - lastFlush < 400) return;
      lastFlush = now;
      lastState = state;
      if (isTerminal(state)) return; // handled by task.done
      setJob(job.md5, {
        state,
        written: snapshot.written || 0,
        total: snapshot.total || job.size,
        speed: snapshot.bytesPerSecond || 0,
      });
    });
    try {
      await task.done;
      recordInstalled(job, destination);
      setJob(job.md5, {state: 'completed', written: job.size, total: job.size, speed: 0, error: ''});
      delete tasks[job.md5];
      activeRef.current = null;
      refreshStorage();
      pumpRef.current();
    } catch (error) {
      const cancelled = String(error && error.name) === 'AbortError';
      if (!cancelled) console.warn('ROM Store download failed:', errorText(error));
      finishJob(job, cancelled ? 'cancelled' : 'failed', cancelled ? '' : errorText(error));
      pumpRef.current();
    }
  }, [finishJob, recordInstalled, refreshStorage, root, setJob]);

  const pump = useCallback(() => {
    if (activeRef.current) return;
    const next = jobsRef.current.find(job => job.state === 'queued');
    if (!next) return;
    activeRef.current = next.md5;
    runJob(next);
  }, [runJob]);

  useEffect(() => { pumpRef.current = pump; }, [pump]);

  const startDownload = useCallback((platform, game) => {
    if (installedRef.current[game.md5]) return;
    const existing = jobsRef.current.find(job => job.md5 === game.md5);
    if (existing && isActive(existing.state)) return;
    const job = {
      md5: game.md5, title: game.title, platform: platform.id, platformShort: platform.short,
      file: game.file, size: game.size, item: game.item || (platform.source ? platform.source.id : ''),
      state: 'queued', written: 0, total: game.size, speed: 0, error: '',
    };
    const next = jobsRef.current.filter(entry => entry.md5 !== game.md5).concat([job]);
    jobsRef.current = next;
    setJobs(next);
    pumpRef.current();
  }, []);

  // Unattended queue test: autotest.json in the app data directory may hold one
  // spec ({"platform":"nes","md5":"..."}) or a list / {"games":[...]}. Every
  // matching title is queued once on boot; the queue downloads in the background.
  useEffect(() => {
    if (index.status !== 'ready' || autoChecked.current) return;
    autoChecked.current = true;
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
      const game = ready.games.find(entry => entry.md5 === spec.md5);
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
    removeFile(entry.path);
    const next = {...installedRef.current};
    delete next[md5];
    installedRef.current = next;
    writeJson(storagePath('installed'), next);
    setInstalled(next);
    dismissJob(md5);
    refreshStorage();
  }, [dismissJob, refreshStorage]);

  const setProvide = useCallback((md5, patch) => {
    setProvides(previous => ({...previous, [md5]: {...(previous[md5] || {}), ...patch}}));
  }, []);

  // Copy the ROM into a recompiled title's folder and start that title (Launch.title).
  const runProvide = useCallback(async (entry, link) => {
    const app = recompRef.current.apps[link.app] || {};
    const appName = app.name || link.app;
    setProvide(entry.md5, {state: 'providing', error: '', app: appName});
    try {
      const target = await provideRom(entry.path, link);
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
    if (!link) return;
    const app = recompRef.current.apps[link.app] || {};
    const entry = installedRef.current[game.md5];
    if (entry) {
      runProvide(entry, link);
      return;
    }
    pendingProvideRef.current[game.md5] = link;
    setProvide(game.md5, {state: 'queued', error: '', app: app.name || link.app});
    startDownload(platform, game);
  }, [runProvide, setProvide, startDownload]);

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
    const game = route.game;
    const job = jobs.find(entry => entry.md5 === game.md5) || null;
    const entry = installed[game.md5] || null;
    screen = (
      <DetailScreen key={game.id} platform={platform} game={game} job={job} installed={entry}
        installedMap={installed} favorite={!!favorites[game.md5]}
        related={relatedFor(catalogs[platform.id], game)}
        recompLink={recomp.byMd5[game.md5] || null}
        recompApp={recomp.byMd5[game.md5] ? (recomp.apps[recomp.byMd5[game.md5].app] || {}) : null}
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
      <SettingsScreen root={root} storage={storage} index={index}
        onReload={loadIndex} onBack={goHome} />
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
