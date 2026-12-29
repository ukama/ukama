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
	"encoding/json"
	"errors"
	"strings"
	"time"

	log "github.com/sirupsen/logrus"
	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
	copr "github.com/ukama/ukama/systems/common/rest/client/operation"
	"github.com/ukama/ukama/systems/common/ukama"
	pb "github.com/ukama/ukama/systems/node/software/pb/gen"
	"github.com/ukama/ukama/systems/node/software/pkg"
	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

type starterCommand struct {
	OperationId string   `json:"operationId,omitempty"`
	Name        string   `json:"name"`
	Tag         string   `json:"tag"`
	Digest      string   `json:"sha256,omitempty"`
	Hub         []string `json:"hub,omitempty"`
}

type starterResult struct {
	OperationId  string `json:"operationId,omitempty"`
	Name         string `json:"name"`
	Space        string `json:"space"`
	Requested    string `json:"requestedTag"`
	Previous     string `json:"previousTag"`
	Candidate    string `json:"candidateTag"`
	CommittedTag string `json:"committedTag"`
	Committed    bool   `json:"committed"`
	Digest       string `json:"sha256,omitempty"`
	Phase        string `json:"phase"`
	Result       string `json:"result"`
	Reason       string `json:"reason"`
}

// Starter accepts v1.2 and 1.2 as the same package VERSION.
func packageTag(tag string) string {
	if len(tag) > 1 && tag[0] == 'v' && tag[1] >= '0' && tag[1] <= '9' {
		return tag[1:]
	}
	return tag
}

func lockOf(job *db.ManagedUpdate) string {
	if job.LockId != "" {
		return job.LockId
	}
	return job.OperationId
}

func dispatched(id, resource string) *pb.UpdateSoftwareResponse {
	return &pb.UpdateSoftwareResponse{
		Message:     "Software update dispatched",
		OperationId: id,
		ResourceKey: resource,
		Status:      copr.StatusRunning,
	}
}

// A repeated API call can look up its operation. It never reissues the command.
func (s *SoftwareServer) activeUpdate(ctx context.Context, node string,
	req *pb.UpdateSoftwareRequest) (*pb.UpdateSoftwareResponse, error) {
	var job db.ManagedUpdate

	err := s.managed.WithContext(ctx).Where("active_node = ?", node).Take(&job).Error
	if errors.Is(err, gorm.ErrRecordNotFound) {
		return nil, nil
	}
	if err != nil {
		return nil, status.Error(codes.Unavailable, "update lookup failed")
	}
	live, err := s.validLease(&job)
	if err != nil {
		return nil, status.Error(codes.Unavailable, "check update operation")
	}
	if !live {
		err = s.stopUpdate(node, job.OperationId, job.Fence, "operation ended", true)
		if err != nil {
			return nil, status.Error(codes.Unavailable, "retire previous update")
		}
		return nil, nil
	}
	if job.Name == req.Name && job.Tag == req.Tag {
		return dispatched(lockOf(&job), "node:"+node), nil
	}
	return nil, status.Error(codes.AlreadyExists, "node update pending")
}

// Reserve the operation before the node can report it. No worker reads the
// command for delivery, including after a Software service restart.
func (s *SoftwareServer) recordUpdate(ctx context.Context, node string,
	sw *db.Software, op *copr.OperationInfo, cmd starterCommand,
	data []byte) (*db.ManagedUpdate, error) {
	job := &db.ManagedUpdate{
		OperationId: cmd.OperationId,
		NodeId:      node,
		ActiveNode:  &node,
		SoftwareId:  sw.Id,
		Name:        cmd.Name,
		Tag:         cmd.Tag,
		Digest:      cmd.Digest,
		Fence:       op.FencingToken,
		ExpiresAt:   op.LeaseExpiresAt,
		Command:     data,
	}
	if cmd.OperationId != op.Id {
		job.LockId = op.Id
	}

	err := s.managed.WithContext(ctx).Transaction(func(tx *gorm.DB) error {
		return reserveUpdate(tx, job)
	})
	if err == nil {
		return job, nil
	}
	if errors.Is(err, errConflict) || errors.Is(err, gorm.ErrRecordNotFound) {
		return nil, status.Error(codes.FailedPrecondition,
			"check node, active repair and promoted release")
	}

	// Retire a reservation even if the database committed but lost the reply.
	if stopErr := s.stopUpdate(node, job.OperationId, op.FencingToken, "record failed", true); stopErr != nil {
		log.Errorf("Cannot retire update %s: %v", job.OperationId, stopErr)
	}
	return nil, status.Error(codes.Unavailable, "cannot record update")
}

