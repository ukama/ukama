/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package db

import (
	"time"

	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/sql"
	"github.com/ukama/ukama/systems/common/uuid"
)

type RunRepo interface {
	Add(run *Run) error
	GetUnfinished(networkId uuid.UUID) (*Run, error)
	GetLatest(networkId uuid.UUID) (*Run, error)
	Exists(networkId uuid.UUID, windowStart time.Time) (bool, error)
	SetLocks(id uuid.UUID, locks []Lock, status RunStatus) error
	AddTasks(id uuid.UUID, tasks []Task) error
	SetStatus(id uuid.UUID, status RunStatus) error
	SetTaskStatus(id uuid.UUID, status TaskStatus) error
}

type runRepo struct {
	db sql.Db
}

func NewRunRepo(db sql.Db) RunRepo {
	return &runRepo{db: db}
}

func (r *runRepo) Add(run *Run) error {
	return r.db.GetGormDb().Create(run).Error
}

func (r *runRepo) GetUnfinished(networkId uuid.UUID) (*Run, error) {
	var run Run
	err := r.db.GetGormDb().Preload("Tasks").
		Where("network_id = ? AND status NOT IN ?", networkId,
			[]RunStatus{RunDone, RunNotStarted}).
		Order("created_at").First(&run).Error
	if err != nil {
		return nil, err
	}
	return &run, nil
}

func (r *runRepo) GetLatest(networkId uuid.UUID) (*Run, error) {
	var run Run
	err := r.db.GetGormDb().Preload("Tasks").Where("network_id = ?", networkId).
		Order("created_at DESC").First(&run).Error
	if err != nil {
		return nil, err
	}
	return &run, nil
}

func (r *runRepo) Exists(networkId uuid.UUID, windowStart time.Time) (bool, error) {
	var count int64
	err := r.db.GetGormDb().Model(&Run{}).
		Where("network_id = ? AND window_start = ?", networkId, windowStart).
		Count(&count).Error
	return count > 0, err
}

func (r *runRepo) SetLocks(id uuid.UUID, locks []Lock, status RunStatus) error {
	return r.db.GetGormDb().Model(&Run{Id: id}).Select("locks", "status").
		Updates(&Run{Locks: locks, Status: status}).Error
}

func (r *runRepo) AddTasks(id uuid.UUID, tasks []Task) error {
	return r.db.GetGormDb().Transaction(func(tx *gorm.DB) error {
		if len(tasks) > 0 {
			if err := tx.Create(&tasks).Error; err != nil {
				return err
			}
		}
		return tx.Model(&Run{Id: id}).Update("status", RunUpdating).Error
	})
}

func (r *runRepo) SetStatus(id uuid.UUID, status RunStatus) error {
	return r.db.GetGormDb().Model(&Run{Id: id}).Update("status", status).Error
}

func (r *runRepo) SetTaskStatus(id uuid.UUID, status TaskStatus) error {
	return r.db.GetGormDb().Model(&Task{Id: id}).Update("status", status).Error
}
