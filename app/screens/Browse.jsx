// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {useCallback, useMemo, useState} from 'react';
import {View, Text, ScrollView, VirtualList, FocusScope} from '@ps5-react/core';
import {formatCount} from '../lib/format.js';
import {Cover, Chip, Loading, ErrorPanel, Hint, Header, shapeOf} from '../ui.jsx';

// The grid always leads with the USA releases; other regions stay in the
// catalog and show their country on the detail card.
function isUSA(game) {
  return String(game.region || '').indexOf('USA') !== -1;
}

// Grid cell sized to the platform's box-art shape (portrait NES/Genesis,
// landscape SNES, square GB/GBA).
function gridItemHeight(platform) {
  const shape = shapeOf(platform);
  if (shape === 'landscape') return 177;
  if (shape === 'square') return 224;
  return 274;
}

const GameCard = ({game, onOpen, installed, autoFocus}) => {
  const shape = shapeOf(game.platform);
  const box = shape === 'landscape' ? 'w-[162px] h-[115px]'
    : shape === 'square' ? 'w-[162px] h-[162px]' : 'w-[162px] h-[212px]';
  return (
  <View onPress={() => onOpen(game)} autoFocus={autoFocus}
    className="w-[166px] gap-1 rounded-lg border-2 border-transparent
      focused:border-accent focused:scale-105">
    <View className={box}>
      <Cover game={game} size="fillRounded" />
      {installed ? (
        <View className="absolute top-2 right-2 px-2 py-0 rounded-full bg-emerald-700">
          <Text className="font-inter text-xs text-white">Installed</Text>
        </View>
      ) : null}
    </View>
    <Text className="font-inter text-xs text-slate-200 line-clamp-2">{game.title}</Text>
  </View>
  );
};

export function BrowseScreen({platform, catalog, installed, onOpen, onSearch, onRetry, onBack}) {
  const [sort, setSort] = useState('az');
  const games = catalog && catalog.status === 'ready' ? catalog.games : null;
  const visible = useMemo(() => {
    if (!games) return [];
    const list = games.filter(isUSA);
    if (sort === 'size') return list.slice().sort((a, b) => a.size - b.size);
    return list;
  }, [games, sort]);

  const renderItem = useCallback(({item, index}) => (
    <GameCard game={item} onOpen={onOpen} installed={!!installed[item.md5]} autoFocus={index === 0} />
  ), [onOpen, installed]);

  const keyExtractor = useCallback(game => game.id, []);

  return (
    <FocusScope autoFocus wrap onBack={onBack}>
      <View className="flex-1 px-12 py-8 gap-4">
        <Header eyebrow={`${platform.short} · ${platform.source.id}`} title={platform.name}
          detail={games ? `${formatCount(visible.length)} USA titles of ${formatCount(games.length)}` : 'loading'} />

        <View className="flex-row items-center gap-2">
          <View className="flex-1" />
          <Chip label={sort === 'az' ? 'Sort: A–Z' : 'Sort: size'} onPress={() => setSort(sort === 'az' ? 'size' : 'az')} />
          <Chip label="Search" onPress={() => onSearch()} />
        </View>

        {catalog.status === 'loading' ? <Loading label={`Loading ${platform.short} catalog…`} /> : null}
        {catalog.status === 'error' ? <ErrorPanel message={catalog.error} onRetry={onRetry} /> : null}
        {catalog.status === 'ready' ? (
          <ScrollView className="flex-1">
            <VirtualList data={visible} keyExtractor={keyExtractor} renderItem={renderItem}
              numColumns={6} itemHeight={gridItemHeight(platform.id)} rowGap={12} columnGap={14} />
          </ScrollView>
        ) : null}

        <View className="pt-2 border-t border-edge">
          <Hint>D-pad: move    L-stick: scroll    X: details    Circle: back</Hint>
        </View>
      </View>
    </FocusScope>
  );
}
