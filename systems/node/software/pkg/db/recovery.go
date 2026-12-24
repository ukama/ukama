/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package db

import "time"

// A repair ID is scoped to the node and the board's boot counter.
// Preserve the exact signed bytes across retries and server restarts.
type Repair struct {
	NodeId     string  `gorm:"primaryKey"`
	Board      string  `gorm:"primaryKey"`
	RepairId   int64   `gorm:"primaryKey;autoIncrement:false"`
	ActiveNode *string `gorm:"uniqueIndex"`
	Request    []byte  `gorm:"not null"`
	Signature  []byte  `gorm:"not null"`
	Phase      string  `gorm:"not null"`
	Reason     string
	CreatedAt  time.Time
	UpdatedAt  time.Time
}

// The Hub catalog does not identify the bytes for each board.
type ReleaseDigest struct {
	NodeId string `gorm:"primaryKey" json:"nodeId"`
	Name   string `gorm:"primaryKey" json:"name"`
	Tag    string `gorm:"primaryKey" json:"tag"`
	SHA256 string `gorm:"not null" json:"sha256"`
}
