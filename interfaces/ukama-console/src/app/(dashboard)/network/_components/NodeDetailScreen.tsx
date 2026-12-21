/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

/**
 * Node detail — per-type tabs, left KPI rail, node product imagery and the
 * "Turn node off" power menu (node-site-detail.jsx NodeDetail).
 */
import { useCallback, useEffect, useRef, useState } from 'react';
import Image from 'next/image';
import { useRouter } from 'next/navigation';
import { useApolloClient } from '@apollo/client';
import Button from '@mui/material/Button';
import RestartAltRounded from '@mui/icons-material/RestartAltRounded';
import CheckCircleRounded from '@mui/icons-material/CheckCircleRounded';
import SystemUpdateAltRounded from '@mui/icons-material/SystemUpdateAltRounded';
import ErrorRounded from '@mui/icons-material/ErrorRounded';
import HelpRounded from '@mui/icons-material/HelpRounded';
import CircularProgress from '@mui/material/CircularProgress';
import Skeleton from '@mui/material/Skeleton';

import { useNodeDetailQuery } from '@/client/graphql/node-detail.generated';
import { useMetricsLastQuery } from '@/client/graphql/last-metrics.generated';
import { useMetricsRangeQuery } from '@/client/graphql/range-metrics.generated';
import { useRestartNodeMutation } from '@/client/graphql/controller.generated';
import {
  useGetAppsQuery,
  useUpdateSoftwareMutation,
} from '@/client/graphql/software.generated';
import AppModal from '@/components/AppModal';
import AppTabs from '@/components/AppTabs';
import MetricChartCard from '@/components/MetricChartCard';
import DetailPicker from '@/components/DetailPicker';
import { heldQuery } from '@/lib/heldQuery';
import { EmptyState } from '@/components/EmptyState';
import KV from '@/components/KV';
import PageHeader from '@/components/PageHeader';
import SectionCard from '@/components/SectionCard';
import { useToast } from '@/components/ToastProvider';
import { ActionButton } from '@/components/ActionButton';
import { byWhom, prettyOpType, useElapsed } from '@/features/operations/labels';
import { useNodeOperationStatus } from '@/features/operations/useOperationStatus';
import { metricLabel } from '@/lib/labels';
import { toUkamaNode } from '@/lib/mappers/nodes';
import { type LatestEntry, seriesLatest } from '@/lib/metrics';
import { formatUptime } from '@/lib/format';
import { formatDate } from '@/lib/parsers';
import { POLL_LIVE_MS } from '@/lib/polling';
import { RANGE_SECONDS } from '@/lib/ranges';
import {
  ConnectivityDot,
  StateChip,
  canUpdateInState,
  nodeStateLabel,
} from './nodeStatus';

const TABS = ['Overview', 'Network', 'Resources', 'Radio', 'Software'];

/** Product imagery keyed by raw node type (tnode/anode/cnode/hnode). */
const NODE_IMAGE_BASE = 'https://ukama-site-assets.s3.amazonaws.com/images';
const NODE_IMAGES: Record<string, string> = {
  tnode: `${NODE_IMAGE_BASE}/ukama_tower_node.png`,
  anode: `${NODE_IMAGE_BASE}/ukama_amplifier_node.png`,
  cnode: `${NODE_IMAGE_BASE}/ukama_home_node.png`,
  hnode: `${NODE_IMAGE_BASE}/ukama_home_node.png`,
};
const NODE_IMAGE_FALLBACK = `${NODE_IMAGE_BASE}/ukama_tower_node.png`;
const nodeImage = (type: string): string =>
  NODE_IMAGES[type.toLowerCase()] ?? NODE_IMAGE_FALLBACK;

/* -------------------------------------------------------------------------- *
 * Per-node-type metric key lists (which KPIs/graphs exist for a node type),
 * mirrored from console-bff getGraphsKeyByType. Labels, units, thresholds and
 * values all come from the BFF (nodeView.kpis / metricsRange) — the console
 * owns none of that; it only decides which keys to ask for.
 * -------------------------------------------------------------------------- */
type NodeKind = 'tnode' | 'anode' | 'cnode' | 'hnode';
const nodeKind = (raw: string): NodeKind => {
  const t = raw.toLowerCase();
  if (t.includes('anode')) return 'anode';
  if (t.includes('cnode')) return 'cnode';
  if (t.includes('hnode')) return 'hnode';
  return 'tnode';
};

