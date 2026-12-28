/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
import { NODE_CONNECTIVITY, NODE_TYPE } from "../common/enums";
import { mapResourceLock } from "./datasource/mapper";
import {
  NodeLockStatus,
  SiteNodeStatus,
  buildSiteActions,
  busyReason,
  isLockBusy,
  leaseExpired,
  nodeResourceKey,
  toNodeStatus,
  withBlocking,
} from "./logic";
import { OperationDto, ResourceLockDto } from "./resolvers/types";

const NOW = Date.parse("2026-07-06T12:00:00Z");

const op = (over: Partial<OperationDto> = {}): OperationDto => ({
  id: "op-1",
  type: "RestartNode",
  system: "node",
  status: "running",
  fencingToken: 1,
  resourceKey: "node:n1",
  requestedBy: "alan",
  leaseExpiresAt: new Date(NOW + 60_000).toISOString(),
  ...over,
});

const lock = (over: Partial<ResourceLockDto> = {}): ResourceLockDto => ({
  locked: true,
  operation: op(),
  ...over,
});

const status = (over: Partial<SiteNodeStatus>): SiteNodeStatus => ({
  nodeId: "n",
  busy: false,
  connectivity: NODE_CONNECTIVITY.Online,
  ...over,
});

describe("nodeResourceKey", () => {
  it("prefixes with node:", () => {
    expect(nodeResourceKey("uk-123")).toBe("node:uk-123");
  });
});

describe("isLockBusy", () => {
  it("false when not locked or missing", () => {
    expect(isLockBusy(undefined, NOW)).toBe(false);
    expect(isLockBusy({ locked: false }, NOW)).toBe(false);
  });
  it("true when locked with a live non-terminal op", () => {
    expect(isLockBusy(lock(), NOW)).toBe(true);
  });
  it("false when op is terminal (any case)", () => {
    expect(
      isLockBusy(lock({ operation: op({ status: "SUCCESS" }) }), NOW)
    ).toBe(false);
    expect(isLockBusy(lock({ operation: op({ status: "failed" }) }), NOW)).toBe(
      false
    );
  });
  it("true when lease expired but the manager has not released the lock", () => {
    const expired = op({ leaseExpiresAt: new Date(NOW - 1000).toISOString() });
    expect(isLockBusy(lock({ operation: expired }), NOW)).toBe(true);
  });
});

describe("leaseExpired", () => {
  it("false when no lease provided", () => {
    expect(leaseExpired(op({ leaseExpiresAt: undefined }), NOW)).toBe(false);
  });
  it("true only once the lease timestamp has passed", () => {
    expect(
      leaseExpired(op({ leaseExpiresAt: new Date(NOW + 1).toISOString() }), NOW)
    ).toBe(false);
    expect(
      leaseExpired(op({ leaseExpiresAt: new Date(NOW - 1).toISOString() }), NOW)
    ).toBe(true);
  });
});

describe("busyReason", () => {
  it.each([
    ["network:n1", "UpdateSoftware", "Network software update"],
    ["site:s1", "UpdateSoftware", "Site software update"],
    ["network:n1", "ToggleRF", "Network RF change"],
    [undefined, "UpdateSoftware", "Software update"],
    ["other:x", "UpdateSoftware", "Software update"],
  ])("scope %s on %s reads as %s", (scopeKey, type, label) => {
    expect(busyReason(op({ scopeKey, type }))).toBe(
      `${label} in progress by alan`
    );
  });
});

describe("mapResourceLock", () => {
  it("carries the scope key", () => {
    const rest = {
      id: "op-1",
      type: "UpdateSoftware",
      system: "node",
      status: "RUNNING",
      fencing_token: 1,
      resource_key: "node:n1",
    };
    expect(
      mapResourceLock({
        locked: true,
        operation: { ...rest, scope_key: "network:n1" },
      }).operation?.scopeKey
    ).toBe("network:n1");
    expect(
      mapResourceLock({ locked: true, operation: rest }).operation?.scopeKey
    ).toBeUndefined();
  });
});

describe("toNodeStatus", () => {
  it("failed read fails open (idle, no op)", () => {
    const s = toNodeStatus(
      { id: "n1", type: NODE_TYPE.tnode, failed: true },
      NOW
    );
    expect(s).toEqual({
      nodeId: "n1",
      type: NODE_TYPE.tnode,
      connectivity: undefined,
      busy: false,
      operation: undefined,
    });
  });
  it("busy node surfaces its operation", () => {
    const s = toNodeStatus(
      { id: "n1", type: NODE_TYPE.anode, lock: lock() },
      NOW
    );
    expect(s.busy).toBe(true);
    expect(s.operation?.id).toBe("op-1");
  });
});

