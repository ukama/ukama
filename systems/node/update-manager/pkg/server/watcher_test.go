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
	"slices"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/mock"
	"github.com/stretchr/testify/require"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/node/update-manager/mocks"
	"github.com/ukama/ukama/systems/node/update-manager/pkg/db"

	cmocks "github.com/ukama/ukama/systems/common/mocks"
	upb "github.com/ukama/ukama/systems/common/pb/gen/ukama"
	creg "github.com/ukama/ukama/systems/common/rest/client/registry"
	spb "github.com/ukama/ukama/systems/node/software/pb/gen"
)

const (
	nodeA = "uk-sa2450-tnode-v0-0001"
	nodeB = "uk-sa2450-tnode-v0-0002"
	nodeC = "uk-sa2450-tnode-v0-0003"
)

type fakeSoftware struct {
	mu      sync.Mutex
	rows    []*spb.Software
	updates []string
	locks   map[string]db.Lock
	refuse  map[string]error
	listErr error
}

func (f *fakeSoftware) add(node, app, current, desired string, status ukama.SoftwareStatusType) {
	f.rows = append(f.rows, &spb.Software{NodeId: node, Name: app,
		CurrentVersion: current, DesiredVersion: desired, Status: status.String()})
}

func (f *fakeSoftware) List(nodeId string, status upb.SoftwareStatus,
	app string) ([]*spb.Software, error) {
	f.mu.Lock()
	defer f.mu.Unlock()
	if f.listErr != nil {
		return nil, f.listErr
	}

	var out []*spb.Software
	for _, row := range f.rows {
		if nodeId != "" && row.NodeId != nodeId {
			continue
		}
		if app != "" && row.Name != app {
			continue
		}
		if status != upb.SoftwareStatus_unknown &&
			row.Status != ukama.SoftwareStatusType(status).String() {
			continue
		}
		out = append(out, &spb.Software{NodeId: row.NodeId, Name: row.Name,
			CurrentVersion: row.CurrentVersion, DesiredVersion: row.DesiredVersion,
			Status: row.Status})
		if row.Status == ukama.UpdateInProgress.String() {
			row.Status = ukama.UpToDate.String()
			row.CurrentVersion = row.DesiredVersion
		}
	}
	return out, nil
}

func (f *fakeSoftware) Update(nodeId, app, version, lockId string, lockToken uint64) error {
	f.mu.Lock()
	defer f.mu.Unlock()

	key := strings.Join([]string{nodeId, app, version}, "|")
	f.updates = append(f.updates, key)
	f.locks[key] = db.Lock{OperationId: lockId, NodeId: nodeId, FencingToken: lockToken}
	if err := f.refuse[key]; err != nil {
		return err
	}
	for _, row := range f.rows {
		if row.NodeId == nodeId && row.Name == app {
			row.Status = ukama.UpdateInProgress.String()
		}
	}
	return nil
}

func (f *fakeSoftware) Close() {}

func (f *fakeSoftware) sent() []string {
	f.mu.Lock()
	defer f.mu.Unlock()
	return slices.Clone(f.updates)
}

type updaterFixture struct {
	updater  *Updater
	windows  *mocks.WindowRepo
	runs     *mocks.RunRepo
	nodes    *cmocks.NodeClient
	locks    *cmocks.ManagerClient
	software *fakeSoftware
	launched []*db.Run
}

func newUpdaterFixture(now time.Time) *updaterFixture {
	f := &updaterFixture{
		windows:  &mocks.WindowRepo{},
		runs:     &mocks.RunRepo{},
		nodes:    &cmocks.NodeClient{},
		locks:    &cmocks.ManagerClient{},
		software: &fakeSoftware{refuse: map[string]error{}, locks: map[string]db.Lock{}},
	}
	f.updater = NewUpdater(f.windows, f.runs, f.nodes, f.locks, f.software,
		UpdaterConfig{
			WatchInterval: time.Hour,
			LockRetry:     time.Millisecond,
			StatusPoll:    time.Millisecond,
			LockHold:      25 * time.Hour,
		})
	f.updater.now = func() time.Time { return now }
	f.updater.launch = func(_ context.Context, run *db.Run) {
		f.launched = append(f.launched, run)
	}
	return f
}