type MetricGroup =
  | 'health'
  | 'customers'
  | 'cellular'
  | 'backhaul'
  | 'resources'
  | 'radio';
const GROUP_KEYS: Record<MetricGroup, Record<NodeKind, string[]>> = {
  // Uptime is shown as a value in Node information, not as a graph.
  health: {
    tnode: ['cpu_temperature', 'memory'],
    anode: ['fem1_temperature', 'fem2_temperature'],
    cnode: ['memory'],
    hnode: [],
  },
  customers: {
    tnode: ['subscribers_active'],
    anode: [],
    cnode: [],
    hnode: [],
  },
  cellular: {
    tnode: ['cellular_uplink', 'cellular_downlink'],
    anode: [],
    cnode: [],
    hnode: [],
  },
  backhaul: {
    tnode: ['backhaul_uplink', 'backhaul_downlink', 'backhaul_latency'],
    anode: [],
    cnode: [],
    hnode: [],
  },
  resources: {
    tnode: ['cpu', 'memory', 'disk'],
    anode: ['cpu', 'memory', 'disk'],
    cnode: ['cpu', 'memory', 'disk'],
    hnode: [],
  },
  radio: {
    tnode: ['power'],
    anode: ['pa_power', 'rx_power', 'tx_power'],
    cnode: [],
    hnode: [],
  },
};

const groupKeys = (group: MetricGroup, kind: NodeKind): string[] =>
  GROUP_KEYS[group][kind] ?? [];

/* Left-rail sections per tab. The 'info' card shows the node board; every
 * other card lists its group's KPIs and drives the right-side charts. Mirrors
 * the legacy console, where the left rail changes with the active tab. */
interface SectionDef {
  key: string;
  title: string;
  group?: MetricGroup;
}
const TAB_SECTIONS: Record<string, SectionDef[]> = {
  Overview: [
    { key: 'info', title: 'Node information' },
    { key: 'health', title: 'Node health', group: 'health' },
    { key: 'customers', title: 'Customers', group: 'customers' },
  ],
  Network: [
    { key: 'cellular', title: 'Cellular', group: 'cellular' },
    { key: 'backhaul', title: 'Backhaul', group: 'backhaul' },
  ],
  Resources: [{ key: 'resources', title: 'Resources', group: 'resources' }],
  Radio: [{ key: 'radio', title: 'Radio', group: 'radio' }],
};

/** Hidden fetcher: one batched metricsRange (Day window) for rail KPIs whose
 *  chart isn't currently shown, so every left-rail value still has a source
 *  without a separate latest query. Reports each series' latest upward. */
function RailLatest({
  nodeId,
  keys,
  onLatest,
}: {
  nodeId: string;
  keys: string[];
  onLatest: (key: string, entry: LatestEntry) => void;
}) {
  const [nowSec] = useState(() => Math.floor(Date.now() / 1000));
  const { data } = useMetricsRangeQuery({
    variables: {
      data: { keys, nodeId, from: nowSec - RANGE_SECONDS.Day, to: nowSec },
    },
    skip: keys.length === 0,
  });
  useEffect(() => {
    for (const m of data?.metricsRange.metrics ?? []) {
      onLatest(m.type, seriesLatest(m));
    }
  }, [data, onLatest]);
  return null;
}

/** Uptime has no chart: read the node's system uptime counter through the
 *  instant endpoint. The sanitizer republishes it as com_uptime for the tower
 *  and controller and ctl_uptime for the amplifier. Reported under the
 *  'uptime' rail key so the Node information card reads it like any KPI. */
const UPTIME_KEY: Record<NodeKind, string | null> = {
  tnode: 'com_uptime',
  cnode: 'com_uptime',
  anode: 'ctl_uptime',
  hnode: null,
};

function UptimeLatest({
  nodeId,
  kind,
  onLatest,
}: {
  nodeId: string;
  kind: NodeKind;
  onLatest: (key: string, entry: LatestEntry) => void;
}) {
  const key = UPTIME_KEY[kind];
  const { data } = useMetricsLastQuery({
    variables: { data: { keys: key ? [key] : [], nodeId } },
    skip: !key,
    pollInterval: POLL_LIVE_MS,
  });
  useEffect(() => {
    const m = data?.metricsLast.metrics?.[0];
    if (!m) return;
    onLatest('uptime', {
      value: m.value,
      success: m.success,
      label: m.label,
      unit: m.unit,
      format: m.format,
    });
  }, [data, onLatest]);
  return null;
}

