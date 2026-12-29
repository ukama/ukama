/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package db

import (
	"gorm.io/gorm"
	"gorm.io/gorm/clause"

	"github.com/ukama/ukama/systems/common/sql"

	uuid "github.com/ukama/ukama/systems/common/uuid"
)

type PackageRepo interface {
	Add(dataPackage *Package, packageRate *PackageRate) error
	Get(uuid uuid.UUID, includeDeleted bool) (*Package, error)
	GetDetails(uuid.UUID) (*Package, error)
	GetByName(name string) (*Package, error)
	Delete(uuid uuid.UUID) error
	GetAll() ([]Package, error)
	Update(uuid uuid.UUID, updates map[string]interface{}) error
}

type packageRepo struct {
	Db sql.Db
}

func NewPackageRepo(db sql.Db) *packageRepo {
	return &packageRepo{
		Db: db,
	}
}

func (r *packageRepo) Add(dataPackage *Package, packageRate *PackageRate) error {
	tx := r.Db.GetGormDb().Begin()
	if tx.Error != nil {
		return tx.Error
	}

	// PackageRate is written explicitly below, so omit it here: letting gorm
	// auto-create the has-one association as well would leave two
	// package_rates rows for the same package_id, and Preload("PackageRate")
	// would then pick one non-deterministically.
	result := tx.Omit("PackageRate").Create(dataPackage)
	if result.Error != nil {
		tx.Rollback()
		return result.Error
	}

	result = tx.Create(packageRate)
	if result.Error != nil {
		tx.Rollback()
		return result.Error
	}

	return tx.Commit().Error
}

func (p *packageRepo) Get(uuid uuid.UUID, includeDeleted bool) (*Package, error) {
	var _package Package

	tx := p.Db.GetGormDb()
	if includeDeleted {
		tx = tx.Unscoped()
	}

	result := tx.Preload("PackageRate").Where("uuid = ?", uuid).First(&_package)

	if result.Error != nil {
		return nil, result.Error
	}

	return &_package, nil
}

func (p *packageRepo) GetDetails(uuid uuid.UUID) (*Package, error) {
	var _package Package

	result := p.Db.GetGormDb().Preload(clause.Associations).Where("uuid = ?", uuid).
		First(&_package)

	if result.Error != nil {
		return nil, result.Error
	}

	return &_package, nil
}

// GetByName returns the package matching the given name, case-insensitively
// (so "Plan", "plan" and "PLAN" are treated as the same). Soft-deleted packages
// are excluded by GORM, mirroring the partial unique index on LOWER(name) WHERE
// deleted_at IS NULL. Returns gorm.ErrRecordNotFound when the name is free.
func (p *packageRepo) GetByName(name string) (*Package, error) {
	var _package Package

	result := p.Db.GetGormDb().Where("LOWER(name) = LOWER(?)", name).First(&_package)
	if result.Error != nil {
		return nil, result.Error
	}

	return &_package, nil
}

func (p *packageRepo) GetAll() ([]Package, error) {
	var packages []Package
	result := p.Db.GetGormDb().Preload("PackageRate").Find(&packages)

	if result.Error != nil {
		return nil, result.Error
	}
	return packages, nil
}

func (r *packageRepo) Delete(uuid uuid.UUID) error {
	return r.Db.GetGormDb().Transaction(func(tx *gorm.DB) error {
		if err := tx.Where("package_id = ?", uuid).Delete(&PackageRate{}).
			Error; err != nil {
			return err
		}
		if err := tx.Where("package_id = ?", uuid).Delete(&PackageDetails{}).
			Error; err != nil {
			return err
		}
		if err := tx.Where("package_id = ?", uuid).Delete(&PackageMarkup{}).
			Error; err != nil {
			return err
		}
		result := tx.Where("uuid = ?", uuid).Delete(&Package{})
		return result.Error
	})
}

// Update applies the supplied columns. A map is used rather than a struct because
// gorm skips zero-value struct fields, which silently dropped active=false and made
// it impossible to deactivate a package.
func (b *packageRepo) Update(uuid uuid.UUID, updates map[string]interface{}) error {
	if len(updates) == 0 {
		return nil
	}

	tx := b.Db.GetGormDb().Begin()
	if tx.Error != nil {
		return tx.Error
	}

	result := tx.Clauses(clause.Returning{}).Model(&Package{}).Where("uuid = ?", uuid).
		Updates(updates)
	if result.Error != nil {
		tx.Rollback()
		return result.Error
	}

	if result.RowsAffected == 0 {
		tx.Rollback()
		return gorm.ErrRecordNotFound
	}

	// TODO: Update is not updating the associations
	// https://stackoverflow.com/questions/65683156/updates-doesnt-seem-to-update-the-associations

	return tx.Commit().Error
}
