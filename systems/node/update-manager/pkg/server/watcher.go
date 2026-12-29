/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"context"
	"errors"
	"strings"
	"sync"
	"time"

	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/node/update-manager/pkg/client"
	"github.com/ukama/ukama/systems/node/update-manager/pkg/db"

	log "github.com/sirupsen/logrus"
	upb "github.com/ukama/ukama/systems/common/pb/gen/ukama"
	copr "github.com/ukama/ukama/systems/common/rest/client/operation"
	creg "github.com/ukama/ukama/systems/common/rest/client/registry"
)

type UpdaterConfig struct {
	WatchInterval time.Duration
	LockRetry     time.Duration
	StatusPoll    time.Duration
	LockHold      time.Duration
}

type Updater struct {
	windows  db.WindowRepo
	runs     db.RunRepo
	nodes    creg.NodeClient
	locks    copr.ManagerClient
	software client.Software
	conf     UpdaterConfig
	now      func() time.Time
	launch   func(ctx context.Context, run *db.Run)

	mu    sync.Mutex
	alive map[uuid.UUID]struct{}
}

func NewUpdater(windows db.WindowRepo, runs db.RunRepo, nodes creg.NodeClient,
	locks copr.ManagerClient, software client.Software, conf UpdaterConfig) *Updater {
	u := &Updater{
		windows:  windows,
		runs:     runs,
		nodes:    nodes,
		locks:    locks,
		software: software,
		conf:     conf,
		now:      time.Now,
		alive:    make(map[uuid.UUID]struct{}),
	}
	u.launch = u.launchRun
	return u
}

func (u *Updater) Watch(ctx context.Context) {
	ticker := time.NewTicker(u.conf.WatchInterval)
	defer ticker.Stop()

	for {
		u.check(ctx)
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
		}
	}
}

func (u *Updater) check(ctx context.Context) {
	windows, err := u.windows.List()
	if err != nil {
		log.Errorf("Watcher failed to read update windows: %v", err)
		return
	}

	for i := range windows {
		u.checkNetwork(ctx, &windows[i])
	}
}

func (u *Updater) checkNetwork(ctx context.Context, window *db.Window) {
	network := window.NetworkId
	if u.isAlive(network) {
		return
	}

	run, err := u.runs.GetUnfinished(network)
	if err == nil {
		log.Infof("Starting run %s of network %s again", run.Id, network)
		u.launch(ctx, run)
		return
	}
	if !errors.Is(err, gorm.ErrRecordNotFound) {
		log.Errorf("Watcher failed to read runs of network %s: %v", network, err)
		return
	}

	if !window.Enabled {
		return
	}
	start, end, open := openPeriod(window, u.now())
	if !open {
		return
	}
	exists, err := u.runs.Exists(network, start)
	if err != nil {
		log.Errorf("Watcher failed to read runs of network %s: %v", network, err)
		return
	}
	if exists {
		return
	}

	pending, err := u.hasUpdates(network)
	if err != nil {
		log.Errorf("Watcher failed to check updates for network %s: %v", network, err)
		return
	}
	if !pending {
		return
	}

	run = &db.Run{
		Id:          uuid.NewV4(),
		NetworkId:   network,
		WindowStart: start,
		WindowEnd:   end,
		Status:      db.RunPending,
	}
	if err = u.runs.Add(run); err != nil {
		log.Errorf("Watcher failed to save a run for network %s: %v", network, err)
		return
	}
	log.Infof("Starting run %s of network %s for window %s to %s", run.Id, network,
		start.Format(time.RFC3339), end.Format(time.RFC3339))
	u.launch(ctx, run)
}

func (u *Updater) hasUpdates(network uuid.UUID) (bool, error) {
	rows, err := u.software.List("", upb.SoftwareStatus_update_available, "")
	if err != nil {
		return false, err
	}
	if len(rows) == 0 {
		return false, nil
	}

	nodes, err := u.networkNodes(network, "")
	if err != nil {
		return false, err
	}
	for _, row := range rows {
		for _, node := range nodes {
			if strings.EqualFold(row.NodeId, node) {
				return true, nil
			}
		}
	}

	return false, nil
}

func (u *Updater) networkNodes(network uuid.UUID, connectivity string) ([]string, error) {
	resp, err := u.nodes.List(creg.ListNodesRequest{
		NetworkId:    network.String(),
		Connectivity: connectivity,
	})
	if err != nil {
		return nil, err
	}

	nodes := make([]string, 0, len(resp.Nodes))
	for _, node := range resp.Nodes {
		if node == nil {
			continue
		}
		id := node.Id
		if nodeId, err := ukama.ValidateNodeId(id); err == nil {
			id = nodeId.String()
		}
		nodes = append(nodes, id)
	}

	return nodes, nil
}

func (u *Updater) isAlive(network uuid.UUID) bool {
	u.mu.Lock()
	defer u.mu.Unlock()
	_, ok := u.alive[network]
	return ok
}

func (u *Updater) launchRun(ctx context.Context, run *db.Run) {
	u.mu.Lock()
	if _, ok := u.alive[run.NetworkId]; ok {
		u.mu.Unlock()
		return
	}
	u.alive[run.NetworkId] = struct{}{}
	u.mu.Unlock()

	go func() {
		defer func() {
			u.mu.Lock()
			delete(u.alive, run.NetworkId)
			u.mu.Unlock()
		}()
		u.run(ctx, run)
	}()
}

func (u *Updater) sleep(ctx context.Context, d time.Duration) bool {
	timer := time.NewTimer(d)
	defer timer.Stop()

	select {
	case <-ctx.Done():
		return false
	case <-timer.C:
		return true
	}
}
