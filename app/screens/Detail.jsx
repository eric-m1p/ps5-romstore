// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {useEffect, useState} from 'react';
import {View, Text, Image, ScrollView, FocusScope} from '@ps5-react/core';
import {coverUrl} from '../lib/catalog.js';
import {formatBytes, formatSpeed, clamp01} from '../lib/format.js';
import {ARCHIVE_DETAILS} from '../config.js';
import {Cover, Btn, Tag, ProgressBar, Hint, shapeOf} from '../ui.jsx';

function Meta({name, value}) {
  return (
    <View className="flex-row gap-4">
      <Text className="font-inter text-sm text-slate-400 w-[92px]">{name}</Text>
      <Text className="font-inter text-sm text-slate-200 flex-1" numberOfLines={2}>{value}</Text>
    </View>
  );
}

const STATE_LABEL = {
  queued: 'Queued',
  probing: 'Connecting…',
  downloading: 'Downloading',
  verifying: 'Verifying checksum…',
  merging: 'Finishing…',
  extracting: 'Unpacking…',
};

function fileKind(file) {
  const lower = String(file).toLowerCase();
  if (lower.endsWith('.7z')) return '7z archive';
  if (lower.endsWith('.zip')) return 'ZIP archive';
  if (lower.endsWith('.chd')) return 'CHD disc image';
  return 'ROM file';
}

function RelatedCard({game, onOpen, installed}) {
  const shape = shapeOf(game.platform);
  const box = shape === 'landscape' ? 'w-[120px] h-[85px]'
    : shape === 'square' ? 'w-[120px] h-[120px]' : 'w-[120px] h-[156px]';
  return (
    <View onPress={() => onOpen(game)}
      className="w-[124px] gap-1 rounded-lg border-2 border-transparent focused:border-accent">
      <View className={box}>
        <Cover game={game} size="fillRounded" hideLabel />
        {installed ? (
          <View className="absolute top-1 right-1 px-2 rounded-full bg-emerald-700">
            <Text className="font-inter text-xs text-white">Installed</Text>
          </View>
        ) : null}
      </View>
      <Text className="font-inter text-xs text-slate-300 line-clamp-1">{game.title}</Text>
    </View>
  );
}

// The region dropdown: every release of this title, best first; the current one is marked.
function RegionMenu({variants, current, installedMap, onPick, onClose}) {
  return (
    <FocusScope trap autoFocus onBack={() => { onClose(); return true; }}>
      <View className="absolute inset-0 bg-black/70 items-center justify-center">
        <View className="w-[760px] max-h-[760px] p-8 gap-4 rounded-2xl border-2 border-edge bg-panel">
          <Text className="font-inter text-xs text-accent tracking-widest">CHOOSE A RELEASE</Text>
          <ScrollView className="max-h-[620px]">
            <View className="gap-2">
              {variants.map(variant => (
                <View key={variant.md5} onPress={() => onPick(variant)} selected={variant.md5 === current.md5}
                  autoFocus={variant.md5 === current.md5}
                  className="flex-row items-center gap-4 px-5 py-3 rounded-xl border-2 border-transparent
                    selected:bg-slate-700 focused:border-accent focused:bg-panel-focus">
                  <Text className="font-inter text-base text-white flex-1" numberOfLines={1}>{variant.variant}</Text>
                  {installedMap && installedMap[variant.md5]
                    ? <Text className="font-inter text-sm text-good">Installed</Text> : null}
                  <Text className="font-inter text-sm text-slate-400">{formatBytes(variant.size)}</Text>
                </View>
              ))}
            </View>
          </ScrollView>
        </View>
      </View>
    </FocusScope>
  );
}