func (f *updaterFixture) networkHas(network uuid.UUID, connectivity string, nodes ...string) {
	infos := make([]*creg.NodeInfo, 0, len(nodes))
	for _, node := range nodes {
		infos = append(infos, &creg.NodeInfo{Id: node})
	}
	f.nodes.On("List", creg.ListNodesRequest{NetworkId: network.String(),
		Connectivity: connectivity}).Return(&creg.ListNodesResponse{Nodes: infos}, nil)
}

func mondayWindow(network uuid.UUID) db.Window {
	return db.Window{NetworkId: network, Enabled: true, Days: []int32{1},
		StartTime: "01:00", DurationMinutes: 180, Timezone: "UTC"}
}

func TestCheck_StartsRunWhenWindowIsOpen(t *testing.T) {
	network := uuid.NewV4()
	f := newUpdaterFixture(utc(28, 2, 0))
	f.windows.On("List").Return([]db.Window{mondayWindow(network)}, nil)
	f.runs.On("GetUnfinished", network).Return(nil, gorm.ErrRecordNotFound)
	f.runs.On("Exists", network, utc(28, 1, 0)).Return(false, nil)
	f.runs.On("Add", mock.Anything).Return(nil)
	f.networkHas(network, "", nodeA)
	f.software.add(nodeA, "meshd", "1.2.2", "1.2.3", ukama.UpdateAvailable)

	f.updater.check(context.TODO())

	require.Len(t, f.launched, 1)
	run := f.launched[0]
	assert.Equal(t, network, run.NetworkId)
	assert.Equal(t, db.RunPending, run.Status)
	assert.True(t, utc(28, 1, 0).Equal(run.WindowStart))
	assert.True(t, utc(28, 4, 0).Equal(run.WindowEnd))
	f.runs.AssertCalled(t, "Add", run)
}

func TestCheck_StartsUnfinishedRunAgain(t *testing.T) {
	network := uuid.NewV4()
	window := mondayWindow(network)
	window.Enabled = false
	saved := &db.Run{Id: uuid.NewV4(), NetworkId: network, Status: db.RunUpdating}
	f := newUpdaterFixture(utc(29, 12, 0))
	f.windows.On("List").Return([]db.Window{window}, nil)
	f.runs.On("GetUnfinished", network).Return(saved, nil)

	f.updater.check(context.TODO())

	require.Len(t, f.launched, 1)
	assert.Same(t, saved, f.launched[0])
	f.runs.AssertNotCalled(t, "Add", mock.Anything)
}

func TestCheck_LeavesAliveRunAlone(t *testing.T) {
	network := uuid.NewV4()
	f := newUpdaterFixture(utc(28, 2, 0))
	f.windows.On("List").Return([]db.Window{mondayWindow(network)}, nil)
	f.updater.alive[network] = struct{}{}

	f.updater.check(context.TODO())

	assert.Empty(t, f.launched)
	f.runs.AssertNotCalled(t, "GetUnfinished", mock.Anything)
}

