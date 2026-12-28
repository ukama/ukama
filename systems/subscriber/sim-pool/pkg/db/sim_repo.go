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

	ukama "github.com/ukama/ukama/systems/common/ukama"
)

type SimRepo interface {
	Get(isPhysicalSim bool, simType ukama.SimType) (*Sim, error)
	GetByIccid(iccid string) (*Sim, error)
	Claim(isPhysicalSim bool, simType ukama.SimType, iccid string) (*Sim, error)
	Release(iccid string) error
	GetSimsByType(simType ukama.SimType) ([]Sim, error)
	Add(sims []Sim) error
	Delete(id []uint64) error
	UpdateStatus(iccid string, isAllocated, IsFailed bool) error
	GetSims(simType ukama.SimType) ([]Sim, error)
}

type simRepo struct {
	Db sql.Db
}

func NewSimRepo(db sql.Db) *simRepo {
	return &simRepo{
		Db: db,
	}
}

func (s *simRepo) GetSims(simType ukama.SimType) ([]Sim, error) {
	var sim []Sim
	if simType != ukama.SimTypeUnknown {
		result := s.Db.GetGormDb().Where("sim_type = ?", simType).Find(&sim)
		if result.Error != nil {
			return nil, result.Error
		}
	} else {
		result := s.Db.GetGormDb().Find(&sim)
		if result.Error != nil {
			return nil, result.Error
		}
	}
	return sim, nil

}

func (s *simRepo) Get(isPhysicalSim bool, simType ukama.SimType) (*Sim, error) {
	var sim Sim
	result := s.Db.GetGormDb().Where("is_allocated = ?", false).
		Where("is_physical = ?", isPhysicalSim).Where("sim_type = ?", simType).First(&sim)

	if result.Error != nil {
		return nil, result.Error
	}

	return &sim, nil
}

func (s *simRepo) UpdateStatus(iccid string, isAllocated, IsFailed bool) error {
	err := s.Db.GetGormDb().Model(&Sim{}).Where("iccid = ?", iccid).
		Updates(map[string]interface{}{
			"is_allocated": isAllocated,
			"is_failed":    IsFailed,
		}).Error

	if err != nil {
		return err
	}
	return nil
}

func (s *simRepo) GetByIccid(iccid string) (*Sim, error) {
	var sim Sim
	result := s.Db.GetGormDb().Where("is_allocated = ? AND iccid = ?", false, iccid).
		First(&sim)

	if result.Error != nil {
		return nil, result.Error
	}

	return &sim, nil
}

func (s *simRepo) Claim(isPhysicalSim bool, simType ukama.SimType,
	iccid string) (*Sim, error) {
	free := s.Db.GetGormDb().Model(&Sim{}).Select("id").Where("is_allocated = ?", false)
	if iccid != "" {
		free = free.Where("iccid = ?", iccid)
	} else {
		free = free.Where("is_physical = ? AND sim_type = ?", isPhysicalSim, simType)
	}

	free = free.Order("id").Limit(1).
		Clauses(clause.Locking{Strength: "UPDATE", Options: "SKIP LOCKED"})

	var sim Sim
	result := s.Db.GetGormDb().Model(&sim).Clauses(clause.Returning{}).
		Where("id = (?)", free).Update("is_allocated", true)
	if result.Error != nil {
		return nil, result.Error
	}

	if result.RowsAffected == 0 {
		return nil, gorm.ErrRecordNotFound
	}

	return &sim, nil
}

func (s *simRepo) Release(iccid string) error {
	result := s.Db.GetGormDb().Model(&Sim{}).
		Where("iccid = ? AND is_allocated = ?", iccid, true).Update("is_allocated", false)
	if result.Error != nil {
		return result.Error
	}

	if result.RowsAffected == 0 {
		return gorm.ErrRecordNotFound
	}

	return nil
}

func (s *simRepo) GetSimsByType(simType ukama.SimType) ([]Sim, error) {
	var sim []Sim
	result := s.Db.GetGormDb().Where("sim_type = ?", simType).Find(&sim)

	if result.Error != nil {
		return nil, result.Error
	}

	return sim, nil
}

func (s *simRepo) Add(sims []Sim) error {
	e := s.Db.GetGormDb().Create(&sims)
	if e != nil {
		return e.Error
	}

	return nil
}

func (s *simRepo) Delete(Id []uint64) error {
	result := s.Db.GetGormDb().Where("id IN (?)", Id).Delete(&Sim{})
	if result.Error != nil {
		return result.Error
	}
	if result.RowsAffected == 0 {
		return gorm.ErrRecordNotFound
	}

	return nil
}
