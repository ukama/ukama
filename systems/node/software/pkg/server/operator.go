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

	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

// Preserve an existing per-node pin. Concurrent requests for the same
// release must agree on the bytes before an operation is issued.
func (s *SoftwareServer) releaseDigest(ctx context.Context,
	node, name, tag string) (string, error) {

	var pin db.ReleaseDigest

	store := s.managed.WithContext(ctx)
	lookup := store.Where("node_id = ? AND name = ? AND tag = ?",
		node, name, tag)
	err := lookup.Session(&gorm.Session{}).Take(&pin).Error
	if err == nil {
		return pin.SHA256, nil
	}
	if !errors.Is(err, gorm.ErrRecordNotFound) {
		return "", err
	}
	sha, err := s.artifactDigest(ctx, name, tag)
	if err != nil {
		return "", err
	}
	pin = db.ReleaseDigest{NodeId: node, Name: name, Tag: tag, SHA256: sha}
	skip := clause.OnConflict{DoNothing: true}
	if err = store.Clauses(skip).Create(&pin).Error; err != nil {
		return "", err
	}
	if err = lookup.Take(&pin).Error; err != nil {
		return "", err
	}
	if pin.SHA256 != sha {
		return "", errConflict
	}
	return sha, nil
}
