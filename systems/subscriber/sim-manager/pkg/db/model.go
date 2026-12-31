/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package db

import (
	"time"

	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
)

type Sim struct {
	Id                 uuid.UUID `gorm:"primaryKey;type:uuid"`
	SubscriberId       uuid.UUID `gorm:"not null;type:uuid"`
	NetworkId          uuid.UUID `gorm:"not null;type:uuid"`
	Package            Package
	Iccid              string `gorm:"index:idx_iccid,unique,where:deleted_at is null;not null;size:22;check:iccid_checker,iccid ~ $$^[0-9]{18,22}$$"`
	Msisdn             string
	Imsi               string
	Type               ukama.SimType
	Status             ukama.SimStatus
	IsPhysical         bool
	ActivationsCount   uint64 `gorm:"default:0"`
	DeactivationsCount uint64 `gorm:"default:0"`
	FirstActivatedOn   time.Time
	LastActivatedOn    time.Time
	TrafficPolicy      uint32
	AllocatedAt        int64 `gorm:"autoCreateTime"`
	UpdatedAt          time.Time
	TerminatedAt       time.Time
	DeletedAt          gorm.DeletedAt `gorm:"index"`
	SyncStatus         ukama.StatusType
	ServiceOffReason   ServiceOffReason `gorm:"default:0"`
}

// Only meaningful while Status is service_off. Every turn-off writes a non-zero reason because gorm struct updates skip zero values.
type ServiceOffReason uint8

const (
	ServiceOffReasonUnknown ServiceOffReason = iota
	ServiceOffReasonNoPackage
	ServiceOffReasonOperator
)

type Package struct {
	Id               uuid.UUID `gorm:"primaryKey;type:uuid"`
	SimId            uuid.UUID `gorm:"uniqueIndex:unique_sim_package_is_currently_in_use,where:is_currently_in_use is true and deleted_at is null;not null;type:uuid"`
	InitialData      uint64
	StartDate        time.Time
	EndDate          time.Time
	DefaultDuration  uint64 // in minutes, cannot be more than 1000 years
	Dlbr             uint64
	Ulbr             uint64
	PackageId        uuid.UUID  `gorm:"not null;type:uuid"`
	PaymentId        *uuid.UUID `gorm:"type:uuid;uniqueIndex"`
	IsCurrentlyInUse bool       `gorm:"uniqueIndex:unique_sim_package_is_currently_in_use,where:is_currently_in_use is true and deleted_at is null;default:false"`
	IsExpired        bool       `gorm:"default:false"`
	UsedDataAtExpiry uint64     `gorm:"default:0"`
	CreatedAt        time.Time
	UpdatedAt        time.Time
	DeletedAt        gorm.DeletedAt `gorm:"index"`
}
