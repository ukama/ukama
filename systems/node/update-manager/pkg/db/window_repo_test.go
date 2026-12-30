/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package db

import (
	"errors"
	"testing"
	"time"

	"github.com/DATA-DOG/go-sqlmock"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
	"gorm.io/driver/postgres"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/uuid"
)

type testDb struct {
	gormDb *gorm.DB
}

func (d testDb) Init(...interface{}) error { return nil }
func (d testDb) Connect() error            { return nil }
func (d testDb) GetGormDb() *gorm.DB       { return d.gormDb }
func (d testDb) ExecuteInTransaction(func(tx *gorm.DB) *gorm.DB,
	...func() error) error {
	return nil
}
func (d testDb) ExecuteInTransaction2(func(tx *gorm.DB) *gorm.DB,
	...func(tx *gorm.DB) error) error {
	return nil
}

var windowColumns = []string{"network_id", "enabled", "days", "start_time", "duration_minutes",
	"timezone", "created_at", "updated_at"}

func setupWindowRepo(t *testing.T) (sqlmock.Sqlmock, WindowRepo) {
	t.Helper()
	sqlDb, mock, err := sqlmock.New()
	require.NoError(t, err)
	gdb, err := gorm.Open(postgres.New(postgres.Config{
		DSN:                  "sqlmock_db_0",
		DriverName:           "postgres",
		Conn:                 sqlDb,
		PreferSimpleProtocol: true,
	}), &gorm.Config{})
	require.NoError(t, err)
	return mock, NewWindowRepo(testDb{gormDb: gdb})
}

func testWindow() *Window {
	return &Window{
		NetworkId:       uuid.NewV4(),
		Enabled:         true,
		Days:            []int32{1, 3},
		StartTime:       "01:00",
		DurationMinutes: 180,
		Timezone:        "Asia/Karachi",
	}
}

func TestWindowRepoSet(t *testing.T) {
	mock, repo := setupWindowRepo(t)
	window := testWindow()

	mock.ExpectBegin()
	mock.ExpectExec(`INSERT INTO "windows" .* ON CONFLICT \("network_id"\) DO UPDATE SET `+
		`"enabled"="excluded"."enabled","days"="excluded"."days",`+
		`"start_time"="excluded"."start_time","duration_minutes"="excluded"."duration_minutes",`+
		`"timezone"="excluded"."timezone","updated_at"="excluded"."updated_at"`).
		WithArgs(window.NetworkId, true, "[1,3]", "01:00", 180, "Asia/Karachi",
			sqlmock.AnyArg(), sqlmock.AnyArg()).
		WillReturnResult(sqlmock.NewResult(0, 1))
	mock.ExpectCommit()

	assert.NoError(t, repo.Set(window))
	assert.False(t, window.UpdatedAt.IsZero())
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestWindowRepoSet_Error(t *testing.T) {
	mock, repo := setupWindowRepo(t)

	mock.ExpectBegin()
	mock.ExpectExec(`INSERT INTO "windows"`).WillReturnError(errors.New("db down"))
	mock.ExpectRollback()

	assert.Error(t, repo.Set(testWindow()))
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestWindowRepoGet(t *testing.T) {
	mock, repo := setupWindowRepo(t)
	window := testWindow()
	now := time.Now()

	mock.ExpectQuery(`SELECT \* FROM "windows" WHERE network_id = \$1`).
		WithArgs(window.NetworkId, 1).
		WillReturnRows(sqlmock.NewRows(windowColumns).AddRow(window.NetworkId, true,
			"[1,3]", "01:00", 180, "Asia/Karachi", now, now))

	got, err := repo.Get(window.NetworkId)

	require.NoError(t, err)
	assert.Equal(t, window.NetworkId, got.NetworkId)
	assert.True(t, got.Enabled)
	assert.Equal(t, []int32{1, 3}, got.Days)
	assert.Equal(t, "01:00", got.StartTime)
	assert.Equal(t, uint32(180), got.DurationMinutes)
	assert.Equal(t, "Asia/Karachi", got.Timezone)
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestWindowRepoGet_NotFound(t *testing.T) {
	mock, repo := setupWindowRepo(t)
	networkId := uuid.NewV4()

	mock.ExpectQuery(`SELECT \* FROM "windows"`).WithArgs(networkId, 1).
		WillReturnError(gorm.ErrRecordNotFound)

	got, err := repo.Get(networkId)

	assert.Nil(t, got)
	assert.ErrorIs(t, err, gorm.ErrRecordNotFound)
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestWindowRepoList(t *testing.T) {
	mock, repo := setupWindowRepo(t)
	first := testWindow()
	second := testWindow()
	second.Enabled = false
	now := time.Now()

	mock.ExpectQuery(`SELECT \* FROM "windows" ORDER BY network_id`).
		WillReturnRows(sqlmock.NewRows(windowColumns).
			AddRow(first.NetworkId, true, "[1,3]", "01:00", 180, "Asia/Karachi", now, now).
			AddRow(second.NetworkId, false, "[0]", "23:00", 90, "UTC", now, now))

	got, err := repo.List()

	require.NoError(t, err)
	require.Len(t, got, 2)
	assert.Equal(t, first.NetworkId, got[0].NetworkId)
	assert.True(t, got[0].Enabled)
	assert.Equal(t, second.NetworkId, got[1].NetworkId)
	assert.False(t, got[1].Enabled)
	assert.Equal(t, []int32{0}, got[1].Days)
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestWindowRepoList_Error(t *testing.T) {
	mock, repo := setupWindowRepo(t)

	mock.ExpectQuery(`SELECT \* FROM "windows"`).WillReturnError(errors.New("db down"))

	got, err := repo.List()

	assert.Nil(t, got)
	assert.Error(t, err)
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestStatusNames(t *testing.T) {
	assert.Equal(t, "not_started", RunNotStarted.String())
	assert.Equal(t, "in_progress", TaskInProgress.String())
	assert.True(t, RunDone.IsFinished())
	assert.True(t, RunNotStarted.IsFinished())
	assert.False(t, RunUpdating.IsFinished())
	assert.True(t, TaskFailed.IsFinished())
	assert.False(t, TaskSent.IsFinished())
}

func TestStatusScan(t *testing.T) {
	var run RunStatus
	var task TaskStatus

	assert.NoError(t, run.Scan(int64(RunLocked)))
	assert.Equal(t, RunLocked, run)
	assert.NoError(t, run.Scan(nil))
	assert.Equal(t, RunPending, run)

	assert.NoError(t, task.Scan(int64(TaskDone)))
	assert.Equal(t, TaskDone, task)
	assert.NoError(t, task.Scan(nil))
	assert.Equal(t, TaskPending, task)

	value, err := RunDone.Value()
	assert.NoError(t, err)
	assert.Equal(t, int64(RunDone), value)
	value, err = TaskFailed.Value()
	assert.NoError(t, err)
	assert.Equal(t, int64(TaskFailed), value)
}
