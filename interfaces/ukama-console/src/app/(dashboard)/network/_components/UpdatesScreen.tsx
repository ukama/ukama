/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

/** Updates — every pending software update on the selected network's nodes. */
import { useMemo } from 'react';
import { useRouter } from 'next/navigation';
import Table from '@mui/material/Table';
import TableBody from '@mui/material/TableBody';
import TableCell from '@mui/material/TableCell';
import TableHead from '@mui/material/TableHead';
import TableRow from '@mui/material/TableRow';

import { useNodesListQuery } from '@/client/graphql/nodes-list.generated';
import { useSitesListQuery } from '@/client/graphql/sites-list.generated';
import { EmptyState } from '@/components/EmptyState';
import SkeletonTable from '@/components/data-table/SkeletonTable';
import TableFooter from '@/components/data-table/TableFooter';
import PageHeader from '@/components/PageHeader';
import { usePendingUpdates } from '@/features/software/usePendingUpdates';
import { heldQuery } from '@/lib/heldQuery';
import { POLL_OVERVIEW_MS, visiblePoll } from '@/lib/polling';
import { useNetworkId, useNetworkQueryPending } from '@/lib/useNetworkId';
import { softwareStatusMeta } from './NodeDetailScreen';

export default function UpdatesScreen() {
  const router = useRouter();
  const networkId = useNetworkId();
  const networkPending = useNetworkQueryPending();

  const nodesResult = useNodesListQuery({
    variables: { networkId },
    skip: !networkId,
    ...visiblePoll(POLL_OVERVIEW_MS),
  });
  const nodesHeld = heldQuery(nodesResult, networkPending);
  const nodesSection = nodesHeld.data?.nodesView.nodes;

  const { data: sitesData } = useSitesListQuery({
    variables: { networkId },
    skip: !networkId,
  });

  const {
    updates,
    loading: updatesLoading,
    error: updatesError,
    refetch: refetchUpdates,
  } = usePendingUpdates(!networkId, networkPending);

  const siteNameById = useMemo(() => {
    const m = new Map<string, string>();
    for (const s of sitesData?.sitesView.sites.sites ?? []) m.set(s.id, s.name);
    return m;
  }, [sitesData]);

  const rows = useMemo(() => {
    const nodeById = new Map<
      string,
      { id: string; name: string; site: string }
    >();
    for (const n of nodesSection?.nodes ?? []) {
      nodeById.set(n.id.toLowerCase(), {
        id: n.id,
        name: n.name || n.id,
        site: (n.site?.siteId && siteNameById.get(n.site.siteId)) || '—',
      });
    }
    return updates
      .flatMap((u) => {
        const node = nodeById.get(u.nodeId);
        return node
          ? [{ ...u, nodeId: node.id, node: node.name, site: node.site }]
          : [];
      })
      .sort(
        (a, b) => a.node.localeCompare(b.node) || a.app.localeCompare(b.app),
      );
  }, [updates, nodesSection?.nodes, siteNameById]);

  const loading = nodesHeld.loading || updatesLoading;
  const errorMessage =
    nodesSection?.error?.message ??
    (updatesError ? "The software service didn't respond." : undefined);

  return (
    <div className="page">
      <PageHeader
        title="Updates"
        count={rows.length}
        sub="Software updates waiting on nodes in this network."
      />
      <div className="card card-pad">
        <div className="tbl-wrap">
          {loading ? (
            <SkeletonTable cols={6} rows={5} />
          ) : errorMessage ? (
            <EmptyState
              art="error"
              title="Couldn't load updates"
              sub={errorMessage}
              cta="Try again"
              onCta={() => {
                nodesResult.refetch();
                refetchUpdates();
              }}
            />
          ) : rows.length === 0 ? (
            <EmptyState
              art="search"
              title="No pending updates"
              sub="Apps with an available or failed update appear here."
            />
          ) : (
            <Table>
              <TableHead>
                <TableRow>
                  <TableCell>Node</TableCell>
                  <TableCell>Site</TableCell>
                  <TableCell>App</TableCell>
                  <TableCell>Current version</TableCell>
                  <TableCell>Target version</TableCell>
                  <TableCell>Status</TableCell>
                </TableRow>
              </TableHead>
              <TableBody>
                {rows.map((r) => {
                  const open = () => router.push(`/network/nodes/${r.nodeId}`);
                  const meta = softwareStatusMeta(r.status);
                  return (
                    <TableRow
                      key={r.id}
                      hover
                      tabIndex={0}
                      sx={{ cursor: 'pointer' }}
                      onClick={open}
                      onKeyDown={(e) => {
                        if (e.key === 'Enter') open();
                      }}
                    >
                      <TableCell style={{ fontWeight: 600 }}>
                        {r.node}
                      </TableCell>
                      <TableCell className="muted">{r.site}</TableCell>
                      <TableCell>{r.app}</TableCell>
                      <TableCell className="tnum">
                        {r.currentVersion || '—'}
                      </TableCell>
                      <TableCell className="tnum">
                        {r.desiredVersion || '—'}
                      </TableCell>
                      <TableCell style={{ fontWeight: 600, color: meta.color }}>
                        {meta.label}
                      </TableCell>
                    </TableRow>
                  );
                })}
              </TableBody>
            </Table>
          )}
        </div>
        {!loading && !errorMessage && (
          <TableFooter count={rows.length} noun="pending updates" />
        )}
      </div>
    </div>
  );
}
