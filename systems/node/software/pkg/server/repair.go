/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"bytes"
	"crypto/ed25519"
	"encoding/json"
	"errors"
	"net/url"
	"regexp"
	"strconv"
	"strings"

	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

var token = regexp.MustCompile(`^[a-zA-Z0-9_+][a-zA-Z0-9_.+-]{0,126}$`)
var digest = regexp.MustCompile(`^[a-f0-9]{64}$`)

type repairRequest struct {
	NodeId   string `json:"nodeId"`
	Board    string `json:"board"`
	RepairId int64  `json:"repairId"`
	Kind     string `json:"kind"`
	Release  string `json:"release"`
	SHA256   string `json:"sha256"`
	Size     int64  `json:"size"`
	URL      string `json:"url,omitempty"`
	Space    string `json:"space,omitempty"`
	App      string `json:"app,omitempty"`
	Tag      string `json:"tag,omitempty"`
}

type repairReport struct {
	Board    string `json:"board"`
	RepairId int64  `json:"repairId"`
	Release  string `json:"release"`
	SHA256   string `json:"sha256"`
	Phase    string `json:"phase"`
	Reason   string `json:"reason"`
}

func boardOf(node string) string {
	id, err := ukama.ValidateNodeId(node)
	if err != nil || node != id.String() {
		return ""
	}
	switch id.GetNodeType() {
	case ukama.NODE_ID_TYPE_TOWERNODE, ukama.NODE_ID_TYPE_HOMENODE:
		return "com"
	case ukama.NODE_ID_TYPE_AMPNODE:
		return "anode"
	case ukama.NODE_ID_TYPE_CNODE:
		return "cnode"
	}
	return ""
}

func exactTag(tag string) bool {
	return token.MatchString(tag) && !strings.EqualFold(tag, "latest") &&
		!strings.EqualFold(tag, "current")
}

func (job *repairRequest) valid() bool {
	if job.Board == "" || job.Board != boardOf(job.NodeId) ||
		job.RepairId < 1 || job.Size < 1 || !digest.MatchString(job.SHA256) ||
		!token.MatchString(job.Release) {
		return false
	}
	if job.URL != "" {
		u, err := url.Parse(job.URL)
		if err != nil || u.Scheme != "https" || u.Hostname() == "" ||
			u.User != nil || u.Fragment != "" || len(job.URL) > 2048 ||
			!strings.HasPrefix(job.URL, "https://") {
			return false
		}
	}
	switch job.Kind {
	case "image":
		return job.Space == "" && job.App == "" && job.Tag == ""
	case "app":
		return token.MatchString(job.App) && token.MatchString(job.Space) &&
			exactTag(job.Tag) && job.Size <= 512<<20
	}
	return false
}

func (b *backend) queue(req repairRequest) error {
	if !req.valid() {
		return errInvalid
	}
	data, err := json.Marshal(req)
	if err != nil || len(data) > 8192 {
		return errInvalid
	}
	job := db.Repair{
		NodeId: req.NodeId, Board: req.Board, RepairId: req.RepairId,
		Phase: "queued", ActiveNode: &req.NodeId, Request: data,
		Signature: ed25519.Sign(b.key, data),
	}
	return b.managed.Transaction(func(tx *gorm.DB) error {
		var last db.Repair
		var count int64

		lock := clause.Locking{Strength: "UPDATE"}
		err := tx.Clauses(lock).Where("node_id = ? AND deleted_at IS NULL",
			req.NodeId).Take(&db.Node{}).Error
		if err != nil {
			return err
		}
		rows := tx.Where("node_id = ? AND board = ?", req.NodeId, req.Board)
		err = rows.Order("repair_id DESC").Take(&last).Error
		if err != nil && !errors.Is(err, gorm.ErrRecordNotFound) {
			return err
		}
		if last.RepairId == req.RepairId && bytes.Equal(last.Request, data) {
			return nil
		}
		if last.RepairId >= req.RepairId {
			return errConflict
		}
		err = tx.Model(&db.ManagedUpdate{}).
			Where("active_node = ?", req.NodeId).Count(&count).Error
		if err != nil {
			return err
		}
		if count != 0 {
			return errConflict
		}

		// A new authorization replaces undeliverable work. Older results
		// remain queryable and cannot clear the new job's active slot.
		err = tx.Model(&db.Repair{}).Where("active_node = ?", req.NodeId).
			Update("active_node", nil).Error
		if err != nil {
			return err
		}
		return tx.Create(&job).Error
	})
}

