/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package server

import (
	"context"
	"errors"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/mock"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/grpc"
	"github.com/ukama/ukama/systems/data-plan/package/mocks"
	"github.com/ukama/ukama/systems/data-plan/package/pkg/db"

	mbmocks "github.com/ukama/ukama/systems/common/mocks"
	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
	ukama "github.com/ukama/ukama/systems/common/ukama"
	uuid "github.com/ukama/ukama/systems/common/uuid"
	bpb "github.com/ukama/ukama/systems/data-plan/base-rate/pb/gen"
	pb "github.com/ukama/ukama/systems/data-plan/package/pb/gen"
	rpb "github.com/ukama/ukama/systems/data-plan/rate/pb/gen"
	splmocks "github.com/ukama/ukama/systems/data-plan/rate/pb/gen/mocks"
)

const OrgName = "testorg"
const OrgId = "8c6c2bec-5f90-4fee-8ffd-ee6456abf4fc"

const (
	TestPackageName         = "Daily-pack"
	TestUpdatedPackageName  = "Daily-pack-updated"
	TestInactivePackageName = "Inactive Package"
	TestFlatratePackageName = "Flatrate Package"
	TestSpecialCharPackage  = "Package with special chars: " +
		"!@#$%^&*()_+-=[]{}|;':\",./<>?"
	TestZeroVolumePackageName = "Zero Volume Package"
	TestPremiumPackageName    = "Premium Data Package"
	TestCountry               = "USA"
	TestProvider              = "ukama"
	TestCurrency              = "USD"
	TestApn                   = "internet.ukama.com"
	TestDefaultApn            = "default.apn"
	TestSimType               = "ukama_data"
	TestPackageTypePrepaid    = "prepaid"
	TestPackageTypePostpaid   = "postpaid"
	TestDataUnitMB            = "megabytes"
	TestDataUnitGB            = "gigabytes"
	TestVoiceUnitMinutes      = "minutes"
	TestVoiceUnitHours        = "hours"
	TestMessageUnitInt        = "int"
	TestMessageUnitMessage    = "message"
)

// Fixed timestamps for consistent testing
var (
	fixedBaseTime = time.Now().AddDate(0, 0, 1)  // 1 day from now
	fixedFromTime = time.Now().AddDate(0, 0, 30) // 30 days from now
	fixedToTime   = time.Now().AddDate(0, 0, 60) // 60 days from now
	fixedPastTime = time.Now().AddDate(0, 0, -1) // 1 day ago
)

type UkamaDbMock struct {
	GormDb *gorm.DB
}

// ============================================================================
// GET TESTS
// ============================================================================

func TestPackageServer_Get(t *testing.T) {
	t.Run("Success", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		packageUUID := uuid.NewV4()

		var mockFilters = &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageRepo.On("Get", packageUUID, false).Return(&db.Package{
			Name: TestPackageName,
		}, nil)
		pkg, err := s.Get(context.TODO(), mockFilters)
		assert.NoError(t, err)
		assert.Equal(t, TestPackageName, pkg.Package.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_Database", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()
		var mockFilters = &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}
		packageRepo.On("Get", packageUUID, false).
			Return(nil,
				grpc.SqlErrorToGrpc(errors.New("SQL error while fetching records"),
					"packages"))
		pkg2, err := s.Get(context.TODO(), mockFilters)
		assert.Error(t, err)
		assert.Nil(t, pkg2)
	})

	t.Run("Error_InvalidUUID", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		req := &pb.GetPackageRequest{
			Uuid: "invalid-uuid",
		}

		pkg, err := s.Get(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, pkg)
		assert.Contains(t, err.Error(), "invalid format of package uuid")
	})

	t.Run("IncludeDeleted", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()
		packageRepo.On("Get", packageUUID, true).Return(&db.Package{
			Name: TestPackageName,
		}, nil).Once()

		pkg, err := s.Get(context.TODO(), &pb.GetPackageRequest{
			Uuid: packageUUID.String(), IncludeDeleted: true})

		assert.NoError(t, err)
		assert.Equal(t, TestPackageName, pkg.Package.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("IncludeDeletedNotFound", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()
		packageRepo.On("Get", packageUUID, true).Return(nil, gorm.ErrRecordNotFound).
			Once()

		pkg, err := s.Get(context.TODO(), &pb.GetPackageRequest{
			Uuid: packageUUID.String(), IncludeDeleted: true})

		assert.Nil(t, pkg)
		assert.Equal(t, codes.NotFound, status.Code(err))
		packageRepo.AssertExpectations(t)
	})
}

func TestPackageServer_GetAll(t *testing.T) {
	t.Run("Success", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}

		req := &pb.GetAllRequest{}

		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packages := []db.Package{
			{Name: TestPackageName},
			{Name: TestUpdatedPackageName},
		}
		packageRepo.On("GetAll").Return(packages, nil)

		resp, err := s.GetAll(context.TODO(), req)
		assert.NoError(t, err)
		assert.Len(t, resp.Packages, 2)
		assert.Equal(t, TestPackageName, resp.Packages[0].Name)
		assert.Equal(t, TestUpdatedPackageName, resp.Packages[1].Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_Database", func(t *testing.T) {
		var orgId = uuid.NewV4()

		packageRepo := &mocks.PackageRepo{}
		var mockFilters = &pb.GetAllRequest{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, orgId.String())

		packageRepo.On("GetAll").
			Return(nil,
				grpc.SqlErrorToGrpc(errors.New("SQL error while fetching records"),
					"packages"))
		pkg, err := s.GetAll(context.TODO(), mockFilters)
		assert.Error(t, err)
		assert.Nil(t, pkg)
		packageRepo.AssertExpectations(t)
	})
}

