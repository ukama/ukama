/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package db

import (
	"database/sql/driver"
	"time"

	"github.com/ukama/ukama/systems/common/uuid"
)

type Window struct {
	NetworkId       uuid.UUID `gorm:"primaryKey;type:uuid"`
	Enabled         bool      `gorm:"not null;default:false"`
	Days            []int32   `gorm:"serializer:json;not null"`
	StartTime       string    `gorm:"not null;size:5"`
	DurationMinutes uint32    `gorm:"not null;default:60"`
	Timezone        string    `gorm:"not null;default:'UTC'"`
	CreatedAt       time.Time
	UpdatedAt       time.Time
}

type RunStatus uint8

const (
	RunPending RunStatus = iota
	RunLocked
	RunUpdating
	RunDone
	RunNotStarted
)

func (s RunStatus) String() string {
	return map[RunStatus]string{
		0: "pending", 1: "locked", 2: "updating", 3: "done", 4: "not_started",
	}[s]
}

func (s *RunStatus) Scan(v interface{}) error {
	if v == nil {
		*s = RunPending
		return nil
	}
	*s = RunStatus(v.(int64))
	return nil
}

func (s RunStatus) Value() (driver.Value, error) {
	return int64(s), nil
}

func (s RunStatus) IsFinished() bool {
	return s == RunDone || s == RunNotStarted
}

type Lock struct {
	OperationId  string `json:"operation_id"`
	NodeId       string `json:"node_id"`
	FencingToken uint64 `json:"fencing_token"`
}

type Run struct {
	Id          uuid.UUID `gorm:"primaryKey;type:uuid"`
	NetworkId   uuid.UUID `gorm:"type:uuid;not null;uniqueIndex:idx_run_network_window,priority:1"`
	WindowStart time.Time `gorm:"not null;uniqueIndex:idx_run_network_window,priority:2"`
	WindowEnd   time.Time `gorm:"not null"`
	Status      RunStatus `gorm:"not null;index"`
	Locks       []Lock    `gorm:"serializer:json"`
	Tasks       []Task    `gorm:"foreignKey:RunId"`
	CreatedAt   time.Time
	UpdatedAt   time.Time
}

type TaskStatus uint8

const (
	TaskPending TaskStatus = iota
	TaskSent
	TaskInProgress
	TaskDone
	TaskFailed
)

func (s TaskStatus) String() string {
	return map[TaskStatus]string{
		0: "pending", 1: "sent", 2: "in_progress", 3: "done", 4: "failed",
	}[s]
}

func (s *TaskStatus) Scan(v interface{}) error {
	if v == nil {
		*s = TaskPending
		return nil
	}
	*s = TaskStatus(v.(int64))
	return nil
}

func (s TaskStatus) Value() (driver.Value, error) {
	return int64(s), nil
}

func (s TaskStatus) IsFinished() bool {
	return s == TaskDone || s == TaskFailed
}

type Task struct {
	Id        uuid.UUID  `gorm:"primaryKey;type:uuid"`
	RunId     uuid.UUID  `gorm:"type:uuid;not null;uniqueIndex:idx_task_run_node_app,priority:1"`
	NodeId    string     `gorm:"not null;size:23;uniqueIndex:idx_task_run_node_app,priority:2"`
	AppName   string     `gorm:"not null;uniqueIndex:idx_task_run_node_app,priority:3"`
	Version   string     `gorm:"not null"`
	Status    TaskStatus `gorm:"not null;index"`
	CreatedAt time.Time
	UpdatedAt time.Time
}
