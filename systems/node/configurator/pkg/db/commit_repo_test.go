/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package db_test

import (
	"database/sql/driver"
	"log"
	"regexp"
	"testing"

	"github.com/DATA-DOG/go-sqlmock"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
	"gorm.io/driver/postgres"
	"gorm.io/gorm"

	extsql "database/sql"
	int_db "github.com/ukama/ukama/systems/node/configurator/pkg/db"
)

type UkamaDbMock struct {
	GormDb *gorm.DB
}

func (u UkamaDbMock) Init(model ...interface{}) error {
	panic("implement me")
}

func (u UkamaDbMock) Connect() error {
	panic("implement me")
}

func (u UkamaDbMock) GetGormDb() *gorm.DB {
	return u.GormDb
}

func (u UkamaDbMock) InitDB() error {
	return nil
}

func (u UkamaDbMock) ExecuteInTransaction(dbOperation func(tx *gorm.DB) *gorm.DB,
	nestedFuncs ...func() error) error {
	log.Fatal("implement me")
	return nil
}

func (u UkamaDbMock) ExecuteInTransaction2(dbOperation func(tx *gorm.DB) *gorm.DB,
	nestedFuncs ...func(tx *gorm.DB) error) (err error) {
	log.Fatal("implement me")
	return nil
}

func TestCommitRepo_Get(t *testing.T) {
	const hash = "6b0a48e3d06ae7708b2257321d17b36bd930f670"
	const query = `SELECT * FROM "commits" WHERE hash=$1 AND ` +
		`"commits"."deleted_at" IS NULL ORDER BY "commits"."id" LIMIT $2`

	t.Run("Found", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectQuery(exactQuery(query)).WithArgs(hash, 1).
			WillReturnRows(sqlmock.NewRows([]string{"id", "hash"}).AddRow(1, hash))

		commit, err := int_db.NewCommitRepo(&UkamaDbMock{GormDb: gdb}).Get(hash)

		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
		if assert.NotNil(t, commit) {
			assert.Equal(t, hash, commit.Hash)
		}
	})

	t.Run("NotFound", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectQuery(exactQuery(query)).WithArgs(hash, 1).
			WillReturnRows(sqlmock.NewRows([]string{"id", "hash"}))

		commit, err := int_db.NewCommitRepo(&UkamaDbMock{GormDb: gdb}).Get(hash)

		assert.ErrorIs(t, err, gorm.ErrRecordNotFound)
		assert.NoError(t, mock.ExpectationsWereMet())
		assert.Nil(t, commit)
	})

	t.Run("DbError", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectQuery(exactQuery(query)).WithArgs(hash, 1).
			WillReturnError(extsql.ErrConnDone)

		commit, err := int_db.NewCommitRepo(&UkamaDbMock{GormDb: gdb}).Get(hash)

		assert.ErrorIs(t, err, extsql.ErrConnDone)
		assert.NoError(t, mock.ExpectationsWereMet())
		assert.Nil(t, commit)
	})
}

func TestCommitRepo_GetLatest(t *testing.T) {
	const hash = "6b0a48e3d06ae7708b2257321d17b36bd930f670"
	const query = `SELECT * FROM "commits" WHERE "commits"."deleted_at" IS NULL ` +
		`ORDER BY "commits"."id" DESC LIMIT $1`

	t.Run("Found", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectQuery(exactQuery(query)).WithArgs(1).
			WillReturnRows(sqlmock.NewRows([]string{"id", "hash"}).AddRow(2, hash))

		commit, err := int_db.NewCommitRepo(&UkamaDbMock{GormDb: gdb}).GetLatest()

		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
		if assert.NotNil(t, commit) {
			assert.Equal(t, hash, commit.Hash)
		}
	})

	t.Run("NotFound", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectQuery(exactQuery(query)).WithArgs(1).
			WillReturnRows(sqlmock.NewRows([]string{"id", "hash"}))

		commit, err := int_db.NewCommitRepo(&UkamaDbMock{GormDb: gdb}).GetLatest()

		assert.ErrorIs(t, err, gorm.ErrRecordNotFound)
		assert.NoError(t, mock.ExpectationsWereMet())
		assert.Nil(t, commit)
	})

	t.Run("DbError", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectQuery(exactQuery(query)).WithArgs(1).
			WillReturnError(extsql.ErrConnDone)

		commit, err := int_db.NewCommitRepo(&UkamaDbMock{GormDb: gdb}).GetLatest()

		assert.ErrorIs(t, err, extsql.ErrConnDone)
		assert.NoError(t, mock.ExpectationsWereMet())
		assert.Nil(t, commit)
	})
}

