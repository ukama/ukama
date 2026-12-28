/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package db

import (
	"errors"

	"gorm.io/gorm"
	"gorm.io/gorm/clause"

	"github.com/ukama/ukama/systems/common/sql"
	"github.com/ukama/ukama/systems/common/uuid"

	log "github.com/sirupsen/logrus"
)

const packageQueueOrder = "start_date ASC, created_at ASC, id ASC"

var ErrPackageInUse = errors.New("package is currently in use")

type PackageRepo interface {
	Add(pkg *Package, nestedFunc func(*Package, []Package, *gorm.DB) error) error
	Get(packageId uuid.UUID) (*Package, error)
	List(simId, dataPlanId, fromStartDate, toSartDate, fromEndDate, toEndDate string,
		isCurrentlyInUse, isExpired *bool, count uint32, sort bool) ([]Package, error)
	Update(packageIds []uuid.UUID, pkg *Package,
		nestedFunc func(*Package, *gorm.DB) error) error
	Delete(packageId uuid.UUID, nestedFunc func(uuid.UUID, *gorm.DB) error) error

	// Deprecated: Use db.PackageRepo.List with simId as filtering param instead.
	GetBySim(simId uuid.UUID) ([]Package, error)
}

type packageRepo struct {
	Db sql.Db
}

func NewPackageRepo(db sql.Db) PackageRepo {
	return &packageRepo{
		Db: db,
	}
}

func (p *packageRepo) Add(pkg *Package,
	nestedFunc func(pkg *Package, queue []Package, tx *gorm.DB) error) error {
	err := p.Db.GetGormDb().Transaction(func(tx *gorm.DB) error {
		err := tx.Clauses(clause.Locking{Strength: "UPDATE"}).Select("id").
			Take(&Sim{}, "id = ?", pkg.SimId).Error
		if err != nil {
			return err
		}

		var queue []Package

		err = tx.Where("sim_id = ?", pkg.SimId).Order(packageQueueOrder).
			Find(&queue).Error
		if err != nil {
			return err
		}

		if nestedFunc != nil {
			nestErr := nestedFunc(pkg, queue, tx)
			if nestErr != nil {
				return nestErr
			}
		}

		log.Info("Adding package", pkg)
		result := tx.Create(pkg)
		if result.Error != nil {
			return result.Error
		}

		return nil
	})

	return err
}

func (p *packageRepo) Get(packageId uuid.UUID) (*Package, error) {
	pkg := &Package{}

	result := p.Db.GetGormDb().Where("id = ?", packageId).First(pkg)
	if result.Error != nil {
		return nil, result.Error
	}

	return pkg, nil
}

func (p *packageRepo) List(simId, dataPlanId, fromStartDate, toStartDate, fromEndDate,
	toEndDate string, isCurrentlyInUse, isExpired *bool, count uint32,
	sort bool) ([]Package, error) {
	packages := []Package{}

	tx := p.Db.GetGormDb().Preload(clause.Associations)

	if simId != "" {
		tx = tx.Where("sim_id = ?", simId)
	}

	if dataPlanId != "" {
		tx = tx.Where("package_id = ?", dataPlanId)
	}

	if fromStartDate != "" {
		tx = tx.Where("start_date >= ?", fromStartDate)
	}

	if toStartDate != "" {
		tx = tx.Where("start_date <= ?", toStartDate)
	}

	if fromEndDate != "" {
		tx = tx.Where("end_date >= ?", fromEndDate)
	}

	if toEndDate != "" {
		tx = tx.Where("end_date <= ?", toEndDate)
	}

	if isCurrentlyInUse != nil {
		tx = tx.Where("is_currently_in_use = ?", *isCurrentlyInUse)
	}

	if isExpired != nil {
		tx = tx.Where("is_expired = ?", *isExpired)
	}

	if sort {
		tx = tx.Order(packageQueueOrder)
	}

	if count > 0 {
		tx = tx.Limit(int(count))
	}

	result := tx.Find(&packages)
	if result.Error != nil {
		return nil, result.Error
	}

	return packages, nil
}

// Deprecated: Use db.PackageRepo.List with simId as filtering param instead.
func (p *packageRepo) GetBySim(simId uuid.UUID) ([]Package, error) {
	var packages []Package

	result := p.Db.GetGormDb().Where(&Package{SimId: simId}).Find(&packages)
	if result.Error != nil {
		return nil, result.Error
	}

	return packages, nil
}

func (p *packageRepo) Update(packageIds []uuid.UUID, pkg *Package,
	nestedFunc func(*Package, *gorm.DB) error) error {
	if len(packageIds) == 0 {
		return nil
	}

	err := p.Db.GetGormDb().Transaction(func(tx *gorm.DB) error {
		if nestedFunc != nil {
			nestErr := nestedFunc(pkg, tx)
			if nestErr != nil {
				return nestErr
			}
		}

		// GORM Updates skips zero-value struct fields, so bool fields like is_currently_in_use
		// cannot be set to false via struct updates alone.
		updates := map[string]interface{}{
			"is_currently_in_use": pkg.IsCurrentlyInUse,
			"is_expired":          pkg.IsExpired,
		}
		if !pkg.StartDate.IsZero() {
			updates["start_date"] = pkg.StartDate
		}
		if !pkg.EndDate.IsZero() {
			updates["end_date"] = pkg.EndDate
		}
		if pkg.DefaultDuration != 0 {
			updates["default_duration"] = pkg.DefaultDuration
		}
		if pkg.UsedDataAtExpiry != 0 {
			updates["used_data_at_expiry"] = pkg.UsedDataAtExpiry
		}

		result := tx.Model(&Package{}).Where("id IN ?", packageIds).Updates(updates)

		if result.Error != nil {
			return result.Error
		}

		if result.RowsAffected == 0 {
			return gorm.ErrRecordNotFound
		}

		return nil
	})

	return err
}

func (p *packageRepo) Delete(packageId uuid.UUID,
	nestedFunc func(uuid.UUID, *gorm.DB) error) error {
	err := p.Db.GetGormDb().Transaction(func(tx *gorm.DB) error {
		result := tx.Where("id = ? AND is_currently_in_use = ?", packageId, false).
			Delete(&Package{})
		if result.Error != nil {
			return result.Error
		}

		if result.RowsAffected == 0 {
			err := tx.Select("id").Take(&Package{}, "id = ?", packageId).Error
			if err != nil {
				return err
			}

			return ErrPackageInUse
		}

		if nestedFunc != nil {
			nestErr := nestedFunc(packageId, tx)
			if nestErr != nil {
				return nestErr
			}
		}

		return nil
	})

	return err
}
