/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

import { create } from 'zustand';

import { SAMPLE_AUTO_UPDATE_RUN } from '@/data/auto-update';
import { publicEnv } from '@/lib/runtime-env';
import type { AutoUpdateRun, AutoUpdateSettings } from './autoUpdate';

interface PreviewState {
  settings: Record<string, AutoUpdateSettings>;
  save: (networkId: string, settings: AutoUpdateSettings) => void;
}

const usePreview = create<PreviewState>()((set) => ({
  settings: {},
  save: (networkId, settings) =>
    set((s) => ({ settings: { ...s.settings, [networkId]: settings } })),
}));

export interface AutoUpdate {
  settings?: AutoUpdateSettings;
  lastRun?: AutoUpdateRun;
  save: (settings: AutoUpdateSettings) => void;
}

/**
 * No service stores or runs an auto-update schedule yet, so this returns
 * undefined unless the preview flag is on, and preview settings stay in memory.
 */
export function useAutoUpdate(networkId: string): AutoUpdate | undefined {
  const settings = usePreview((s) => s.settings[networkId]);
  const save = usePreview((s) => s.save);
  if (publicEnv().autoUpdatePreview !== 'true') return undefined;
  return {
    settings,
    lastRun: settings?.enabled ? SAMPLE_AUTO_UPDATE_RUN : undefined,
    save: (next) => save(networkId, next),
  };
}
