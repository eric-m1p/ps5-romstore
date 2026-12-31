// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {useEffect, useState} from 'react';
import {View, Text, Image} from '@ps5-react/core';
import {coverUrl} from './lib/catalog.js';

const PLACEHOLDER_FULL = 'bg-gradient-to-br from-slate-800 to-slate-950';

function toneFor(platform) {
  if (platform === 'nes') return 'bg-gradient-to-br from-red-900 to-slate-950';
  if (platform === 'snes') return 'bg-gradient-to-br from-violet-900 to-slate-950';
  if (platform === 'genesis') return 'bg-gradient-to-br from-blue-900 to-slate-950';
  if (platform === 'gb') return 'bg-gradient-to-br from-emerald-900 to-slate-950';
  if (platform === 'gba') return 'bg-gradient-to-br from-indigo-900 to-slate-950';
  if (platform === 'n64') return 'bg-gradient-to-br from-green-900 to-slate-950';
  if (platform === 'ps1') return 'bg-gradient-to-br from-cyan-900 to-slate-950';
  return PLACEHOLDER_FULL;
}

const SHORT = {nes: 'NES', snes: 'SNES', genesis: 'GEN', gb: 'GB', gba: 'GBA', n64: 'N64', ps1: 'PS1'};

// libretro-thumbnails has no fixed per-system size — it only caps width at 512px —
// so the frame follows each console's modal scan shape, measured over ~150 covers:
//   nes 512x731, genesis 483x680  -> portrait 3:4
//   snes 512x364                  -> landscape 1.41
//   gb 256/512 square, gba 256/500 square (+ a 500x315 minority) -> 1:1
//   n64 512x374 (US boxes; some 512x720 PAL ones) -> landscape 1.37
//   ps1 512x512 (US jewel cases) -> 1:1
const SHAPE = {nes: 'portrait', genesis: 'portrait', snes: 'landscape', gb: 'square', gba: 'square',
  n64: 'landscape', ps1: 'square'};

export function shapeOf(platform) {
  return SHAPE[platform] || 'portrait';
}

// Box art with a designed placeholder tile when the title has no thumbnail.
// `size` picks a fixed shape here so every class name stays a literal.
export function Cover({game, size, hideLabel}) {
  const [attempt, setAttempt] = useState(0);
  const [failed, setFailed] = useState(false);
  useEffect(() => { setAttempt(0); setFailed(false); }, [game.md5]);
  const uri = failed ? '' : coverUrl(game, attempt);
  const tone = game.platform === 'nes' ? 'bg-gradient-to-br from-red-900 to-slate-950'
    : game.platform === 'snes' ? 'bg-gradient-to-br from-violet-900 to-slate-950'
      : game.platform === 'genesis' ? 'bg-gradient-to-br from-blue-900 to-slate-950'
        : game.platform === 'gb' ? 'bg-gradient-to-br from-emerald-900 to-slate-950'
          : game.platform === 'gba' ? 'bg-gradient-to-br from-indigo-900 to-slate-950'
            : game.platform === 'n64' ? 'bg-gradient-to-br from-green-900 to-slate-950'
              : game.platform === 'ps1' ? 'bg-gradient-to-br from-cyan-900 to-slate-950'
                : 'bg-gradient-to-br from-slate-800 to-slate-950';
  const artShape = shapeOf(game.platform);
  const shape = size === 'bg' ? 'absolute inset-0 w-full h-full'
    : size === 'fillRounded' ? 'w-full h-full rounded-lg'
      : size === 'slot' ? 'w-[148px] h-[196px] rounded-lg'
      : size === 'card'
        ? (artShape === 'landscape' ? 'w-[148px] h-[105px] rounded-lg'
          : artShape === 'square' ? 'w-[148px] h-[148px] rounded-lg' : 'w-[148px] h-[196px] rounded-lg')
        : size === 'heroArt'
          ? (artShape === 'landscape' ? 'w-[180px] h-[128px] rounded-xl border border-edge'
            : artShape === 'square' ? 'w-[180px] h-[180px] rounded-xl border border-edge'
              : 'w-[180px] h-[240px] rounded-xl border border-edge')
          : size === 'heroCard'
            ? (artShape === 'landscape' ? 'w-[132px] h-[94px] rounded-xl border border-edge'
              : artShape === 'square' ? 'w-[132px] h-[132px] rounded-xl border border-edge'
                : 'w-[132px] h-[178px] rounded-xl border border-edge')
            : size === 'detail'
              ? (artShape === 'landscape' ? 'w-[280px] h-[199px] rounded-2xl border-2 border-edge'
                : artShape === 'square' ? 'w-[280px] h-[280px] rounded-2xl border-2 border-edge'
                  : 'w-[280px] h-[372px] rounded-2xl border-2 border-edge')
              : 'w-full h-full';
  // Named frames match the console's scan shape, so "contain" fills them and
  // only the outlier scans get thin bars instead of losing half the artwork.
  const fit = size === 'bg' ? 'cover' : 'contain';
  if (uri) {
    return (
      <Image source={{uri}} resizeMode={fit}
        onError={() => { if (attempt === 0) setAttempt(1); else setFailed(true); }}
        className={`${shape} bg-panel`} />
    );
  }
  return (
    <View className={`${shape} ${tone} items-center justify-center gap-2 px-3`}>
      <Text className="font-inter text-2xl text-white/80">{SHORT[game.platform] || ''}</Text>
      {hideLabel ? null : (
        <Text className="font-inter text-xs text-slate-300 text-center line-clamp-3">{game.title}</Text>
      )}
    </View>
  );
}

