/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

import { useState } from 'react';
import Button from '@mui/material/Button';
import Skeleton from '@mui/material/Skeleton';

import { useUpdateWindowQuery } from '@/client/graphql/software.generated';
import KV from '@/components/KV';
import SectionCard from '@/components/SectionCard';
import { heldQuery } from '@/lib/heldQuery';

import AutoUpdateDialog, {
  type AutoUpdateDialogWindow,
} from './AutoUpdateDialog';
import { formatDays, windowTiming } from './updateWindow';

type CardState = 'loading' | 'failed' | 'empty' | 'ready';

const NOTE_STYLE = {
  fontSize: 13.5,
  color: 'var(--uk-ink-2)',
  margin: 0,
} as const;

const nextWindowLabel = (updateWindow: AutoUpdateDialogWindow): string => {
  const timing = windowTiming(updateWindow);
  if (!timing) return '—';
  return timing.openNow ? `${timing.nextLabel} · open now` : timing.nextLabel;
};

function WindowDetails({
  updateWindow,
}: Readonly<{ updateWindow: AutoUpdateDialogWindow }>) {
  const on = updateWindow.enabled;
  return (
    <>
      <KV
        k="Status"
        v={on ? 'On' : 'Off'}
        vColor={on ? 'var(--uk-success)' : 'var(--uk-ink-3)'}
      />
      <KV k="Days" v={formatDays(updateWindow.days)} />
      <KV
        k="Window"
        v={`${updateWindow.startTime} to ${updateWindow.endTime} (${updateWindow.timezone})`}
      />
      {on && <KV k="Next window" v={nextWindowLabel(updateWindow)} />}
    </>
  );
}

function CardBody({
  state,
  updateWindow,
}: Readonly<{
  state: CardState;
  updateWindow: AutoUpdateDialogWindow | null;
}>) {
  if (state === 'loading') {
    return <Skeleton variant="rounded" height={64} />;
  }
  if (state === 'failed') {
    return (
      <p style={NOTE_STYLE}>Couldn&apos;t load the auto-update settings.</p>
    );
  }
  if (!updateWindow) {
    return (
      <p style={NOTE_STYLE}>
        Auto-update is off. Pick the days and hours when nodes in this network
        may update on their own.
      </p>
    );
  }
  return <WindowDetails updateWindow={updateWindow} />;
}

function CardAction({
  state,
  onRetry,
  onEdit,
}: Readonly<{
  state: CardState;
  onRetry: () => void;
  onEdit: () => void;
}>) {
  if (state === 'loading') return null;
  if (state === 'failed') {
    return (
      <Button size="small" onClick={onRetry}>
        Try again
      </Button>
    );
  }
  return (
    <Button
      size="small"
      variant={state === 'ready' ? 'outlined' : 'contained'}
      onClick={onEdit}
    >
      {state === 'ready' ? 'Edit' : 'Set up auto-update'}
    </Button>
  );
}

export default function AutoUpdateCard({
  networkId,
  pending = false,
}: Readonly<{
  networkId: string;
  pending?: boolean;
}>) {
  const [editing, setEditing] = useState(false);
  const result = useUpdateWindowQuery({
    variables: { networkId },
    skip: !networkId,
    fetchPolicy: 'cache-and-network',
  });
  const { data, loading } = heldQuery(result, pending);
  const updateWindow = data?.getUpdateWindow ?? null;

  let state: CardState = updateWindow ? 'ready' : 'empty';
  if (loading) {
    state = 'loading';
  } else if (!data && result.error) {
    state = 'failed';
  }

  return (
    <>
      <SectionCard
        title="Auto-update"
        right={
          <CardAction
            state={state}
            onRetry={() => void result.refetch()}
            onEdit={() => setEditing(true)}
          />
        }
      >
        <CardBody state={state} updateWindow={updateWindow} />
      </SectionCard>
      {editing && (
        <AutoUpdateDialog
          networkId={networkId}
          current={updateWindow}
          onClose={() => setEditing(false)}
        />
      )}
    </>
  );
}