func reserveUpdate(tx *gorm.DB, job *db.ManagedUpdate) error {
	var node db.Node
	var repairs int64
	var rows []db.Software
	var desired db.AppDesiredRelease

	lock := clause.Locking{Strength: "UPDATE"}
	err := tx.Clauses(lock).Where("node_id = ?", job.NodeId).
		Where("deleted_at IS NULL").Take(&node).Error
	if err != nil {
		return err
	}
	err = tx.Model(&db.Repair{}).Where("active_node = ?", job.NodeId).
		Count(&repairs).Error
	if err != nil {
		return err
	}
	if repairs != 0 {
		return errConflict
	}
	err = tx.Clauses(lock).Where("node_id = ? AND app_name = ?",
		job.NodeId, job.Name).Where("deleted_at IS NULL").Limit(2).
		Find(&rows).Error
	if err != nil {
		return err
	}
	if len(rows) != 1 || rows[0].Id != job.SoftwareId || rows[0].DesiredVersion != job.Tag ||
		(rows[0].Status != ukama.UpdateAvailable &&
			rows[0].Status != ukama.UpdateFailed) ||
		packageTag(rows[0].CurrentVersion) == packageTag(job.Tag) {
		return errConflict
	}
	err = tx.Clauses(lock).Where("name = ? AND type = ?", job.Name, "app").
		Take(&desired).Error
	if err != nil {
		return err
	}
	if desired.DesiredVersion != job.Tag || !time.Now().Before(job.ExpiresAt) {
		return errConflict
	}
	if err = tx.Create(job).Error; err != nil {
		return err
	}
	sw := &rows[0]
	sw.ChangeLogs = append(sw.ChangeLogs, "Updating app "+job.Name+" to version "+job.Tag)
	sw.Status = ukama.UpdateInProgress
	return tx.Select("status", "change_logs").Updates(sw).Error
}

func (s *SoftwareServer) operationStatus(job *db.ManagedUpdate) (string, error) {
	if !time.Now().Before(job.ExpiresAt) {
		return copr.StatusTimeout, nil
	}
	lock := lockOf(job)
	op, err := s.opManager.Get(lock)
	if err != nil {
		return "", err
	}
	if op == nil || op.Id != lock || op.FencingToken != job.Fence ||
		op.ResourceKey != "node:"+job.NodeId ||
		op.Type != copr.TypeUpdateSoftware {
		return "", errors.New("operation owner mismatch")
	}
	if !time.Now().Before(op.LeaseExpiresAt) || !time.Now().Before(job.ExpiresAt) {
		return copr.StatusTimeout, nil
	}
	return op.Status, nil
}

func (s *SoftwareServer) validLease(job *db.ManagedUpdate) (bool, error) {
	state, err := s.operationStatus(job)
	return state == copr.StatusRunning, err
}

func (r *starterResult) matches(job *db.ManagedUpdate) bool {
	if r.OperationId != job.OperationId || r.Name != job.Name ||
		r.Requested != job.Tag || r.Digest != job.Digest ||
		len(r.Reason) > 128 {
		return false
	}
	if r.Phase == "rejected" {
		return r.Reason != "" && !r.Committed && r.Result == "failed"
	}
	if !token.MatchString(r.Space) {
		return false
	}
	candidate := packageTag(r.Candidate) == packageTag(job.Tag)
	switch r.Phase {
	case "completed":
		return candidate && r.Committed && r.Result == "success" &&
			r.CommittedTag == r.Candidate
	case "rolledBack":
		return candidate && !r.Committed && r.Result == "failed" &&
			exactTag(r.Previous) && r.CommittedTag == r.Previous &&
			packageTag(r.Previous) != packageTag(job.Tag)
	case "rollbackFailed":
		return candidate && !r.Committed && r.Result == "failed"
	case "failed":
		return !r.Committed && r.Result == "failed"
	}
	return false
}

