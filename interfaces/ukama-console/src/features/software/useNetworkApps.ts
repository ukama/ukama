/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

import { useEffect, useMemo, useState } from 'react';
import { useApolloClient } from '@apollo/client';

import { useNodesListQuery } from '@/client/graphql/nodes-list.generated';
import {
  GetSiteOperationStatusDocument,
  type GetSiteOperationStatusQuery,
} from '@/client/graphql/operation.generated';
import { useSoftwareQuery } from '@/client/graphql/software.generated';
import { SoftwareStatusEnum } from '@/client/graphql/types';
import { heldQuery } from '@/lib/heldQuery';
import { POLL_OVERVIEW_MS, visiblePoll } from '@/lib/polling';
import { useLastFetched } from '@/lib/useLastFetched';
import { useNetworkId, useNetworkQueryPending } from '@/lib/useNetworkId';
import {
  buildAppUpdates,
  buildAppVersions,
  type NetworkNode,
} from './appUpdates';

const LIVE_POLL_MS = 10_000;
const NO_SITES: ReadonlySet<string> = new Set();

const ALL_SOFTWARE = {
  data: { name: '', nodeId: '', status: SoftwareStatusEnum.Unknown },
};

export type SiteOperation = NonNullable<
  GetSiteOperationStatusQuery['getSiteOperationStatus']['nodes'][number]['operation']
>;

function useSiteLocks(siteIds: string[], active: boolean) {
  const client = useApolloClient();
  const [locks, setLocks] = useState<{
    busy: ReadonlySet<string>;
    operations: ReadonlyMap<string, SiteOperation>;
  }>({ busy: NO_SITES, operations: new Map() });
  const key = siteIds.join(',');

  useEffect(() => {
    if (!active || !key) return;
    let cancelled = false;
    const read = async () => {
      const results = await Promise.allSettled(
        key.split(',').map((siteId) =>
          client.query<GetSiteOperationStatusQuery>({
            query: GetSiteOperationStatusDocument,
            variables: { siteId },
            fetchPolicy: 'network-only',
          }),
        ),
      );
      if (cancelled) return;
      const busy = new Set<string>();
      const operations = new Map<string, SiteOperation>();
      for (const r of results) {
        if (r.status === 'rejected') continue;
        const site = r.value.data?.getSiteOperationStatus;
        if (site?.busy) busy.add(site.siteId);
        for (const n of site?.nodes ?? []) {
          if (n.operation) operations.set(n.nodeId.toLowerCase(), n.operation);
        }
      }
      setLocks({ busy, operations });
    };
    void read();
    const id = setInterval(() => {
      if (document.visibilityState === 'visible') void read();
    }, LIVE_POLL_MS);
    return () => {
      cancelled = true;
      clearInterval(id);
    };
  }, [client, key, active]);

  return locks;
}

export function useNetworkApps({ locks = false }: { locks?: boolean } = {}) {
  const networkId = useNetworkId();
  const networkPending = useNetworkQueryPending();

  const nodesResult = useNodesListQuery({
    variables: { networkId },
    skip: !networkId,
    ...visiblePoll(POLL_OVERVIEW_MS),
  });
  const nodesHeld = heldQuery(nodesResult, networkPending);
  const nodesSection = nodesHeld.data?.nodesView.nodes;

  const softwareResult = useSoftwareQuery({
    variables: ALL_SOFTWARE,
    skip: !networkId,
    fetchPolicy: locks ? 'cache-and-network' : 'cache-first',
    notifyOnNetworkStatusChange: true,
    ...visiblePoll(POLL_OVERVIEW_MS),
  });
  const softwareHeld = heldQuery(softwareResult, networkPending);
  const fetchedAt = useLastFetched(softwareResult.networkStatus);
  const software = softwareHeld.data?.getSoftwares.software;

  const nodes: NetworkNode[] = useMemo(
    () =>
      (nodesSection?.nodes ?? []).map((n) => ({
        id: n.id,
        name: n.name || n.id,
        siteId: n.site?.siteId || undefined,
        connectivity: n.status.connectivity,
        state: n.status.state,
      })),
    [nodesSection?.nodes],
  );

  const pendingSites = useMemo(() => {
    const ids = buildAppUpdates(software ?? [], nodes, NO_SITES)
      .flatMap((a) => a.nodes)
      .flatMap((n) => (n.siteId ? [n.siteId] : []));
    return [...new Set(ids)].sort();
  }, [software, nodes]);
  const { busy, operations } = useSiteLocks(pendingSites, locks);

  const updates = useMemo(
    () => buildAppUpdates(software ?? [], nodes, busy),
    [software, nodes, busy],
  );
  const versions = useMemo(
    () => buildAppVersions(software ?? [], nodes),
    [software, nodes],
  );

  const updating = updates.some((a) =>
    a.nodes.some((n) => n.readiness === 'updating'),
  );
  const { refetch: refetchSoftware } = softwareResult;
  useEffect(() => {
    if (!locks || !updating) return;
    const id = setInterval(() => {
      if (document.visibilityState === 'visible') {
        refetchSoftware().catch(() => undefined);
      }
    }, LIVE_POLL_MS);
    return () => clearInterval(id);
  }, [locks, updating, refetchSoftware]);

  let error = nodesSection?.error?.message;
  if (!nodesSection && nodesResult.error) {
    error = "Couldn't load the node list.";
  } else if (!error && softwareResult.error) {
    error = "The software service didn't respond.";
  }

  return {
    networkId,
    updates,
    versions,
    operations,
    fetchedAt,
    loading: nodesHeld.loading || softwareHeld.loading,
    error,
    refetch: () => {
      nodesResult.refetch().catch(() => undefined);
      refetchSoftware().catch(() => undefined);
    },
  };
}
