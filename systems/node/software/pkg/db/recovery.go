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
)

// A repair ID is scoped to the node and the board's boot counter.
// Keep the original request for retries and restart recovery.
type Repair struct {
	NodeId     string  `gorm:"primaryKey"`
	Board      string  `gorm:"primaryKey"`
	RepairId   int64   `gorm:"primaryKey;autoIncrement:false"`
	ActiveNode *string `gorm:"uniqueIndex"`
	Request    []byte  `gorm:"not null"`
	Phase      string  `gorm:"not null"`
	Reason     string
	CreatedAt  time.Time
	UpdatedAt  time.Time
}

// MigrateRepairSchema preserves existing rows from the earlier DEV07 schema.
// Fresh databases omit the legacy column entirely.
func MigrateRepairSchema(conn *gorm.DB) error {
	var required bool

	err := conn.Raw(`SELECT EXISTS (
		SELECT 1 FROM information_schema.columns
		WHERE table_schema = current_schema() AND table_name = 'repairs'
		  AND column_name = 'signature' AND is_nullable = 'NO'
		  AND column_default IS NULL
	)`).Scan(&required).Error
	if err != nil || !required {
		return err
	}
	return conn.Exec("ALTER TABLE repairs ALTER COLUMN signature SET DEFAULT ''::bytea").Error
}

// The Hub catalog does not identify the bytes for each board.
type ReleaseDigest struct {
	NodeId string `gorm:"primaryKey" json:"nodeId"`
	Name   string `gorm:"primaryKey" json:"name"`
	Tag    string `gorm:"primaryKey" json:"tag"`
	SHA256 string `gorm:"not null" json:"sha256"`
}

// Receipts can arrive after a locally staged repair with no backend job.
type RepairReceipt struct {
	NodeId    string `gorm:"primaryKey"`
	Board     string `gorm:"primaryKey"`
	RepairId  int64  `gorm:"primaryKey;autoIncrement:false"`
	Phase     string `gorm:"primaryKey"`
	Reason    string
	CreatedAt time.Time
}