/** Right-panel charts for a metric group — one self-filtering chart per key. */
function GroupCharts({
  nodeId,
  keys,
  off,
  onLatest,
}: {
  nodeId: string;
  keys: string[];
  off: boolean;
  onLatest?: (key: string, entry: LatestEntry) => void;
}) {
  if (keys.length === 0) {
    return (
      <SectionCard title="Metrics">
        <EmptyState
          art="search"
          title="No metrics for this node type"
          sub="This node type doesn't report metrics in this category."
        />
      </SectionCard>
    );
  }
  return (
    <div
      style={{ display: 'flex', flexDirection: 'column', gap: 'var(--uk-gap)' }}
    >
      {keys.map((k) => (
        <MetricChartCard
          key={k}
          nodeId={nodeId}
          metricKey={k}
          off={off}
          onLatest={onLatest}
          hideLegend
        />
      ))}
    </div>
  );
}

/** Restart node — single action, confirmation dialog, then mutation.
 *  Reflects the node's operation-lock so the button stays busy for the whole
 *  async reboot (not just the HTTP call) and disables when another user's
 *  operation holds the lock. */
function RestartAction({
  nodeId,
  name,
  connectivity,
}: {
  nodeId: string;
  name: string;
  connectivity?: string | null;
}) {
  const [open, setOpen] = useState(false);
  const toast = useToast();
  const lock = useNodeOperationStatus(nodeId);
  const op = lock.operation;
  const elapsed = useElapsed(op?.startedAt);

  const blocker = lock.blockingOperation;
  const offline = (connectivity ?? '').toLowerCase() !== 'online';
  const siteBusy = lock.blocked && !lock.busy;
  const busyLabel = `Restarting…${elapsed ? ` (${elapsed})` : ''}`;
  const busyReason = offline
    ? `${name} is offline — it can't be restarted until it reconnects`
    : blocker
      ? `${prettyOpType(blocker.type)} in progress${byWhom(blocker.requestedBy)}`
      : undefined;

  const [restart, { loading }] = useRestartNodeMutation({
    onCompleted: (d) => {
      setOpen(false);
      if (d.restartNode.success) {
        lock.markBusy();
        toast(`Restarting ${name}…`);
      } else {
        toast(`Couldn't restart ${name}`);
      }
      lock.refetch();
    },
    onError: () => {
      setOpen(false);
      toast(`Couldn't restart ${name}`);
      lock.refetch();
    },
  });

  const submit = () => {
    lock.markBusy(); // optimistic — busy immediately, before the first poll
    restart({ variables: { data: { nodeId } } });
  };
  // Guard against firing into a guaranteed conflict if the node turned busy
  // (by someone else) while the confirm dialog was open.
  const submitBlocked = offline || loading || (lock.blocked && !loading);

  return (
    <>
      <ActionButton
        variant="contained"
        startIcon={<RestartAltRounded />}
        sx={{ bgcolor: '#1C1E22', '&:hover': { bgcolor: '#2c2f36' } }}
        onClick={() => setOpen(true)}
        busy={lock.busy}
        busyLabel={busyLabel}
        blocked={offline || siteBusy}
        reason={busyReason}
      >
        Restart node
      </ActionButton>
      {open && (
        <AppModal
          title="Restart node"
          width={440}
          onClose={() => {
            if (!loading) setOpen(false);
          }}
          footer={
            <>
              <Button
                color="inherit"
                sx={{ color: 'var(--uk-ink-3)' }}
                disabled={loading}
                onClick={() => setOpen(false)}
              >
                Cancel
              </Button>
              <Button
                variant="contained"
                startIcon={<RestartAltRounded />}
                disabled={submitBlocked}
                onClick={submit}
              >
                {loading
                  ? 'Restarting…'
                  : lock.blocked
                    ? 'Node is busy'
                    : 'Restart node'}
              </Button>
            </>
          }
        >
          <div
            style={{ fontSize: 14, color: 'var(--uk-ink-2)', lineHeight: 1.55 }}
          >
            This will reboot <b style={{ color: 'var(--uk-ink)' }}>{name}</b>.
            The node will be briefly offline while it restarts, and active
            sessions may be interrupted.
          </div>
        </AppModal>
      )}
    </>
  );
}

