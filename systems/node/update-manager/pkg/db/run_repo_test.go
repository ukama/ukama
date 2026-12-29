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

const testNode = "uk-sa2450-tnode-v0-0001"

var runColumns = []string{"id", "network_id", "window_start", "window_end", "status",
	"locks", "created_at", "updated_at"}

var taskColumns = []string{"id", "run_id", "node_id", "app_name", "version", "status",
	"created_at", "updated_at"}

func setupRunRepo(t *testing.T) (sqlmock.Sqlmock, RunRepo) {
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
	return mock, NewRunRepo(testDb{gormDb: gdb})
}

func testRun() *Run {
	start := time.Date(2026, time.December, 28, 1, 0, 0, 0, time.UTC)
	return &Run{
		Id:          uuid.NewV4(),
		NetworkId:   uuid.NewV4(),
		WindowStart: start,
		WindowEnd:   start.Add(3 * time.Hour),
		Status:      RunPending,
	}
}

func TestRunRepoAdd(t *testing.T) {
	mock, repo := setupRunRepo(t)
	run := testRun()

	mock.ExpectBegin()
	mock.ExpectExec(`INSERT INTO "runs"`).
		WithArgs(run.Id, run.NetworkId, run.WindowStart, run.WindowEnd, RunPending,
			nil, sqlmock.AnyArg(), sqlmock.AnyArg()).
		WillReturnResult(sqlmock.NewResult(0, 1))
	mock.ExpectCommit()

	assert.NoError(t, repo.Add(run))
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoGetUnfinished(t *testing.T) {
	mock, repo := setupRunRepo(t)
	run := testRun()
	taskId := uuid.NewV4()
	now := time.Now()

	mock.ExpectQuery(`SELECT \* FROM "runs" WHERE network_id = \$1 AND status NOT IN `+
		`\(\$2,\$3\) ORDER BY created_at,"runs"."id" LIMIT \$4`).
		WithArgs(run.NetworkId, RunDone, RunNotStarted, 1).
		WillReturnRows(sqlmock.NewRows(runColumns).AddRow(run.Id, run.NetworkId,
			run.WindowStart, run.WindowEnd, int64(RunUpdating),
			`[{"operation_id":"op-a","node_id":"`+testNode+`","fencing_token":7}]`,
			now, now))
	mock.ExpectQuery(`SELECT \* FROM "tasks" WHERE "tasks"."run_id" = \$1`).
		WithArgs(run.Id).
		WillReturnRows(sqlmock.NewRows(taskColumns).AddRow(taskId, run.Id, testNode,
			"meshd", "1.2.3", int64(TaskSent), now, now))

	got, err := repo.GetUnfinished(run.NetworkId)

	require.NoError(t, err)
	assert.Equal(t, run.Id, got.Id)
	assert.Equal(t, RunUpdating, got.Status)
	assert.Equal(t, []Lock{{OperationId: "op-a", NodeId: testNode, FencingToken: 7}},
		got.Locks)
	require.Len(t, got.Tasks, 1)
	assert.Equal(t, taskId, got.Tasks[0].Id)
	assert.Equal(t, "meshd", got.Tasks[0].AppName)
	assert.Equal(t, TaskSent, got.Tasks[0].Status)
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoGetUnfinished_NotFound(t *testing.T) {
	mock, repo := setupRunRepo(t)

	mock.ExpectQuery(`SELECT \* FROM "runs"`).WillReturnError(gorm.ErrRecordNotFound)

	got, err := repo.GetUnfinished(uuid.NewV4())

	assert.Nil(t, got)
	assert.ErrorIs(t, err, gorm.ErrRecordNotFound)
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoGetLatest(t *testing.T) {
	mock, repo := setupRunRepo(t)
	run := testRun()
	taskId := uuid.NewV4()
	now := time.Now()

	mock.ExpectQuery(`SELECT \* FROM "runs" WHERE network_id = \$1 `+
		`ORDER BY created_at DESC,"runs"."id" LIMIT \$2`).
		WithArgs(run.NetworkId, 1).
		WillReturnRows(sqlmock.NewRows(runColumns).AddRow(run.Id, run.NetworkId,
			run.WindowStart, run.WindowEnd, int64(RunDone), "null", now, now))
	mock.ExpectQuery(`SELECT \* FROM "tasks" WHERE "tasks"."run_id" = \$1`).
		WithArgs(run.Id).
		WillReturnRows(sqlmock.NewRows(taskColumns).AddRow(taskId, run.Id, testNode,
			"meshd", "1.2.3", int64(TaskDone), now, now))

	got, err := repo.GetLatest(run.NetworkId)

	require.NoError(t, err)
	assert.Equal(t, run.Id, got.Id)
	assert.Equal(t, RunDone, got.Status)
	require.Len(t, got.Tasks, 1)
	assert.Equal(t, TaskDone, got.Tasks[0].Status)
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoGetLatest_NotFound(t *testing.T) {
	mock, repo := setupRunRepo(t)

	mock.ExpectQuery(`SELECT \* FROM "runs"`).WillReturnError(gorm.ErrRecordNotFound)

	got, err := repo.GetLatest(uuid.NewV4())

	assert.Nil(t, got)
	assert.ErrorIs(t, err, gorm.ErrRecordNotFound)
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoExists(t *testing.T) {
	for _, count := range []int64{0, 1} {
		mock, repo := setupRunRepo(t)
		run := testRun()

		mock.ExpectQuery(`SELECT count\(\*\) FROM "runs" WHERE network_id = \$1 AND `+
			`window_start = \$2`).
			WithArgs(run.NetworkId, run.WindowStart).
			WillReturnRows(sqlmock.NewRows([]string{"count"}).AddRow(count))

		exists, err := repo.Exists(run.NetworkId, run.WindowStart)

		assert.NoError(t, err)
		assert.Equal(t, count == 1, exists)
		assert.NoError(t, mock.ExpectationsWereMet())
	}
}

func TestRunRepoSetLocks(t *testing.T) {
	mock, repo := setupRunRepo(t)
	id := uuid.NewV4()
	locks := []Lock{{OperationId: "op-a", NodeId: testNode, FencingToken: 7}}

	mock.ExpectBegin()
	mock.ExpectExec(`UPDATE "runs" SET "status"=\$1,"locks"=\$2,"updated_at"=\$3 `+
		`WHERE "id" = \$4`).
		WithArgs(RunLocked,
			`[{"operation_id":"op-a","node_id":"`+testNode+`","fencing_token":7}]`,
			sqlmock.AnyArg(), id).
		WillReturnResult(sqlmock.NewResult(0, 1))
	mock.ExpectCommit()

	assert.NoError(t, repo.SetLocks(id, locks, RunLocked))
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoSetLocks_Clear(t *testing.T) {
	mock, repo := setupRunRepo(t)
	id := uuid.NewV4()

	mock.ExpectBegin()
	mock.ExpectExec(`UPDATE "runs" SET "status"=\$1,"locks"=\$2,"updated_at"=\$3 `+
		`WHERE "id" = \$4`).
		WithArgs(RunPending, nil, sqlmock.AnyArg(), id).
		WillReturnResult(sqlmock.NewResult(0, 1))
	mock.ExpectCommit()

	assert.NoError(t, repo.SetLocks(id, nil, RunPending))
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoAddTasks(t *testing.T) {
	mock, repo := setupRunRepo(t)
	id := uuid.NewV4()
	tasks := []Task{{Id: uuid.NewV4(), RunId: id, NodeId: testNode, AppName: "meshd",
		Version: "1.2.3", Status: TaskPending}}

	mock.ExpectBegin()
	mock.ExpectExec(`INSERT INTO "tasks"`).
		WithArgs(tasks[0].Id, id, testNode, "meshd", "1.2.3", TaskPending,
			sqlmock.AnyArg(), sqlmock.AnyArg()).
		WillReturnResult(sqlmock.NewResult(0, 1))
	mock.ExpectExec(`UPDATE "runs" SET "status"=\$1,"updated_at"=\$2 WHERE "id" = \$3`).
		WithArgs(RunUpdating, sqlmock.AnyArg(), id).
		WillReturnResult(sqlmock.NewResult(0, 1))
	mock.ExpectCommit()

	assert.NoError(t, repo.AddTasks(id, tasks))
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoAddTasks_EmptyList(t *testing.T) {
	mock, repo := setupRunRepo(t)
	id := uuid.NewV4()

	mock.ExpectBegin()
	mock.ExpectExec(`UPDATE "runs" SET "status"=\$1,"updated_at"=\$2 WHERE "id" = \$3`).
		WithArgs(RunUpdating, sqlmock.AnyArg(), id).
		WillReturnResult(sqlmock.NewResult(0, 1))
	mock.ExpectCommit()

	assert.NoError(t, repo.AddTasks(id, nil))
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoAddTasks_RollsBack(t *testing.T) {
	mock, repo := setupRunRepo(t)
	id := uuid.NewV4()
	tasks := []Task{{Id: uuid.NewV4(), RunId: id, NodeId: testNode, AppName: "meshd",
		Version: "1.2.3"}}

	mock.ExpectBegin()
	mock.ExpectExec(`INSERT INTO "tasks"`).WillReturnError(errors.New("db down"))
	mock.ExpectRollback()

	assert.Error(t, repo.AddTasks(id, tasks))
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoSetStatus(t *testing.T) {
	mock, repo := setupRunRepo(t)
	id := uuid.NewV4()

	mock.ExpectBegin()
	mock.ExpectExec(`UPDATE "runs" SET "status"=\$1,"updated_at"=\$2 WHERE "id" = \$3`).
		WithArgs(RunDone, sqlmock.AnyArg(), id).
		WillReturnResult(sqlmock.NewResult(0, 1))
	mock.ExpectCommit()

	assert.NoError(t, repo.SetStatus(id, RunDone))
	assert.NoError(t, mock.ExpectationsWereMet())
}

func TestRunRepoSetTaskStatus(t *testing.T) {
	mock, repo := setupRunRepo(t)
	id := uuid.NewV4()

	mock.ExpectBegin()
	mock.ExpectExec(`UPDATE "tasks" SET "status"=\$1,"updated_at"=\$2 WHERE "id" = \$3`).
		WithArgs(TaskFailed, sqlmock.AnyArg(), id).
		WillReturnResult(sqlmock.NewResult(0, 1))
	mock.ExpectCommit()

	assert.NoError(t, repo.SetTaskStatus(id, TaskFailed))
	assert.NoError(t, mock.ExpectationsWereMet())
}
