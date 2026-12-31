// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {View, Text, FocusScope} from '@ps5-react/core';
import {CATALOG_BASE, APP_VERSION} from '../config.js';
import {formatBytes, formatCount} from '../lib/format.js';
import {Btn, Hint, Header} from '../ui.jsx';

function Row({name, value}) {
  return (
    <View className="gap-1 py-3 border-b border-edge">
      <Text className="font-inter text-sm text-slate-400">{name}</Text>
      <Text className="font-inter text-base text-white">{value}</Text>
    </View>
  );
}

export function SettingsScreen({root, storage, index, onReload, onBack}) {
  const data = index.status === 'ready' ? index.data : null;
  const free = storage && storage.total
    ? `${formatBytes(storage.free)} free of ${formatBytes(storage.total)}`
    : (storage && storage.error) || 'unavailable';
  return (
    <FocusScope autoFocus wrap onBack={onBack}>
      <View className="flex-1 px-12 py-8 gap-4">
        <Header eyebrow="SETTINGS" title="About & storage" />
        <View className="flex-1">
          <Row name="ROM folder" value={root} />
          <Row name="Space on that folder" value={free} />
          <Row name="Catalog" value={CATALOG_BASE} />
          <Row name="Catalog built" value={data ? String(data.generated || '') : 'not loaded'} />
          <Row name="Titles" value={data && data.total ? `${formatCount(data.total.games)} · ${formatBytes(data.total.bytes)}` : 'not loaded'} />
          <Row name="Version" value={`ROM Store ${APP_VERSION} · PPSA99521`} />
          <Row name="Sources" value="Archive files: Internet Archive (No-Intro sets) · Box art: libretro-thumbnails · Catalog: this repo on GitHub" />
        </View>
        <View className="flex-row gap-3">
          <Btn label="Reload catalog" onPress={onReload} />
        </View>
        <View className="pt-2 border-t border-edge">
          <Hint>{'ROMs stay on your USB stick under roms/<system>/ as the archive files they were downloaded as.    Circle: back'}</Hint>
        </View>
      </View>
    </FocusScope>
  );
}
