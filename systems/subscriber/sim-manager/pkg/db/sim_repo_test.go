/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package db_test

import (
	"database/sql"
	"database/sql/driver"
	"errors"
	"regexp"
	"testing"

	"github.com/DATA-DOG/go-sqlmock"
	"github.com/tj/assert"
	"gorm.io/driver/postgres"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/subscriber/sim-manager/pkg/db"

	log "github.com/sirupsen/logrus"
)

const (
	testIccid = "8910300123456789053"
	testImsi  = "001012223334445"
)

var (
	validNestedSimFunc = func(sim *db.Sim, tx *gorm.DB) error {
		return nil
	}
	unvalidNestedSimFunc = func(sim *db.Sim, tx *gorm.DB) error {
		return errors.New("some errors occurred")
	}
)

type UkamaDbMock struct {
	GormDb *gorm.DB
}

func (u UkamaDbMock) Init(model ...interface{}) error {
	panic("implement me: Init()")
}

func (u UkamaDbMock) Connect() error {
	panic("implement me: Connect()")
}

func (u UkamaDbMock) GetGormDb() *gorm.DB {
	return u.GormDb
}

func (u UkamaDbMock) InitDB() error {
	return nil
}

func (u UkamaDbMock) ExecuteInTransaction(dbOperation func(tx *gorm.DB) *gorm.DB,
	nestedFuncs ...func() error) error {
	log.Fatal("implement me: ExecuteInTransaction()")
	return nil
}

func (u UkamaDbMock) ExecuteInTransaction2(dbOperation func(tx *gorm.DB) *gorm.DB,
	nestedFuncs ...func(tx *gorm.DB) error) error {
	log.Fatal("implement me: ExecuteInTransaction2()")
	return nil
}

