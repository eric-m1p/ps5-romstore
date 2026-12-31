// Copyright (C) 2026 ROM Store contributors
// SPDX-License-Identifier: GPL-3.0-or-later
import {View, Text, ScrollView, FocusScope} from '@ps5-react/core';
import {formatBytes, formatSpeed, clamp01} from '../lib/format.js';
import {Btn, ProgressBar, Hint, Header} from '../ui.jsx';

const STATE_TEXT = {
  queued: 'Queued',
  probing: 'Connecting…',
  downloading: 'Downloading',
  verifying: 'Verifying…',
  merging: 'Finishing…',
  extracting: 'Unpacking…',
  completed: 'Completed',
  failed: 'Failed',
  cancelled: 'Stopped',
  active: 'Downloading',
};

function JobRow({job, onCancel, onRetry, onDismiss}) {
  const active = job.state === 'queued' || job.state === 'probing' || job.state === 'downloading'
    || job.state === 'verifying' || job.state === 'merging' || job.state === 'active' || job.state === 'extracting';
  const fraction = job.total ? clamp01(job.written / job.total) : 0;
  return (
    <View className="flex-row items-center gap-6 rounded-2xl border-2 border-edge bg-panel px-6 py-4">
      <View className="flex-1 gap-2">
        <Text className="font-inter text-lg text-white" numberOfLines={1}>{job.title}</Text>
        <Text className="font-inter text-sm text-slate-400" numberOfLines={1}>
          {job.platform} · {job.discs && job.discs.length > 1 ? `${job.discs.length} discs` : job.file}
        </Text>
        {active ? <ProgressBar value={fraction} /> : null}
        <Text className="font-inter text-sm text-slate-300">
          {STATE_TEXT[job.state] || job.state}
          {job.step && (job.state !== 'completed') ? ` · ${job.step}` : ''}
          {job.total ? ` · ${formatBytes(job.written)} of ${formatBytes(job.total)}` : ''}
          {job.speed ? ` · ${formatSpeed(job.speed)}` : ''}
          {(job.state === 'failed' || job.state === 'completed') && job.error ? ` · ${job.error}` : ''}
        </Text>
      </View>
      {active && job.state !== 'extracting' ? <Btn label="Cancel" tone="danger" onPress={() => onCancel(job.md5)} /> : null}
      {job.state === 'failed' || job.state === 'cancelled' ? (
        <Btn label="Retry" onPress={() => onRetry(job.md5)} />
      ) : null}
      {job.state === 'completed' ? <Btn label="Hide" onPress={() => onDismiss(job.md5)} /> : null}
    </View>
  );
}

export function DownloadsScreen({jobs, onCancel, onRetry, onDismiss, onBack}) {
  const ordered = jobs.slice().reverse();
  return (
    <FocusScope autoFocus wrap onBack={onBack}>
      <View className="flex-1 px-12 py-8 gap-4">
        <Header eyebrow="DOWNLOADS" title="Transfers"
          detail={jobs.length ? `${jobs.length} ${jobs.length === 1 ? 'item' : 'items'}` : 'nothing yet'} />
        {jobs.length === 0 ? (
          <View className="flex-1 items-center justify-center">
            <View className="items-center gap-5">
              <Text className="font-inter text-lg text-slate-400">Pick a game and press Download.</Text>
              <Btn label="Back to home" onPress={onBack} />
            </View>
          </View>
        ) : (
          <ScrollView className="flex-1">
            <View className="gap-3">
              {ordered.map(job => (
                <JobRow key={job.md5} job={job} onCancel={onCancel} onRetry={onRetry} onDismiss={onDismiss} />
              ))}
            </View>
          </ScrollView>
        )}
        <View className="pt-2 border-t border-edge">
          <Hint>Downloads run one at a time and resume where they stopped.    Circle: back</Hint>
        </View>
      </View>
    </FocusScope>
  );
}
