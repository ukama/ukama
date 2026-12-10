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
	"errors"
	"regexp"
	"strings"
	"testing"

	"github.com/DATA-DOG/go-sqlmock"
	"github.com/stretchr/testify/assert"
	"gorm.io/driver/postgres"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/store"
	"github.com/ukama/ukama/systems/common/ukama"

	extsql "database/sql"
	int_db "github.com/ukama/ukama/systems/node/configurator/pkg/db"
)

func TestConfigurationRepo_Get(t *testing.T) {

	t.Run("NodeExist", func(t *testing.T) {
		// Arrange
		nid := ukama.NewVirtualNodeId(ukama.NODE_ID_TYPE_HOMENODE)

		var db *extsql.DB
		var err error

		db, mock, err := sqlmock.New() // mock sql.DB
		assert.NoError(t, err)

		rows := sqlmock.NewRows([]string{"node_id"}).
			AddRow(nid.String())

		mock.ExpectQuery(`^SELECT.*configurations.*`).
			WithArgs(nid.String(), sqlmock.AnyArg()).
			WillReturnRows(rows)

		dialector := postgres.New(postgres.Config{
			DSN:                  "sqlmock_db_0",
			DriverName:           "postgres",
			Conn:                 db,
			PreferSimpleProtocol: true,
		})
		gdb, err := gorm.Open(dialector, &gorm.Config{})
		assert.NoError(t, err)

		r := int_db.NewConfigurationRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		assert.NoError(t, err)

		// Act
		cfg, err := r.Get(nid.String())

		// Assert
		assert.NoError(t, err)

		err = mock.ExpectationsWereMet()
		assert.NoError(t, err)
		if assert.NotNil(t, cfg) {
			assert.Equal(t, nid.String(), cfg.NodeId)
		}
	})

	t.Run("Node Doesn't Exist", func(t *testing.T) {
		// Arrange
		nid := ukama.NewVirtualNodeId(ukama.NODE_ID_TYPE_HOMENODE)
		var db *extsql.DB
		var err error

		db, mock, err := sqlmock.New() // mock sql.DB
		assert.NoError(t, err)

		mock.ExpectQuery(`^SELECT.*configurations.*`).
			WithArgs(nid.String(), sqlmock.AnyArg()).
			WillReturnError(gorm.ErrRecordNotFound)

		dialector := postgres.New(postgres.Config{
			DSN:                  "sqlmock_db_0",
			DriverName:           "postgres",
			Conn:                 db,
			PreferSimpleProtocol: true,
		})
		gdb, err := gorm.Open(dialector, &gorm.Config{})
		assert.NoError(t, err)

		r := int_db.NewConfigurationRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		assert.NoError(t, err)

		// Act
		_, err = r.Get(nid.String())

		// Assert
		if assert.Error(t, err) {
			assert.Equal(t, true, errors.Is(err, gorm.ErrRecordNotFound))
		}

		err = mock.ExpectationsWereMet()
		assert.NoError(t, err)

	})
}

