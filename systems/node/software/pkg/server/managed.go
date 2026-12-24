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
	"net"
	"strings"
	"time"

	log "github.com/sirupsen/logrus"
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

const managedLease = 3600

type starterCommand struct {
	OperationId string   `json:"operationId"`
	Name        string   `json:"name"`
	Tag         string   `json:"tag"`
	Digest      string   `json:"sha256"`
	Hub         []string `json:"hub,omitempty"`
}

type starterResult struct {
	OperationId  string `json:"operationId"`
	Name         string `json:"name"`
	Space        string `json:"space"`
	Requested    string `json:"requestedTag"`
	Previous     string `json:"previousTag"`
	Candidate    string `json:"candidateTag"`
	CommittedTag string `json:"committedTag"`
	Committed    bool   `json:"committed"`
	Digest       string `json:"sha256"`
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

func (s *SoftwareServer) command(node string,
	name, tag string) (starterCommand, error) {

	var cmd starterCommand
	var ip net.IP

	sha, err := s.releaseDigest(node, name, tag)
	if err != nil {
		return cmd, err
	}
	if !digest.MatchString(sha) || len(s.nodeGwIPs) > 8 {
		return cmd, errConflict
	}

	// Starter resolves the unique manifest space for this app. Health's
	// discovery record only has a placeholder space.
	cmd.Name = name
	cmd.Tag = tag
	cmd.Digest = sha
	for _, host := range s.nodeGwIPs {
		ip = net.ParseIP(host)
		if ip == nil && !token.MatchString(host) {
			return cmd, errConflict
		}
		cmd.Hub = append(cmd.Hub, "http://"+net.JoinHostPort(host, "8080"))
	}
	return cmd, nil
}

func queued(job *db.ManagedUpdate) *pb.UpdateSoftwareResponse {
	return &pb.UpdateSoftwareResponse{
		Message:     "Software update queued",
		OperationId: job.OperationId,
		ResourceKey: "node:" + job.NodeId,
		Status:      copr.StatusRunning,
	}
}

// Only the operation owner settles this lease. Registering an app-version
// intent would allow a trial binary to satisfy it before observation ends.
func (s *SoftwareServer) startUpdate(node string) (*copr.OperationInfo, error) {
	if s.opManager == nil {
		return nil, status.Error(codes.Unavailable, "operation manager missing")
	}
	info, err := s.updatableNode(node)
	if err != nil {
		return nil, err
	}
	keys, err := s.siteNodeKeys(info.Site.SiteId)
	if err != nil {
		return nil, err
	}
	start, err := s.opManager.Start(copr.StartRequest{
		Type:         copr.TypeUpdateSoftware,
		System:       "node",
		RequestedBy:  pkg.ServiceName,
		ResourceKeys: []string{"node:" + node},
		MustBeFree:   keys,
		LeaseSeconds: managedLease,
	})
	if errors.Is(err, copr.ErrBusy) {
		return nil, status.Error(codes.AlreadyExists, "node or site busy")
	}
	if err != nil || start == nil || len(start.Operations) != 1 {
		return nil, status.Error(codes.Unavailable, "cannot acquire node")
	}
	op := start.Operations[0]
	if op == nil || op.Id == "" || op.ResourceKey != "node:"+node ||
		op.FencingToken == 0 || !op.LeaseExpiresAt.After(time.Now()) {
		return nil, status.Error(codes.Unavailable, "invalid node lease")
	}
	if err = s.markRunning(op, copr.TypeUpdateSoftware); err != nil {
		s.markFailed(op, copr.TypeUpdateSoftware, "cannot start update")
		return nil, status.Error(markRunningCode(err), "cannot start update")
	}
	return op, nil
}

func (s *SoftwareServer) queueUpdate(ctx context.Context, node string,
	req *pb.UpdateSoftwareRequest) (*pb.UpdateSoftwareResponse, error) {
	var job db.ManagedUpdate
	var existing db.ManagedUpdate

	if !token.MatchString(req.Name) || !exactTag(req.Tag) {
		return nil, status.Error(codes.InvalidArgument, "invalid app or tag")
	}
	store := s.managed.WithContext(ctx)
	err := store.Where("active_node = ?", node).Take(&job).Error
	if err == nil {
		if job.Name == req.Name && job.Tag == req.Tag &&
			time.Now().Before(job.ExpiresAt) {
			return queued(&job), nil
		}
		return nil, status.Error(codes.AlreadyExists, "node update pending")
	}
	if !errors.Is(err, gorm.ErrRecordNotFound) {
		return nil, status.Error(codes.Unavailable, "update lookup failed")
	}
	cmd, err := s.command(node, req.Name, req.Tag)
	if err != nil {
		return nil, status.Error(codes.FailedPrecondition,
			"check release digest and node gateway addresses")
	}
	op, err := s.startUpdate(node)
	if err != nil {
		return nil, err
	}
	cmd.OperationId = op.Id
	job = db.ManagedUpdate{
		OperationId: op.Id,
		NodeId:      node,
		ActiveNode:  &node,
		Name:        cmd.Name,
		Tag:         cmd.Tag,
		Digest:      cmd.Digest,
		Fence:       op.FencingToken,
		ExpiresAt:   op.LeaseExpiresAt,
	}
	job.Command, err = json.Marshal(cmd)
	if err == nil {
		err = store.Transaction(func(tx *gorm.DB) error {
			return reserveUpdate(tx, &job)
		})
	}
	if err == nil {
		return queued(&job), nil
	}

	// A lost COMMIT response does not prove that the transaction failed.
	check := s.managed.Where("operation_id = ?", op.Id).Take(&existing)
	if check.Error == nil && existing.NodeId == node &&
		existing.Fence == job.Fence {
		return queued(&existing), nil
	}
	if errors.Is(check.Error, gorm.ErrRecordNotFound) {
		s.markFailed(op, copr.TypeUpdateSoftware, "cannot queue update")
	}
	if errors.Is(err, errConflict) || errors.Is(err, gorm.ErrRecordNotFound) {
		return nil, status.Error(codes.FailedPrecondition,
			"check node, active repair and promoted release")
	}
	return nil, status.Error(codes.Unavailable, "cannot queue update")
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
	if len(rows) != 1 || rows[0].DesiredVersion != job.Tag ||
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
	job.SoftwareId = rows[0].Id
	if err = tx.Create(job).Error; err != nil {
		return err
	}
	return tx.Model(&rows[0]).
		Update("status", uint8(ukama.UpdateInProgress)).Error
}

func (s *SoftwareServer) validLease(job *db.ManagedUpdate) (bool, error) {
	if !time.Now().Before(job.ExpiresAt) {
		return false, nil
	}
	op, err := s.opManager.Get(job.OperationId)
	if err != nil {
		return false, err
	}
	if op == nil || op.Id != job.OperationId || op.FencingToken != job.Fence ||
		op.ResourceKey != "node:"+job.NodeId ||
		op.Type != copr.TypeUpdateSoftware {
		return false, errors.New("operation owner mismatch")
	}
	return op.Status == copr.StatusRunning &&
		time.Now().Before(op.LeaseExpiresAt) &&
		time.Now().Before(job.ExpiresAt), nil
}

func (s *SoftwareServer) nextUpdate(node string) ([]byte, error) {
	var job db.ManagedUpdate
	var count int64

	err := s.managed.Where("active_node = ?", node).Take(&job).Error
	if errors.Is(err, gorm.ErrRecordNotFound) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	valid, err := s.validLease(&job)
	if err != nil {
		return nil, err
	}
	if !valid {
		return nil, s.expireUpdate(job.OperationId)
	}

	// A result could have arrived while the manager call was in flight.
	live := s.managed.Model(&db.Software{}).Select("id").
		Where("node_id = ? AND deleted_at IS NULL", node).
		Where("status = ?", uint8(ukama.UpdateInProgress))
	err = s.managed.Model(&db.ManagedUpdate{}).
		Where("active_node = ? AND operation_id = ?", node, job.OperationId).
		Where("software_id IN (?)", live).Count(&count).Error
	if err != nil || count != 1 {
		return nil, err
	}
	return job.Command, nil
}

func (r *starterResult) matches(job *db.ManagedUpdate) bool {
	if r.OperationId != job.OperationId || r.Name != job.Name ||
		r.Requested != job.Tag || r.Digest != job.Digest ||
		len(r.Reason) > 128 {
		return false
	}
	if r.Phase == "rejected" {
		return r.Reason != "" && !r.Committed && r.Result != "success"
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
			exactTag(r.Previous) &&
			packageTag(r.Previous) != packageTag(job.Tag)
	case "rollbackFailed":
		return candidate && !r.Committed && r.Result == "failed"
	case "failed":
		return !r.Committed && r.Result == "failed"
	}
	return false
}

func (s *SoftwareServer) updateResult(node string, data []byte) error {
	var result starterResult
	var old starterResult
	var job db.ManagedUpdate
	var applied bool
	var err error

	if json.Unmarshal(data, &result) != nil || result.OperationId == "" {
		return errConflict
	}
	err = s.managed.Transaction(func(tx *gorm.DB) error {
		lock := clause.Locking{Strength: "UPDATE"}
		err = tx.Clauses(lock).Where("operation_id = ? AND node_id = ?",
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
		if !job.Interrupted {
			applied, err = updateInventory(tx, &job, &result)
			if err != nil {
				return err
			}
		}
		job.Result = data
		job.ActiveNode = nil
		return tx.Save(&job).Error
	})
	if err != nil || !applied {
		return err
	}
	state := ukama.SoftwareStatusType(ukama.UpdateFailed)
	if result.Phase == "completed" {
		state = ukama.UpToDate
	}
	s.publishUpdateResult(node, job.Name, job.Tag, state)
	return nil
}

// Retain late receipts after lease expiry. An older result has no right
// to change inventory after a newer update, repair or re-provisioning.
func superseded(tx *gorm.DB, job *db.ManagedUpdate) (bool, error) {
	var count int64

	err := tx.Model(&db.ManagedUpdate{}).
		Where("node_id = ? AND fence > ?", job.NodeId, job.Fence).
		Count(&count).Error
	if err != nil || count != 0 {
		return true, err
	}
	err = tx.Model(&db.Repair{}).
		Where("node_id = ? AND created_at >= ?", job.NodeId, job.CreatedAt).
		Count(&count).Error
	return count != 0, err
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
	if job.ActiveNode == nil {
		stale, err := superseded(tx, job)
		if err != nil || stale || sw.Status != ukama.UpdateFailed {
			return false, err
		}
	} else if sw.Status != ukama.UpdateInProgress ||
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

func retireUpdate(tx *gorm.DB, job *db.ManagedUpdate, reason string) error {
	result := starterResult{Phase: "unconfirmed", Reason: reason}

	if job.ActiveNode != nil {
		if _, err := updateInventory(tx, job, &result); err != nil {
			return err
		}
		job.ActiveNode = nil
	}
	return tx.Save(job).Error
}

func (s *SoftwareServer) expireUpdate(id string) error {
	var job db.ManagedUpdate

	return s.managed.Transaction(func(tx *gorm.DB) error {
		lock := clause.Locking{Strength: "UPDATE"}
		err := tx.Clauses(lock).Where("operation_id = ?", id).Take(&job).Error
		if err != nil || job.Settled {
			return err
		}
		job.Settled = true
		return retireUpdate(tx, &job, "lease no longer active")
	})
}

// B must be able to request a repair even when A could not send a result.
// Retire the command now and let the normal worker fail the fenced lease.
func (s *SoftwareServer) inRecovery(node string) error {
	var job db.ManagedUpdate

	return s.managed.Transaction(func(tx *gorm.DB) error {
		lock := clause.Locking{Strength: "UPDATE"}
		err := tx.Clauses(lock).Where("active_node = ?", node).Take(&job).Error
		if errors.Is(err, gorm.ErrRecordNotFound) {
			return nil
		}
		if err != nil {
			return err
		}
		job.Interrupted = true
		return retireUpdate(tx, &job, "node entered recovery")
	})
}

// The durable report is also the retry queue. Only the original manager
// operation and its stored fencing token can be completed.
func (s *SoftwareServer) reconcileUpdate(job *db.ManagedUpdate) error {
	var result starterResult

	if job.Settled {
		return nil
	}
	if !time.Now().Before(job.ExpiresAt) {
		return s.expireUpdate(job.OperationId)
	}
	if job.Interrupted {
		result.Phase = "recovery"
	} else if len(job.Result) == 0 {
		return nil
	} else if err := json.Unmarshal(job.Result, &result); err != nil {
		return err
	}
	valid, err := s.validLease(job)
	if err != nil {
		return err
	}
	if valid {
		finish := s.opManager.Fail
		if result.Phase == "completed" {
			finish = s.opManager.Complete
		}
		_, err = finish(job.OperationId, job.Fence, pkg.ServiceName,
			strings.TrimSpace(result.Phase+" "+result.Reason))
		if err != nil {
			return err
		}
	}
	return s.managed.Model(job).Update("settled", true).Error
}

func (s *SoftwareServer) runManaged(ctx context.Context) {
	var jobs []db.ManagedUpdate

	ticker := time.NewTicker(5 * time.Second)
	defer ticker.Stop()
	for {
		err := s.managed.WithContext(ctx).
			Where("settled = false").
			Where("active_node IS NULL OR expires_at <= ?", time.Now()).
			Find(&jobs).Error
		if err != nil {
			log.Errorf("update queue: %v", err)
		} else {
			for i := range jobs {
				if ctx.Err() != nil {
					return
				}
				err = s.reconcileUpdate(&jobs[i])
				if err != nil {
					log.Errorf("operation %s: %v", jobs[i].OperationId, err)
				}
			}
		}
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
		}
	}
}