func TestPackageServer_GetDetails(t *testing.T) {
	t.Run("Success", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		packageUUID := uuid.NewV4()

		req := &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}

		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageRepo.On("GetDetails", packageUUID).Return(&db.Package{
			Name: TestUpdatedPackageName,
		}, nil)

		pkg, err := s.GetDetails(context.TODO(), req)
		assert.NoError(t, err)
		assert.Equal(t, TestUpdatedPackageName, pkg.Package.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_InvalidUUID", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		req := &pb.GetPackageRequest{
			Uuid: "invalid-uuid",
		}

		pkg, err := s.GetDetails(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, pkg)
		assert.Contains(t, err.Error(), "invalid format of package uuid")
	})

	t.Run("Error_Database", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		packageUUID := uuid.NewV4()
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		req := &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}

		// Mock database error
		packageRepo.On("GetDetails", packageUUID).
			Return(nil, errors.New("database connection failed"))

		pkg, err := s.GetDetails(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, pkg)
		assert.Contains(t, err.Error(), "database connection failed")
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_EmptyUUID", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		req := &pb.GetPackageRequest{
			Uuid: "",
		}

		pkg, err := s.GetDetails(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, pkg)
		assert.Contains(t, err.Error(), "invalid format of package uuid")
	})

	t.Run("Success_CompletePackageData", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		packageUUID := uuid.NewV4()
		ownerUUID := uuid.NewV4()
		baseRateUUID := uuid.NewV4()
		now := fixedBaseTime

		req := &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}

		completePackage := &db.Package{
			Uuid:          packageUUID,
			OwnerId:       ownerUUID,
			Name:          TestPremiumPackageName,
			SimType:       ukama.ParseSimType(TestSimType),
			Active:        true,
			Duration:      30,
			SmsVolume:     1000,
			DataVolume:    5000,
			VoiceVolume:   100,
			Type:          ukama.ParsePackageType(TestPackageTypePrepaid),
			DataUnits:     ukama.ParseDataUnitType(TestDataUnitMB),
			VoiceUnits:    ukama.ParseCallUnitType(TestVoiceUnitMinutes),
			MessageUnits:  ukama.ParseMessageType(TestMessageUnitInt),
			Flatrate:      false,
			Currency:      TestCurrency,
			From:          now,
			To:            now.AddDate(0, 1, 0),
			Country:       TestCountry,
			Provider:      TestProvider,
			Overdraft:     10.5,
			TrafficPolicy: 1,
			Networks:      []string{"network1", "network2"},
			SyncStatus:    ukama.ParseStatusType("pending"),
			PackageRate: db.PackageRate{
				Amount: 99.99,
				SmsMo:  0.05,
				SmsMt:  0.05,
				Data:   0.02,
			},
			PackageMarkup: db.PackageMarkup{
				BaseRateId: baseRateUUID,
				Markup:     15.0,
			},
			PackageDetails: db.PackageDetails{
				Apn:  TestApn,
				Dlbr: 10240000,
				Ulbr: 10240000,
			},
		}

		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageRepo.On("GetDetails", packageUUID).Return(completePackage, nil)

		pkg, err := s.GetDetails(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, pkg)
		assert.Equal(t, packageUUID.String(), pkg.Package.Uuid)
		assert.Equal(t, TestPremiumPackageName, pkg.Package.Name)
		assert.Equal(t, true, pkg.Package.Active)
		assert.Equal(t, uint64(30), pkg.Package.Duration)
		assert.Equal(t, int64(1000), pkg.Package.SmsVolume)
		assert.Equal(t, int64(5000), pkg.Package.DataVolume)
		assert.Equal(t, int64(100), pkg.Package.VoiceVolume)
		assert.Equal(t, TestPackageTypePrepaid, pkg.Package.Type)
		assert.Equal(t, TestDataUnitMB, pkg.Package.DataUnit)
		assert.Equal(t, TestVoiceUnitMinutes, pkg.Package.VoiceUnit)
		assert.Equal(t, TestMessageUnitInt, pkg.Package.MessageUnit)
		assert.Equal(t, false, pkg.Package.Flatrate)
		assert.Equal(t, TestCurrency, pkg.Package.Currency)
		assert.Equal(t, TestCountry, pkg.Package.Country)
		assert.Equal(t, TestProvider, pkg.Package.Provider)
		assert.Equal(t, float64(10.5), pkg.Package.Overdraft)
		assert.Equal(t, uint32(1), pkg.Package.TrafficPolicy)
		assert.Equal(t, []string{"network1", "network2"}, pkg.Package.Networks)
		assert.Equal(t, "pending", pkg.Package.SyncStatus)
		assert.Equal(t, TestApn, pkg.Package.Apn)

		assert.Equal(t, float64(99.99), pkg.Package.Rate.Amount)
		assert.Equal(t, float64(0.05), pkg.Package.Rate.SmsMo)
		assert.Equal(t, float64(0.05), pkg.Package.Rate.SmsMt)
		assert.Equal(t, float64(0.02), pkg.Package.Rate.Data)

		assert.Equal(t, baseRateUUID.String(), pkg.Package.Markup.Baserate)
		assert.Equal(t, float64(15.0), pkg.Package.Markup.Markup)

		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_InactivePackage", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		packageUUID := uuid.NewV4()

		req := &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}

		inactivePackage := &db.Package{
			Uuid:   packageUUID,
			Name:   TestInactivePackageName,
			Active: false,
			From:   fixedBaseTime,
			To:     fixedToTime,
		}

		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageRepo.On("GetDetails", packageUUID).Return(inactivePackage, nil)

		pkg, err := s.GetDetails(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, pkg)
		assert.Equal(t, false, pkg.Package.Active)
		assert.Equal(t, TestInactivePackageName, pkg.Package.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_FlatratePackage", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		packageUUID := uuid.NewV4()

		req := &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}

		flatratePackage := &db.Package{
			Uuid:     packageUUID,
			Name:     TestFlatratePackageName,
			Active:   true,
			Flatrate: true,
			From:     fixedBaseTime,
			To:       fixedToTime,
			PackageRate: db.PackageRate{
				Amount: 29.99,
				SmsMo:  0.0,
				SmsMt:  0.0,
				Data:   0.0,
			},
		}

		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageRepo.On("GetDetails", packageUUID).Return(flatratePackage, nil)

		pkg, err := s.GetDetails(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, pkg)
		assert.Equal(t, true, pkg.Package.Flatrate)
		assert.Equal(t, float64(29.99), pkg.Package.Rate.Amount)
		assert.Equal(t, float64(0.0), pkg.Package.Rate.SmsMo)
		assert.Equal(t, float64(0.0), pkg.Package.Rate.SmsMt)
		assert.Equal(t, float64(0.0), pkg.Package.Rate.Data)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_SpecialCharactersInName", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		packageUUID := uuid.NewV4()

		req := &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}

		specialNamePackage := &db.Package{
			Uuid:   packageUUID,
			Name:   TestSpecialCharPackage,
			Active: true,
			From:   fixedBaseTime,
			To:     fixedToTime,
		}

		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageRepo.On("GetDetails", packageUUID).Return(specialNamePackage, nil)

		pkg, err := s.GetDetails(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, pkg)
		assert.Equal(t, TestSpecialCharPackage, pkg.Package.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_ZeroVolumes", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		packageUUID := uuid.NewV4()

		req := &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}

		zeroVolumePackage := &db.Package{
			Uuid:        packageUUID,
			Name:        TestZeroVolumePackageName,
			Active:      true,
			SmsVolume:   0,
			DataVolume:  0,
			VoiceVolume: 0,
			From:        fixedBaseTime,
			To:          fixedToTime,
		}

		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageRepo.On("GetDetails", packageUUID).Return(zeroVolumePackage, nil)

		pkg, err := s.GetDetails(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, pkg)
		assert.Equal(t, int64(0), pkg.Package.SmsVolume)
		assert.Equal(t, int64(0), pkg.Package.DataVolume)
		assert.Equal(t, int64(0), pkg.Package.VoiceVolume)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_ContextCancellation", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		packageUUID := uuid.NewV4()
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		req := &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}

		// Create a context that's already cancelled
		ctx, cancel := context.WithCancel(context.Background())
		cancel()

		// Mock the GetDetails call to avoid panic
		packageRepo.On("GetDetails", packageUUID).Return(nil, context.Canceled)

		// The method should handle context cancellation gracefully
		// The actual behavior depends on the gRPC framework implementation
		// We're testing that it doesn't panic
		assert.NotPanics(t, func() {
			_, _ = s.GetDetails(ctx, req)
		})
	})

	t.Run("Error_RecordNotFound", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		packageUUID := uuid.NewV4()
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		req := &pb.GetPackageRequest{
			Uuid: packageUUID.String(),
		}

		// Mock record not found error
		packageRepo.On("GetDetails", packageUUID).Return(nil, gorm.ErrRecordNotFound)

		pkg, err := s.GetDetails(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, pkg)
		assert.Contains(t, err.Error(), "record not found")
		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_DifferentSimTypes", func(t *testing.T) {
		testCases := []struct {
			name     string
			simType  string
			expected string
		}{
			{"ukama_data", "ukama_data", "ukama_data"},
			{"operator_data", "operator_data", "operator_data"},
			{"test", "test", "test"},
		}

		for _, tc := range testCases {
			t.Run(tc.name, func(t *testing.T) {
				packageRepo := &mocks.PackageRepo{}
				packageUUID := uuid.NewV4()
				s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

				req := &pb.GetPackageRequest{
					Uuid: packageUUID.String(),
				}

				testPackage := &db.Package{
					Uuid:    packageUUID,
					Name:    tc.name,
					SimType: ukama.ParseSimType(tc.simType),
					Active:  true,
					From:    fixedBaseTime,
					To:      fixedToTime,
				}

				packageRepo.On("GetDetails", packageUUID).Return(testPackage, nil)

				pkg, err := s.GetDetails(context.TODO(), req)
				assert.NoError(t, err)
				assert.NotNil(t, pkg)
				assert.Equal(t, tc.expected, pkg.Package.SimType)
				packageRepo.AssertExpectations(t)
			})
		}
	})
}