export function Btn({label, onPress, disabled, tone, large}) {
  const colors = disabled
    ? 'border-transparent bg-slate-800/50'
    : tone === 'danger'
      ? 'border-transparent bg-red-900/60 focused:bg-red-800 focused:border-red-400'
      : tone === 'primary'
        ? 'border-transparent bg-accent/90 focused:bg-accent focused:border-white'
        : 'border-transparent bg-slate-800 focused:bg-panel-focus focused:border-accent';
  const size = large ? 'px-8 py-4' : 'px-6 py-3';
  const textColor = disabled ? 'text-slate-500' : tone === 'primary' ? 'text-slate-950' : 'text-white';
  return (
    <View focusable={!disabled} onPress={disabled ? undefined : onPress}
      className={`${size} rounded-xl border-2 items-center justify-center ${colors}`}>
      <Text className={`font-inter ${large ? 'text-xl' : 'text-lg'} ${textColor}`}>{label}</Text>
    </View>
  );
}

export function Chip({label, active, onPress}) {
  return (
    <View onPress={onPress} selected={active}
      className={`px-4 py-1 rounded-full border-2 border-transparent
        ${active ? 'bg-slate-700' : ''} focused:border-accent focused:bg-panel-focus`}>
      <Text className={`font-inter text-sm ${active ? 'text-white' : 'text-slate-400'}`}>{label}</Text>
    </View>
  );
}

export function Tag({label, tone}) {
  const colors = tone === 'good' ? 'bg-emerald-900/60'
    : tone === 'accent' ? 'bg-accent/20'
      : 'bg-slate-700/80';
  const text = tone === 'good' ? 'text-emerald-200'
    : tone === 'accent' ? 'text-accent'
      : 'text-slate-200';
  return (
    <View className={`px-3 py-1 rounded-full ${colors}`}>
      <Text className={`font-inter text-xs ${text}`}>{label}</Text>
    </View>
  );
}

export function ProgressBar({value}) {
  const pct = Math.round(Math.max(0, Math.min(1, Number(value) || 0)) * 100);
  return (
    <View className="w-full h-[10px] rounded-full bg-slate-800 overflow-hidden">
      <View style={{width: `${pct}%`}} className="h-full rounded-full bg-accent" />
    </View>
  );
}

export function Loading({label}) {
  return (
    <View className="flex-1 items-center justify-center">
      <Text className="font-inter text-lg text-slate-300">{label || 'Loading…'}</Text>
    </View>
  );
}

export function ErrorPanel({message, onRetry}) {
  return (
    <View className="flex-1 items-center justify-center gap-5">
      <Text className="font-inter text-lg text-bad">{message}</Text>
      {onRetry ? <Btn label="Retry" onPress={onRetry} /> : null}
      <Text className="font-inter text-sm text-slate-400">Circle: back</Text>
    </View>
  );
}

export function Hint({children}) {
  return <Text className="font-inter text-sm text-slate-400">{children}</Text>;
}

export function Header({eyebrow, title, detail}) {
  return (
    <View className="flex-row items-end justify-between gap-6">
      <View className="gap-1 flex-1">
        {eyebrow ? <Text className="font-inter text-xs text-accent tracking-widest">{eyebrow}</Text> : null}
        <Text className="font-inter text-2xl text-white" numberOfLines={1}>{title}</Text>
      </View>
      {detail ? <Text className="font-inter text-sm text-slate-400 text-right">{detail}</Text> : null}
    </View>
  );
}
