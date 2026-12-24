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
	"encoding/json"
	"errors"
	"strings"
	"time"

	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

var errResultConflict = errors.New("result conflicts with the update")

type receipt struct {
	OperationID string `json:"operationId"`
	Sequence    int64  `json:"sequence"`
}

type result struct {
	receipt
	Version     int    `json:"version"`
	NodeID      string `json:"nodeId"`
	Board       string `json:"board"`
	Space       string `json:"space"`
	Name        string `json:"name"`
	Generation  int64  `json:"generation"`
	Policy      policy `json:"policy"`
	Status      string `json:"status"`
	Reason      string `json:"reason"`
	Restoration string `json:"restoration"`
	Requested   build  `json:"requested"`
	Observed    *build `json:"observed"`
	Committed   *build `json:"committed"`
}

// encoding/json accepts repeated keys. Reject duplicates including case
// aliases and require explicit nulls for missing build observations.
func resultFields(raw []byte, count int) bool {
	var dec = json.NewDecoder(bytes.NewReader(raw))
	var fields = make(map[string]bool)
	var value json.RawMessage
	start, err := dec.Token()
	if err != nil || start != json.Delim('{') {
		return false
	}
	for dec.More() {
		token, err := dec.Token()
		name, ok := token.(string)
		if err != nil || !ok || fields[strings.ToLower(name)] {
			return false
		}
		fields[strings.ToLower(name)] = true
		if dec.Decode(&value) != nil || len(value) == 0 {
			return false
		}
		if value[0] == '{' && (count == 2 || !resultFields(value, 2)) {
			return false
		}
	}
	return len(fields) == count
}

// Version 1 has one terminal event per operation.
func (r *result) validFor(c command) bool {
	if r.Version != 1 || r.Sequence != 1 || r.OperationID != c.OperationID ||
		r.NodeID != c.NodeID || r.Board != c.Board || r.Space != c.Space ||
		r.Name != c.Name || r.Generation != c.Generation ||
		r.Policy != c.Policy || r.Requested != c.Requested {
		return false
	}
	if r.Observed != nil && !r.Observed.valid() {
		return false
	}
	if r.Status == "succeeded" {
		return r.Reason == "verified" && r.Restoration == "notNeeded" &&
			r.Observed != nil && r.Observed.matches(c.Requested) &&
			r.Committed != nil && r.Committed.matches(c.Requested)
	}
	if r.Status != "failed" {
		return false
	}
	if r.Committed != nil && !r.Committed.matches(c.ExpectedBase) {
		return false
	}
	switch r.Reason {
	case "command_expired":
		return r.Restoration == "notNeeded" && r.Observed == nil &&
			r.Committed != nil
	case "local_fault", "storage_fault", "proof_failed", "proof_timeout",
		"build_mismatch":
	default:
		return false
	}
	switch r.Restoration {
	case "restored":
		return r.Committed != nil && r.Observed != nil &&
			r.Observed.matches(c.ExpectedBase)
	case "notNeeded", "failed":
		return true
	}
	return false
}

// A retried receipt confirms only the previously committed outcome.
// Field order and insignificant JSON whitespace do not change that outcome.
func (r *result) persist(tx *gorm.DB) error {
	var job db.UpdateJob
	var wire envelope
	var saved request
	var lock = clause.Locking{Strength: "UPDATE"}
	var sw db.Software
	var desired db.AppDesiredRelease

	raw, err := json.Marshal(r)
	if err != nil {
		return err
	}
	err = tx.Clauses(lock).Where("operation_id = ? AND node_id = ?",
		r.OperationID, r.NodeID).Take(&job).Error
	if errors.Is(err, gorm.ErrRecordNotFound) {
		return errResultConflict
	}
	if err != nil {
		return err
	}
	if job.ActiveNode == nil {
		if bytes.Equal(job.Result, raw) {
			return nil
		}
		return errResultConflict
	}
	if *job.ActiveNode != r.NodeID || job.Generation != r.Generation ||
		decodeRecord(job.Envelope, &wire) != nil ||
		decodeRecord(wire.Payload, &saved) != nil ||
		!r.validFor(saved.Command) {
		return errResultConflict
	}

	err = tx.Clauses(lock).Where("id = ? AND node_id = ? AND app_name = ?",
		job.SoftwareID, r.NodeID, r.Name).
		Where("deleted_at IS NULL").Take(&sw).Error
	if errors.Is(err, gorm.ErrRecordNotFound) {
		// Deprovisioning deletes inventory. Retain the authenticated
		// history without recreating or updating a different node.
		return r.record(tx, &job, raw)
	}
	if err != nil {
		return err
	}
	if sw.Status != ukama.UpdateInProgress || sw.DesiredVersion != job.Tag {
		return errResultConflict
	}

	// Keep a newer promotion made while the node was updating.
	err = tx.Where("name = ? AND type = ?", r.Name, "app").
		Take(&desired).Error
	if err == nil {
		sw.DesiredVersion = desired.DesiredVersion
	} else if !errors.Is(err, gorm.ErrRecordNotFound) {
		return err
	}

	if r.Committed != nil {
		sw.CurrentVersion = r.Committed.Tag
	}
	sw.Status = ukama.UpdateFailed
	if r.Status == "succeeded" {
		sw.Status = ukama.UpToDate
		if version(sw.CurrentVersion) != version(sw.DesiredVersion) {
			sw.Status = ukama.UpdateAvailable
		}
	}
	note := r.OperationID + " " + r.Reason + " " + r.Restoration
	sw.ChangeLogs = append(sw.ChangeLogs, note)
	err = tx.Select("CurrentVersion", "DesiredVersion", "Status",
		"ChangeLogs").Updates(&sw).Error
	if err != nil {
		return err
	}
	return r.record(tx, &job, raw)
}

func (r *result) record(tx *gorm.DB, job *db.UpdateJob, raw []byte) error {
	job.ActiveNode = nil
	job.Uncertain = false
	job.Result = raw
	job.Outcome = r.Status
	job.NextAttempt = time.Now()
	if r.Committed != nil {
		job.Committed = r.Committed.Tag
		job.Digest = r.Committed.SHA256
	}
	return tx.Select("ActiveNode", "Result", "Outcome", "NextAttempt",
		"Committed", "Digest", "Uncertain").Updates(job).Error
}