func (b *backend) nextRepair(node string, q url.Values) (*db.Repair, error) {
	var job db.Repair

	after, err := strconv.ParseInt(q.Get("after"), 10, 64)
	board := q.Get("board")
	if err != nil || after < 0 || board == "" || board != boardOf(node) {
		return nil, errInvalid
	}
	if err := b.inRecovery(node); err != nil {
		return nil, err
	}
	err = b.managed.Where("active_node = ? AND board = ?", node, board).
		Where("repair_id > ?", after).Take(&job).Error
	if errors.Is(err, gorm.ErrRecordNotFound) {
		return nil, nil
	}
	return &job, err
}

func finalRepair(phase string) bool {
	return phase == "confirmed" || phase == "failed" ||
		phase == "trial-failed"
}

func (b *backend) repairResult(node string, data []byte) error {
	var report repairReport

	if decode(data, &report) != nil || report.RepairId < 1 ||
		report.Board != boardOf(node) || len(report.Reason) > 128 {
		return errInvalid
	}
	final := finalRepair(report.Phase)
	if !final && report.Phase != "artifact-unavailable" &&
		report.Phase != "trial-armed" {
		return errInvalid
	}

	return b.managed.Transaction(func(tx *gorm.DB) error {
		var job db.Repair
		var signed repairRequest
		lock := clause.Locking{Strength: "UPDATE"}

		err := tx.Clauses(lock).Where("node_id = ? AND board = ?",
			node, report.Board).Where("repair_id = ?", report.RepairId).
			Take(&job).Error
		if err != nil {
			return err
		}
		if decode(job.Request, &signed) != nil ||
			report.Release != signed.Release || report.SHA256 != signed.SHA256 {
			return errConflict
		}
		if job.Phase == report.Phase && job.Reason == report.Reason {
			return nil
		}
		if finalRepair(job.Phase) ||
			(job.Phase == "trial-armed" && !final) {
			return errConflict
		}

		if job.ActiveNode != nil && report.Phase == "confirmed" &&
			signed.Kind == "app" {
			if err := repairedApp(tx, signed); err != nil {
				return err
			}
		}
		// A reboot may skip the intermediate trial-armed notification.
		job.Phase = report.Phase
		job.Reason = report.Reason
		if final {
			job.ActiveNode = nil
		}
		return tx.Save(&job).Error
	})
}

// Only a confirmed repair of the active target can change app inventory.
// An image receipt carries no individual application versions.
func repairedApp(tx *gorm.DB, req repairRequest) error {
	var app db.Software
	var desired db.AppDesiredRelease

	lock := clause.Locking{Strength: "UPDATE"}
	err := tx.Clauses(lock).Where("node_id = ? AND app_name = ?",
		req.NodeId, req.App).Where("deleted_at IS NULL").Take(&app).Error
	if errors.Is(err, gorm.ErrRecordNotFound) {
		// Discovery will add the app when the node comes online.
		return nil
	}
	if err != nil {
		return err
	}
	if app.Status == ukama.UpdateInProgress {
		return errConflict
	}
	err = tx.Where("name = ? AND type = ?", req.App, "app").Take(&desired).Error
	if err == nil {
		app.DesiredVersion = desired.DesiredVersion
	} else if !errors.Is(err, gorm.ErrRecordNotFound) {
		return err
	}
	app.CurrentVersion = req.Tag
	app.Status = ukama.UpToDate
	if app.DesiredVersion != "" &&
		packageTag(app.DesiredVersion) != packageTag(req.Tag) {
		app.Status = ukama.UpdateAvailable
	}
	entry := "repair " + strconv.FormatInt(req.RepairId, 10) +
		" confirmed " + req.Tag
	app.ChangeLogs = append(app.ChangeLogs, entry)
	return tx.Omit("App").Save(&app).Error
}
