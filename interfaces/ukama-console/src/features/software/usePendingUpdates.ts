/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

import { useMemo } from 'react';

import { useSoftwareQuery } from '@/client/graphql/software.generated';
import { SoftwareStatusEnum } from '@/client/graphql/types';
import { heldQuery } from '@/lib/heldQuery';
import { POLL_OVERVIEW_MS, visiblePoll } from '@/lib/polling';

export interface PendingUpdate {
  id: string;
  nodeId: string;
  app: string;
  currentVersion: string;
  desiredVersion: string;
  status: SoftwareStatusEnum;
}

/**
 * Apps in Update available or Update failed, for every node of the org.
 * The software service has no network filter, so callers keep only the nodes
 * of the selected network.
 */
export function usePendingUpdates(skip = false, pending = false) {
  const result = useSoftwareQuery({
    // An empty nodeId lists every node; `unknown` is the "any status" filter.
    variables: {
      data: { name: '', nodeId: '', status: SoftwareStatusEnum.Unknown },
    },
    skip,
    fetchPolicy: 'cache-and-network',
    ...visiblePoll(POLL_OVERVIEW_MS),
  });
  const { data, loading } = heldQuery(result, pending);

  const updates: PendingUpdate[] = useMemo(
    () =>
      (data?.getSoftwares.software ?? [])
        .filter(
          (s) =>
            s.status === SoftwareStatusEnum.UpdateAvailable ||
            s.status === SoftwareStatusEnum.UpdateFailed,
        )
        .map((s) => ({
          id: s.id,
          nodeId: s.nodeId.toLowerCase(),
          app: s.name,
          currentVersion: s.currentVersion,
          desiredVersion: s.desiredVersion,
          status: s.status,
        })),
    [data],
  );

  return { updates, loading, error: result.error, refetch: result.refetch };
}