export function DetailScreen({platform, game, job, installed, installedMap, favorite, related, variants, onSelectVariant,
  recompLink, recompApp, provide, onProvide,
  onDownload, onCancel, onRetry, onRemove, onToggleFavorite, onOpenRelated, onBack}) {
  const active = job && (job.state === 'queued' || job.state === 'probing' || job.state === 'downloading'
    || job.state === 'verifying' || job.state === 'merging' || job.state === 'active' || job.state === 'extracting');
  const progressed = job && job.total ? clamp01(job.written / job.total) : 0;
  const [tint, setTint] = useState('');
  const [picking, setPicking] = useState(false);
  const releases = variants && variants.length ? variants : [game];
  let provideText = '';
  if (provide) {
    if (provide.state === 'queued') provideText = `Waiting for the download, then starting ${provide.app}…`;
    else if (provide.state === 'providing') provideText = `Copying the ROM to ${provide.app}…`;
    else if (provide.state === 'starting') provideText = `Starting ${provide.app}…`;
    else if (provide.state === 'started') provideText = `${provide.app} should start now — this app closes.`;
    else if (provide.state === 'error') provideText = `Failed: ${provide.error || 'unknown error'}`;
  }
  const provideBusy = provide && (provide.state === 'providing' || provide.state === 'starting'
    || provide.state === 'started' || provide.state === 'queued');

  useEffect(() => {
    let alive = true;
    setTint('');
    const uri = coverUrl(game);
    if (!uri || typeof Image.getColor !== 'function') return () => { alive = false; };
    Image.getColor(uri).then(color => {
      if (alive && color) setTint(color);
    }).catch(() => {});
    return () => { alive = false; };
  }, [game.md5]);

  return (
    <FocusScope autoFocus wrap onBack={onBack}>
      <View className="flex-1 px-12 py-8 overflow-hidden">
        <View style={{
          position: 'absolute', top: -200, right: -180, width: 860, height: 860, borderRadius: 430,
          backgroundColor: tint || '#1d4a72', opacity: tint ? 0.22 : 0.4,
        }} />
        <View className="flex-1 gap-5">
          <View className="flex-row gap-8">
            <Cover game={game} size="detail" />

            <View className="flex-1 gap-4">
              <View className="gap-1">
                <Text className="font-inter text-xs text-accent tracking-widest">
                  {platform.name.toUpperCase()} · {(game.region || 'REGION FREE').toUpperCase()}
                </Text>
                <Text className="font-inter text-3xl text-white" numberOfLines={2}>{game.title}</Text>
              </View>

              {releases.length > 1 ? (
                <View className="flex-row items-center gap-3">
                  <Btn label={`Region: ${game.variant || game.region || 'Other'}`} onPress={() => setPicking(true)} />
                  <Text className="font-inter text-sm text-slate-400">
                    {`${releases.length - 1} other ${releases.length === 2 ? 'release' : 'releases'}`}
                  </Text>
                </View>
              ) : null}

              <View className="flex-row gap-2">
                {game.region ? <Tag label={game.region} /> : null}
                <Tag label={formatBytes(game.size)} />
                <Tag label={fileKind(game.file)} />
                {game.discs ? <Tag label={`${game.discs.length} discs`} /> : null}
                {installed ? <Tag label="Installed" tone="good" /> : null}
                {installed && installed.verified ? <Tag label="Checksum OK" tone="good" /> : null}
              </View>

              {installed ? (
                <View className="gap-3">
                  <Text className="font-inter text-sm text-slate-400" numberOfLines={1}>{installed.path}</Text>
                  <View className="flex-row gap-3">
                    <Btn label="Remove from storage" tone="danger" onPress={onRemove} />
                    <Btn label={favorite ? 'Remove favorite' : 'Add to favorites'} onPress={onToggleFavorite} />
                  </View>
                </View>
              ) : null}

              {!installed && active ? (
                <View className="gap-3">
                  <Text className="font-inter text-lg text-white">
                    {STATE_LABEL[job.state] || 'Downloading'}
                    {job.step ? ` · ${job.step}` : ''}
                    {job.total ? ` · ${Math.round(progressed * 100)}%` : ''}
                  </Text>
                  <ProgressBar value={progressed} />
                  <Text className="font-inter text-sm text-slate-400">
                    {formatBytes(job.written)}{job.total ? ` of ${formatBytes(job.total)}` : ''}
                    {job.speed ? ` · ${formatSpeed(job.speed)}` : ''}
                  </Text>
                  <View className="flex-row gap-3">
                    {job.state !== 'extracting' ? <Btn label="Cancel download" tone="danger" onPress={onCancel} /> : null}
                    <Btn label={favorite ? 'Remove favorite' : 'Add to favorites'} onPress={onToggleFavorite} />
                  </View>
                </View>
              ) : null}

              {!installed && job && !active ? (
                <View className="gap-3">
                  <Text className="font-inter text-lg text-warn">
                    {job.state === 'failed' ? `Failed: ${job.error || 'unknown error'}` : 'Download stopped'}
                  </Text>
                  <View className="flex-row gap-3">
                    <Btn label="Retry download" tone="primary" large onPress={onRetry} />
                    <Btn label={favorite ? 'Remove favorite' : 'Add to favorites'} onPress={onToggleFavorite} />
                  </View>
                </View>
              ) : null}

              {!installed && !job ? (
                <View className="flex-row gap-3">
                  <Btn label="Download" tone="primary" large onPress={onDownload} />
                  <Btn label={favorite ? 'Remove favorite' : 'Add to favorites'} onPress={onToggleFavorite} />
                </View>
              ) : null}

              {recompLink && recompApp ? (
                <View className="gap-3 rounded-2xl border-2 border-edge bg-panel/80 px-6 py-4">
                  <Text className="font-inter text-xs text-accent tracking-widest">
                    RECOMPILED FOR PS5 · {String(recompApp.name).toUpperCase()}
                  </Text>
                  <Text className="font-inter text-sm text-slate-300" numberOfLines={3}>
                    {recompApp.name} runs this game natively and needs its ROM. Your ROM is unpacked into
                    its folder and it starts.
                  </Text>
                  <View className="flex-row items-center gap-3">
                    <Btn label={installed ? `Play in ${recompApp.name}` : `Download & play in ${recompApp.name}`}
                      tone="primary" disabled={!!provideBusy} onPress={onProvide} />
                    {provideText ? (
                      <Text className={provide && provide.state === 'error'
                        ? 'font-inter text-sm text-warn flex-1' : 'font-inter text-sm text-slate-400 flex-1'}>
                        {provideText}
                      </Text>
                    ) : null}
                  </View>
                </View>
              ) : null}

              <View className="gap-2 rounded-2xl border-2 border-edge bg-panel/80 px-6 py-4">
                <Meta name="File" value={game.discs ? `${game.discs.length} discs + .m3u playlist` : game.file} />
                <Meta name="Checksum" value={game.discs ? 'SHA-1 per disc · checked on download'
                  : game.sha1 ? `SHA-1 ${game.sha1} · checked on download` : `MD5 ${game.md5}`} />
                <Meta name="Source" value={`${ARCHIVE_DETAILS}${game.item}`} />
              </View>
            </View>
          </View>

          {related && related.length ? (
            <View className="gap-2">
              <Text className="font-inter text-lg text-white">More from {platform.short}</Text>
              <View className="flex-row gap-3">
                {related.map(item => (
                  <RelatedCard key={item.id} game={item} onOpen={onOpenRelated}
                    installed={!!(installedMap && installedMap[item.md5])} />
                ))}
              </View>
            </View>
          ) : null}
        </View>

        <View className="pt-2 mt-2 border-t border-edge">
          <Hint>X: select    Circle: back</Hint>
        </View>
        {picking ? (
          <RegionMenu variants={releases} current={game} installedMap={installedMap}
            onClose={() => setPicking(false)}
            onPick={variant => {
              setPicking(false);
              if (variant.md5 !== game.md5 && onSelectVariant) onSelectVariant(variant);
            }} />
        ) : null}
      </View>
    </FocusScope>
  );
}