describe("buildSiteActions — independent async release", () => {
  it("keeps service unavailable after lease expiry until the manager releases it", () => {
    const expired = op({ leaseExpiresAt: new Date(NOW - 1000).toISOString() });
    const tower = toNodeStatus(
      {
        id: "t",
        type: NODE_TYPE.tnode,
        lock: lock({ operation: expired }),
        connectivity: NODE_CONNECTIVITY.Online,
      },
      NOW
    );
    const amp = status({ nodeId: "a", type: NODE_TYPE.anode });
    const waiting = buildSiteActions([tower, amp]);

    expect(tower.operation?.id).toBe(expired.id);
    expect(waiting.service.available).toBe(false);
    expect(waiting.restartSite.available).toBe(false);
    expect(waiting.rf.available).toBe(false);

    const released = toNodeStatus(
      {
        id: "t",
        type: NODE_TYPE.tnode,
        lock: { locked: false },
        connectivity: NODE_CONNECTIVITY.Online,
      },
      NOW
    );
    const ready = buildSiteActions([released, amp]);
    expect(released.operation).toBe(undefined);
    expect(ready.service.available).toBe(true);
    expect(ready.restartSite.available).toBe(true);
    expect(ready.rf.available).toBe(true);
  });

  it("all idle → everything available", () => {
    const a = buildSiteActions([
      status({ nodeId: "t", type: NODE_TYPE.tnode }),
      status({ nodeId: "a", type: NODE_TYPE.anode }),
    ]);
    expect(a.restartSite.available).toBe(true);
    expect(a.rf.available).toBe(true);
    expect(a.service.available).toBe(true);
  });

  it("amplifier busy → service, RF and restartSite locked", () => {
    const a = buildSiteActions([
      status({ nodeId: "t", type: NODE_TYPE.tnode }),
      status({
        nodeId: "a",
        type: NODE_TYPE.anode,
        busy: true,
        operation: op({ type: "ToggleRF", requestedBy: "sam" }),
      }),
    ]);
    expect(a.rf.available).toBe(false);
    expect(a.rf.reason).toContain("sam");
    expect(a.restartSite.available).toBe(false);
    expect(a.service.available).toBe(false);
    expect(a.service.reason).toContain("sam");
  });

  it("busy node of another type → every action locked", () => {
    const a = buildSiteActions([
      status({ nodeId: "t", type: NODE_TYPE.tnode }),
      status({ nodeId: "a", type: NODE_TYPE.anode }),
      status({
        nodeId: "x",
        busy: true,
        operation: op({ type: "UpdateSoftware", requestedBy: "kim" }),
      }),
    ]);
    for (const action of [a.restartSite, a.rf, a.service]) {
      expect(action.available).toBe(false);
      expect(action.reason).toBe("Software update in progress by kim");
    }
  });

  it("a busy node is reported before an offline one", () => {
    const a = buildSiteActions([
      status({
        nodeId: "t",
        type: NODE_TYPE.tnode,
        connectivity: NODE_CONNECTIVITY.Offline,
      }),
      status({
        nodeId: "a",
        type: NODE_TYPE.anode,
        busy: true,
        operation: op({ requestedBy: "sam" }),
      }),
    ]);
    expect(a.service.reason).toBe("Restart in progress by sam");
  });

  it("tower busy → service, RF and restartSite locked", () => {
    const a = buildSiteActions([
      status({
        nodeId: "t",
        type: NODE_TYPE.tnode,
        busy: true,
        operation: op({ type: "ToggleService" }),
      }),
      status({ nodeId: "a", type: NODE_TYPE.anode }),
    ]);
    expect(a.service.available).toBe(false);
    expect(a.rf.available).toBe(false);
    expect(a.rf.reason).toContain("Service change in progress");
    expect(a.restartSite.available).toBe(false);
  });

  it("missing role node → action unavailable with a clear reason", () => {
    const a = buildSiteActions([
      status({ nodeId: "t", type: NODE_TYPE.tnode }),
    ]);
    expect(a.rf.available).toBe(false);
    expect(a.rf.reason).toBe("No amplifier node on this site");
  });

  it("missing tower → RF and service unavailable", () => {
    const a = buildSiteActions([
      status({ nodeId: "a", type: NODE_TYPE.anode }),
    ]);
    expect(a.rf.available).toBe(false);
    expect(a.rf.reason).toBe("No tower node on this site");
    expect(a.service.available).toBe(false);
    expect(a.service.reason).toBe("No tower node on this site");
  });
});