func TestConfigurationRepo_GetLoadsCommits(t *testing.T) {
	const currentHash = "6b0a48e3d06ae7708b2257321d17b36bd930f670"
	const lastHash = "6b0a48e3d06ae7708b2257321d17b36bd930f671"
	const query = `SELECT * FROM "configurations" WHERE node_id=$1 AND ` +
		`"configurations"."deleted_at" IS NULL ORDER BY "configurations"."id" LIMIT $2`
	const commits = `SELECT * FROM "commits" WHERE "commits"."id" = $1 ` +
		`AND "commits"."deleted_at" IS NULL`

	nid := ukama.NewVirtualNodeId(ukama.NODE_ID_TYPE_HOMENODE).String()
	gdb, mock := newMockDb(t)
	mock.ExpectQuery(exactQuery(query)).WithArgs(nid, 1).
		WillReturnRows(sqlmock.NewRows([]string{"id", "node_id", "commit_id",
			"last_commit_id"}).AddRow(1, nid, 1, 2))
	mock.ExpectQuery(exactQuery(commits)).WithArgs(1).
		WillReturnRows(sqlmock.NewRows([]string{"id", "hash"}).AddRow(1, currentHash))
	mock.ExpectQuery(exactQuery(commits)).WithArgs(2).
		WillReturnRows(sqlmock.NewRows([]string{"id", "hash"}).AddRow(2, lastHash))

	cfg, err := int_db.NewConfigurationRepo(&UkamaDbMock{GormDb: gdb}).
		Get(strings.ToUpper(nid))

	assert.NoError(t, err)
	assert.NoError(t, mock.ExpectationsWereMet())
	if assert.NotNil(t, cfg) {
		assert.Equal(t, currentHash, cfg.Commit.Hash)
		assert.Equal(t, lastHash, cfg.LastCommit.Hash)
	}
}

func TestConfigurationRepo_Delete(t *testing.T) {
	const query = `UPDATE "configurations" SET "deleted_at"=$1 WHERE node_id=$2 AND ` +
		`"configurations"."deleted_at" IS NULL`

	nid := ukama.NewVirtualNodeId(ukama.NODE_ID_TYPE_HOMENODE).String()

	t.Run("Deleted", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectBegin()
		mock.ExpectExec(exactQuery(query)).WithArgs(sqlmock.AnyArg(), nid).
			WillReturnResult(sqlmock.NewResult(0, 1))
		mock.ExpectCommit()

		err := int_db.NewConfigurationRepo(&UkamaDbMock{GormDb: gdb}).
			Delete(strings.ToUpper(nid))

		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("DbError", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectBegin()
		mock.ExpectExec(exactQuery(query)).WithArgs(sqlmock.AnyArg(), nid).
			WillReturnError(extsql.ErrConnDone)
		mock.ExpectRollback()

		err := int_db.NewConfigurationRepo(&UkamaDbMock{GormDb: gdb}).Delete(nid)

		assert.ErrorIs(t, err, extsql.ErrConnDone)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestConfigurationRepo_Add(t *testing.T) {

	t.Run("Add", func(t *testing.T) {
		// Arrange

		nid := ukama.NewVirtualNodeId(ukama.NODE_ID_TYPE_HOMENODE)
		hash := ""
		id := 1
		var db *extsql.DB
		var err error

		db, mock, err := sqlmock.New() // mock sql.DB
		assert.NoError(t, err)

		mock.ExpectBegin()

		mock.ExpectQuery(regexp.QuoteMeta(`INSERT`)).
			WithArgs(sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), hash, id).
			WillReturnRows(sqlmock.NewRows([]string{"id"}).AddRow(1))

		mock.ExpectQuery(regexp.QuoteMeta(`INSERT`)).
			WithArgs(sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), hash, id).
			WillReturnRows(sqlmock.NewRows([]string{"id"}).AddRow(1))

		mock.ExpectQuery(regexp.QuoteMeta(`INSERT`)).
			WithArgs(sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), nid.String(),
				int_db.Default, 1, 1, 0).
			WillReturnRows(sqlmock.NewRows([]string{"id"}).AddRow(1))

		mock.ExpectCommit()

		dialector := postgres.New(postgres.Config{
			DSN:                  "sqlmock_db_0",
			DriverName:           "postgres",
			Conn:                 db,
			PreferSimpleProtocol: true,
		})
		gdb, err := gorm.Open(dialector, &gorm.Config{})
		assert.NoError(t, err)

		r := int_db.NewConfigurationRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		assert.NoError(t, err)

		// Act
		err = r.Add(nid.String())

		// Assert
		assert.NoError(t, err)

		err = mock.ExpectationsWereMet()
		assert.NoError(t, err)
	})

}

