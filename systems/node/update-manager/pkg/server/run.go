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
	"time"

	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/node/update-manager/pkg"
	"github.com/ukama/ukama/systems/node/update-manager/pkg/db"

	log "github.com/sirupsen/logrus"
	upb "github.com/ukama/ukama/systems/common/pb/gen/ukama"
	copr "github.com/ukama/ukama/systems/common/rest/client/operation"
)

const (
	nodeKeyPrefix = "node:"
	releaseReason = "update run finished"
)

func (u *Updater) run(ctx context.Context, run *db.Run) {
	if run.Status == db.RunPending && !u.takeLocks(ctx, run) {
		return
	}
	if run.Status == db.RunLocked && !u.buildTasks(ctx, run) {
		return
	}
	if !u.updateApps(ctx, run) {
		return
	}
	u.finish(run)
}

func (u *Updater) takeLocks(ctx context.Context, run *db.Run) bool {
	for u.canLock(run) {
		if u.lockNodes(run) {
			return true
		}
		if !u.sleep(ctx, u.conf.LockRetry) {
			return false
		}
	}

	log.Infof("Run %s of network %s not started: window closed without the locks",
		run.Id, run.NetworkId)
	if err := u.runs.SetStatus(run.Id, db.RunNotStarted); err != nil {
		log.Errorf("Failed to mark run %s not started: %v", run.Id, err)
	}
	return false
}

func (u *Updater) canLock(run *db.Run) bool {
	if u.now().Before(run.WindowEnd) {
		return true
	}
	return len(run.Locks) > 0 && !u.lockExpired(run)
}

func (u *Updater) lockExpired(run *db.Run) bool {
	return !u.now().Before(run.WindowStart.Add(u.conf.LockHold))
}

func (u *Updater) lockNodes(run *db.Run) bool {
	if len(run.Locks) == 0 {
		nodes, err := u.networkNodes(run.NetworkId,
			ukama.NodeConnectivityOnline.String())
		if err != nil {
			log.Errorf("Run %s failed to read online nodes: %v", run.Id, err)
			return false
		}
		if len(nodes) == 0 {
			log.Infof("Run %s found no online node in network %s", run.Id, run.NetworkId)
			return false
		}

		targets := make([]db.Lock, 0, len(nodes))
		for _, node := range nodes {
			targets = append(targets, db.Lock{NodeId: node})
		}
		if err = u.runs.SetLocks(run.Id, targets, db.RunPending); err != nil {
			log.Errorf("Run %s failed to save its lock targets: %v", run.Id, err)
			return false
		}
		run.Locks = targets
	}

	keys := make([]string, 0, len(run.Locks))
	for _, lock := range run.Locks {
		keys = append(keys, nodeKeyPrefix+lock.NodeId)
	}
	resp, err := u.locks.Start(copr.StartRequest{
		Type:           copr.TypeUpdateSoftware,
		System:         pkg.SystemName,
		ResourceKeys:   keys,
		RequestedBy:    pkg.ServiceName,
		IdempotencyKey: run.Id.String(),
		Window: &copr.Window{
			StartsAt: run.WindowStart,
			EndsAt:   run.WindowStart.Add(u.conf.LockHold),
		},
	})
	if errors.Is(err, copr.ErrBusy) {
		log.Infof("Run %s could not lock all nodes: %v", run.Id, err)
		if err = u.runs.SetLocks(run.Id, nil, db.RunPending); err == nil {
			run.Locks = nil
		}
		return false
	}
	if err != nil {
		log.Errorf("Run %s lock request failed: %v", run.Id, err)
		return false
	}
	if resp == nil || len(resp.Operations) != len(keys) {
		log.Errorf("Run %s lock request returned an unexpected number of locks", run.Id)
		return false
	}

	locks := make([]db.Lock, 0, len(resp.Operations))
	for _, op := range resp.Operations {
		if op.Status != copr.StatusRunning {
			if _, err = u.locks.MarkRunning(op.Id, op.FencingToken,
				pkg.ServiceName); err != nil {
				log.Errorf("Run %s failed to mark lock %s running: %v", run.Id, op.Id, err)
				return false
			}
		}
		locks = append(locks, db.Lock{
			OperationId:  op.Id,
			NodeId:       strings.TrimPrefix(op.ResourceKey, nodeKeyPrefix),
			FencingToken: op.FencingToken,
		})
	}

	if grantedAfter(resp.Operations, run.WindowEnd) {
		log.Infof("Run %s got its locks after the window closed and gives them back",
			run.Id)
		u.release(run, locks)
		if err = u.runs.SetLocks(run.Id, nil, db.RunPending); err != nil {
			log.Errorf("Run %s failed to clear its lock targets: %v", run.Id, err)
		}
		run.Locks = nil
		return false
	}

	if err = u.runs.SetLocks(run.Id, locks, db.RunLocked); err != nil {
		log.Errorf("Run %s failed to save its locks: %v", run.Id, err)
		return false
	}
	run.Locks = locks
	run.Status = db.RunLocked
	log.Infof("Run %s locked %d nodes of network %s", run.Id, len(locks), run.NetworkId)
	return true
}

