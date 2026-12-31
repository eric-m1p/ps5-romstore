// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {View, Text, ScrollView, FocusScope} from '@ps5-react/core';
import {featuredGames} from '../lib/catalog.js';
import {formatCount, formatBytes} from '../lib/format.js';
import {Cover, Tag, Loading, ErrorPanel, Hint} from '../ui.jsx';

const SHELF_CARD = 'w-[152px] gap-1 rounded-lg border-2 border-transparent focused:border-accent';

function ShelfCard({game, onOpen, installed, autoFocus}) {
  return (
    <View onPress={() => onOpen(game)} autoFocus={autoFocus} className={SHELF_CARD}>
      <Cover game={game} size="slot" hideLabel />
      <Text className="font-inter text-xs text-slate-200 line-clamp-1">{game.title}</Text>
      <View className="flex-row gap-2">
        <Text className="font-inter text-xs text-slate-400">{String(game.platform).toUpperCase()}</Text>
        {installed[game.md5] ? <Text className="font-inter text-xs text-good">Installed</Text> : null}
      </View>
    </View>
  );
}

function PlatformCard({platform, art, onOpen}) {
  return (
    <View onPress={onOpen}
      className="w-[228px] h-[124px] rounded-2xl border-2 border-edge overflow-hidden
        focused:border-accent focused:scale-105">
      {art ? <Cover game={art} size="bg" hideLabel /> : null}
      <View className="absolute inset-0 bg-gradient-to-r from-ink via-ink/80 to-ink/10" />
      <View className="flex-1 justify-end px-5 py-4 gap-1">
        <Text className="font-inter text-2xl text-white">{platform.short}</Text>
        <Text className="font-inter text-sm text-slate-300">{formatCount(platform.count)} titles</Text>
      </View>
    </View>
  );
}

function UtilCard({label, detail, onOpen}) {
  return (
    <View onPress={onOpen}
      className="w-[200px] px-5 py-4 rounded-2xl border-2 border-edge bg-panel gap-1
        focused:border-accent focused:bg-panel-focus">
      <Text className="font-inter text-lg text-white">{label}</Text>
      <Text className="font-inter text-sm text-slate-400">{detail}</Text>
    </View>
  );
}

function mixShelves(featured) {
  // Round-robin across platforms so the shelf is not one console only.
  const groups = {};
  for (const game of featured) (groups[game.platform] = groups[game.platform] || []).push(game);
  const keys = Object.keys(groups);
  const out = [];
  for (let round = 0; round < 4; round += 1) {
    for (const key of keys) {
      if (groups[key][round]) out.push(groups[key][round]);
    }
  }
  return out;
}

export function HomeScreen({index, installed, favorites, downloadsDetail, onOpenPlatform, onOpenGame, onOpenUtility, onRetry}) {
  if (index.status === 'loading') {
    return (
      <FocusScope key="loading" autoFocus wrap onBack={() => true}>
        <View className="flex-1 px-12 py-8">
          <Loading label="Loading catalog…" />
        </View>
      </FocusScope>
    );
  }
  if (index.status === 'error') {
    return (
      <FocusScope key="error" autoFocus wrap onBack={() => true}>
        <View className="flex-1 px-12 py-8">
          <ErrorPanel message={`Catalog unavailable: ${index.error}`} onRetry={onRetry} />
        </View>
      </FocusScope>
    );
  }
  const {data} = index;
  const total = data.total ? data.total.games : 0;
  const platforms = data.platforms || [];
  const featured = featuredGames(data);
  const hero = featured[0];
  const shelf = mixShelves(featured.filter(game => game !== hero)).slice(0, 7);
  const favoriteList = [];
  for (const key in favorites) {
    if (Object.prototype.hasOwnProperty.call(favorites, key)) favoriteList.push(favorites[key]);
  }
  const platformArt = {};
  for (const game of featured) {
    if (!platformArt[game.platform]) platformArt[game.platform] = game;
  }

  return (
    <FocusScope key="ready" autoFocus wrap onBack={() => true}>
      <View className="flex-1">
        <ScrollView className="flex-1 px-12 py-6">
          <View className="gap-5">
            <View className="flex-row items-end justify-between">
              <View className="gap-1">
                <Text className="font-inter text-xs text-accent tracking-widest">LIBRARY</Text>
                <Text className="font-inter text-3xl text-white">ROM Store</Text>
              </View>
              <View className="items-end">
                <Text className="font-inter text-lg text-white">{formatCount(total)} titles</Text>
                <Text className="font-inter text-sm text-slate-400">catalog {String(data.generated || '').slice(0, 10)}</Text>
              </View>
            </View>

            {hero ? (
              <View onPress={() => onOpenGame(hero)}
                className="h-[264px] rounded-3xl border-2 border-edge bg-panel overflow-hidden focused:border-accent">
                <View className="absolute inset-y-0 right-0 w-[460px] bg-gradient-to-l from-panel-focus/70 via-panel/50 to-transparent" />
                <View className="flex-1 flex-row items-center gap-7 px-8">
                  <View className="flex-1 gap-3">
                    <Text className="font-inter text-xs text-accent tracking-widest">FEATURED · {String(hero.platform).toUpperCase()}</Text>
                    <Text className="font-inter text-4xl text-white" numberOfLines={2}>{hero.title}</Text>
                    <View className="flex-row gap-2">
                      <Tag label={formatBytes(hero.size)} />
                      <Tag label="Ready to download" tone="accent" />
                    </View>
                    <Text className="font-inter text-sm text-slate-400">Press X to open</Text>
                  </View>
                  <Cover game={hero} size="heroArt" />
                </View>
              </View>
            ) : null}

            {shelf.length ? (
              <View className="gap-2">
                <Text className="font-inter text-lg text-white">Hand-picked</Text>
                <View className="flex-row gap-3">
                  {shelf.map((game, position) => (
                    <ShelfCard key={game.id} game={game} onOpen={onOpenGame} installed={installed}
                      autoFocus={!hero && position === 0} />
                  ))}
                </View>
              </View>
            ) : null}

            {favoriteList.length ? (
              <View className="gap-2">
                <Text className="font-inter text-lg text-white">Your favorites</Text>
                <View className="flex-row gap-3">
                  {favoriteList.slice(0, 6).map(game => (
                    <ShelfCard key={game.id} game={game} onOpen={onOpenGame} installed={installed} />
                  ))}
                </View>
              </View>
            ) : null}

            <View className="gap-2">
              <Text className="font-inter text-lg text-white">Platforms</Text>
              <View className="flex-row flex-wrap gap-3">
                {platforms.map(platform => (
                  <PlatformCard key={platform.id} platform={platform} art={platformArt[platform.id]}
                    onOpen={() => onOpenPlatform(platform)} />
                ))}
              </View>
            </View>

            <View className="flex-row gap-3">
              <UtilCard label="Downloads" detail={downloadsDetail} onOpen={() => onOpenUtility('downloads')} />
              <UtilCard label="Library" detail={`${Object.keys(installed).length} installed`} onOpen={() => onOpenUtility('library')} />
              <UtilCard label="Settings" detail="Storage, catalog, about" onOpen={() => onOpenUtility('settings')} />
            </View>
          </View>
        </ScrollView>
        <View className="px-12 py-3 border-t border-edge">
          <Hint>D-pad: move    X / Enter: select    Circle: back</Hint>
        </View>
      </View>
    </FocusScope>
  );
}