func (s *SoftwareServer) updateResult(node string, data []byte) error {
	var result, old starterResult
	var job db.ManagedUpdate

	if json.Unmarshal(data, &result) != nil || result.OperationId == "" {
		return errConflict
	}
	return s.managed.Transaction(func(tx *gorm.DB) error {
		lock := clause.Locking{Strength: "UPDATE"}
		err := tx.Clauses(lock).Where("operation_id = ? AND node_id = ?",
			result.OperationId, node).Take(&job).Error
		if errors.Is(err, gorm.ErrRecordNotFound) {
			return errConflict
		}
		if err != nil {
			return err
		}
		if !result.matches(&job) {
			return errConflict
		}
		if len(job.Result) != 0 {
			// Runtime fields such as activeTag can change after a reboot.
			if json.Unmarshal(job.Result, &old) != nil || old != result {
				return errConflict
			}
			return nil
		}

		// Store a late receipt for acknowledgement, without changing an
		// interrupted operation or the inventory of a newer update.
		if job.ActiveNode != nil && !job.Interrupted && !job.Settled {
			live, err := s.validLease(&job)
			if err != nil {
				return err
			}
			if !live {
				if err = retireUpdate(tx, &job, "operation ended", true); err != nil {
					return err
				}
			} else {
				applied, err := updateInventory(tx, &job, &result)
				if err != nil {
					return err
				}
				if !applied {
					job.Settled = true
				}
			}
		}
		job.Result = data
		job.ActiveNode = nil
		return tx.Save(&job).Error
	})
}

func updateInventory(tx *gorm.DB, job *db.ManagedUpdate,
	r *starterResult) (bool, error) {
	var sw db.Software
	var desired db.AppDesiredRelease

	lock := clause.Locking{Strength: "UPDATE"}
	err := tx.Clauses(lock).Where("id = ? AND node_id = ? AND app_name = ?",
		job.SoftwareId, job.NodeId, job.Name).
		Where("deleted_at IS NULL").Take(&sw).Error
	if errors.Is(err, gorm.ErrRecordNotFound) {
		return false, nil
	}
	if err != nil {
		return false, err
	}
	if sw.Status != ukama.UpdateInProgress ||
		sw.DesiredVersion != job.Tag {
		return false, errConflict
	}
	err = tx.Where("name = ? AND type = ?", job.Name, "app").
		Take(&desired).Error
	if err == nil {
		sw.DesiredVersion = desired.DesiredVersion
	} else if !errors.Is(err, gorm.ErrRecordNotFound) {
		return false, err
	}

	sw.Status = ukama.UpdateFailed
	switch r.Phase {
	case "completed":
		sw.CurrentVersion = job.Tag
		sw.Status = ukama.UpToDate
	case "rolledBack":
		sw.CurrentVersion = r.Previous
	}
	if sw.DesiredVersion != job.Tag {
		sw.Status = ukama.UpdateAvailable
		if sw.CurrentVersion == sw.DesiredVersion {
			sw.Status = ukama.UpToDate
		}
	}
	logEntry := job.OperationId + " " + job.Tag + " " + r.Phase
	if r.Reason != "" {
		logEntry += " " + r.Reason
	}
	sw.ChangeLogs = append(sw.ChangeLogs, logEntry)
	return true, tx.Omit("App").Save(&sw).Error
}

// Recovery, a failed publish and a final Node Feeder failure all release
// the same reservation. Preserve the first outcome across races and replays.
func retireUpdate(tx *gorm.DB, job *db.ManagedUpdate, reason string, settled bool) error {
	result := starterResult{Phase: "unconfirmed", Reason: reason}
	if _, err := updateInventory(tx, job, &result); err != nil {
		return err
	}
	job.ActiveNode = nil
	job.Interrupted = true
	job.StopReason = reason
	job.Settled = settled
	return tx.Save(job).Error
}

func (s *SoftwareServer) markDelivered(node, id string, fence uint64) error {
	return s.managed.Model(&db.ManagedUpdate{}).
		Where("active_node = ? AND operation_id = ? AND fence = ?", node, id, fence).
		Update("delivered", true).Error
}

func (s *SoftwareServer) deliveryFailed(node, id string, fence uint64, reason string) error {
	return s.retireActive(s.managed.Where("operation_id = ? AND fence = ?", id, fence).
		Where("delivered IS NOT TRUE"), node, reason, false)
}