func (u *Updater) buildTasks(ctx context.Context, run *db.Run) bool {
	for {
		tasks, err := u.pendingTasks(run)
		if err == nil {
			err = u.runs.AddTasks(run.Id, tasks)
		}
		if err == nil {
			run.Tasks = tasks
			run.Status = db.RunUpdating
			log.Infof("Run %s has %d tasks", run.Id, len(tasks))
			return true
		}

		log.Errorf("Run %s failed to build its task list: %v", run.Id, err)
		if u.lockExpired(run) {
			log.Errorf("Run %s has no task list and its locks expired", run.Id)
			return true
		}
		if !u.sleep(ctx, u.conf.StatusPoll) {
			return false
		}
	}
}

func (u *Updater) pendingTasks(run *db.Run) ([]db.Task, error) {
	var tasks []db.Task
	for _, lock := range run.Locks {
		rows, err := u.software.List(lock.NodeId,
			upb.SoftwareStatus_update_available, "")
		if err != nil {
			return nil, err
		}
		for _, row := range rows {
			tasks = append(tasks, db.Task{
				Id:      uuid.NewV4(),
				RunId:   run.Id,
				NodeId:  lock.NodeId,
				AppName: row.Name,
				Version: row.DesiredVersion,
				Status:  db.TaskPending,
			})
		}
	}
	return tasks, nil
}

func (u *Updater) updateApps(ctx context.Context, run *db.Run) bool {
	var apps []string
	for _, task := range run.Tasks {
		if !slices.Contains(apps, task.AppName) {
			apps = append(apps, task.AppName)
		}
	}
	slices.Sort(apps)

	locks := make(map[string]db.Lock, len(run.Locks))
	for _, lock := range run.Locks {
		locks[lock.NodeId] = lock
	}

	for _, app := range apps {
		var tasks []*db.Task
		for i := range run.Tasks {
			if run.Tasks[i].AppName == app {
				tasks = append(tasks, &run.Tasks[i])
			}
		}

		u.refresh(tasks)
		for _, task := range tasks {
			if task.Status != db.TaskPending && task.Status != db.TaskSent {
				continue
			}
			lock, ok := locks[task.NodeId]
			if !ok {
				log.Errorf("Run %s has no lock for node %s", run.Id, task.NodeId)
				u.setTask(task, db.TaskFailed)
				continue
			}
			u.setTask(task, db.TaskSent)
			if err := u.software.Update(task.NodeId, task.AppName, task.Version,
				lock.OperationId, lock.FencingToken); err != nil {
				log.Errorf("Run %s update of %s to %s refused for node %s: %v", run.Id,
					task.AppName, task.Version, task.NodeId, err)
				u.setTask(task, db.TaskFailed)
			}
		}

		for !allFinished(tasks) {
			if u.lockExpired(run) {
				log.Errorf("Run %s has unfinished tasks and its locks expired", run.Id)
				u.failUnfinished(run)
				return true
			}
			if !u.sleep(ctx, u.conf.StatusPoll) {
				return false
			}
			u.refresh(tasks)
		}
	}

	return true
}

func (u *Updater) refresh(tasks []*db.Task) {
	for _, task := range tasks {
		if task.Status.IsFinished() {
			continue
		}

		rows, err := u.software.List(task.NodeId, upb.SoftwareStatus_unknown,
			task.AppName)
		if err != nil {
			log.Errorf("Failed to read status of %s on node %s: %v", task.AppName,
				task.NodeId, err)
			continue
		}
		if len(rows) == 0 {
			continue
		}

		switch rows[0].Status {
		case ukama.UpdateInProgress.String():
			u.setTask(task, db.TaskInProgress)
		case ukama.UpToDate.String():
			if sameVersion(rows[0].CurrentVersion, task.Version) {
				u.setTask(task, db.TaskDone)
			}
		case ukama.UpdateFailed.String():
			u.setTask(task, db.TaskFailed)
		}
	}
}

func (u *Updater) setTask(task *db.Task, status db.TaskStatus) {
	if task.Status == status {
		return
	}
	if err := u.runs.SetTaskStatus(task.Id, status); err != nil {
		log.Errorf("Failed to save status %s of task %s: %v", status, task.Id, err)
	}
	task.Status = status
}

func (u *Updater) failUnfinished(run *db.Run) {
	for i := range run.Tasks {
		if !run.Tasks[i].Status.IsFinished() {
			u.setTask(&run.Tasks[i], db.TaskFailed)
		}
	}
}

func (u *Updater) release(run *db.Run, locks []db.Lock) {
	for _, lock := range locks {
		if _, err := u.locks.Complete(lock.OperationId, lock.FencingToken,
			pkg.ServiceName, releaseReason); err != nil {
			log.Errorf("Run %s failed to release lock %s of node %s: %v", run.Id,
				lock.OperationId, lock.NodeId, err)
		}
	}
}

func (u *Updater) finish(run *db.Run) {
	u.release(run, run.Locks)

	if err := u.runs.SetStatus(run.Id, db.RunDone); err != nil {
		log.Errorf("Failed to mark run %s done: %v", run.Id, err)
		return
	}
	run.Status = db.RunDone
	log.Infof("Run %s of network %s is done", run.Id, run.NetworkId)
}

func grantedAfter(ops []*copr.OperationInfo, end time.Time) bool {
	for _, op := range ops {
		if !op.CreatedAt.Before(end) {
			return true
		}
	}
	return false
}

func allFinished(tasks []*db.Task) bool {
	for _, task := range tasks {
		if !task.Status.IsFinished() {
			return false
		}
	}
	return true
}

func sameVersion(a, b string) bool {
	return strings.TrimPrefix(a, "v") == strings.TrimPrefix(b, "v")
}