export default function NodeDetailScreen({ nodeId }: { nodeId: string }) {
  const router = useRouter();
  const [tab, setTab] = useState('Overview');
  // Which left-rail section is selected (key from TAB_SECTIONS for the tab).
  const [section, setSection] = useState<string>('info');

  // Structural data — node core, site name and sibling nodes — as one
  // composite query (one-shot; no polling).
  const detailResult = useNodeDetailQuery({
    variables: { nodeId },
  });
  const refetch = detailResult.refetch;
  const { data, loading } = heldQuery(detailResult);
  // Latest rail KPI values keyed by metric key. Single source of truth is the
  // metricsRange series (chart for charted keys, a batched Day fetch for the
  // rest) — no separate latest query, so a metric is never fetched twice.
  const [latestByKey, setLatestByKey] = useState<Record<string, LatestEntry>>(
    {},
  );
  const reportLatest = useCallback((key: string, entry: LatestEntry) => {
    setLatestByKey((prev) => {
      const cur = prev[key];
      if (cur && cur.value === entry.value && cur.success === entry.success) {
        return prev; // unchanged — skip to avoid a render loop
      }
      return { ...prev, [key]: entry };
    });
  }, []);

  const view = data?.nodeView;
  const nodeSection = view?.node;
  const softwareSection = view?.software;
  // Sibling nodes power the switcher dropdown.
  const pickerItems = (view?.siblings.nodes ?? []).map((nd) => ({
    id: nd.id,
    label: `${nd.name || nd.id} (${nd.id})`,
    status: '',
  }));
  if (loading) {
    return (
      <div className="page">
        <PageHeader crumb={['Nodes', nodeId]} title={`Node ${nodeId}`} />
        <Skeleton variant="rounded" sx={{ height: 42, mb: 2 }} />
        <Skeleton variant="rounded" sx={{ height: 420 }} />
      </div>
    );
  }
  if (!nodeSection?.node) {
    return (
      <div className="page">
        <PageHeader crumb={['Nodes', nodeId]} title={`Node ${nodeId}`} />
        <div className="card">
          <EmptyState
            art="error"
            title="Couldn't load node"
            sub={nodeSection?.error?.message ?? 'Node not found.'}
            cta="Try again"
            onCta={() => refetch()}
          />
        </div>
      </div>
    );
  }

  const n = toUkamaNode(nodeSection.node, view?.site.site?.name ?? undefined);
  const nodeName = n.name ?? n.serial;
  const off = n.status === 'offline';
  const apps = softwareSection?.softwares?.software ?? [];

  // KPIs are node-type specific (legacy console parity, backend gap #6).
  const kind = nodeKind(nodeSection.node.type);
  // Render straight from series-derived metadata: label, unit, value. Never
  // shows a raw snake_case key — falls back to a humanized key.
  const labelFor = (key: string) => metricLabel(latestByKey[key]?.label, key);
  const fmtKpi = (key: string): string => {
    const e = latestByKey[key];
    if (!e || !e.success) return '—';
    const v = e.format === 'decimal' ? e.value.toFixed(2) : Math.round(e.value);
    const unit = e.unit ?? '';
    if (!unit) return `${v}`;
    return unit === '%' ? `${v}%` : `${v} ${unit}`;
  };
  const fmtUptime = (): string => {
    const e = latestByKey['uptime'];
    if (!e || !e.success) return '—';
    return formatUptime(e.value);
  };
  // KV rows for a metric group (one per node-type key, value or "—").
  const groupRows = (group: MetricGroup) => {
    const keys = groupKeys(group, kind);
    if (keys.length === 0) return <KV k="Metrics" v="—" />;
    return keys.map((k) => <KV key={k} k={labelFor(k)} v={fmtKpi(k)} />);
  };

  // Hide tabs that have no KPIs for this node type. Overview always shows
  // (node info), Software always shows (apps aren't KPI-gated).
  const tabHasKpis = (t: string) =>
    (TAB_SECTIONS[t] ?? []).some(
      (s) => s.group && groupKeys(s.group, kind).length > 0,
    );
  const visibleTabs = TABS.filter(
    (t) => t === 'Overview' || t === 'Software' || tabHasKpis(t),
  );
  const activeTab = visibleTabs.includes(tab) ? tab : 'Overview';

  // The left rail (and its selection) changes with the active tab. Drop any
  // section whose group has no KPIs for this node type (e.g. Customers on
  // controller/amplifier nodes); 'info' has no group and always shows.
  const sections = (TAB_SECTIONS[activeTab] ?? []).filter(
    (s) => !s.group || groupKeys(s.group, kind).length > 0,
  );
  const activeKey = sections.some((s) => s.key === section)
    ? section
    : (sections[0]?.key ?? 'info');
  const activeGroup = sections.find((s) => s.key === activeKey)?.group;

  // Charted keys (active group) get their latest from the chart series; every
  // other rail key (other cards + uptime) is fetched once by the batched
  // RailLatest below. Union by key so nothing is fetched twice.
  const chartedKeys = activeGroup ? groupKeys(activeGroup, kind) : [];
  const showsUptime = sections.some((s) => s.key === 'info');
  const railKeys = Array.from(
    new Set(
      sections.flatMap((s) => (s.group ? groupKeys(s.group, kind) : [])),
    ),
  );
  const nonChartedKeys = railKeys.filter((k) => !chartedKeys.includes(k));

  return (
    <div className="page">
      <RailLatest
        nodeId={n.id}
        keys={nonChartedKeys}
        onLatest={reportLatest}
      />
      {showsUptime && (
        <UptimeLatest nodeId={n.id} kind={kind} onLatest={reportLatest} />
      )}
      <PageHeader
        crumb={['Nodes', n.serial]}
        title={
          <span
            style={{ display: 'inline-flex', alignItems: 'center', gap: 10 }}
          >
            <ConnectivityDot connectivity={n.connectivity} />
            {nodeName}
          </span>
        }
        onBack={() => router.push('/network/nodes')}
        actions={
          <RestartAction
            nodeId={n.id}
            name={nodeName}
            connectivity={n.connectivity}
          />
        }
      />

      <div className="detail-subrow">
        <DetailPicker
          value={{ id: n.id, label: `${nodeName} (${n.id})`, status: n.status }}
          items={
            pickerItems.length > 0
              ? pickerItems
              : [{ id: n.id, label: `${nodeName} (${n.id})`, status: n.status }]
          }
          onPick={(it) => router.push(`/network/nodes/${it.id}`)}
        />
        <StateChip state={n.state} />
      </div>

      <AppTabs
        tabs={visibleTabs}
        value={activeTab}
        onChange={setTab}
        scrollable
      />

      {activeTab === 'Software' ? (
        <NodeApps
          apps={apps}
          error={!!softwareSection?.error}
          nodeId={nodeId}
          connectivity={n.connectivity}
          state={n.state}
        />
      ) : (
        <div className="detail-grid">
          <div
            style={{
              display: 'flex',
              flexDirection: 'column',
              gap: 'var(--uk-gap)',
            }}
          >
            {sections.map((s) => (
              <SectionCard
                key={s.key}
                title={s.title}
                selectable
                active={activeKey === s.key}
                onClick={() => setSection(s.key)}
              >
                {s.key === 'info' ? (
                  <>
                    <KV k="Model type" v={n.type} />
                    <KV k="Serial #" v={n.serial} />
                    <KV k="Site" v={n.site} />
                    <KV k={labelFor('uptime')} v={fmtUptime()} />
                  </>
                ) : (
                  groupRows(s.group as MetricGroup)
                )}
              </SectionCard>
            ))}
          </div>

          <div style={{ minWidth: 0 }}>
            {activeKey === 'info' ? (
              <SectionCard
                title="Node hardware"
                right={
                  <span style={{ fontSize: 12, color: 'var(--uk-ink-3)' }}>
                    {n.type}
                  </span>
                }
              >
                <div
                  style={{
                    position: 'relative',
                    height: 440,
                    display: 'flex',
                    alignItems: 'center',
                    justifyContent: 'center',
                    padding: '12px 0',
                  }}
                >
                  <Image
                    src={nodeImage(nodeSection.node.type)}
                    alt={n.type}
                    fill
                    priority
                    sizes="(max-width: 900px) 100vw, 420px"
                    style={{ objectFit: 'contain' }}
                  />
                </div>
              </SectionCard>
            ) : (
              <GroupCharts
                nodeId={n.id}
                keys={activeGroup ? groupKeys(activeGroup, kind) : []}
                off={off}
                onLatest={reportLatest}
              />
            )}
          </div>
        </div>
      )}
    </div>
  );
}