func TestSimRepo_Add(t *testing.T) {
	t.Run("AddSim", func(t *testing.T) {
		sim := db.Sim{
			Id:           uuid.NewV4(),
			SubscriberId: uuid.NewV4(),
		}

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		mock.ExpectExec(regexp.QuoteMeta(`INSERT`)).
			WithArgs(sim.Id, sim.SubscriberId, sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg()).
			WillReturnResult(sqlmock.NewResult(1, 1))

		mock.ExpectCommit()

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Add(&sim, nil)

		// Assert
		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("AddSimError", func(t *testing.T) {
		sim := db.Sim{
			Id:           uuid.NewV4(),
			SubscriberId: uuid.NewV4(),
		}

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		mock.ExpectExec(regexp.QuoteMeta(`INSERT`)).
			WithArgs(sim.Id, sim.SubscriberId, sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg()).
			WillReturnError(sql.ErrNoRows)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Add(&sim, validNestedSimFunc)

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("AddSimNestedFuncError", func(t *testing.T) {
		sim := db.Sim{
			Id:           uuid.NewV4(),
			SubscriberId: uuid.NewV4(),
		}

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Add(&sim, unvalidNestedSimFunc)

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestSimRepo_AddWithPackage(t *testing.T) {
	newSim := func() *db.Sim {
		return &db.Sim{
			Id:           uuid.NewV4(),
			SubscriberId: uuid.NewV4(),
			Package: db.Package{
				Id:               uuid.NewV4(),
				PackageId:        uuid.NewV4(),
				IsCurrentlyInUse: true,
			},
		}
	}

	expectPackageInsert := func(mock sqlmock.Sqlmock, sim *db.Sim) *sqlmock.ExpectedExec {
		args := []driver.Value{sim.Package.Id, sim.Id}
		for len(args) < 15 {
			args = append(args, sqlmock.AnyArg())
		}

		mock.ExpectBegin()
		mock.ExpectExec(regexp.QuoteMeta(`INSERT INTO "sims"`)).
			WillReturnResult(sqlmock.NewResult(1, 1))

		return mock.ExpectExec(regexp.QuoteMeta(`INSERT INTO "packages"`)).
			WithArgs(args...)
	}

	t.Run("SimAndPackageSavedTogether", func(t *testing.T) {
		sim := newSim()
		mock, gdb := prepareDb(t)

		expectPackageInsert(mock, sim).WillReturnResult(sqlmock.NewResult(1, 1))
		mock.ExpectCommit()

		err := db.NewSimRepo(&UkamaDbMock{GormDb: gdb}).Add(sim, nil)

		assert.NoError(t, err)
		assert.Equal(t, sim.Id, sim.Package.SimId)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("PackageErrorRollsBackSim", func(t *testing.T) {
		sim := newSim()
		mock, gdb := prepareDb(t)

		expectPackageInsert(mock, sim).WillReturnError(errors.New("insert failure"))
		mock.ExpectRollback()

		err := db.NewSimRepo(&UkamaDbMock{GormDb: gdb}).Add(sim, nil)

		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestSimRepo_AddWithSubscriberLimit(t *testing.T) {
	const limit = uint32(1)

	lockQuery := regexp.QuoteMeta(`SELECT pg_advisory_xact_lock(hashtextextended($1, 0))`)
	countQuery := `^SELECT count\(\*\) FROM "sims" WHERE \(subscriber_id = \$1 AND ` +
		`status <> \$2\) AND "sims"."deleted_at" IS NULL`

	expectSlotCheck := func(mock sqlmock.Sqlmock, sim *db.Sim, heldSims int) {
		mock.ExpectBegin()
		mock.ExpectExec(lockQuery).WithArgs(sim.SubscriberId.String()).
			WillReturnResult(sqlmock.NewResult(0, 0))
		mock.ExpectQuery(countQuery).
			WithArgs(sim.SubscriberId.String(), ukama.SimStatusTerminated).
			WillReturnRows(sqlmock.NewRows([]string{"count"}).AddRow(heldSims))
	}

	t.Run("BelowLimitSavesSim", func(t *testing.T) {
		sim := &db.Sim{Id: uuid.NewV4(), SubscriberId: uuid.NewV4()}
		mock, gdb := prepareDb(t)

		expectSlotCheck(mock, sim, 0)
		mock.ExpectExec(regexp.QuoteMeta(`INSERT INTO "sims"`)).
			WillReturnResult(sqlmock.NewResult(1, 1))
		mock.ExpectCommit()

		nestedCalled := false
		err := db.NewSimRepo(&UkamaDbMock{GormDb: gdb}).AddWithSubscriberLimit(sim, limit,
			func(*db.Sim, *gorm.DB) error {
				nestedCalled = true
				return nil
			})

		assert.NoError(t, err)
		assert.True(t, nestedCalled)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("LimitReachedSavesNothing", func(t *testing.T) {
		sim := &db.Sim{Id: uuid.NewV4(), SubscriberId: uuid.NewV4()}
		mock, gdb := prepareDb(t)

		expectSlotCheck(mock, sim, 1)
		mock.ExpectRollback()

		err := db.NewSimRepo(&UkamaDbMock{GormDb: gdb}).AddWithSubscriberLimit(sim, limit,
			unvalidNestedSimFunc)

		assert.True(t, errors.Is(err, db.ErrSubscriberSimLimitReached))
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("LockErrorSavesNothing", func(t *testing.T) {
		sim := &db.Sim{Id: uuid.NewV4(), SubscriberId: uuid.NewV4()}
		mock, gdb := prepareDb(t)

		mock.ExpectBegin()
		mock.ExpectExec(lockQuery).WithArgs(sim.SubscriberId.String()).
			WillReturnError(errors.New("lock failure"))
		mock.ExpectRollback()

		err := db.NewSimRepo(&UkamaDbMock{GormDb: gdb}).AddWithSubscriberLimit(sim, limit,
			nil)

		assert.Error(t, err)
		assert.False(t, errors.Is(err, db.ErrSubscriberSimLimitReached))
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestSimRepo_Get(t *testing.T) {
	t.Run("SimFound", func(t *testing.T) {
		var (
			simId     = uuid.NewV4()
			netId     = uuid.NewV4()
			subId     = uuid.NewV4()
			packageId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)
		simRow := sqlmock.NewRows([]string{"id", "network_id", "subscriber_id"}).
			AddRow(simId, netId, subId)
		packageRow := sqlmock.NewRows([]string{"id", "sim_id"}).
			AddRow(packageId, simId)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs(simId, sqlmock.AnyArg()).
			WillReturnRows(simRow)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnRows(packageRow)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		sim, err := r.Get(simId)

		// Assert
		assert.NoError(t, err)
		assert.NotNil(t, sim)
		assert.Equal(t, packageId, sim.Package.Id)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("SimNotFound", func(t *testing.T) {
		var simId = uuid.NewV4()

		mock, gdb := prepareDb(t)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs(simId, sqlmock.AnyArg()).
			WillReturnError(sql.ErrNoRows)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		sim, err := r.Get(simId)

		// Assert
		assert.Error(t, err)
		assert.Nil(t, sim)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestSimRepo_List(t *testing.T) {
	t.Run("ListAll", func(t *testing.T) {
		var (
			simId     = uuid.NewV4()
			netId     = uuid.NewV4()
			subId     = uuid.NewV4()
			packageId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)
		simRow := sqlmock.NewRows([]string{"id", "network_id", "subscriber_id", "iccid"}).
			AddRow(simId, netId, subId, testIccid)

		packageRow := sqlmock.NewRows([]string{"id", "sim_id"}).
			AddRow(packageId, simId)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs().
			WillReturnRows(simRow)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnRows(packageRow)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		list, err := r.List("", "", "", "", ukama.SimTypeUnknown, ukama.SimStatusUnknown,
			0, false, 0, false)

		// Assert
		assert.NoError(t, err)
		assert.NotNil(t, list)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("SimFound", func(t *testing.T) {
		var (
			simId     = uuid.NewV4()
			netId     = uuid.NewV4()
			subId     = uuid.NewV4()
			packageId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)
		simRow := sqlmock.NewRows([]string{"id", "network_id", "subscriber_id", "iccid"}).
			AddRow(simId, netId, subId, testIccid)

		packageRow := sqlmock.NewRows([]string{"id", "sim_id"}).
			AddRow(packageId, simId)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs().
			WillReturnRows(simRow)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnRows(packageRow)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		list, err := r.List(testIccid, testImsi, subId.String(), netId.String(),
			ukama.SimTypeUkamaData, ukama.SimStatusServiceOn, 22, true, 1, true)

		// Assert
		assert.NoError(t, err)
		assert.NotNil(t, list)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("SimNotFound", func(t *testing.T) {
		var (
			netId = uuid.NewV4()
			subId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs().
			WillReturnError(sql.ErrNoRows)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		list, err := r.List(testIccid, testImsi, subId.String(), netId.String(),
			ukama.SimTypeUkamaData, ukama.SimStatusServiceOn, 22, true, 1, true)

		// Assert
		assert.Error(t, err)
		assert.Nil(t, list)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestSimRepo_GetByIccid(t *testing.T) {
	t.Run("IccidFound", func(t *testing.T) {
		var (
			simId     = uuid.NewV4()
			netId     = uuid.NewV4()
			subId     = uuid.NewV4()
			packageId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)
		simRow := sqlmock.NewRows([]string{"id", "network_id", "subscriber_id", "iccid"}).
			AddRow(simId, netId, subId, testIccid)
		packageRow := sqlmock.NewRows([]string{"id", "sim_id"}).
			AddRow(packageId, simId)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs(testIccid, 1).
			WillReturnRows(simRow)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnRows(packageRow)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		sim, err := r.GetByIccid(testIccid)

		// Assert
		assert.NoError(t, err)
		assert.NotNil(t, sim)
		assert.Equal(t, testIccid, sim.Iccid)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("IccidNotFound", func(t *testing.T) {
		mock, gdb := prepareDb(t)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs(testIccid, 1).
			WillReturnError(sql.ErrNoRows)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		sim, err := r.GetByIccid(testIccid)

		// Assert
		assert.Error(t, err)
		assert.Nil(t, sim)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestSimRepo_GetBySubscriber(t *testing.T) {
	t.Run("SubscriberFound", func(t *testing.T) {
		var (
			simId     = uuid.NewV4()
			netId     = uuid.NewV4()
			subId     = uuid.NewV4()
			packageId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)
		simRow := sqlmock.NewRows([]string{"id", "network_id", "subscriber_id"}).
			AddRow(simId, netId, subId)
		packageRow := sqlmock.NewRows([]string{"id", "sim_id"}).
			AddRow(packageId, simId)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs(subId).
			WillReturnRows(simRow)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnRows(packageRow)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		sims, err := r.GetBySubscriber(subId)

		// Assert
		assert.NoError(t, err)
		assert.NotNil(t, sims)
		assert.Equal(t, packageId, sims[0].Package.Id)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("SubscriberNotFound", func(t *testing.T) {
		var subId = uuid.NewV4()

		mock, gdb := prepareDb(t)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs(subId).
			WillReturnError(sql.ErrNoRows)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		sims, err := r.GetBySubscriber(subId)

		// Assert
		assert.Error(t, err)
		assert.Nil(t, sims)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestSimRepo_GetByNetwork(t *testing.T) {
	t.Run("NetworkFound", func(t *testing.T) {
		var (
			simId     = uuid.NewV4()
			netId     = uuid.NewV4()
			subId     = uuid.NewV4()
			packageId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)
		simRow := sqlmock.NewRows([]string{"id", "network_id", "subscriber_id"}).
			AddRow(simId, netId, subId)
		packageRow := sqlmock.NewRows([]string{"id", "sim_id"}).
			AddRow(packageId, simId)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs(netId).
			WillReturnRows(simRow)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnRows(packageRow)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		sims, err := r.GetByNetwork(netId)

		// Assert
		assert.NoError(t, err)
		assert.NotNil(t, sims)
		assert.Equal(t, packageId, sims[0].Package.Id)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("NetworkNotFound", func(t *testing.T) {
		var netId = uuid.NewV4()

		mock, gdb := prepareDb(t)

		mock.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs(netId).
			WillReturnError(sql.ErrNoRows)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		sims, err := r.GetByNetwork(netId)

		// Assert
		assert.Error(t, err)
		assert.Nil(t, sims)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestSimRepo_Update(t *testing.T) {
	t.Run("SimFound", func(t *testing.T) {
		var (
			simId = uuid.NewV4()
			netId = uuid.NewV4()
			subId = uuid.NewV4()
		)

		sim := db.Sim{
			Id:           simId,
			SubscriberId: subId,
			NetworkId:    netId,
		}

		mock, gdb := prepareDb(t)
		simRow := sqlmock.NewRows([]string{"id", "network_id", "subscriber_id"}).
			AddRow(simId, netId, subId)

		mock.ExpectBegin()

		mock.ExpectQuery(`^UPDATE.*sims.*`).
			WithArgs(sim.SubscriberId, sim.NetworkId, sqlmock.AnyArg(), sim.Id).
			WillReturnRows(simRow)

		mock.ExpectCommit()

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Update(&sim, nil)

		// Assert
		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("SimNotFound", func(t *testing.T) {
		var (
			simId = uuid.NewV4()
			netId = uuid.NewV4()
			subId = uuid.NewV4()
		)

		sim := db.Sim{
			Id:           simId,
			SubscriberId: subId,
			NetworkId:    netId,
		}

		mock, gdb := prepareDb(t)
		simRow := sqlmock.NewRows([]string{"id", "network_id", "subscriber_id"})
		mock.ExpectBegin()

		mock.ExpectQuery(`^UPDATE.*sims.*`).
			WithArgs(sim.SubscriberId, sim.NetworkId, sqlmock.AnyArg(), sim.Id).
			WillReturnRows(simRow)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Update(&sim, validNestedSimFunc)

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("SimUpdateError", func(t *testing.T) {
		var (
			simId = uuid.NewV4()
			netId = uuid.NewV4()
			subId = uuid.NewV4()
		)

		sim := db.Sim{
			Id:           simId,
			SubscriberId: subId,
			NetworkId:    netId,
		}

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		mock.ExpectQuery(`^UPDATE.*sims.*`).
			WithArgs(sim.SubscriberId, sim.NetworkId, sqlmock.AnyArg(), sim.Id).
			WillReturnError(sql.ErrNoRows)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Update(&sim, nil)

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("SimUpdateNestedFuncError", func(t *testing.T) {
		var (
			simId = uuid.NewV4()
			netId = uuid.NewV4()
			subId = uuid.NewV4()
		)

		sim := db.Sim{
			Id:           simId,
			SubscriberId: subId,
			NetworkId:    netId,
		}

		mock, gdb := prepareDb(t)

		r := db.NewSimRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Update(&sim, unvalidNestedSimFunc)

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func prepareDb(t *testing.T) (sqlmock.Sqlmock, *gorm.DB) {
	var db *sql.DB
	var err error

	db, mock, err := sqlmock.New() // mock sql.DB
	assert.NoError(t, err)

	dialector := postgres.New(postgres.Config{
		DSN:                  "sqlmock_db_0",
		DriverName:           "postgres",
		Conn:                 db,
		PreferSimpleProtocol: true,
	})

	gdb, err := gorm.Open(dialector, &gorm.Config{})
	assert.NoError(t, err)

	return mock, gdb
}

func TestSimRepo_UpdateWithStatusGuard(t *testing.T) {
	guardQuery := `^UPDATE "sims" SET .* WHERE \(id = \$4 AND status = \$5 AND ` +
		`service_off_reason = \$6\)`

	tests := []struct {
		name    string
		rows    *sqlmock.Rows
		dbErr   error
		wantErr error
	}{
		{name: "Updated", rows: sqlmock.NewRows([]string{"id"}).AddRow(uuid.NewV4())},
		{name: "GuardMiss", rows: sqlmock.NewRows([]string{"id"}),
			wantErr: gorm.ErrRecordNotFound},
		{name: "DbError", dbErr: sql.ErrConnDone, wantErr: sql.ErrConnDone},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			simId := uuid.NewV4()
			sim := db.Sim{Id: simId, ServiceOffReason: db.ServiceOffReasonOperator}

			mock, gdb := prepareDb(t)
			mock.ExpectBegin()

			query := mock.ExpectQuery(guardQuery).
				WithArgs(simId, sqlmock.AnyArg(), db.ServiceOffReasonOperator, simId,
					ukama.SimStatusServiceOff, db.ServiceOffReasonNoPackage)

			if tt.dbErr != nil {
				query.WillReturnError(tt.dbErr)
			} else {
				query.WillReturnRows(tt.rows)
			}

			if tt.wantErr == nil {
				mock.ExpectCommit()
			} else {
				mock.ExpectRollback()
			}

			r := db.NewSimRepo(&UkamaDbMock{GormDb: gdb})

			err := r.UpdateWithStatusGuard(&sim, ukama.SimStatusServiceOff,
				db.ServiceOffReasonNoPackage)

			if tt.wantErr == nil {
				assert.NoError(t, err)
			} else {
				assert.True(t, errors.Is(err, tt.wantErr))
			}

			assert.NoError(t, mock.ExpectationsWereMet())
		})
	}
}

func TestSimRepo_UpdateWithPackageInUseGuard(t *testing.T) {
	tests := []struct {
		name    string
		rows    *sqlmock.Rows
		dbErr   error
		wantErr error
	}{
		{name: "PackageInUse",
			rows: sqlmock.NewRows([]string{"id"}).AddRow(uuid.NewV4())},
		{name: "NoPackageInUse", rows: sqlmock.NewRows([]string{"id"}),
			wantErr: db.ErrNoPackageInUse},
		{name: "DbError", dbErr: sql.ErrConnDone, wantErr: sql.ErrConnDone},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			simId := uuid.NewV4()
			sim := db.Sim{Id: simId, Status: ukama.SimStatusServiceOn}

			mock, gdb := prepareDb(t)
			mock.ExpectBegin()

			query := mock.ExpectQuery(`^SELECT "id" FROM "packages" WHERE `+
				`\(sim_id = \$1 AND is_currently_in_use = \$2\) AND `+
				`"packages"."deleted_at" IS NULL LIMIT \$3 FOR UPDATE$`).
				WithArgs(simId, true, 1)

			if tt.dbErr != nil {
				query.WillReturnError(tt.dbErr)
			} else {
				query.WillReturnRows(tt.rows)
			}

			if tt.wantErr == nil {
				mock.ExpectQuery(`^UPDATE "sims" SET .* WHERE \(id = \$\d+ AND ` +
					`status = \$\d+ AND service_off_reason = \$\d+\)`).
					WillReturnRows(sqlmock.NewRows([]string{"id"}).AddRow(simId))
				mock.ExpectCommit()
			} else {
				mock.ExpectRollback()
			}

			r := db.NewSimRepo(&UkamaDbMock{GormDb: gdb})

			err := r.UpdateWithPackageInUseGuard(&sim, ukama.SimStatusServiceOff,
				db.ServiceOffReasonOperator)

			if tt.wantErr == nil {
				assert.NoError(t, err)
			} else {
				assert.True(t, errors.Is(err, tt.wantErr))
			}

			assert.NoError(t, mock.ExpectationsWereMet())
		})
	}
}