describe("buildSiteActions — connectivity and controller dependencies", () => {
  const site = (): SiteNodeStatus[] => [
    status({ nodeId: "t", type: NODE_TYPE.tnode }),
    status({ nodeId: "a", type: NODE_TYPE.anode }),
    status({ nodeId: "c", type: NODE_TYPE.cnode }),
  ];

  const expectBlocked = (actions: ReturnType<typeof buildSiteActions>) => {
    for (const action of [actions.restartSite, actions.rf, actions.service]) {
      expect(action.available).toBe(false);
      expect(action.reason?.trim().length).toBeGreaterThan(0);
    }
  };

  it("all offline and unlocked disables every action with a reason", () => {
    const nodes = site().map(n => ({
      ...n,
      connectivity: NODE_CONNECTIVITY.Offline,
    }));
    expectBlocked(buildSiteActions(nodes));
  });

  it("offline amplifier blocks RF and restart, but leaves service available", () => {
    const nodes = site();
    nodes[1].connectivity = NODE_CONNECTIVITY.Offline;
    const actions = buildSiteActions(nodes);
    expect(actions.restartSite.available).toBe(false);
    expect(actions.rf.available).toBe(false);
    expect(actions.rf.reason).toContain("Node a ");
    expect(actions.service.available).toBe(true);
  });

  it("offline tower blocks service, RF and restart", () => {
    const nodes = site();
    nodes[0].connectivity = NODE_CONNECTIVITY.Offline;
    const actions = buildSiteActions(nodes);
    expect(actions.restartSite.available).toBe(false);
    expect(actions.service.available).toBe(false);
    expect(actions.service.reason).toContain("Node t ");
    expect(actions.rf.available).toBe(false);
    expect(actions.rf.reason).toContain("Node t ");
  });

  it("offline controller disables every action with a reason", () => {
    const nodes = site();
    nodes[2].connectivity = NODE_CONNECTIVITY.Offline;
    expectBlocked(buildSiteActions(nodes));
  });

  it("unknown or missing connectivity never enables an action", () => {
    for (const connectivity of [NODE_CONNECTIVITY.Unknown, undefined, ""]) {
      expectBlocked(
        buildSiteActions(site().map(n => ({ ...n, connectivity })))
      );
    }
  });

  it("busy controller disables all actions until its lock clears", () => {
    const nodes = site();
    nodes[2].busy = true;
    nodes[2].operation = op({ type: "RestartNode", requestedBy: "sam" });
    const busy = buildSiteActions(nodes);
    expectBlocked(busy);
    expect(busy.rf.reason).toContain("sam");
    expect(busy.service.reason).toContain("sam");

    nodes[2].busy = false;
    nodes[2].operation = undefined;
    const ready = buildSiteActions(nodes);
    expect(ready).toEqual({
      restartSite: { available: true },
      rf: { available: true },
      service: { available: true },
    });
  });

  it("clearing a lock while still offline does not enable actions", () => {
    const nodes = site();
    nodes[2] = toNodeStatus(
      {
        id: "c",
        type: NODE_TYPE.cnode,
        connectivity: NODE_CONNECTIVITY.Offline,
        lock: { locked: false },
      },
      NOW
    );
    expectBlocked(buildSiteActions(nodes));
    nodes[2].connectivity = NODE_CONNECTIVITY.Online;
    const ready = buildSiteActions(nodes);
    expect(ready.restartSite.available).toBe(true);
    expect(ready.rf.available).toBe(true);
    expect(ready.service.available).toBe(true);
  });

  it("failed lock reads preserve connectivity and existing fail-open behavior", () => {
    const nodes = site().map(n =>
      toNodeStatus(
        {
          id: n.nodeId,
          type: n.type,
          connectivity: NODE_CONNECTIVITY.Offline,
          failed: true,
        },
        NOW
      )
    );
    expectBlocked(buildSiteActions(nodes));
    const ready = buildSiteActions(
      nodes.map(n => ({
        ...n,
        connectivity: NODE_CONNECTIVITY.Online,
      }))
    );
    expect(ready.restartSite.available).toBe(true);
    expect(ready.rf.available).toBe(true);
    expect(ready.service.available).toBe(true);
  });

  it("an empty node list disables every action with a reason", () => {
    expectBlocked(buildSiteActions([]));
  });

  it("checks every controller, even if an earlier controller is idle", () => {
    const nodes = site();
    nodes.push(
      status({
        nodeId: "c2",
        type: NODE_TYPE.cnode,
        busy: true,
        operation: op(),
      })
    );
    expectBlocked(buildSiteActions(nodes));
  });
});

describe("withBlocking", () => {
  const idle = (nodeId: string): NodeLockStatus => ({ nodeId, busy: false });
  const busy = (nodeId: string, requestedBy: string): NodeLockStatus => ({
    nodeId,
    busy: true,
    operation: op({ requestedBy }),
  });

  it("idle node on an idle site is not blocked", () => {
    expect(withBlocking(idle("t"), [idle("a"), idle("c")])).toEqual({
      nodeId: "t",
      busy: false,
      blocked: false,
      blockingOperation: undefined,
    });
  });

  it("busy node is blocked by its own operation", () => {
    const b = withBlocking(busy("t", "own"), [busy("c", "sibling")]);
    expect(b.blocked).toBe(true);
    expect(b.blockingOperation?.requestedBy).toBe("own");
  });

  it("idle node is blocked by a busy site node", () => {
    const b = withBlocking(idle("t"), [idle("a"), busy("c", "sam")]);
    expect(b.busy).toBe(false);
    expect(b.operation).toBe(undefined);
    expect(b.blocked).toBe(true);
    expect(b.blockingOperation?.requestedBy).toBe("sam");
  });

  it("keeps the node's own fields", () => {
    const node = status({ nodeId: "t", type: NODE_TYPE.tnode });
    expect(withBlocking(node, [node])).toMatchObject({
      nodeId: "t",
      type: NODE_TYPE.tnode,
      connectivity: NODE_CONNECTIVITY.Online,
      blocked: false,
    });
  });
});