/** Software tab — node apps as a card grid (legacy NodeSoftwareTab). */
/** Presentable label + colour for each backend SoftwareStatusType. */
type SoftwareStatus =
  | 'up_to_date'
  | 'update_available'
  | 'update_in_progress'
  | 'update_failed'
  | 'unknown';

const SOFTWARE_STATUS_META: Record<
  SoftwareStatus,
  { label: string; color: string }
> = {
  up_to_date: { label: 'Up to date', color: 'var(--uk-success)' },
  update_available: { label: 'Update available', color: 'var(--uk-ac-dark)' },
  update_in_progress: { label: 'Updating…', color: 'var(--uk-ac-dark)' },
  update_failed: { label: 'Update failed', color: 'var(--uk-error)' },
  unknown: { label: 'Status unknown', color: 'var(--uk-ink-3)' },
};

export const softwareStatusMeta = (status: string) =>
  SOFTWARE_STATUS_META[status as SoftwareStatus] ??
  SOFTWARE_STATUS_META.unknown;

function SoftwareStatusIcon({ status }: { status: string }) {
  const sx = { fontSize: 18, color: softwareStatusMeta(status).color };
  switch (status) {
    case 'up_to_date':
      return <CheckCircleRounded sx={sx} />;
    case 'update_available':
      return <SystemUpdateAltRounded sx={sx} />;
    case 'update_in_progress':
      return <CircularProgress size={15} sx={{ color: 'var(--uk-ac-dark)' }} />;
    case 'update_failed':
      return <ErrorRounded sx={sx} />;
    default:
      return <HelpRounded sx={sx} />;
  }
}

