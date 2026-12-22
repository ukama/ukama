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
	"errors"
	"regexp"
	"testing"

	"github.com/DATA-DOG/go-sqlmock"
	"github.com/tj/assert"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/subscriber/sim-manager/pkg/db"
)

var (
	validNestedPackageFunc = func(pckg *db.Package, tx *gorm.DB) error {
		return nil
	}
	unvalidNestedPackageFunc = func(pckg *db.Package, tx *gorm.DB) error {
		return errors.New("some errors occurred")
	}
)

func TestPackageRepo_Add(t *testing.T) {
	t.Run("AddPackage", func(t *testing.T) {
		pkg := db.Package{
			Id:    uuid.NewV4(),
			SimId: uuid.NewV4(),
		}

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		mock.ExpectExec(regexp.QuoteMeta(`INSERT`)).
			WithArgs(pkg.Id, pkg.SimId, sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg()).
			WillReturnResult(sqlmock.NewResult(1, 1))

		mock.ExpectCommit()

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Add(&pkg, nil)

		// Assert
		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("AddPackageError", func(t *testing.T) {
		pkg := db.Package{
			Id:    uuid.NewV4(),
			SimId: uuid.NewV4(),
		}

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		mock.ExpectExec(regexp.QuoteMeta(`INSERT`)).
			WithArgs(pkg.Id, pkg.SimId, sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(), sqlmock.AnyArg(),
				sqlmock.AnyArg(), sqlmock.AnyArg()).
			WillReturnError(sql.ErrNoRows)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Add(&pkg, validNestedPackageFunc)

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("AddPackageNestedFuncError", func(t *testing.T) {
		pkg := db.Package{
			Id:    uuid.NewV4(),
			SimId: uuid.NewV4(),
		}

		mock, gdb := prepareDb(t)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Add(&pkg, unvalidNestedPackageFunc)

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestPackageRepo_Get(t *testing.T) {
	t.Run("PackageFound", func(t *testing.T) {
		var (
			simId     = uuid.NewV4()
			packageId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)

		row := sqlmock.NewRows([]string{"id", "sim_id"}).
			AddRow(packageId, simId)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(packageId, sqlmock.AnyArg()).
			WillReturnRows(row)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		pkg, err := r.Get(packageId)

		// Assert
		assert.NoError(t, err)
		assert.NotNil(t, pkg)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("PackageNotFound", func(t *testing.T) {
		var packageId = uuid.NewV4()

		mock, gdb := prepareDb(t)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(packageId, sqlmock.AnyArg()).
			WillReturnError(sql.ErrNoRows)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		pkg, err := r.Get(packageId)

		// Assert
		assert.Error(t, err)
		assert.Nil(t, pkg)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestPackageRepo_List(t *testing.T) {
	const (
		from = "2022-12-01T00:00:00Z"
		to   = "2023-12-01T00:00:00Z"
	)

	t.Run("ListAll", func(t *testing.T) {
		var (
			packageId = uuid.NewV4()
			simId     = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)
		packageRow := sqlmock.NewRows([]string{"id", "sim_id"}).
			AddRow(packageId, simId)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs().
			WillReturnRows(packageRow)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		list, err := r.List("", "", "", "", "", "", nil, nil, 0, false)

		// Assert
		assert.NoError(t, err)
		assert.NotNil(t, list)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("PackageFound", func(t *testing.T) {
		var (
			packageId  = uuid.NewV4()
			simId      = uuid.NewV4()
			dataplanId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)
		packageRow := sqlmock.NewRows([]string{"id", "sim_id"}).
			AddRow(packageId, simId)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs().
			WillReturnRows(packageRow)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		filterTrue := true
		list, err := r.List(simId.String(), dataplanId.String(), from, to, from, to,
			&filterTrue, &filterTrue, 1, true)

		// Assert
		assert.NoError(t, err)
		assert.NotNil(t, list)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("PackageNotFound", func(t *testing.T) {
		var (
			simId      = uuid.NewV4()
			dataplanId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs().
			WillReturnError(sql.ErrNoRows)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		filterTrue := true
		list, err := r.List(simId.String(), dataplanId.String(), from, to, from, to,
			&filterTrue, &filterTrue, 1, true)

		// Assert
		assert.Error(t, err)
		assert.Nil(t, list)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestPackageRepo_GetBySim(t *testing.T) {
	t.Run("SimFound", func(t *testing.T) {
		var (
			simId     = uuid.NewV4()
			packageId = uuid.NewV4()
		)

		mock, gdb := prepareDb(t)
		packageRow := sqlmock.NewRows([]string{"id", "sim_id"}).
			AddRow(packageId, simId)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnRows(packageRow)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		packages, err := r.GetBySim(simId)

		// Assert
		assert.NoError(t, err)
		assert.NotNil(t, packages)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("SimNotFound", func(t *testing.T) {
		var simId = uuid.NewV4()

		mock, gdb := prepareDb(t)

		mock.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnError(sql.ErrNoRows)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		packages, err := r.GetBySim(simId)

		// Assert
		assert.Error(t, err)
		assert.Nil(t, packages)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestPackageRepo_Update(t *testing.T) {
	t.Run("PackageFound", func(t *testing.T) {
		var (
			packageId = uuid.NewV4()
			simId     = uuid.NewV4()
		)

		pckg := db.Package{
			Id:    packageId,
			SimId: simId,
		}

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		mock.ExpectExec(`^UPDATE.*packages.*`).
			WithArgs(false, false, sqlmock.AnyArg(), pckg.Id).
			WillReturnResult(sqlmock.NewResult(0, 1))

		mock.ExpectCommit()

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Update([]uuid.UUID{packageId}, &pckg, nil)

		// Assert
		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("PackageNotFound", func(t *testing.T) {
		var (
			packageId = uuid.NewV4()
			simId     = uuid.NewV4()
		)

		pckg := db.Package{
			Id:    packageId,
			SimId: simId,
		}

		mock, gdb := prepareDb(t)
		mock.ExpectBegin()

		mock.ExpectExec(`^UPDATE.*packages.*`).
			WithArgs(false, false, sqlmock.AnyArg(), pckg.Id).
			WillReturnResult(sqlmock.NewResult(0, 0))

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Update([]uuid.UUID{packageId}, &pckg, validNestedPackageFunc)

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("PackageUpdateError", func(t *testing.T) {
		var (
			packageId = uuid.NewV4()
			simId     = uuid.NewV4()
		)

		pckg := db.Package{
			Id:    packageId,
			SimId: simId,
		}

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		mock.ExpectExec(`^UPDATE.*packages.*`).
			WithArgs(false, false, sqlmock.AnyArg(), pckg.Id).
			WillReturnError(sql.ErrNoRows)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Update([]uuid.UUID{packageId}, &pckg, nil)

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("PackageUpdateNestedFuncError", func(t *testing.T) {
		var (
			packageId = uuid.NewV4()
			simId     = uuid.NewV4()
		)

		pckg := db.Package{
			Id:    packageId,
			SimId: simId,
		}

		mock, gdb := prepareDb(t)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Update([]uuid.UUID{packageId}, &pckg, unvalidNestedPackageFunc)

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("MultiplePackagesFound", func(t *testing.T) {
		var (
			packageId1 = uuid.NewV4()
			packageId2 = uuid.NewV4()
			simId      = uuid.NewV4()
		)

		pckg := db.Package{
			SimId: simId,
		}

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		mock.ExpectExec(`^UPDATE.*packages.*`).
			WithArgs(false, false, sqlmock.AnyArg(), packageId1, packageId2).
			WillReturnResult(sqlmock.NewResult(0, 2))

		mock.ExpectCommit()

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Update([]uuid.UUID{packageId1, packageId2}, &pckg, nil)

		// Assert
		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})
}

func TestPackageRepo_Delete(t *testing.T) {
	t.Run("PackageFound", func(t *testing.T) {
		var packageId = uuid.NewV4()

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		mock.ExpectExec(regexp.QuoteMeta(`UPDATE "packages" SET`)).
			WithArgs(sqlmock.AnyArg(), packageId, false).
			WillReturnResult(sqlmock.NewResult(1, 1))

		mock.ExpectCommit()

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Delete(packageId, nil)

		// Assert
		assert.NoError(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("PackageDeleteError", func(t *testing.T) {
		var packageId = uuid.NewV4()

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()

		mock.ExpectExec(regexp.QuoteMeta(`UPDATE "packages" SET`)).
			WithArgs(sqlmock.AnyArg(), packageId, false).
			WillReturnError(sql.ErrNoRows)

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Delete(packageId,
			func(uuid.UUID, *gorm.DB) error { return nil })

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	t.Run("PackageDeleteNetedFuncError", func(t *testing.T) {
		var packageId = uuid.NewV4()

		mock, gdb := prepareDb(t)

		mock.ExpectBegin()
		mock.ExpectExec(regexp.QuoteMeta(`UPDATE "packages" SET`)).
			WithArgs(sqlmock.AnyArg(), packageId, false).
			WillReturnResult(sqlmock.NewResult(1, 1))

		r := db.NewPackageRepo(&UkamaDbMock{
			GormDb: gdb,
		})

		// Act
		err := r.Delete(packageId,
			func(uuid.UUID, *gorm.DB) error {
				return errors.
					New("some error occurred")
			})

		// Assert
		assert.Error(t, err)
		assert.NoError(t, mock.ExpectationsWereMet())
	})

	for _, tt := range []struct {
		name  string
		found *sqlmock.Rows
		want  error
	}{
		{"PackageInUse", sqlmock.NewRows([]string{"id"}).AddRow(uuid.NewV4()),
			db.ErrPackageInUse},
		{"PackageNotFound", sqlmock.NewRows([]string{"id"}), gorm.ErrRecordNotFound},
	} {
		t.Run(tt.name, func(t *testing.T) {
			packageId := uuid.NewV4()

			mock, gdb := prepareDb(t)

			mock.ExpectBegin()
			mock.ExpectExec(regexp.QuoteMeta(`UPDATE "packages" SET`)).
				WithArgs(sqlmock.AnyArg(), packageId, false).
				WillReturnResult(sqlmock.NewResult(0, 0))
			mock.ExpectQuery(`SELECT "id" FROM "packages"`).
				WithArgs(packageId, 1).
				WillReturnRows(tt.found)
			mock.ExpectRollback()

			r := db.NewPackageRepo(&UkamaDbMock{
				GormDb: gdb,
			})

			err := r.Delete(packageId, nil)

			assert.True(t, errors.Is(err, tt.want))
			assert.NoError(t, mock.ExpectationsWereMet())
		})
	}
}