func TestConfigurationRepo_Update(t *testing.T) {
	const setCommit = `UPDATE "configurations" SET "updated_at"=$1,"commit_id"=$2`
	const setLastCommit = `UPDATE "configurations" SET "updated_at"=$1,` +
		`"last_commit_id"=$2`

	nid := ukama.NewVirtualNodeId(ukama.NODE_ID_TYPE_HOMENODE).String()
	state := int_db.Success
	undefined := int_db.Undefined
	lastState := int_db.Failed
	errDb := errors.New("db down")

	config := int_db.Configuration{Model: gorm.Model{ID: 1}, NodeId: nid,
		Commit: int_db.Commit{Model: gorm.Model{ID: 1}, Hash: "first"}, CommitId: 1,
		LastCommitId: 1}
	commit := func() *int_db.Commit {
		return &int_db.Commit{Model: gorm.Model{ID: 2}, Hash: "second"}
	}
	lastCommit := func() *int_db.Commit {
		return &int_db.Commit{Model: gorm.Model{ID: 3}, Hash: "third"}
	}

	expectCommit := func(mock sqlmock.Sqlmock, update string, c *int_db.Commit) {
		mock.ExpectQuery(regexp.QuoteMeta(`INSERT INTO "commits"`)).
			WithArgs(sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), c.Hash, c.ID).
			WillReturnRows(sqlmock.NewRows([]string{"id"}).AddRow(c.ID))
		mock.ExpectExec(regexp.QuoteMeta(update)).
			WithArgs(sqlmock.AnyArg(), c.ID, config.ID).
			WillReturnResult(sqlmock.NewResult(1, 1))
	}

	tests := []struct {
		name   string
		update int_db.ConfigurationUpdate
		set    string
		args   []driver.Value
	}{
		{name: "Commit",
			update: int_db.ConfigurationUpdate{Commit: commit(), State: &state},
			set:    `SET "state"=$1,"updated_at"=$2 WHERE node_id = $3`,
			args:   []driver.Value{state, sqlmock.AnyArg(), nid}},
		{name: "UndefinedState",
			update: int_db.ConfigurationUpdate{Commit: commit(), State: &undefined},
			set:    `SET "state"=$1,"updated_at"=$2 WHERE node_id = $3`,
			args:   []driver.Value{undefined, sqlmock.AnyArg(), nid}},
		{name: "LastCommit",
			update: int_db.ConfigurationUpdate{LastCommit: lastCommit(),
				LastCommitState: &lastState},
			set:  `SET "last_commit_state"=$1,"updated_at"=$2 WHERE node_id = $3`,
			args: []driver.Value{lastState, sqlmock.AnyArg(), nid}},
		{name: "BothCommits",
			update: int_db.ConfigurationUpdate{Commit: commit(), State: &state,
				LastCommit: lastCommit(), LastCommitState: &lastState},
			set: `SET "last_commit_state"=$1,"state"=$2,"updated_at"=$3 ` +
				`WHERE node_id = $4`,
			args: []driver.Value{lastState, state, sqlmock.AnyArg(), nid}},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			gdb, mock := newMockDb(t)
			mock.ExpectBegin()
			if tt.update.Commit != nil {
				expectCommit(mock, setCommit, tt.update.Commit)
			}
			if tt.update.LastCommit != nil {
				expectCommit(mock, setLastCommit, tt.update.LastCommit)
			}
			mock.ExpectExec(regexp.QuoteMeta(`UPDATE "configurations" ` + tt.set)).
				WithArgs(tt.args...).WillReturnResult(sqlmock.NewResult(1, 1))
			mock.ExpectCommit()

			err := int_db.NewConfigurationRepo(&UkamaDbMock{GormDb: gdb}).
				Update(config, tt.update)

			assert.NoError(t, err)
			assert.NoError(t, mock.ExpectationsWereMet())
		})
	}

	invalid := []struct {
		name   string
		update int_db.ConfigurationUpdate
	}{
		{name: "NoFields"},
		{name: "CommitWithoutState",
			update: int_db.ConfigurationUpdate{Commit: commit()}},
		{name: "StateWithoutCommit",
			update: int_db.ConfigurationUpdate{State: &state}},
		{name: "LastCommitWithoutState",
			update: int_db.ConfigurationUpdate{LastCommit: lastCommit()}},
		{name: "LastCommitStateWithoutCommit",
			update: int_db.ConfigurationUpdate{LastCommitState: &lastState}},
		{name: "OnePairIncomplete",
			update: int_db.ConfigurationUpdate{Commit: commit(), State: &state,
				LastCommit: lastCommit()}},
	}

	for _, tt := range invalid {
		t.Run(tt.name, func(t *testing.T) {
			gdb, mock := newMockDb(t)

			err := int_db.NewConfigurationRepo(&UkamaDbMock{GormDb: gdb}).
				Update(config, tt.update)

			assert.ErrorIs(t, err, store.ErrInvalid)
			assert.NoError(t, mock.ExpectationsWereMet())
		})
	}

	failures := []struct {
		name   string
		update int_db.ConfigurationUpdate
		expect func(mock sqlmock.Sqlmock)
	}{
		{name: "CommitFailure",
			update: int_db.ConfigurationUpdate{Commit: commit(), State: &state},
			expect: func(mock sqlmock.Sqlmock) {
				mock.ExpectQuery(regexp.QuoteMeta(`INSERT INTO "commits"`)).
					WillReturnError(errDb)
			}},
		{name: "LastCommitFailure",
			update: int_db.ConfigurationUpdate{Commit: commit(), State: &state,
				LastCommit: lastCommit(), LastCommitState: &lastState},
			expect: func(mock sqlmock.Sqlmock) {
				expectCommit(mock, setCommit, commit())
				mock.ExpectQuery(regexp.QuoteMeta(`INSERT INTO "commits"`)).
					WillReturnError(errDb)
			}},
		{name: "StateFailure",
			update: int_db.ConfigurationUpdate{Commit: commit(), State: &state},
			expect: func(mock sqlmock.Sqlmock) {
				expectCommit(mock, setCommit, commit())
				mock.ExpectExec(regexp.QuoteMeta(`UPDATE "configurations" SET "state"`)).
					WillReturnError(errDb)
			}},
	}

	for _, tt := range failures {
		t.Run(tt.name, func(t *testing.T) {
			gdb, mock := newMockDb(t)
			mock.ExpectBegin()
			tt.expect(mock)
			mock.ExpectRollback()

			err := int_db.NewConfigurationRepo(&UkamaDbMock{GormDb: gdb}).
				Update(config, tt.update)

			assert.ErrorIs(t, err, errDb)
			assert.NoError(t, mock.ExpectationsWereMet())
		})
	}
}