/** Humanize a byte count (e.g. 204800 → "200 KB"). */
const humanBytes = (n?: number | null): string => {
  if (n == null) return '—';
  const units = ['B', 'KB', 'MB', 'GB', 'TB'];
  let v = n;
  let i = 0;
  while (v >= 1024 && i < units.length - 1) {
    v /= 1024;
    i += 1;
  }
  return `${v.toFixed(i > 0 && v < 100 ? 1 : 0)} ${units[i]}`;
};

function ResourceRow({ label, value }: { label: string; value: string }) {
  return (
    <div
      style={{
        display: 'flex',
        justifyContent: 'space-between',
        gap: 16,
        padding: '10px 0',
        borderBottom: '1px solid var(--uk-line-soft)',
      }}
    >
      <span style={{ fontSize: 13, color: 'var(--uk-ink-3)' }}>{label}</span>
      <span className="tnum" style={{ fontSize: 13, fontWeight: 600 }}>
        {value}
      </span>
    </div>
  );
}

/**
 * App detail dialog — fetches the node's runtime resource usage for a single
 * app (getApps with nodeId + appName) and renders CPU / memory / disk I/O.
 */
function AppResourceDialog({
  nodeId,
  appName,
  onClose,
}: {
  nodeId: string;
  appName: string;
  onClose: () => void;
}) {
  const { data, loading, error } = useGetAppsQuery({
    variables: { data: { nodeId, appName } },
    fetchPolicy: 'network-only',
  });
  const app = data?.getApps?.apps?.[0];
  const res = app?.resource;
  return (
    <AppModal
      title={appName}
      width={460}
      onClose={onClose}
      footer={
        <Button
          color="inherit"
          sx={{ color: 'var(--uk-ink-3)' }}
          onClick={onClose}
        >
          Close
        </Button>
      }
    >
      {loading ? (
        <div style={{ display: 'flex', justifyContent: 'center', padding: 28 }}>
          <CircularProgress size={22} />
        </div>
      ) : error || !app ? (
        <div
          style={{ fontSize: 13.5, color: 'var(--uk-ink-3)', padding: '8px 0' }}
        >
          {error
            ? "Couldn't load app resources."
            : 'No resource data for this app.'}
        </div>
      ) : (
        <div>
          <div style={{ display: 'flex', gap: 8, marginBottom: 10 }}>
            <span style={{ fontSize: 12.5, color: 'var(--uk-ink-2)' }}>
              {app.version}
              {app.tag && app.tag !== app.version ? ` · ${app.tag}` : ''}
            </span>
            <span
              style={{
                fontSize: 12,
                fontWeight: 600,
                textTransform: 'capitalize',
                color:
                  app.status === 'running'
                    ? 'var(--uk-success)'
                    : 'var(--uk-ink-2)',
              }}
            >
              {app.status}
            </span>
          </div>
          <ResourceRow
            label="CPU"
            value={res ? `${res.cpuPercent.toFixed(1)}%` : '—'}
          />
          <ResourceRow
            label="Memory (RSS)"
            value={res ? humanBytes(res.memoryRssKb * 1024) : '—'}
          />
          <ResourceRow
            label="Disk read"
            value={res ? humanBytes(res.diskReadBytes) : '—'}
          />
          <ResourceRow
            label="Disk write"
            value={res ? humanBytes(res.diskWriteBytes) : '—'}
          />
        </div>
      )}
    </AppModal>
  );
}