// ============================================================================
// ADD TESTS
// ============================================================================

func TestPackageServer_Add(t *testing.T) {
	t.Run("Success", func(t *testing.T) {
		ownerId := uuid.NewV4().String()
		baserate := uuid.NewV4().String()
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}
		packageRepo.On("GetByName", TestPackageName).Return(nil, gorm.ErrRecordNotFound).
			Once()
		packageRepo.On("Add", mock.MatchedBy(func(p *db.Package) bool {
			return p.Active == true && p.Name == TestPackageName
		}), mock.Anything).Return(nil).Once()

		rateClient := &splmocks.RateServiceClient{}
		rate.On("GetClient").Return(rateClient, nil).Once()

		rateResponse := &rpb.GetRateByIdResponse{
			Rate: &bpb.Rate{
				SmsMo:    1,
				SmsMt:    1,
				Data:     10,
				Country:  "USA",
				Provider: "ukama",
			},
		}

		rateClient.On("GetRateById", mock.Anything, &rpb.GetRateByIdRequest{
			OwnerId:  ownerId,
			BaseRate: baserate,
		}).Return(rateResponse, nil).Once()

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		ActPackage, err := s.Add(context.TODO(), &pb.AddPackageRequest{
			Active:     true,
			Name:       TestPackageName,
			SimType:    TestSimType,
			Duration:   1,
			OwnerId:    ownerId,
			BaserateId: baserate,
			Country:    TestCountry,
			Provider:   TestProvider,
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		})
		assert.NoError(t, err)
		assert.NotEmpty(t, ActPackage.Package.Active)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_InvalidOwnerUUID", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			OwnerId:    "invalid-uuid",
			BaserateId: uuid.NewV4().String(),
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "invalid format of owner uuid")
	})

	t.Run("Error_InvalidBaserateUUID", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			OwnerId:    uuid.NewV4().String(),
			BaserateId: "invalid-uuid",
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "invalid format of base rate")
	})

	t.Run("Error_InvalidFromDate", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			OwnerId:    uuid.NewV4().String(),
			BaserateId: uuid.NewV4().String(),
			From:       "invalid-date",
			To:         fixedToTime.Format(time.RFC3339),
		}

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "Error:")
	})

	t.Run("Error_InvalidToDate", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			OwnerId:    uuid.NewV4().String(),
			BaserateId: uuid.NewV4().String(),
			From:       fixedFromTime.Format(time.RFC3339),
			To:         "invalid-date",
		}

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "Error:")
	})

	t.Run("Error_PastFromDate", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			OwnerId:    uuid.NewV4().String(),
			BaserateId: uuid.NewV4().String(),
			From:       fixedPastTime.Format(time.RFC3339), // Past date
			To:         fixedToTime.Format(time.RFC3339),
		}

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "Error:")
	})

	t.Run("Error_PastToDate", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			OwnerId:    uuid.NewV4().String(),
			BaserateId: uuid.NewV4().String(),
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedPastTime.Format(time.RFC3339), // Past date
		}

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "Error:")
	})

	t.Run("Error_InvalidDateRange", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			OwnerId:    uuid.NewV4().String(),
			BaserateId: uuid.NewV4().String(),
			From:       fixedToTime.Format(time.RFC3339),   // Later date
			To:         fixedFromTime.Format(time.RFC3339), // Earlier date
		}

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "Error:")
	})

	t.Run("Error_RateClientError", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			OwnerId:    uuid.NewV4().String(),
			Duration:   1,
			BaserateId: uuid.NewV4().String(),
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		rate.On("GetClient").Return(nil, errors.New("rate client error"))

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "rate client error")
	})

	t.Run("Error_GetRateByIdError", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}
		ownerId := uuid.NewV4().String()
		baserate := uuid.NewV4().String()

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			OwnerId:    ownerId,
			Duration:   1,
			BaserateId: baserate,
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		rateClient := &splmocks.RateServiceClient{}
		rate.On("GetClient").Return(rateClient, nil)
		rateClient.On("GetRateById", mock.Anything, &rpb.GetRateByIdRequest{
			OwnerId:  ownerId,
			BaseRate: baserate,
		}).Return(nil, errors.New("rate not found"))

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "invalid base id")
	})

	t.Run("Error_PackageRepoError", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}
		ownerId := uuid.NewV4().String()
		baserate := uuid.NewV4().String()

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			Name:       TestPackageName,
			OwnerId:    ownerId,
			Duration:   1,
			BaserateId: baserate,
			Country:    TestCountry,
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		rateClient := &splmocks.RateServiceClient{}
		rate.On("GetClient").Return(rateClient, nil)
		rateClient.On("GetRateById", mock.Anything, &rpb.GetRateByIdRequest{
			OwnerId:  ownerId,
			BaseRate: baserate,
		}).Return(&rpb.GetRateByIdResponse{
			Rate: &bpb.Rate{
				SmsMo:    1,
				SmsMt:    1,
				Data:     10,
				Country:  "USA",
				Provider: "ukama",
			},
		}, nil)

		packageRepo.On("GetByName", TestPackageName).Return(nil, gorm.ErrRecordNotFound).
			Once()
		packageRepo.On("Add", mock.Anything, mock.Anything).
			Return(errors.New("package repo error"))

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "package repo error")
	})

	t.Run("Success_FlatratePackage", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}
		ownerId := uuid.NewV4().String()
		baserate := uuid.NewV4().String()

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		const flatrateAmount = 5.00

		req := &pb.AddPackageRequest{
			Name:       TestFlatratePackageName,
			OwnerId:    ownerId,
			BaserateId: baserate,
			Duration:   1,
			Flatrate:   true, // Test flatrate package
			Amount:     flatrateAmount,
			Currency:   "USD",
			Country:    TestCountry,
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		rateClient := &splmocks.RateServiceClient{}
		rate.On("GetClient").Return(rateClient, nil)
		rateClient.On("GetRateById", mock.Anything, &rpb.GetRateByIdRequest{
			OwnerId:  ownerId,
			BaseRate: baserate,
		}).Return(&rpb.GetRateByIdResponse{
			Rate: &bpb.Rate{
				SmsMo:    1,
				SmsMt:    1,
				Data:     10,
				Country:  TestCountry,
				Provider: "ukama",
			},
		}, nil)

		// Capture what actually gets persisted so we can assert the response
		// and the stored rate agree (regression for issue #1505).
		var persistedRate *db.PackageRate
		packageRepo.On("GetByName", TestFlatratePackageName).
			Return(nil, gorm.ErrRecordNotFound).Once()
		packageRepo.On("Add", mock.Anything, mock.Anything).Return(nil).
			Run(func(args mock.Arguments) {
				persistedRate = args.Get(1).(*db.PackageRate)
			})

		resp, err := s.Add(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, resp)
		assert.True(t, resp.Package.Flatrate)

		// Issue #1505: a flatrate package created with a non-zero amount must
		// report that amount in the Add response, not 0. Previously the
		// requested amount only reached the persisted row, so the mutation
		// response disagreed with a follow-up Get.
		assert.Equal(t, flatrateAmount, resp.Package.Amount)
		assert.Equal(t, flatrateAmount, resp.Package.Rate.Amount)

		// ...and the response must match what was written to the DB.
		assert.NotNil(t, persistedRate)
		assert.Equal(t, flatrateAmount, persistedRate.Amount)
		assert.Equal(t, resp.Package.Rate.Amount, persistedRate.Amount)

		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_WithNetworkId", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}
		ownerId := uuid.NewV4().String()
		baserate := uuid.NewV4().String()
		networkId := uuid.NewV4()

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			Name:       TestPackageName,
			OwnerId:    ownerId,
			Duration:   1,
			BaserateId: baserate,
			Country:    TestCountry,
			NetworkId:  networkId.String(),
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		rateClient := &splmocks.RateServiceClient{}
		rate.On("GetClient").Return(rateClient, nil)
		rateClient.On("GetRateById", mock.Anything, mock.Anything).
			Return(&rpb.GetRateByIdResponse{
				Rate: &bpb.Rate{Country: "USA", Provider: "ukama"},
			}, nil)

		packageRepo.On("GetByName", TestPackageName).Return(nil, gorm.ErrRecordNotFound).
			Once()
		packageRepo.On("Add", mock.MatchedBy(func(p *db.Package) bool {
			return p.NetworkId == networkId
		}), mock.Anything).Return(nil).Once()

		resp, err := s.Add(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, resp)
		assert.Equal(t, networkId.String(), resp.Package.NetworkId)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_EventCarriesNetworkId", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}
		msgbusClient := &mbmocks.MsgBusServiceClient{}
		ownerId := uuid.NewV4().String()
		baserate := uuid.NewV4().String()
		networkId := uuid.NewV4()

		s := NewPackageServer(OrgName, packageRepo, rate, msgbusClient, OrgId)

		req := &pb.AddPackageRequest{
			Name:       TestPackageName,
			OwnerId:    ownerId,
			BaserateId: baserate,
			Country:    TestCountry,
			Duration:   1,
			NetworkId:  networkId.String(),
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		rateClient := &splmocks.RateServiceClient{}
		rate.On("GetClient").Return(rateClient, nil)
		rateClient.On("GetRateById", mock.Anything, mock.Anything).
			Return(&rpb.GetRateByIdResponse{
				Rate: &bpb.Rate{Country: "USA", Provider: "ukama"},
			}, nil)

		packageRepo.On("GetByName", TestPackageName).Return(nil, gorm.ErrRecordNotFound).
			Once()
		packageRepo.On("Add", mock.Anything, mock.Anything).Return(nil).Once()
		msgbusClient.On("PublishRequest", mock.Anything,
			mock.MatchedBy(func(e *epb.CreatePackageEvent) bool {
				return e.NetworkId == networkId.String()
			})).Return(nil).Once()

		resp, err := s.Add(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, resp)
		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("Success_WithoutNetworkId", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}
		ownerId := uuid.NewV4().String()
		baserate := uuid.NewV4().String()

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			Name:       TestPackageName,
			OwnerId:    ownerId,
			Duration:   1,
			BaserateId: baserate,
			Country:    TestCountry,
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		rateClient := &splmocks.RateServiceClient{}
		rate.On("GetClient").Return(rateClient, nil)
		rateClient.On("GetRateById", mock.Anything, mock.Anything).
			Return(&rpb.GetRateByIdResponse{
				Rate: &bpb.Rate{Country: "USA", Provider: "ukama"},
			}, nil)

		packageRepo.On("GetByName", TestPackageName).Return(nil, gorm.ErrRecordNotFound).
			Once()
		packageRepo.On("Add", mock.MatchedBy(func(p *db.Package) bool {
			return p.NetworkId == uuid.Nil
		}), mock.Anything).Return(nil).Once()

		resp, err := s.Add(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, resp)
		assert.Equal(t, "", resp.Package.NetworkId)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_InvalidNetworkUUID", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			Name:       TestPackageName,
			Duration:   1,
			OwnerId:    uuid.NewV4().String(),
			BaserateId: uuid.NewV4().String(),
			NetworkId:  "invalid-uuid",
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Equal(t, codes.InvalidArgument, status.Code(err))
		assert.Contains(t, err.Error(), "invalid format of network uuid")
	})

	t.Run("Error_DuplicateName", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}
		ownerId := uuid.NewV4().String()
		baserate := uuid.NewV4().String()

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			Name:       TestPackageName,
			OwnerId:    ownerId,
			Duration:   1,
			BaserateId: baserate,
			Country:    TestCountry,
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		rateClient := &splmocks.RateServiceClient{}
		rate.On("GetClient").Return(rateClient, nil)
		rateClient.On("GetRateById", mock.Anything, &rpb.GetRateByIdRequest{
			OwnerId:  ownerId,
			BaseRate: baserate,
		}).Return(&rpb.GetRateByIdResponse{
			Rate: &bpb.Rate{Country: "USA", Provider: "ukama"},
		}, nil)

		packageRepo.On("GetByName", TestPackageName).
			Return(&db.Package{Uuid: uuid.NewV4(), Name: TestPackageName}, nil).Once()

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Equal(t, codes.AlreadyExists, status.Code(err))
		packageRepo.AssertNotCalled(t, "Add", mock.Anything, mock.Anything)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_EmptyName", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		rate := &mocks.RateClientProvider{}
		ownerId := uuid.NewV4().String()
		baserate := uuid.NewV4().String()

		s := NewPackageServer(OrgName, packageRepo, rate, nil, OrgId)

		req := &pb.AddPackageRequest{
			Name:       "   ",
			OwnerId:    ownerId,
			Duration:   1,
			BaserateId: baserate,
			Country:    TestCountry,
			From:       fixedFromTime.Format(time.RFC3339),
			To:         fixedToTime.Format(time.RFC3339),
		}

		rateClient := &splmocks.RateServiceClient{}
		rate.On("GetClient").Return(rateClient, nil)
		rateClient.On("GetRateById", mock.Anything, mock.Anything).
			Return(&rpb.GetRateByIdResponse{
				Rate: &bpb.Rate{Country: "USA", Provider: "ukama"},
			}, nil)

		resp, err := s.Add(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Equal(t, codes.InvalidArgument, status.Code(err))
		packageRepo.AssertNotCalled(t, "Add", mock.Anything, mock.Anything)
	})
	addRateTests := []struct {
		name        string
		rateCountry string
		publishErr  error
		wantCode    codes.Code
		wantAdd     bool
	}{
		{name: "Error_CountryMismatch", rateCountry: "Kenya",
			wantCode: codes.InvalidArgument, wantAdd: false},
		{name: "Success_MessageBusPublishError", rateCountry: TestCountry,
			publishErr: errors.New("publish failed"), wantCode: codes.OK, wantAdd: true},
	}

	for _, tc := range addRateTests {
		t.Run(tc.name, func(t *testing.T) {
			ownerId := uuid.NewV4().String()
			baserate := uuid.NewV4().String()
			packageRepo := &mocks.PackageRepo{}
			rate := &mocks.RateClientProvider{}
			rateClient := &splmocks.RateServiceClient{}
			msgbusClient := &mbmocks.MsgBusServiceClient{}

			rate.On("GetClient").Return(rateClient, nil).Once()
			rateClient.On("GetRateById", mock.Anything, &rpb.GetRateByIdRequest{
				OwnerId:  ownerId,
				BaseRate: baserate,
			}).Return(&rpb.GetRateByIdResponse{Rate: &bpb.Rate{
				Data: 10, Country: tc.rateCountry, Provider: TestProvider,
			}}, nil).Once()

			if tc.wantAdd {
				packageRepo.On("GetByName", TestPackageName).
					Return(nil, gorm.ErrRecordNotFound).Once()
				packageRepo.On("Add", mock.Anything, mock.Anything).Return(nil).Once()
				msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).
					Return(tc.publishErr).Once()
			}

			s := NewPackageServer(OrgName, packageRepo, rate, msgbusClient, OrgId)

			resp, err := s.Add(context.TODO(), &pb.AddPackageRequest{
				Active:     true,
				Name:       TestPackageName,
				SimType:    TestSimType,
				Duration:   1,
				OwnerId:    ownerId,
				BaserateId: baserate,
				Country:    TestCountry,
				Provider:   TestProvider,
				From:       fixedFromTime.Format(time.RFC3339),
				To:         fixedToTime.Format(time.RFC3339),
			})

			assert.Equal(t, tc.wantCode, status.Code(err))
			assert.Equal(t, tc.wantAdd, resp != nil)
			packageRepo.AssertExpectations(t)
			msgbusClient.AssertExpectations(t)
			if !tc.wantAdd {
				packageRepo.AssertNotCalled(t, "Add", mock.Anything, mock.Anything)
				msgbusClient.AssertNotCalled(t, "PublishRequest", mock.Anything,
					mock.Anything)
			}
		})
	}
}

