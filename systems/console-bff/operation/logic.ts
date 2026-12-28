/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/**
 * Pure, framework-free aggregation logic for operation-lock status.
 *
 * Kept separate from the resolvers so it can be unit-tested without a
 * GraphQL context or network. All functions are stateless and take an
 * injectable `now` for deterministic tests.
 */
import { NODE_CONNECTIVITY, NODE_TYPE } from "../common/enums";
import {
  NodeOperationStatusDto,
  OperationDto,
  ResourceLockDto,
  SiteActionsDto,
} from "./resolvers/types";

/** Operation lifecycle states that mean the lock is (or is about to be) free. */
const TERMINAL_STATUSES = new Set([
  "success",
  "failed",
  "timeout",
  "cancelled",
]);

/** The operation system always keys locks as `node:<NODE_ID>`. */
export const nodeResourceKey = (nodeId: string): string => `node:${nodeId}`;

const isTerminal = (op?: OperationDto): boolean =>
  !!op && TERMINAL_STATUSES.has(op.status?.toLowerCase());

/**
 * Reports lease expiry only. The manager still holds the lock until
 * completion or its sweeper releases it; expiry alone does not free it.
 */
export const leaseExpired = (
  op: OperationDto | undefined,
  now: number
): boolean => {
  if (!op?.leaseExpiresAt) return false;
  const t = Date.parse(op.leaseExpiresAt);
  return Number.isFinite(t) && t <= now;
};

/** A node is busy while the manager holds its non-terminal operation lock. */
export const isLockBusy = (
  lock: ResourceLockDto | undefined,
  now: number = Date.now()
): boolean => {
  // Preserve the clock argument for callers; lock release is authoritative.
  void now;
  if (!lock || !lock.locked) return false;
  const op = lock.operation;
  if (isTerminal(op)) return false;
  return true;
};

/** The operation to surface for a node — only when genuinely busy. */
export const activeOperation = (
  lock: ResourceLockDto | undefined,
  now: number = Date.now()
): OperationDto | undefined =>
  isLockBusy(lock, now) ? lock?.operation : undefined;

/** A per-request read result for one node (lock resolved, or read failed). */
export interface NodeLockRead {
  id: string;
  type?: NODE_TYPE;
  connectivity?: string;
  lock?: ResourceLockDto;
  /** True when the lock read failed — fail-open (treated as not busy). */
  failed?: boolean;
}

export type NodeLockStatus = Omit<
  NodeOperationStatusDto,
  "blocked" | "blockingOperation"
>;

export interface SiteNodeStatus extends NodeLockStatus {
  connectivity?: string;
}

export const withBlocking = <T extends NodeLockStatus>(
  node: T,
  siteNodes: NodeLockStatus[]
): T & Pick<NodeOperationStatusDto, "blocked" | "blockingOperation"> => {
  const blocker = node.busy ? node : siteNodes.find(s => s.busy);
  return {
    ...node,
    blocked: !!blocker,
    blockingOperation: blocker?.operation,
  };
};

export const toNodeStatus = (
  n: NodeLockRead,
  now: number = Date.now()
): SiteNodeStatus => ({
  nodeId: n.id,
  type: n.type,
  connectivity: n.connectivity,
  busy: n.failed ? false : isLockBusy(n.lock, now),
  operation: n.failed ? undefined : activeOperation(n.lock, now),
});

const OP_LABELS: Record<string, string> = {
  restartnode: "Restart",
  restartsite: "Site restart",
  togglerf: "RF change",
  togglerfstatus: "RF change",
  toggleservice: "Service change",
  updatesoftware: "Software update",
};

/** Short, human label for an operation type; falls back to the raw type. */
export const prettyOpType = (type?: string): string => {
  if (!type) return "An operation";
  return OP_LABELS[type.toLowerCase()] ?? type;
};

const SCOPE_LABELS: Record<string, string> = {
  network: "Network",
  site: "Site",
};

export const scopedOpType = (op?: OperationDto): string => {
  const label = prettyOpType(op?.type);
  const scope = SCOPE_LABELS[op?.scopeKey?.split(":")[0] ?? ""];
  if (!scope) return label;
  return `${scope} ${label.replace(/^[A-Z](?=[a-z])/, c => c.toLowerCase())}`;
};

/** Reason string for a disabled action, derived from the blocking op. */
export const busyReason = (op?: OperationDto): string => {
  const who = op?.requestedBy ? ` by ${op.requestedBy}` : "";
  return `${scopedOpType(op)} in progress${who}`;
};

/**
 * Per-action availability for the site page. Every action is refused while
 * any node of the site is busy; connectivity is checked per action:
 *  - restartSite needs every node online
 *  - rf          needs the amplifier, tower and controller nodes online
 *  - service     needs the tower and controller nodes online
 */
export const buildSiteActions = (
  statuses: SiteNodeStatus[]
): SiteActionsDto => {
  const tower = statuses.find(s => s.type === NODE_TYPE.tnode);
  const amp = statuses.find(s => s.type === NODE_TYPE.anode);
  const controllers = statuses.filter(s => s.type === NODE_TYPE.cnode);
  const busy = statuses.find(s => s.busy);

  const unavailableReason = (nodes: SiteNodeStatus[]): string | undefined => {
    if (busy) return busyReason(busy.operation);
    const notOnline = nodes.find(
      n =>
        n.connectivity?.trim().toLowerCase() !==
        NODE_CONNECTIVITY.Online.toLowerCase()
    );
    if (notOnline) return `Node ${notOnline.nodeId} is not online`;
    return undefined;
  };

  const restartReason = statuses.length
    ? unavailableReason(statuses)
    : "No nodes on this site";
  const restartSite: SiteActionsDto["restartSite"] = restartReason
    ? { available: false, reason: restartReason }
    : { available: true };

  const roleAction = (
    required: [SiteNodeStatus | undefined, string][]
  ): SiteActionsDto["rf"] => {
    const nodes: SiteNodeStatus[] = [];
    for (const [node, missingReason] of required) {
      if (!node) return { available: false, reason: missingReason };
      nodes.push(node);
    }
    const reason = unavailableReason([...nodes, ...controllers]);
    if (reason) return { available: false, reason };
    return { available: true };
  };

  return {
    restartSite,
    rf: roleAction([
      [amp, "No amplifier node on this site"],
      [tower, "No tower node on this site"],
    ]),
    service: roleAction([[tower, "No tower node on this site"]]),
  };
};