func TestCommitRepo_List(t *testing.T) {
	const hash0 = "6b0a48e3d06ae7708b2257321d17b36bd930f670"
	const hash1 = "6b0a48e3d06ae7708b2257321d17b36bd930f671"

	const base = `SELECT * FROM "commits" WHERE `
	const tail = `"commits"."deleted_at" IS NULL ORDER BY id`

	tests := []struct {
		name   string
		filter int_db.CommitFilter
		query  string
		args   []driver.Value
	}{
		{name: "NoFilter", query: base + tail},
		{name: "Hash", filter: int_db.CommitFilter{Hash: hash0},
			query: base + `hash = $1 AND ` + tail, args: []driver.Value{hash0}},
		{name: "Limit", filter: int_db.CommitFilter{Limit: 2},
			query: base + tail + ` LIMIT $1`, args: []driver.Value{2}},
		{name: "AllFilters", filter: int_db.CommitFilter{Hash: hash0, Limit: 2},
			query: base + `hash = $1 AND ` + tail + ` LIMIT $2`,
			args:  []driver.Value{hash0, 2}},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			gdb, mock := newMockDb(t)
			mock.ExpectQuery(exactQuery(tt.query)).WithArgs(tt.args...).
				WillReturnRows(sqlmock.NewRows([]string{"id", "hash"}).
					AddRow(1, hash0).AddRow(2, hash1))

			commits, err := int_db.NewCommitRepo(&UkamaDbMock{GormDb: gdb}).
				List(tt.filter)

			assert.NoError(t, err)
			assert.NoError(t, mock.ExpectationsWereMet())
			if assert.Len(t, commits, 2) {
				assert.Equal(t, hash0, commits[0].Hash)
				assert.Equal(t, hash1, commits[1].Hash)
			}
		})
	}

	t.Run("NothingFound", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectQuery(exactQuery(base + tail)).
			WillReturnRows(sqlmock.NewRows([]string{"id", "hash"}))

		commits, err := int_db.NewCommitRepo(&UkamaDbMock{GormDb: gdb}).
			List(int_db.CommitFilter{})

		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
		assert.Empty(t, commits)
	})

	t.Run("DbError", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectQuery(exactQuery(base + tail)).WillReturnError(extsql.ErrConnDone)

		commits, err := int_db.NewCommitRepo(&UkamaDbMock{GormDb: gdb}).
			List(int_db.CommitFilter{})

		assert.ErrorIs(t, err, extsql.ErrConnDone)
		assert.NoError(t, mock.ExpectationsWereMet())
		assert.Nil(t, commits)
	})
}

func newMockDb(t *testing.T) (*gorm.DB, sqlmock.Sqlmock) {
	db, mock, err := sqlmock.New()
	require.NoError(t, err)

	gdb, err := gorm.Open(postgres.New(postgres.Config{
		DSN:                  "sqlmock_db_0",
		DriverName:           "postgres",
		Conn:                 db,
		PreferSimpleProtocol: true,
	}), &gorm.Config{})
	require.NoError(t, err)

	return gdb, mock
}

func exactQuery(query string) string {
	return "^" + regexp.QuoteMeta(query) + "$"
}