func TestConfigurationRepo_List(t *testing.T) {
	const currentHash = "6b0a48e3d06ae7708b2257321d17b36bd930f670"
	const lastHash = "6b0a48e3d06ae7708b2257321d17b36bd930f671"

	const base = `SELECT * FROM "configurations" WHERE `
	const tail = `"configurations"."deleted_at" IS NULL ORDER BY id`
	const commits = `SELECT * FROM "commits" WHERE "commits"."id" = $1 ` +
		`AND "commits"."deleted_at" IS NULL`

	nid := ukama.NewVirtualNodeId(ukama.NODE_ID_TYPE_HOMENODE).String()
	state := int_db.Undefined
	lastState := int_db.Failed

	commitIn := func(column, arg string) string {
		return column + ` IN (SELECT "id" FROM "commits" WHERE hash = ` + arg +
			` AND "commits"."deleted_at" IS NULL) AND `
	}

	tests := []struct {
		name   string
		filter int_db.ConfigurationFilter
		query  string
		args   []driver.Value
	}{
		{name: "NoFilter", query: base + tail},
		{name: "NodeId",
			filter: int_db.ConfigurationFilter{NodeId: strings.ToUpper(nid)},
			query:  base + `node_id = $1 AND ` + tail, args: []driver.Value{nid}},
		{name: "State", filter: int_db.ConfigurationFilter{State: &state},
			query: base + `state = $1 AND ` + tail, args: []driver.Value{state}},
		{name: "LastCommitState",
			filter: int_db.ConfigurationFilter{LastCommitState: &lastState},
			query:  base + `last_commit_state = $1 AND ` + tail,
			args:   []driver.Value{lastState}},
		{name: "CommitHash",
			filter: int_db.ConfigurationFilter{CommitHash: currentHash},
			query:  base + commitIn("commit_id", "$1") + tail,
			args:   []driver.Value{currentHash}},
		{name: "LastCommitHash",
			filter: int_db.ConfigurationFilter{LastCommitHash: lastHash},
			query:  base + commitIn("last_commit_id", "$1") + tail,
			args:   []driver.Value{lastHash}},
		{name: "Limit", filter: int_db.ConfigurationFilter{Limit: 5},
			query: base + tail + ` LIMIT $1`, args: []driver.Value{5}},
		{name: "AllFilters",
			filter: int_db.ConfigurationFilter{NodeId: nid, State: &state,
				LastCommitState: &lastState, CommitHash: currentHash,
				LastCommitHash: lastHash, Limit: 5},
			query: base + `node_id = $1 AND state = $2 AND last_commit_state = $3 AND ` +
				commitIn("commit_id", "$4") + commitIn("last_commit_id", "$5") + tail +
				` LIMIT $6`,
			args: []driver.Value{nid, state, lastState, currentHash, lastHash, 5}},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			gdb, mock := newMockDb(t)
			mock.ExpectQuery(exactQuery(tt.query)).WithArgs(tt.args...).
				WillReturnRows(sqlmock.NewRows([]string{"id", "node_id", "commit_id",
					"last_commit_id"}).AddRow(1, nid, 1, 2))
			mock.ExpectQuery(exactQuery(commits)).WithArgs(1).
				WillReturnRows(sqlmock.NewRows([]string{"id", "hash"}).
					AddRow(1, currentHash))
			mock.ExpectQuery(exactQuery(commits)).WithArgs(2).
				WillReturnRows(sqlmock.NewRows([]string{"id", "hash"}).
					AddRow(2, lastHash))

			configs, err := int_db.NewConfigurationRepo(&UkamaDbMock{GormDb: gdb}).
				List(tt.filter)

			assert.NoError(t, err)
			assert.NoError(t, mock.ExpectationsWereMet())
			if assert.Len(t, configs, 1) {
				assert.Equal(t, nid, configs[0].NodeId)
				assert.Equal(t, currentHash, configs[0].Commit.Hash)
				assert.Equal(t, lastHash, configs[0].LastCommit.Hash)
			}
		})
	}

	t.Run("NothingFound", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectQuery(exactQuery(base + tail)).
			WillReturnRows(sqlmock.NewRows([]string{"id", "node_id"}))

		configs, err := int_db.NewConfigurationRepo(&UkamaDbMock{GormDb: gdb}).
			List(int_db.ConfigurationFilter{})

		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
		assert.Empty(t, configs)
	})

	t.Run("DbError", func(t *testing.T) {
		gdb, mock := newMockDb(t)
		mock.ExpectQuery(exactQuery(base + tail)).WillReturnError(extsql.ErrConnDone)

		configs, err := int_db.NewConfigurationRepo(&UkamaDbMock{GormDb: gdb}).
			List(int_db.ConfigurationFilter{})

		assert.ErrorIs(t, err, extsql.ErrConnDone)
		assert.NoError(t, mock.ExpectationsWereMet())
		assert.Nil(t, configs)
	})
}