// ============================================================================
// DELETE TESTS
// ============================================================================

func TestPackageServer_Delete(t *testing.T) {
	t.Run("Success", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		msgbusClient := &mbmocks.MsgBusServiceClient{}
		packageUUID := uuid.NewV4()

		s := NewPackageServer(OrgName, packageRepo, nil, msgbusClient, OrgId)

		req := &pb.DeletePackageRequest{
			Uuid: packageUUID.String(),
		}

		packageRepo.On("Delete", packageUUID).Return(nil)
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil)

		resp, err := s.Delete(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, resp)
		assert.Equal(t, packageUUID.String(), resp.Uuid)
		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("Error_InvalidUUID", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		req := &pb.DeletePackageRequest{
			Uuid: "invalid-uuid",
		}

		resp, err := s.Delete(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "invalid format of package uuid")
	})

	t.Run("Error_DatabaseError1", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()
		var mockFilters = &pb.DeletePackageRequest{
			Uuid: packageUUID.String(),
		}
		packageRepo.On("Delete", packageUUID).
			Return(status.Errorf(codes.InvalidArgument, "OrgId is required."))
		pkg1, err := s.Delete(context.TODO(), mockFilters)
		assert.Error(t, err)
		assert.Nil(t, pkg1)
	})

	t.Run("Error_DatabaseError2", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()
		var mockFilters = &pb.DeletePackageRequest{
			Uuid: packageUUID.String(),
		}
		packageRepo.On("Delete", packageUUID).
			Return(status.Errorf(codes.InvalidArgument, "Id is required."))
		pkg2, err := s.Delete(context.TODO(), mockFilters)
		assert.Error(t, err)
		assert.Nil(t, pkg2)
	})

	t.Run("Success_MessageBusPublishError", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		msgbusClient := &mbmocks.MsgBusServiceClient{}
		packageUUID := uuid.NewV4()

		s := NewPackageServer(OrgName, packageRepo, nil, msgbusClient, OrgId)

		req := &pb.DeletePackageRequest{
			Uuid: packageUUID.String(),
		}

		packageRepo.On("Delete", packageUUID).Return(nil)

		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).
			Return(errors.New("message bus publish failed"))

		resp, err := s.Delete(context.TODO(), req)
		assert.NoError(t, err)
		assert.NotNil(t, resp)
		assert.Equal(t, packageUUID.String(), resp.Uuid)

		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})
}

