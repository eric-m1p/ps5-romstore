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

function Toggle({name, detail, value, onChange}) {
  return (
    <View className="flex-row items-center gap-6 py-3 border-b border-edge">
      <View className="flex-1 gap-1">
        <Text className="font-inter text-base text-white">{name}</Text>
        <Text className="font-inter text-sm text-slate-400" numberOfLines={2}>{detail}</Text>
      </View>
      <Btn label={value ? 'On' : 'Off'} tone={value ? 'primary' : undefined} onPress={() => onChange(!value)} />
    </View>
  );
}

export function SettingsScreen({root, storage, index, settings, onChangeSetting, onReload, onBack}) {
  const data = index.status === 'ready' ? index.data : null;
  const free = storage && storage.total
    ? `${formatBytes(storage.free)} free of ${formatBytes(storage.total)}`
    : (storage && storage.error) || 'unavailable';
  return (
    <FocusScope autoFocus wrap onBack={onBack}>
      <View className="flex-1 px-12 py-8 gap-4">
        <Header eyebrow="SETTINGS" title="About & storage" />
        <View className="flex-1">
          <Toggle name="Unpack downloads"
            detail="Extract .zip/.7z archives after the checksum passes and delete the archive. Titles a recompiled game needs keep theirs in roms/.archives/."
            value={settings.autoExtract} onChange={value => onChangeSetting('autoExtract', value)} />
          <Toggle name="Developer: autotest.json hook"
            detail="Queue the downloads listed in autotest.json in the app data folder at launch. Takes effect next launch."
            value={settings.devHooks} onChange={value => onChangeSetting('devHooks', value)} />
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
          <Hint>{settings.autoExtract
            ? 'ROMs are unpacked into roms/<system>/ on your USB stick.    Circle: back'
            : 'ROMs stay under roms/<system>/ as the archives they were downloaded as.    Circle: back'}</Hint>
        </View>
      </View>
    </FocusScope>
  );
}
