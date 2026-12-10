/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package db

import (
	"fmt"
	"strings"

	"gorm.io/gorm"
	"gorm.io/gorm/clause"

	"github.com/ukama/ukama/systems/common/sql"
	"github.com/ukama/ukama/systems/common/store"
)

type ConfigurationRepo interface {
	Add(id string) error
	Get(id string) (*Configuration, error)
	List(f ConfigurationFilter) ([]Configuration, error)
	Update(c Configuration, ch ConfigurationUpdate) error
	Delete(id string) error
}

type ConfigurationFilter struct {
	NodeId          string
	State           *CommitState
	LastCommitState *CommitState
	CommitHash      string
	LastCommitHash  string
	Limit           int
}

type ConfigurationUpdate struct {
	Commit          *Commit
	State           *CommitState
	LastCommit      *Commit
	LastCommitState *CommitState
}

type configurationRepo struct {
	Db sql.Db
}

func NewConfigurationRepo(db sql.Db) ConfigurationRepo {
	return &configurationRepo{
		Db: db,
	}
}

func (n *configurationRepo) Add(node string) error {
	def := Commit{
		Model: gorm.Model{
			ID: 1,
		},
	}
	config := Configuration{
		NodeId:     node,
		State:      Default,
		LastCommit: def,
		Commit:     def,
	}

	notDeleted := clause.Where{Exprs: []clause.Expression{
		clause.Expr{SQL: "deleted_at IS NULL"}}}

	r := n.Db.GetGormDb().Clauses(clause.OnConflict{
		Columns:     []clause.Column{{Name: "node_id"}},
		TargetWhere: notDeleted,
		DoNothing:   true,
	}).Create(&config)

	return r.Error
}

func (n *configurationRepo) Get(id string) (*Configuration, error) {
	var config Configuration

	result := n.Db.GetGormDb().Preload("Commit").Preload("LastCommit").
		First(&config, "node_id=?", strings.ToLower(id))
	if result.Error != nil {
		return nil, result.Error
	}

	return &config, nil
}

func (n *configurationRepo) List(f ConfigurationFilter) ([]Configuration, error) {
	var configs []Configuration

	db := n.Db.GetGormDb()
	q := db.Preload("Commit").Preload("LastCommit")

	if f.NodeId != "" {
		q = q.Where("node_id = ?", strings.ToLower(f.NodeId))
	}

	if f.State != nil {
		q = q.Where("state = ?", *f.State)
	}

	if f.LastCommitState != nil {
		q = q.Where("last_commit_state = ?", *f.LastCommitState)
	}

	if f.CommitHash != "" {
		q = q.Where("commit_id IN (?)", db.Model(&Commit{}).Select("id").
			Where("hash = ?", f.CommitHash))
	}

	if f.LastCommitHash != "" {
		q = q.Where("last_commit_id IN (?)", db.Model(&Commit{}).Select("id").
			Where("hash = ?", f.LastCommitHash))
	}

	if f.Limit > 0 {
		q = q.Limit(f.Limit)
	}

	result := q.Order("id").Find(&configs)
	if result.Error != nil {
		return nil, result.Error
	}

	return configs, nil
}

func (n *configurationRepo) Delete(id string) error {
	var configs Configuration

	result := n.Db.GetGormDb().Where("node_id=?", strings.ToLower(id)).Delete(&configs)
	if result.Error != nil {
		return result.Error
	}

	return nil
}

func (n *configurationRepo) Update(c Configuration, ch ConfigurationUpdate) error {
	if (ch.Commit == nil) != (ch.State == nil) ||
		(ch.LastCommit == nil) != (ch.LastCommitState == nil) {
		return fmt.Errorf("configuration update needs both a commit and its state: %w",
			store.ErrInvalid)
	}

	if ch.Commit == nil && ch.LastCommit == nil {
		return fmt.Errorf("configuration update has no fields: %w", store.ErrInvalid)
	}

	return n.Db.GetGormDb().Transaction(func(tx *gorm.DB) error {
		states := map[string]any{}

		if ch.Commit != nil {
			err := tx.Model(&c).Association("Commit").Replace(ch.Commit)
			if err != nil {
				return fmt.Errorf("error updating commit of node %s: %w", c.NodeId, err)
			}

			states["state"] = *ch.State
		}

		if ch.LastCommit != nil {
			err := tx.Model(&c).Association("LastCommit").Replace(ch.LastCommit)
			if err != nil {
				return fmt.Errorf("error updating last commit of node %s: %w", c.NodeId,
					err)
			}

			states["last_commit_state"] = *ch.LastCommitState
		}

		err := tx.Model(&Configuration{}).Where("node_id = ?", c.NodeId).
			Updates(states).Error
		if err != nil {
			return fmt.Errorf("error updating commit states of node %s: %w", c.NodeId,
				err)
		}

		return nil
	})
}
