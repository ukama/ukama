/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package db

import (
	"github.com/ukama/ukama/systems/common/sql"
)

type CommitRepo interface {
	Get(hash string) (*Commit, error)
	List(f CommitFilter) ([]Commit, error)
	GetLatest() (*Commit, error)
}

type CommitFilter struct {
	Hash  string
	Limit int
}

type commitRepo struct {
	Db sql.Db
}

func NewCommitRepo(db sql.Db) CommitRepo {
	return &commitRepo{
		Db: db,
	}
}

func (n *commitRepo) Get(hash string) (*Commit, error) {
	var commit Commit

	result := n.Db.GetGormDb().First(&commit, "hash=?", hash)
	if result.Error != nil {
		return nil, result.Error
	}

	return &commit, nil
}

func (n *commitRepo) List(f CommitFilter) ([]Commit, error) {
	var commits []Commit

	q := n.Db.GetGormDb()

	if f.Hash != "" {
		q = q.Where("hash = ?", f.Hash)
	}

	if f.Limit > 0 {
		q = q.Limit(f.Limit)
	}

	result := q.Order("id").Find(&commits)
	if result.Error != nil {
		return nil, result.Error
	}

	return commits, nil
}

func (n *commitRepo) GetLatest() (*Commit, error) {
	var commit Commit

	result := n.Db.GetGormDb().Last(&commit)
	if result.Error != nil {
		return nil, result.Error
	}

	return &commit, nil
}
