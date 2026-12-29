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
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/mock"
	"github.com/stretchr/testify/require"

	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/node/update-manager/pkg"
	"github.com/ukama/ukama/systems/node/update-manager/pkg/db"

	copr "github.com/ukama/ukama/systems/common/rest/client/operation"
)

const online = "online"

func pendingRun(network uuid.UUID) *db.Run {
	return &db.Run{
		Id:          uuid.NewV4(),
		NetworkId:   network,
		WindowStart: utc(28, 1, 0),
		WindowEnd:   utc(28, 4, 0),
		Status:      db.RunPending,
	}
}

func operation(id, node, status string, token uint64) *copr.OperationInfo {
	return &copr.OperationInfo{Id: id, ResourceKey: nodeKeyPrefix + node,
		Status: status, FencingToken: token}
}

func lockRequest(run *db.Run, nodes ...string) copr.StartRequest {
	keys := make([]string, 0, len(nodes))
	for _, node := range nodes {
		keys = append(keys, nodeKeyPrefix+node)
	}
	return copr.StartRequest{
		Type:           copr.TypeUpdateSoftware,
		System:         pkg.SystemName,
		ResourceKeys:   keys,
		RequestedBy:    pkg.ServiceName,
		IdempotencyKey: run.Id.String(),
		Window: &copr.Window{
			StartsAt: run.WindowStart,
			EndsAt:   run.WindowStart.Add(25 * time.Hour),
		},
	}
}

func (f *updaterFixture) acceptRunWrites() {
	f.runs.On("SetLocks", mock.Anything, mock.Anything, mock.Anything).Return(nil)
	f.runs.On("AddTasks", mock.Anything, mock.Anything).Return(nil)
	f.runs.On("SetTaskStatus", mock.Anything, mock.Anything).Return(nil)
	f.runs.On("SetStatus", mock.Anything, mock.Anything).Return(nil)
}

func taskStatuses(run *db.Run) map[string]db.TaskStatus {
	out := make(map[string]db.TaskStatus, len(run.Tasks))
	for _, task := range run.Tasks {
		out[task.NodeId+"|"+task.AppName] = task.Status
	}
	return out
}