func (s *SoftwareServer) stopUpdate(node, id string, fence uint64,
	reason string, settled bool) error {
	return s.retireActive(s.managed.Where("operation_id = ? AND fence = ?", id, fence),
		node, reason, settled)
}

func (s *SoftwareServer) retireActive(query *gorm.DB, node, reason string, settled bool) error {
	return s.managed.Transaction(func(tx *gorm.DB) error {
		var job db.ManagedUpdate
		lock := clause.Locking{Strength: "UPDATE"}
		err := tx.Clauses(lock).Where("active_node = ?", node).
			Where(query).Limit(1).Find(&job).Error
		if err != nil || job.ActiveNode == nil {
			return err
		}
		return retireUpdate(tx, &job, reason, settled)
	})
}

func (s *SoftwareServer) inRecovery(node string) error {
	return s.retireActive(s.managed, node, "node entered recovery", false)
}

// The existing update event is the input to Operation Monitor. A failed
// update uses the manager's failure path and its normal intent notification.
func (s *SoftwareServer) notifyResult(job *db.ManagedUpdate) error {
	var result starterResult

	if job.Interrupted {
		result.Phase = "interrupted"
		result.Reason = job.StopReason
	} else if err := json.Unmarshal(job.Result, &result); err != nil {
		return err
	}
	if job.LockId != "" {
		return s.notifyHeld(job, result.Phase)
	}
	state, err := s.operationStatus(job)
	if err != nil {
		return err
	}

	action := "completed"
	if result.Phase == "completed" {
		if state != copr.StatusRunning {
			return nil
		}
	} else {
		action = "failed"
		switch state {
		case copr.StatusRunning:
			reason := strings.TrimSpace(result.Phase + " " + result.Reason)
			if _, err = s.opManager.Fail(job.OperationId, job.Fence, pkg.ServiceName, reason); err != nil {
				return err
			}
		case copr.StatusFailed:
			// The manager accepted the failure before a bus outage.
		default:
			return nil
		}
	}
	route := s.nodeFeederRoutingKey.SetObject("update").SetAction(action).MustBuild()
	return s.msgbus.PublishRequest(route, &epb.SoftwareUpdateResultEvent{
		NodeId:       job.NodeId,
		Name:         job.Name,
		Version:      job.Tag,
		OperationId:  job.OperationId,
		FencingToken: job.Fence,
	})
}

func (s *SoftwareServer) notifyHeld(job *db.ManagedUpdate, phase string) error {
	action := "failed"
	if phase == "completed" {
		action = "completed"
	}
	route := s.nodeFeederRoutingKey.SetObject("update").SetAction(action).MustBuild()
	return s.msgbus.PublishRequest(route, &epb.SoftwareUpdateResultEvent{
		NodeId:  job.NodeId,
		Name:    job.Name,
		Version: job.Tag,
	})
}

// Only recorded outcomes and expired operations need attention. An active
// command must never be published again, even after a service restart.
func (s *SoftwareServer) flushResults(ctx context.Context) {
	var ids []string
	store := s.managed.WithContext(ctx)
	err := store.Model(&db.ManagedUpdate{}).Where("settled = false").
		Where("active_node IS NULL OR expires_at <= ?", time.Now()).
		Pluck("operation_id", &ids).Error
	if err != nil {
		log.Errorf("list update results: %v", err)
		return
	}
	for _, id := range ids {
		if ctx.Err() != nil {
			return
		}
		err = store.Transaction(func(tx *gorm.DB) error {
			var job db.ManagedUpdate
			lock := clause.Locking{Strength: "UPDATE", Options: "SKIP LOCKED"}
			err := tx.Clauses(lock).Where("operation_id = ? AND settled = false", id).
				Limit(1).Find(&job).Error
			if err != nil || job.OperationId == "" {
				return err
			}
			if job.ActiveNode != nil {
				return retireUpdate(tx, &job, "lease expired", true)
			}
			if err := s.notifyResult(&job); err != nil {
				return err
			}
			return tx.Model(&job).Update("settled", true).Error
		})
		if err != nil {
			log.Errorf("report operation %s: %v", id, err)
		}
	}
}

func (s *SoftwareServer) runResults(ctx context.Context) {
	ticker := time.NewTicker(5 * time.Second)
	defer ticker.Stop()

	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
			s.flushResults(ctx)
		}
	}
}