const UPDATE_POLL_MS = 10_000;

function NodeApps({
  apps,
  error,
  nodeId,
  connectivity,
  state,
}: {
  apps: {
    name: string;
    status: string;
    currentVersion: string;
    desiredVersion: string;
    releaseDate: string;
  }[];
  error: boolean;
  nodeId: string;
  connectivity?: string | null;
  state?: string;
}) {
  const toast = useToast();
  const lock = useNodeOperationStatus(nodeId);
  const op = lock.operation;
  const elapsed = useElapsed(
    op?.type.toLowerCase() === 'updatesoftware' ? op.startedAt : undefined,
  );
  const client = useApolloClient();
  const updateRunning = apps.some((a) => a.status === 'update_in_progress');
  const wasRunning = useRef(false);
  useEffect(() => {
    if (!updateRunning) {
      if (wasRunning.current) {
        client.refetchQueries({ include: ['TopBarAlerts'] });
      }
      wasRunning.current = false;
      return;
    }
    wasRunning.current = true;
    const id = setInterval(() => {
      if (document.visibilityState !== 'hidden') {
        client.refetchQueries({ include: ['NodeDetail'] });
      }
    }, UPDATE_POLL_MS);
    return () => clearInterval(id);
  }, [updateRunning, client]);
  const offline = (connectivity ?? '').toLowerCase() !== 'online';
  const stateBlocked = !canUpdateInState(state);
  const updateBlockedReason = offline
    ? "Node is offline — software can't be updated until it reconnects"
    : lock.blocked
      ? `${prettyOpType(lock.blockingOperation?.type)} in progress${byWhom(lock.blockingOperation?.requestedBy)}`
      : stateBlocked
        ? `Node is ${nodeStateLabel(state)}. Software can be updated once it is Ready, Operational or Faulty`
        : undefined;
  const [updatingName, setUpdatingName] = useState<string | null>(null);
  const [selectedApp, setSelectedApp] = useState<string | null>(null);
  const [confirmApp, setConfirmApp] = useState<{
    name: string;
    current: string;
    target: string;
  } | null>(null);
  const updateDisabled =
    updatingName !== null || offline || lock.blocked || stateBlocked;
  const [updateSoftware] = useUpdateSoftwareMutation({
    refetchQueries: ['NodeDetail'],
    awaitRefetchQueries: true,
  });

  const runUpdate = async (name: string, tag: string) => {
    setUpdatingName(name);
    try {
      await updateSoftware({ variables: { data: { name, nodeId, tag } } });
      toast(`Updating ${name} → ${tag}`);
    } catch {
      toast(`Couldn't update ${name}`);
    } finally {
      setUpdatingName(null);
      lock.refetch(); // the lock holds the update's start time
    }
  };

  if (error) {
    return (
      <div className="card">
        <EmptyState
          art="error"
          title="Couldn't load apps"
          sub="The software service didn't respond."
        />
      </div>
    );
  }
  if (apps.length === 0) {
    return (
      <div className="card">
        <EmptyState
          art="search"
          title="No apps"
          sub="This node isn't reporting any installed apps."
        />
      </div>
    );
  }
  return (
    <SectionCard title="Node apps" count={apps.length}>
      <div className="apps-grid">
        {apps.map((app) => {
          const meta = softwareStatusMeta(app.status);
          // In-flight either optimistically (this card was just clicked) or per
          // the freshly-fetched backend status.
          const inProgress =
            app.status === 'update_in_progress' || updatingName === app.name;
          const canUpdate =
            !inProgress &&
            (app.status === 'update_available' ||
              app.status === 'update_failed');
          const showTarget =
            (app.status === 'update_available' ||
              app.status === 'update_failed') &&
            !!app.desiredVersion;
          return (
            <div
              key={app.name}
              className="app-card app-card-clickable"
              role="button"
              tabIndex={0}
              aria-label={`View ${app.name} resources`}
              onClick={() => setSelectedApp(app.name)}
              onKeyDown={(e) => {
                if (e.key === 'Enter' || e.key === ' ') {
                  e.preventDefault();
                  setSelectedApp(app.name);
                }
              }}
            >
              <div
                style={{
                  display: 'flex',
                  alignItems: 'center',
                  gap: 8,
                  marginBottom: 6,
                }}
              >
                <SoftwareStatusIcon
                  status={inProgress ? 'update_in_progress' : app.status}
                />
                <span style={{ fontWeight: 600, textTransform: 'capitalize' }}>
                  {app.name}
                </span>
              </div>
              <div style={{ fontSize: 12.5, color: 'var(--uk-ink-2)' }}>
                Version:{' '}
                <span className="tnum">{app.currentVersion || '—'}</span>
              </div>
              {app.releaseDate && (
                <div
                  style={{
                    fontSize: 12,
                    color: 'var(--uk-ink-3)',
                    marginTop: 2,
                  }}
                >
                  Released {formatDate(app.releaseDate)}
                </div>
              )}
              <div
                style={{
                  marginTop: 10,
                  display: 'flex',
                  flexDirection: 'column',
                  alignItems: 'flex-start',
                  gap: 8,
                }}
              >
                <span
                  style={{
                    fontSize: 12.5,
                    fontWeight: app.status === 'up_to_date' ? 400 : 600,
                    color: inProgress ? 'var(--uk-ac-dark)' : meta.color,
                  }}
                >
                  {inProgress
                    ? `Updating…${elapsed ? ` (${elapsed})` : ''}`
                    : meta.label}
                  {showTarget ? ` → ${app.desiredVersion}` : ''}
                </span>
                {canUpdate && (
                  <Button
                    size="small"
                    variant="contained"
                    disabled={updateDisabled}
                    title={updateBlockedReason}
                    onClick={(e) => {
                      e.stopPropagation(); // don't open the resource dialog
                      setConfirmApp({
                        name: app.name,
                        current: app.currentVersion,
                        target: app.desiredVersion,
                      });
                    }}
                  >
                    {app.status === 'update_failed'
                      ? 'Retry update'
                      : 'Update Now'}
                  </Button>
                )}
              </div>
            </div>
          );
        })}
      </div>
      {selectedApp && (
        <AppResourceDialog
          nodeId={nodeId}
          appName={selectedApp}
          onClose={() => setSelectedApp(null)}
        />
      )}
      {confirmApp && (
        <AppModal
          title={`Update ${confirmApp.name}`}
          width={440}
          onClose={() => setConfirmApp(null)}
          footer={
            <>
              <Button
                color="inherit"
                sx={{ color: 'var(--uk-ink-3)' }}
                onClick={() => setConfirmApp(null)}
              >
                Cancel
              </Button>
              <Button
                variant="contained"
                disabled={updateDisabled}
                title={updateBlockedReason}
                onClick={() => {
                  setConfirmApp(null);
                  runUpdate(confirmApp.name, confirmApp.target);
                }}
              >
                Update now
              </Button>
            </>
          }
        >
          <div
            style={{ fontSize: 14, color: 'var(--uk-ink-2)', lineHeight: 1.55 }}
          >
            This will update{' '}
            <b style={{ color: 'var(--uk-ink)' }}>{confirmApp.name}</b> on this
            node from {confirmApp.current || '—'} to {confirmApp.target}. The
            app is down while it updates.
          </div>
        </AppModal>
      )}
    </SectionCard>
  );
}