// ============================================================================
// UPDATE TESTS
// ============================================================================

func TestPackageServer_Update(t *testing.T) {
	t.Run("Success", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		msgbusClient := &mbmocks.MsgBusServiceClient{}
		s := NewPackageServer(OrgName, packageRepo, nil, msgbusClient, OrgId)
		packageUUID := uuid.NewV4()
		mockPackage := &pb.UpdatePackageRequest{
			Name: "Daily-pack-updated",
		}
		packageRepo.On("GetByName", "Daily-pack-updated").
			Return(nil, gorm.ErrRecordNotFound).Once()
		packageRepo.On("Update", packageUUID,
			mock.MatchedBy(func(u map[string]interface{}) bool {
				return u["active"] == true && u["name"] == "Daily-pack-updated"
			})).Return(nil).Once()

		packageRepo.On("Get", packageUUID, false).Return(&db.Package{
			Uuid:   packageUUID,
			Name:   "Daily-pack-updated",
			Active: true,
			From:   fixedBaseTime,
			To:     fixedToTime,
		}, nil).Once()

		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()
		pkg, err := s.Update(context.TODO(), &pb.UpdatePackageRequest{
			Uuid:   packageUUID.String(),
			Name:   "Daily-pack-updated",
			Active: true,
		})
		assert.NoError(t, err)
		assert.Equal(t, mockPackage.Name, pkg.Package.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_InvalidUUID", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		req := &pb.UpdatePackageRequest{
			Uuid: "invalid-uuid",
			Name: "Updated Package",
		}

		resp, err := s.Update(context.TODO(), req)
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "invalid format of package uuid")
	})

	t.Run("Error_RepoError", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		msgbusClient := &mbmocks.MsgBusServiceClient{}
		s := NewPackageServer(OrgName, packageRepo, nil, msgbusClient, OrgId)
		packageUUID := uuid.NewV4()
		packageRepo.On("GetByName", "fail-update").Return(nil, gorm.ErrRecordNotFound).
			Once()
		packageRepo.On("Update", packageUUID, mock.Anything).
			Return(errors.New("db error")).Once()
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).
			Maybe()
		resp, err := s.Update(context.TODO(), &pb.UpdatePackageRequest{
			Uuid:   packageUUID.String(),
			Name:   "fail-update",
			Active: true,
		})
		assert.Error(t, err)
		assert.Nil(t, resp)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_MessageBusError", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		msgbusClient := &mbmocks.MsgBusServiceClient{}
		s := NewPackageServer(OrgName, packageRepo, nil, msgbusClient, OrgId)
		packageUUID := uuid.NewV4()
		packageRepo.On("GetByName", "msgbus-fail").Return(nil, gorm.ErrRecordNotFound).
			Once()
		packageRepo.On("Update", packageUUID, mock.Anything).Return(nil).Once()

		packageRepo.On("Get", packageUUID, false).Return(&db.Package{
			Uuid:   packageUUID,
			Name:   "msgbus-fail",
			Active: true,
			From:   fixedBaseTime,
			To:     fixedToTime,
		}, nil).Once()

		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).
			Return(errors.New("msgbus error")).Once()
		resp, err := s.Update(context.TODO(), &pb.UpdatePackageRequest{
			Uuid:   packageUUID.String(),
			Name:   "msgbus-fail",
			Active: true,
		})
		assert.NoError(t, err)
		assert.NotNil(t, resp)
		assert.Equal(t, "msgbus-fail", resp.Package.Name)
		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("Success_OnlyName", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()

		packageRepo.On("GetByName", "NameOnly").Return(nil, gorm.ErrRecordNotFound).Once()
		packageRepo.On("Update", packageUUID,
			mock.MatchedBy(func(u map[string]interface{}) bool {
				return u["name"] == "NameOnly" && u["active"] == false
			})).Return(nil).Once()

		packageRepo.On("Get", packageUUID, false).Return(&db.Package{
			Uuid:   packageUUID,
			Name:   "NameOnly",
			Active: false,
			From:   fixedBaseTime,
			To:     fixedToTime,
		}, nil).Once()

		resp, err := s.Update(context.TODO(), &pb.UpdatePackageRequest{
			Uuid: packageUUID.String(),
			Name: "NameOnly",
		})
		assert.NoError(t, err)
		assert.Equal(t, "NameOnly", resp.Package.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_Inactive", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()

		packageRepo.On("Update", packageUUID,
			mock.MatchedBy(func(u map[string]interface{}) bool {
				return u["active"] == false
			})).Return(nil).Once()

		packageRepo.On("Get", packageUUID, false).Return(&db.Package{
			Uuid:   packageUUID,
			Name:   "Inactive Package",
			Active: false,
			From:   fixedBaseTime,
			To:     fixedToTime,
		}, nil).Once()

		resp, err := s.Update(context.TODO(), &pb.UpdatePackageRequest{
			Uuid:   packageUUID.String(),
			Active: false,
		})
		assert.NoError(t, err)
		assert.False(t, resp.Package.Active)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_NilMsgBus", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()

		packageRepo.On("GetByName", "NoMsgBus").Return(nil, gorm.ErrRecordNotFound).Once()
		packageRepo.On("Update", packageUUID, mock.Anything).Return(nil).Once()

		packageRepo.On("Get", packageUUID, false).Return(&db.Package{
			Uuid:   packageUUID,
			Name:   "NoMsgBus",
			Active: true,
			From:   fixedBaseTime,
			To:     fixedToTime,
		}, nil).Once()

		resp, err := s.Update(context.TODO(), &pb.UpdatePackageRequest{
			Uuid:   packageUUID.String(),
			Name:   "NoMsgBus",
			Active: true,
		})
		assert.NoError(t, err)
		assert.Equal(t, "NoMsgBus", resp.Package.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_GetAfterUpdateError", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()

		packageRepo.On("GetByName", "GetFail").Return(nil, gorm.ErrRecordNotFound).Once()
		packageRepo.On("Update", packageUUID, mock.Anything).Return(nil).Once()

		packageRepo.On("Get", packageUUID, false).Return(nil, errors.New("get error")).
			Once()

		resp, err := s.Update(context.TODO(), &pb.UpdatePackageRequest{
			Uuid:   packageUUID.String(),
			Name:   "GetFail",
			Active: true,
		})
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Contains(t, err.Error(), "get error")
		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_EmptyName", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()

		packageRepo.On("Update", packageUUID,
			mock.MatchedBy(func(u map[string]interface{}) bool {
				_, hasName := u["name"]

				return !hasName && u["active"] == true
			})).Return(nil).Once()

		packageRepo.On("Get", packageUUID, false).Return(&db.Package{
			Uuid:   packageUUID,
			Name:   "",
			Active: true,
			From:   fixedBaseTime,
			To:     fixedToTime,
		}, nil).Once()

		resp, err := s.Update(context.TODO(), &pb.UpdatePackageRequest{
			Uuid:   packageUUID.String(),
			Name:   "",
			Active: true,
		})
		assert.NoError(t, err)
		assert.Equal(t, "", resp.Package.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_DuplicateName", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()
		otherUUID := uuid.NewV4()

		// A different package already owns the requested name.
		packageRepo.On("GetByName", TestUpdatedPackageName).
			Return(&db.Package{Uuid: otherUUID, Name: TestUpdatedPackageName}, nil).Once()

		resp, err := s.Update(context.TODO(), &pb.UpdatePackageRequest{
			Uuid:   packageUUID.String(),
			Name:   TestUpdatedPackageName,
			Active: true,
		})
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Equal(t, codes.AlreadyExists, status.Code(err))
		packageRepo.AssertNotCalled(t, "Update", mock.Anything, mock.Anything)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Success_RenameToOwnName", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)
		packageUUID := uuid.NewV4()

		// GetByName returns the same package being updated; not a collision.
		packageRepo.On("GetByName", TestPackageName).
			Return(&db.Package{Uuid: packageUUID, Name: TestPackageName}, nil).Once()
		packageRepo.On("Update", packageUUID, mock.Anything).Return(nil).Once()
		packageRepo.On("Get", packageUUID, false).Return(&db.Package{
			Uuid:   packageUUID,
			Name:   TestPackageName,
			Active: true,
			From:   fixedBaseTime,
			To:     fixedToTime,
		}, nil).Once()

		resp, err := s.Update(context.TODO(), &pb.UpdatePackageRequest{
			Uuid:   packageUUID.String(),
			Name:   TestPackageName,
			Active: true,
		})
		assert.NoError(t, err)
		assert.Equal(t, TestPackageName, resp.Package.Name)
		packageRepo.AssertExpectations(t)
	})
}

// ============================================================================
// IS NAME AVAILABLE TESTS
// ============================================================================

func TestPackageServer_IsNameAvailable(t *testing.T) {
	t.Run("Available", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		packageRepo.On("GetByName", TestPackageName).Return(nil, gorm.ErrRecordNotFound).
			Once()

		resp, err := s.IsNameAvailable(context.TODO(),
			&pb.IsNameAvailableRequest{Name: TestPackageName})
		assert.NoError(t, err)
		assert.NotNil(t, resp)
		assert.True(t, resp.IsAvailable)
		assert.Equal(t, TestPackageName, resp.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Taken", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		packageRepo.On("GetByName", TestPackageName).
			Return(&db.Package{Uuid: uuid.NewV4(), Name: TestPackageName}, nil).Once()

		resp, err := s.IsNameAvailable(context.TODO(),
			&pb.IsNameAvailableRequest{Name: TestPackageName})
		assert.NoError(t, err)
		assert.NotNil(t, resp)
		assert.False(t, resp.IsAvailable)
		packageRepo.AssertExpectations(t)
	})

	t.Run("TrimsWhitespace", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		packageRepo.On("GetByName", TestPackageName).Return(nil, gorm.ErrRecordNotFound).
			Once()

		resp, err := s.IsNameAvailable(context.TODO(),
			&pb.IsNameAvailableRequest{Name: "  " + TestPackageName + "  "})
		assert.NoError(t, err)
		assert.True(t, resp.IsAvailable)
		assert.Equal(t, TestPackageName, resp.Name)
		packageRepo.AssertExpectations(t)
	})

	t.Run("Error_EmptyName", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		resp, err := s.IsNameAvailable(context.TODO(),
			&pb.IsNameAvailableRequest{Name: "   "})
		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Equal(t, codes.InvalidArgument, status.Code(err))
		packageRepo.AssertNotCalled(t, "GetByName", mock.Anything)
	})

	t.Run("Error_Database", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		s := NewPackageServer(OrgName, packageRepo, nil, nil, OrgId)

		packageRepo.On("GetByName", TestPackageName).Return(nil, errors.New("db error")).
			Once()

		resp, err := s.IsNameAvailable(context.TODO(),
			&pb.IsNameAvailableRequest{Name: TestPackageName})
		assert.Error(t, err)
		assert.Nil(t, resp)
		packageRepo.AssertExpectations(t)
	})
}