func TestRun_UpdatesAppsOneAtATime(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	f := newUpdaterFixture(utc(28, 2, 0))
	f.acceptRunWrites()
	f.networkHas(network, online, nodeA, nodeB)
	f.software.add(nodeA, "meshd", "1.2.2", "1.2.3", ukama.UpdateAvailable)
	f.software.add(nodeB, "meshd", "1.2.2", "v1.2.3", ukama.UpdateAvailable)
	f.software.add(nodeB, "gpsd", "0.9.0", "1.0.0", ukama.UpdateAvailable)
	f.software.add(nodeA, "gpsd", "1.0.0", "1.0.0", ukama.UpToDate)
	f.locks.On("Start", lockRequest(run, nodeA, nodeB)).Return(&copr.StartResponse{
		Operations: []*copr.OperationInfo{
			operation("op-a", nodeA, copr.StatusPending, 7),
			operation("op-b", nodeB, copr.StatusPending, 8),
		}}, nil).Once()
	f.locks.On("MarkRunning", "op-a", uint64(7), pkg.ServiceName).Return(nil, nil).Once()
	f.locks.On("MarkRunning", "op-b", uint64(8), pkg.ServiceName).Return(nil, nil).Once()
	f.locks.On("Complete", "op-a", uint64(7), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()
	f.locks.On("Complete", "op-b", uint64(8), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()

	f.updater.run(context.TODO(), run)

	assert.Equal(t, db.RunDone, run.Status)
	assert.Equal(t, []string{
		nodeB + "|gpsd|1.0.0",
		nodeA + "|meshd|1.2.3",
		nodeB + "|meshd|v1.2.3",
	}, f.software.sent())
	assert.Equal(t, map[string]db.TaskStatus{
		nodeA + "|meshd": db.TaskDone,
		nodeB + "|meshd": db.TaskDone,
		nodeB + "|gpsd":  db.TaskDone,
	}, taskStatuses(run))
	locks := []db.Lock{
		{OperationId: "op-a", NodeId: nodeA, FencingToken: 7},
		{OperationId: "op-b", NodeId: nodeB, FencingToken: 8},
	}
	assert.Equal(t, map[string]db.Lock{
		nodeB + "|gpsd|1.0.0":   locks[1],
		nodeA + "|meshd|1.2.3":  locks[0],
		nodeB + "|meshd|v1.2.3": locks[1],
	}, f.software.locks)
	f.runs.AssertCalled(t, "SetLocks", run.Id, locks, db.RunLocked)
	f.runs.AssertCalled(t, "SetStatus", run.Id, db.RunDone)
	f.locks.AssertExpectations(t)
}

func TestRun_RetriesLocksWhileWindowIsOpen(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	f := newUpdaterFixture(utc(28, 2, 0))
	f.acceptRunWrites()
	f.networkHas(network, online, nodeA)
	f.locks.On("Start", lockRequest(run, nodeA)).
		Return(nil, &copr.BusyError{Reason: "node is restarting"}).Twice()
	f.locks.On("Start", lockRequest(run, nodeA)).Return(&copr.StartResponse{
		Operations: []*copr.OperationInfo{
			operation("op-a", nodeA, copr.StatusPending, 7),
		}}, nil).Once()
	f.locks.On("MarkRunning", "op-a", uint64(7), pkg.ServiceName).Return(nil, nil).Once()
	f.locks.On("Complete", "op-a", uint64(7), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()

	f.updater.run(context.TODO(), run)

	assert.Equal(t, db.RunDone, run.Status)
	assert.Empty(t, f.software.sent())
	f.locks.AssertNumberOfCalls(t, "Start", 3)
	f.runs.AssertCalled(t, "SetLocks", run.Id, []db.Lock(nil), db.RunPending)
	f.locks.AssertExpectations(t)
}

func TestRun_NotStartedWhenWindowClosesWithoutLocks(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	f := newUpdaterFixture(utc(28, 3, 59))
	now := utc(28, 3, 59)
	f.updater.now = func() time.Time { return now }
	f.acceptRunWrites()
	f.networkHas(network, online, nodeA)
	f.locks.On("Start", lockRequest(run, nodeA)).Run(func(mock.Arguments) {
		now = utc(28, 4, 0)
	}).Return(nil, &copr.BusyError{Reason: "node is restarting"}).Once()

	f.updater.run(context.TODO(), run)

	f.runs.AssertCalled(t, "SetStatus", run.Id, db.RunNotStarted)
	f.runs.AssertNotCalled(t, "AddTasks", mock.Anything, mock.Anything)
	f.locks.AssertNotCalled(t, "Complete", mock.Anything, mock.Anything, mock.Anything,
		mock.Anything)
	f.locks.AssertExpectations(t)
}

func TestRun_NotStartedWithoutOnlineNodes(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	f := newUpdaterFixture(utc(28, 3, 59))
	now := utc(28, 3, 59)
	f.updater.now = func() time.Time { return now }
	f.acceptRunWrites()
	f.nodes.On("List", mock.Anything).Run(func(mock.Arguments) {
		now = utc(28, 4, 0)
	}).Return(nil, errors.New("registry unavailable")).Once()

	f.updater.run(context.TODO(), run)

	f.runs.AssertCalled(t, "SetStatus", run.Id, db.RunNotStarted)
	f.locks.AssertNotCalled(t, "Start", mock.Anything)
}

func TestRun_AsksForSavedTargetsAfterWindowClosed(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Locks = []db.Lock{{NodeId: nodeA}}
	f := newUpdaterFixture(utc(28, 6, 0))
	f.acceptRunWrites()
	f.locks.On("Start", lockRequest(run, nodeA)).Return(&copr.StartResponse{
		Operations: []*copr.OperationInfo{
			operation("op-a", nodeA, copr.StatusRunning, 7),
		}}, nil).Once()
	f.locks.On("Complete", "op-a", uint64(7), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()

	f.updater.run(context.TODO(), run)

	assert.Equal(t, db.RunDone, run.Status)
	f.nodes.AssertNotCalled(t, "List", mock.Anything)
	f.locks.AssertNotCalled(t, "MarkRunning", mock.Anything, mock.Anything, mock.Anything)
	f.locks.AssertExpectations(t)
}

func TestRun_NotStartedWhenSavedTargetsNeverLock(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Locks = []db.Lock{{NodeId: nodeA}}
	f := newUpdaterFixture(utc(29, 1, 59))
	now := utc(29, 1, 59)
	f.updater.now = func() time.Time { return now }
	f.acceptRunWrites()
	f.locks.On("Start", lockRequest(run, nodeA)).Run(func(mock.Arguments) {
		now = utc(29, 2, 0)
	}).Return(nil, errors.New("operation manager unavailable")).Once()

	f.updater.run(context.TODO(), run)

	f.runs.AssertCalled(t, "SetStatus", run.Id, db.RunNotStarted)
	f.runs.AssertNotCalled(t, "AddTasks", mock.Anything, mock.Anything)
	f.locks.AssertNumberOfCalls(t, "Start", 1)
	f.locks.AssertNotCalled(t, "Complete", mock.Anything, mock.Anything, mock.Anything,
		mock.Anything)
}

func TestRun_GivesBackLocksGrantedAfterWindowClosed(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Locks = []db.Lock{{NodeId: nodeA}, {NodeId: nodeB}}
	f := newUpdaterFixture(utc(28, 6, 0))
	f.acceptRunWrites()
	early := operation("op-a", nodeA, copr.StatusRunning, 7)
	early.CreatedAt = utc(28, 3, 0)
	late := operation("op-b", nodeB, copr.StatusPending, 8)
	late.CreatedAt = utc(28, 4, 0)
	f.locks.On("Start", lockRequest(run, nodeA, nodeB)).Return(&copr.StartResponse{
		Operations: []*copr.OperationInfo{early, late}}, nil).Once()
	f.locks.On("MarkRunning", "op-b", uint64(8), pkg.ServiceName).Return(nil, nil).Once()
	f.locks.On("Complete", "op-a", uint64(7), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()
	f.locks.On("Complete", "op-b", uint64(8), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()

	f.updater.run(context.TODO(), run)

	assert.Equal(t, db.RunPending, run.Status)
	assert.Empty(t, run.Locks)
	f.runs.AssertCalled(t, "SetLocks", run.Id, []db.Lock(nil), db.RunPending)
	f.runs.AssertCalled(t, "SetStatus", run.Id, db.RunNotStarted)
	f.runs.AssertNotCalled(t, "SetLocks", run.Id, mock.Anything, db.RunLocked)
	f.runs.AssertNotCalled(t, "AddTasks", mock.Anything, mock.Anything)
	f.locks.AssertNumberOfCalls(t, "Start", 1)
	f.locks.AssertExpectations(t)
}

func TestRun_NotStartedWhenLateLocksCannotBeCleared(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Locks = []db.Lock{{NodeId: nodeA}}
	f := newUpdaterFixture(utc(28, 6, 0))
	f.runs.On("SetLocks", run.Id, []db.Lock(nil), db.RunPending).
		Return(errors.New("db down")).Once()
	f.runs.On("SetStatus", run.Id, db.RunNotStarted).Return(nil).Once()
	late := operation("op-a", nodeA, copr.StatusRunning, 7)
	late.CreatedAt = utc(28, 5, 0)
	f.locks.On("Start", lockRequest(run, nodeA)).Return(&copr.StartResponse{
		Operations: []*copr.OperationInfo{late}}, nil).Once()
	f.locks.On("Complete", "op-a", uint64(7), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()

	f.updater.run(context.TODO(), run)

	assert.Empty(t, run.Locks)
	f.locks.AssertNumberOfCalls(t, "Start", 1)
	f.locks.AssertExpectations(t)
	f.runs.AssertExpectations(t)
}

func TestRun_FailsUnfinishedTasksWhenLocksExpire(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Status = db.RunUpdating
	run.Locks = []db.Lock{{OperationId: "op-a", NodeId: nodeA, FencingToken: 7}}
	run.Tasks = []db.Task{
		{Id: uuid.NewV4(), RunId: run.Id, NodeId: nodeA, AppName: "gpsd",
			Version: "2.0.1", Status: db.TaskDone},
		{Id: uuid.NewV4(), RunId: run.Id, NodeId: nodeA, AppName: "meshd",
			Version: "1.2.3", Status: db.TaskInProgress},
		{Id: uuid.NewV4(), RunId: run.Id, NodeId: nodeA, AppName: "wimc",
			Version: "0.9.0", Status: db.TaskPending},
	}
	f := newUpdaterFixture(utc(29, 2, 0))
	f.acceptRunWrites()
	f.software.add(nodeA, "meshd", "1.2.2", "1.2.3", ukama.UpdateInProgress)
	f.locks.On("Complete", "op-a", uint64(7), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()

	f.updater.run(context.TODO(), run)

	assert.Equal(t, db.RunDone, run.Status)
	assert.Equal(t, map[string]db.TaskStatus{
		nodeA + "|gpsd":  db.TaskDone,
		nodeA + "|meshd": db.TaskFailed,
		nodeA + "|wimc":  db.TaskFailed,
	}, taskStatuses(run))
	assert.Empty(t, f.software.sent())
	f.locks.AssertExpectations(t)
}

func TestRun_FinishesWithoutTasksWhenLocksExpire(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Status = db.RunLocked
	run.Locks = []db.Lock{{OperationId: "op-a", NodeId: nodeA, FencingToken: 7}}
	f := newUpdaterFixture(utc(29, 2, 0))
	f.acceptRunWrites()
	f.software.listErr = errors.New("unavailable")
	f.locks.On("Complete", "op-a", uint64(7), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()

	f.updater.run(context.TODO(), run)

	assert.Equal(t, db.RunDone, run.Status)
	assert.Empty(t, run.Tasks)
	f.runs.AssertNotCalled(t, "AddTasks", mock.Anything, mock.Anything)
	f.locks.AssertExpectations(t)
}

func TestRun_RestartedRunDoesNotSendAgain(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Status = db.RunUpdating
	run.Locks = []db.Lock{{OperationId: "op-a", NodeId: nodeA, FencingToken: 7}}
	run.Tasks = []db.Task{
		{Id: uuid.NewV4(), RunId: run.Id, NodeId: nodeA, AppName: "gpsd",
			Version: "1.0.0", Status: db.TaskDone},
		{Id: uuid.NewV4(), RunId: run.Id, NodeId: nodeA, AppName: "meshd",
			Version: "1.2.3", Status: db.TaskSent},
		{Id: uuid.NewV4(), RunId: run.Id, NodeId: nodeA, AppName: "wimcd",
			Version: "2.0.0", Status: db.TaskSent},
		{Id: uuid.NewV4(), RunId: run.Id, NodeId: nodeA, AppName: "zebra",
			Version: "3.0.0", Status: db.TaskPending},
	}
	f := newUpdaterFixture(utc(28, 6, 0))
	f.acceptRunWrites()
	f.software.add(nodeA, "gpsd", "1.0.0", "1.0.0", ukama.UpToDate)
	f.software.add(nodeA, "meshd", "1.2.2", "1.2.3", ukama.UpdateInProgress)
	f.software.add(nodeA, "wimcd", "1.9.0", "2.0.0", ukama.UpdateAvailable)
	f.software.add(nodeA, "zebra", "2.9.0", "3.0.0", ukama.UpdateAvailable)
	f.locks.On("Complete", "op-a", uint64(7), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()

	f.updater.run(context.TODO(), run)

	assert.Equal(t, db.RunDone, run.Status)
	assert.Equal(t, []string{
		nodeA + "|wimcd|2.0.0",
		nodeA + "|zebra|3.0.0",
	}, f.software.sent())
	f.locks.AssertNotCalled(t, "Start", mock.Anything)
	f.runs.AssertNotCalled(t, "AddTasks", mock.Anything, mock.Anything)
	f.locks.AssertExpectations(t)
}

func TestRun_TaskWithoutLockFails(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Status = db.RunUpdating
	run.Locks = []db.Lock{{OperationId: "op-a", NodeId: nodeA, FencingToken: 7}}
	run.Tasks = []db.Task{
		{Id: uuid.NewV4(), RunId: run.Id, NodeId: nodeA, AppName: "meshd",
			Version: "1.2.3", Status: db.TaskPending},
		{Id: uuid.NewV4(), RunId: run.Id, NodeId: nodeB, AppName: "meshd",
			Version: "1.2.3", Status: db.TaskPending},
	}
	f := newUpdaterFixture(utc(28, 2, 0))
	f.acceptRunWrites()
	f.software.add(nodeA, "meshd", "1.2.2", "1.2.3", ukama.UpdateAvailable)
	f.software.add(nodeB, "meshd", "1.2.2", "1.2.3", ukama.UpdateAvailable)
	f.locks.On("Complete", "op-a", uint64(7), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()

	f.updater.run(context.TODO(), run)

	assert.Equal(t, []string{nodeA + "|meshd|1.2.3"}, f.software.sent())
	assert.Equal(t, map[string]db.TaskStatus{
		nodeA + "|meshd": db.TaskDone,
		nodeB + "|meshd": db.TaskFailed,
	}, taskStatuses(run))
}

func TestRun_FailedTaskDoesNotStopTheRun(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Status = db.RunLocked
	run.Locks = []db.Lock{
		{OperationId: "op-a", NodeId: nodeA, FencingToken: 7},
		{OperationId: "op-b", NodeId: nodeB, FencingToken: 8},
		{OperationId: "op-c", NodeId: nodeC, FencingToken: 9},
	}
	f := newUpdaterFixture(utc(28, 6, 0))
	f.acceptRunWrites()
	f.software.add(nodeA, "gpsd", "0.9.0", "1.0.0", ukama.UpdateAvailable)
	f.software.add(nodeB, "gpsd", "0.9.0", "1.0.0", ukama.UpdateAvailable)
	f.software.add(nodeC, "gpsd", "0.9.0", "1.0.0", ukama.UpdateAvailable)
	f.software.add(nodeA, "meshd", "1.2.2", "1.2.3", ukama.UpdateAvailable)
	f.software.refuse[nodeA+"|gpsd|1.0.0"] = errors.New("node is offline")
	f.locks.On("Complete", mock.Anything, mock.Anything, pkg.ServiceName, releaseReason).
		Return(nil, errors.New("lock expired"))

	go func() {
		assert.Eventually(t, func() bool {
			f.software.mu.Lock()
			defer f.software.mu.Unlock()
			for _, row := range f.software.rows {
				if row.NodeId == nodeC && row.Status == ukama.UpdateInProgress.String() {
					row.Status = ukama.UpdateFailed.String()
					return true
				}
			}
			return false
		}, time.Second, 50*time.Microsecond)
	}()
	f.updater.conf.StatusPoll = 20 * time.Millisecond

	f.updater.run(context.TODO(), run)

	assert.Equal(t, db.RunDone, run.Status)
	assert.Equal(t, map[string]db.TaskStatus{
		nodeA + "|gpsd":  db.TaskFailed,
		nodeB + "|gpsd":  db.TaskDone,
		nodeC + "|gpsd":  db.TaskFailed,
		nodeA + "|meshd": db.TaskDone,
	}, taskStatuses(run))
	f.locks.AssertNumberOfCalls(t, "Complete", 3)
	f.runs.AssertCalled(t, "SetStatus", run.Id, db.RunDone)
}

func TestRun_RetriesTaskListUntilSoftwareAnswers(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Status = db.RunLocked
	run.Locks = []db.Lock{{OperationId: "op-a", NodeId: nodeA, FencingToken: 7}}
	f := newUpdaterFixture(utc(28, 2, 0))
	f.runs.On("SetTaskStatus", mock.Anything, mock.Anything).Return(nil)
	f.runs.On("SetStatus", mock.Anything, mock.Anything).Return(nil)
	f.runs.On("AddTasks", run.Id, mock.Anything).Return(errors.New("db down")).Once()
	f.runs.On("AddTasks", run.Id, mock.Anything).Return(nil).Once()
	f.software.add(nodeA, "meshd", "1.2.2", "1.2.3", ukama.UpdateAvailable)
	f.locks.On("Complete", "op-a", uint64(7), pkg.ServiceName, releaseReason).
		Return(nil, nil).Once()

	f.updater.run(context.TODO(), run)

	assert.Equal(t, db.RunDone, run.Status)
	require.Len(t, run.Tasks, 1)
	assert.Equal(t, []string{nodeA + "|meshd|1.2.3"}, f.software.sent())
	f.runs.AssertNumberOfCalls(t, "AddTasks", 2)
}

func TestRun_StopsWhenServiceStops(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	run.Status = db.RunUpdating
	run.Locks = []db.Lock{{OperationId: "op-a", NodeId: nodeA, FencingToken: 7}}
	run.Tasks = []db.Task{{Id: uuid.NewV4(), RunId: run.Id, NodeId: nodeA,
		AppName: "meshd", Version: "1.2.3", Status: db.TaskInProgress}}
	f := newUpdaterFixture(utc(28, 2, 0))
	f.acceptRunWrites()
	f.software.listErr = errors.New("unavailable")
	ctx, cancel := context.WithCancel(context.Background())
	cancel()

	f.updater.run(ctx, run)

	assert.Equal(t, db.RunUpdating, run.Status)
	assert.Empty(t, f.software.sent())
	f.locks.AssertNotCalled(t, "Complete", mock.Anything, mock.Anything, mock.Anything,
		mock.Anything)
	f.runs.AssertNotCalled(t, "SetStatus", mock.Anything, mock.Anything)
}

func TestLockNodes_KeepsTargetsWhenRequestFails(t *testing.T) {
	network := uuid.NewV4()

	tests := []struct {
		name  string
		setup func(f *updaterFixture, run *db.Run)
	}{
		{"operation manager is unreachable", func(f *updaterFixture, run *db.Run) {
			f.locks.On("Start", lockRequest(run, nodeA)).
				Return(nil, errors.New("connection refused")).Once()
		}},
		{"fewer locks than nodes", func(f *updaterFixture, run *db.Run) {
			f.locks.On("Start", lockRequest(run, nodeA)).
				Return(&copr.StartResponse{}, nil).Once()
		}},
		{"lock cannot be marked running", func(f *updaterFixture, run *db.Run) {
			f.locks.On("Start", lockRequest(run, nodeA)).Return(&copr.StartResponse{
				Operations: []*copr.OperationInfo{
					operation("op-a", nodeA, copr.StatusPending, 7),
				}}, nil).Once()
			f.locks.On("MarkRunning", "op-a", uint64(7), pkg.ServiceName).
				Return(nil, errors.New("unavailable")).Once()
		}},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			run := pendingRun(network)
			f := newUpdaterFixture(utc(28, 2, 0))
			f.runs.On("SetLocks", run.Id, []db.Lock{{NodeId: nodeA}}, db.RunPending).
				Return(nil).Once()
			f.networkHas(network, online, nodeA)
			tt.setup(f, run)

			assert.False(t, f.updater.lockNodes(run))

			assert.Equal(t, []db.Lock{{NodeId: nodeA}}, run.Locks)
			assert.Equal(t, db.RunPending, run.Status)
			f.runs.AssertExpectations(t)
			f.locks.AssertExpectations(t)
		})
	}
}

func TestLockNodes_StoreFailure(t *testing.T) {
	network := uuid.NewV4()
	run := pendingRun(network)
	f := newUpdaterFixture(utc(28, 2, 0))
	f.runs.On("SetLocks", run.Id, mock.Anything, db.RunPending).
		Return(errors.New("db down")).Once()
	f.networkHas(network, online, nodeA)

	assert.False(t, f.updater.lockNodes(run))

	assert.Empty(t, run.Locks)
	f.locks.AssertNotCalled(t, "Start", mock.Anything)
}

func TestSameVersion(t *testing.T) {
	assert.True(t, sameVersion("1.2.3", "v1.2.3"))
	assert.True(t, sameVersion("v1.2.3", "v1.2.3"))
	assert.False(t, sameVersion("1.2.2", "1.2.3"))
}
