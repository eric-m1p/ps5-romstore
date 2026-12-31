// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {useCallback, useMemo, useState} from 'react';
import {View, Text, ScrollView, VirtualList, FocusScope} from '@ps5-react/core';
import {formatCount, formatBytes} from '../lib/format.js';
import {Loading, ErrorPanel, Hint, Header} from '../ui.jsx';

const ROWS = ['ABCDEFGHIJKLM', 'NOPQRSTUVWXYZ', '0123456789'];

const KEY = 'w-[74px] h-[48px] rounded-lg border-2 border-transparent bg-slate-800 items-center justify-center focused:border-accent focused:bg-panel-focus focused:scale-105';
const WIDE_KEY = 'px-6 h-[48px] rounded-lg border-2 border-transparent bg-slate-800 items-center justify-center focused:border-accent focused:bg-panel-focus';

// "USA · Japan +2": the regions a title comes in, first three.
function regionSummary(group) {
  const seen = [];
  for (const variant of group.variants) {
    const region = String(variant.region || 'Other').split(', ')[0];
    if (seen.indexOf(region) === -1) seen.push(region);
  }
  return seen.slice(0, 3).join(' · ') + (seen.length > 3 ? ` +${seen.length - 3}` : '');
}

const ResultRow = ({group, onOpen, installed}) => (
  <View onPress={() => onOpen(group.primary)}
    className="flex-row items-center gap-4 px-5 py-3 rounded-xl border-2 border-transparent
      focused:border-accent focused:bg-panel-focus">
    <Text className="font-inter text-base text-white flex-1" numberOfLines={1}>{group.title}</Text>
    <Text className="font-inter text-sm text-slate-400">{regionSummary(group)}</Text>
    <Text className="font-inter text-sm text-slate-400">{formatBytes(group.primary.size)}</Text>
    {installed ? <Text className="font-inter text-sm text-good">Installed</Text> : null}
  </View>
);

export function SearchScreen({platform, catalog, installed, onOpen, onBack}) {
  const [query, setQuery] = useState('');
  const games = catalog && catalog.status === 'ready' ? catalog.groups : null;
  const needle = query.trim().toLowerCase();
  const results = useMemo(() => {
    if (!games || !needle) return [];
    return games.filter(group => group.title.toLowerCase().indexOf(needle) !== -1);
  }, [games, needle]);

  const type = letter => setQuery(current => current + letter);
  const backspace = () => setQuery(current => current.slice(0, -1));
  const done = () => {
    if (results.length) onOpen(results[0].primary);
    else onBack();
  };

  const renderItem = useCallback(({item}) => (
    <ResultRow group={item} onOpen={onOpen} installed={item.variants.some(variant => !!installed[variant.md5])} />
  ), [onOpen, installed]);
  const keyExtractor = useCallback(group => group.id, []);

  return (
    <FocusScope autoFocus wrap onBack={onBack}>
      <View className="flex-1 px-12 py-8 gap-3">
        <Header eyebrow={`SEARCH · ${platform.short}`} title="Find a title"
          detail={games ? (needle ? `${formatCount(results.length)} matches` : `${formatCount(games.length)} titles`) : 'loading'} />

        <View className="h-[52px] flex-row items-center rounded-xl border-2 border-edge bg-panel px-6">
          {query
            ? <Text className="font-inter text-xl text-white">{query}</Text>
            : <Text className="font-inter text-xl text-slate-500">Use the keyboard below…</Text>}
        </View>

        {catalog.status === 'loading' ? <Loading label={`Loading ${platform.short} catalog…`} /> : null}
        {catalog.status === 'error' ? <ErrorPanel message={catalog.error} /> : null}

        {catalog.status === 'ready' ? (
          <View className="gap-2">
            {ROWS.map(row => (
              <View key={row} className="flex-row justify-center gap-2">
                {row.split('').map(letter => (
                  <View key={letter} focusKey={`key:${letter}`} onPress={() => type(letter)} className={KEY}>
                    <Text className="font-inter text-lg text-white">{letter}</Text>
                  </View>
                ))}
              </View>
            ))}
            <View className="flex-row justify-center gap-2">
              <View focusKey="key:space" onPress={() => type(' ')} className={WIDE_KEY}>
                <Text className="font-inter text-base text-white">Space</Text>
              </View>
              <View focusKey="key:delete" onPress={backspace} className={WIDE_KEY}>
                <Text className="font-inter text-base text-white">Delete</Text>
              </View>
              <View focusKey="key:clear" onPress={() => setQuery('')} className={WIDE_KEY}>
                <Text className="font-inter text-base text-white">Clear</Text>
              </View>
              <View focusKey="key:done" onPress={done} className={WIDE_KEY}>
                <Text className="font-inter text-base text-white">Done</Text>
              </View>
            </View>
          </View>
        ) : null}

        <View className="flex-1">
          {games && needle ? (
            results.length ? (
              <ScrollView className="flex-1">
                <VirtualList data={results} keyExtractor={keyExtractor} renderItem={renderItem}
                  itemHeight={58} rowGap={4} />
              </ScrollView>
            ) : (
              <View className="flex-1 items-center justify-center">
                <Text className="font-inter text-lg text-slate-400">{`No title matches "${query}".`}</Text>
              </View>
            )
          ) : null}
        </View>

        <View className="pt-2 border-t border-edge">
          <Hint>X on a result: open it    D-pad: move    Circle: back</Hint>
        </View>
      </View>
    </FocusScope>
  );
}