func TestCheck_StartsNothing(t *testing.T) {
	network := uuid.NewV4()
	other := uuid.NewV4()

	tests := []struct {
		name  string
		now   time.Time
		setup func(f *updaterFixture, window *db.Window)
	}{
		{"window is closed", utc(28, 5, 0), func(*updaterFixture, *db.Window) {}},
		{"auto-update is off", utc(28, 2, 0), func(_ *updaterFixture, window *db.Window) {
			window.Enabled = false
		}},
		{"window already has a run", utc(28, 2, 0), func(f *updaterFixture, _ *db.Window) {
			f.runs.On("Exists", network, utc(28, 1, 0)).Return(true, nil)
		}},
		{"no update available", utc(28, 2, 0), func(f *updaterFixture, _ *db.Window) {
			f.runs.On("Exists", network, utc(28, 1, 0)).Return(false, nil)
			f.software.add(nodeA, "meshd", "1.2.3", "1.2.3", ukama.UpToDate)
		}},
		{"update is on another network", utc(28, 2, 0), func(f *updaterFixture, _ *db.Window) {
			f.runs.On("Exists", network, utc(28, 1, 0)).Return(false, nil)
			f.networkHas(network, "", nodeA)
			f.networkHas(other, "", nodeB)
			f.software.add(nodeB, "meshd", "1.2.2", "1.2.3", ukama.UpdateAvailable)
		}},
		{"software is unreachable", utc(28, 2, 0), func(f *updaterFixture, _ *db.Window) {
			f.runs.On("Exists", network, utc(28, 1, 0)).Return(false, nil)
			f.software.listErr = errors.New("unavailable")
		}},
		{"runs cannot be read", utc(28, 2, 0), func(f *updaterFixture, _ *db.Window) {
			f.runs.On("Exists", network, utc(28, 1, 0)).Return(false, errors.New("db down"))
		}},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			f := newUpdaterFixture(tt.now)
			window := mondayWindow(network)
			tt.setup(f, &window)
			f.windows.On("List").Return([]db.Window{window}, nil)
			f.runs.On("GetUnfinished", network).Return(nil, gorm.ErrRecordNotFound)

			f.updater.check(context.TODO())

			assert.Empty(t, f.launched)
			f.runs.AssertNotCalled(t, "Add", mock.Anything)
		})
	}
}

func TestCheck_SkipsNetworkWhenRunLookupFails(t *testing.T) {
	network := uuid.NewV4()
	f := newUpdaterFixture(utc(28, 2, 0))
	f.windows.On("List").Return([]db.Window{mondayWindow(network)}, nil)
	f.runs.On("GetUnfinished", network).Return(nil, errors.New("db down"))

	f.updater.check(context.TODO())

	assert.Empty(t, f.launched)
	f.runs.AssertNotCalled(t, "Exists", mock.Anything, mock.Anything)
}

func TestCheck_WindowsCannotBeRead(t *testing.T) {
	f := newUpdaterFixture(utc(28, 2, 0))
	f.windows.On("List").Return(nil, errors.New("db down"))

	f.updater.check(context.TODO())

	assert.Empty(t, f.launched)
}

func TestLaunchRun_OneRunPerNetwork(t *testing.T) {
	network := uuid.NewV4()
	f := newUpdaterFixture(utc(28, 2, 0))
	release := make(chan struct{})
	f.runs.On("SetStatus", mock.Anything, db.RunDone).Run(func(mock.Arguments) {
		<-release
	}).Return(nil)
	run := &db.Run{Id: uuid.NewV4(), NetworkId: network, Status: db.RunUpdating}

	f.updater.launchRun(context.TODO(), run)
	assert.True(t, f.updater.isAlive(network))
	f.updater.launchRun(context.TODO(), run)

	close(release)
	assert.Eventually(t, func() bool { return !f.updater.isAlive(network) },
		time.Second, time.Millisecond)
	f.runs.AssertNumberOfCalls(t, "SetStatus", 1)
}

func TestWatch_ChecksAtStartAndStops(t *testing.T) {
	f := newUpdaterFixture(utc(28, 2, 0))
	checked := make(chan struct{}, 1)
	f.windows.On("List").Run(func(mock.Arguments) {
		checked <- struct{}{}
	}).Return([]db.Window{}, nil)
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan struct{})

	go func() {
		f.updater.Watch(ctx)
		close(done)
	}()

	select {
	case <-checked:
	case <-time.After(time.Second):
		t.Fatal("watcher did not check at start")
	}
	cancel()
	select {
	case <-done:
	case <-time.After(time.Second):
		t.Fatal("watcher did not stop")
	}
}
