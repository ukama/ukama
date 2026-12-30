/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package db

import (
	"gorm.io/gorm/clause"

	"github.com/ukama/ukama/systems/common/sql"
	"github.com/ukama/ukama/systems/common/uuid"
)

type WindowRepo interface {
	Set(window *Window) error
	Get(networkId uuid.UUID) (*Window, error)
	List() ([]Window, error)
}

type windowRepo struct {
	db sql.Db
}

func NewWindowRepo(db sql.Db) WindowRepo {
	return &windowRepo{db: db}
}

func (r *windowRepo) Set(window *Window) error {
	return r.db.GetGormDb().Clauses(clause.OnConflict{
		Columns: []clause.Column{{Name: "network_id"}},
		DoUpdates: clause.AssignmentColumns([]string{"enabled", "days", "start_time",
			"duration_minutes", "timezone", "updated_at"}),
	}).Create(window).Error
}

func (r *windowRepo) Get(networkId uuid.UUID) (*Window, error) {
	var window Window
	if err := r.db.GetGormDb().Where("network_id = ?",
		networkId).First(&window).Error; err != nil {
		return nil, err
	}
	return &window, nil
}

func (r *windowRepo) List() ([]Window, error) {
	var windows []Window
	if err := r.db.GetGormDb().Order("network_id").Find(&windows).Error; err != nil {
		return nil, err
	}
	return windows, nil
}
