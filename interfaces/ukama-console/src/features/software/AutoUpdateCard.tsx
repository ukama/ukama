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

import AutoUpdateDialog from './AutoUpdateDialog';
import { formatDays, windowTiming } from './updateWindow';

export default function AutoUpdateCard({
  networkId,
  pending = false,
}: {
  networkId: string;
  pending?: boolean;
}) {
  const [editing, setEditing] = useState(false);
  const result = useUpdateWindowQuery({
    variables: { networkId },
    skip: !networkId,
    fetchPolicy: 'cache-and-network',
  });
  const { data, loading } = heldQuery(result, pending);
  const updateWindow = data?.getUpdateWindow ?? null;
  const failed = !data && Boolean(result.error);
  const on = Boolean(updateWindow?.enabled);
  const timing = updateWindow && on ? windowTiming(updateWindow) : null;

  let body: React.ReactNode;
  if (loading) {
    body = <Skeleton variant="rounded" height={64} />;
  } else if (failed) {
    body = (
      <p style={{ fontSize: 13.5, color: 'var(--uk-ink-2)', margin: 0 }}>
        Couldn&apos;t load the auto-update settings.
      </p>
    );
  } else if (!updateWindow) {
    body = (
      <p style={{ fontSize: 13.5, color: 'var(--uk-ink-2)', margin: 0 }}>
        Auto-update is off. Pick the days and hours when nodes in this network
        may update on their own.
      </p>
    );
  } else {
    body = (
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
        {on && (
          <KV
            k="Next window"
            v={
              timing
                ? `${timing.nextLabel}${timing.openNow ? ' · open now' : ''}`
                : '—'
            }
          />
        )}
      </>
    );
  }

  let action: React.ReactNode = null;
  if (failed) {
    action = (
      <Button size="small" onClick={() => void result.refetch()}>
        Try again
      </Button>
    );
  } else if (!loading) {
    action = (
      <Button
        size="small"
        variant={updateWindow ? 'outlined' : 'contained'}
        onClick={() => setEditing(true)}
      >
        {updateWindow ? 'Edit' : 'Set up auto-update'}
      </Button>
    );
  }

  return (
    <>
      <SectionCard title="Auto-update" right={action}>
        {body}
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
