/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"errors"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"time"

	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"gorm.io/gorm"
)

const devArtifactRoute = "GET /v1/repairs/artifacts/"

// Use a separate directory containing only digest-named development artifacts.
func (s *SoftwareServer) devArtifactDir() (string, error) {
	dir := os.Getenv("SOFTWARE_LAB_ARTIFACTS")
	if dir == "" {
		home, err := os.UserHomeDir()
		if err != nil {
			return "", err
		}
		dir = filepath.Join(home, "ukama-lab-artifacts")
	}
	if !filepath.IsAbs(dir) {
		return "", errors.New("SOFTWARE_LAB_ARTIFACTS requires an absolute path")
	}
	if err := os.MkdirAll(dir, 0700); err != nil {
		return "", err
	}
	info, err := os.Lstat(dir)
	if err != nil {
		return "", err
	}
	if !info.IsDir() {
		return "", errors.New("SOFTWARE_LAB_ARTIFACTS must be a directory")
	}
	return dir, nil
}

func (b *backend) devArtifact(w http.ResponseWriter, r *http.Request,
	node, sha string) error {
	var job db.Repair
	var req repairRequest

	if !digest.MatchString(sha) {
		return gorm.ErrRecordNotFound
	}
	err := b.managed.WithContext(r.Context()).
		Where("active_node = ? AND node_id = ? AND board = ?", node, node, boardOf(node)).
		Take(&job).Error
	if err != nil {
		return err
	}
	if (job.Phase != "queued" && job.Phase != "artifact-unavailable") ||
		decode(job.Request, &req) != nil || req.NodeId != node ||
		req.Board != job.Board || req.RepairId != job.RepairId ||
		req.SHA256 != sha || req.Size < 1 {
		return gorm.ErrRecordNotFound
	}

	root, err := os.OpenRoot(b.artifacts)
	if err != nil {
		return err
	}
	defer root.Close()
	info, err := root.Lstat(sha)
	if err != nil || !info.Mode().IsRegular() || info.Size() != req.Size {
		return gorm.ErrRecordNotFound
	}
	file, err := root.Open(sha)
	if err != nil {
		return err
	}
	defer file.Close()
	current, err := file.Stat()
	if err != nil || !os.SameFile(info, current) || current.Size() != req.Size {
		return gorm.ErrRecordNotFound
	}

	// Allow the full recovery download window for this response only.
	controller := http.NewResponseController(w)
	err = controller.SetWriteDeadline(time.Now().Add(time.Hour))
	if err != nil && !errors.Is(err, http.ErrNotSupported) {
		return err
	}
	w.Header().Set("Content-Type", "application/octet-stream")
	w.Header().Set("Content-Length", strconv.FormatInt(req.Size, 10))
	if _, err = io.CopyN(w, file, req.Size); err != nil {
		panic(http.ErrAbortHandler)
	}
	return nil
}
