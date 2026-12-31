// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {View, Text, ScrollView, FocusScope} from '@ps5-react/core';
import {formatBytes} from '../lib/format.js';
import {Btn, Hint, Header} from '../ui.jsx';

function byTitle(a, b) {
  const left = String(a.title).toLowerCase();
  const right = String(b.title).toLowerCase();
  return left < right ? -1 : left > right ? 1 : 0;
}

export function LibraryScreen({entries, onRemove, onBack}) {
  const list = entries.slice().sort(byTitle);
  return (
    <FocusScope autoFocus wrap onBack={onBack}>
      <View className="flex-1 px-12 py-8 gap-4">
        <Header eyebrow="LIBRARY" title="Installed ROMs"
          detail={list.length ? `${list.length} ${list.length === 1 ? 'title' : 'titles'}` : 'empty'} />
        {list.length === 0 ? (
          <View className="flex-1 items-center justify-center">
            <View className="items-center gap-5">
              <Text className="font-inter text-lg text-slate-400">Nothing installed yet.</Text>
              <Btn label="Back to home" onPress={onBack} />
            </View>
          </View>
        ) : (
          <ScrollView className="flex-1">
            <View className="gap-3">
              {list.map(entry => (
                <View key={entry.md5}
                  className="flex-row items-center gap-6 rounded-2xl border-2 border-edge bg-panel px-6 py-4">
                  <View className="flex-1 gap-1">
                    <Text className="font-inter text-lg text-white" numberOfLines={1}>{entry.title}</Text>
                    <Text className="font-inter text-sm text-slate-400" numberOfLines={1}>
                      {entry.platform} · {formatBytes(entry.size)} · {entry.path}
                    </Text>
                  </View>
                  <Btn label="Remove" tone="danger" onPress={() => onRemove(entry.md5)} />
                </View>
              ))}
            </View>
          </ScrollView>
        )}
        <View className="pt-2 border-t border-edge">
          <Hint>Remove deletes the title's files from the ROM folder.    Circle: back</Hint>
        </View>
      </View>
    </FocusScope>
  );
}
