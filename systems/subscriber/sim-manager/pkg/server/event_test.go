/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package server_test

import (
	"context"
	"database/sql/driver"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"testing"

	"github.com/DATA-DOG/go-sqlmock"
	"github.com/jackc/pgx/v5/pgconn"
	"github.com/jackc/pgx/v5/pgproto3"
	"github.com/stretchr/testify/mock"
	"github.com/tj/assert"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
	"google.golang.org/protobuf/reflect/protoreflect"
	"google.golang.org/protobuf/types/known/anypb"
	"gorm.io/driver/postgres"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/msgbus"
	"github.com/ukama/ukama/systems/common/rest/client"
	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/subscriber/sim-manager/mocks"
	"github.com/ukama/ukama/systems/subscriber/sim-manager/pkg/server"

	cmocks "github.com/ukama/ukama/systems/common/mocks"
	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
	cgenukama "github.com/ukama/ukama/systems/common/pb/gen/ukama"
	cdplan "github.com/ukama/ukama/systems/common/rest/client/dataplan"
	cnucl "github.com/ukama/ukama/systems/common/rest/client/nucleus"
	creg "github.com/ukama/ukama/systems/common/rest/client/registry"
	subregpb "github.com/ukama/ukama/systems/subscriber/registry/pb/gen"
	subregpbmocks "github.com/ukama/ukama/systems/subscriber/registry/pb/gen/mocks"
	sims "github.com/ukama/ukama/systems/subscriber/sim-manager/pkg/db"
)

type ukamaDbMock struct {
	GormDb *gorm.DB
}

func (u ukamaDbMock) Init(model ...interface{}) error { panic("not needed for this test") }
func (u ukamaDbMock) Connect() error                  { panic("not needed for this test") }
func (u ukamaDbMock) GetGormDb() *gorm.DB             { return u.GormDb }
func (u ukamaDbMock) InitDB() error                   { return nil }
func (u ukamaDbMock) ExecuteInTransaction(dbOperation func(tx *gorm.DB) *gorm.DB,
	nestedFuncs ...func() error) error {
	panic("not needed for this test")
}
func (u ukamaDbMock) ExecuteInTransaction2(dbOperation func(tx *gorm.DB) *gorm.DB,
	nestedFuncs ...func(tx *gorm.DB) error) error {
	panic("not needed for this test")
}

func prepareTestDb(t *testing.T) (sqlmock.Sqlmock, *gorm.DB) {
	t.Helper()

	rawDb, mockSql, err := sqlmock.New()
	assert.NoError(t, err)

	dialector := postgres.New(postgres.Config{
		DSN:                  "sqlmock_db_0",
		DriverName:           "postgres",
		Conn:                 rawDb,
		PreferSimpleProtocol: true,
	})

	gdb, err := gorm.Open(dialector, &gorm.Config{})
	assert.NoError(t, err)

	return mockSql, gdb
}

func TestSimManagerEventServer_HandleProcessorPaymentSuccessEvent(t *testing.T) {
	msgbusClient := &cmocks.MsgBusServiceClient{}

	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.payments.processor.payment.success")

	msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

	t.Run("AddPackageSuccess", func(t *testing.T) {
		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		packageClient := &cmocks.PackageClient{}
		orgClient := &cmocks.OrgClient{}
		userClient := &cmocks.UserClient{}
		networkClient := &cmocks.NetworkClient{}
		subscriberRegistryProvider := &mocks.SubscriberRegistryClientProvider{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simRepo.On("Get", mock.Anything).Return(&sims.Sim{
			Id: simId,
			Package: sims.Package{
				Id:              packageId,
				DefaultDuration: 1,
			},
			Type: ukama.SimTypeUkamaData,
		}, nil)

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:              packageId,
					DefaultDuration: 1,
					SimId:           simId,
				},
			}, nil)

		packageRepo.On("Add", mock.Anything, mock.Anything).Return(nil)

		packageClient.On("GetIncludingDeleted", mock.Anything).
			Return(&cdplan.PackageInfo{
				Duration:   1,
				IsActive:   true,
				SimType:    ukama.SimTypeUkamaData.String(),
				DataVolume: 10,
				DataUnit:   "GB",
				Name:       "Ukama Package",
				Amount:     100,
			}, nil)

		orgClient.On("Get", mock.Anything).
			Return(&cnucl.OrgInfo{}, nil)

		userClient.On("GetById", mock.Anything).
			Return(&cnucl.UserInfo{}, nil)

		subscriberRegistryClient := subscriberRegistryProvider.On("GetClient",
			mock.Anything).Return(&subregpbmocks.RegistryServiceClient{}, nil).Once().
			ReturnArguments.Get(0).(*subregpbmocks.RegistryServiceClient)

		subscriberRegistryClient.On("Get", mock.Anything, mock.Anything).
			Return(&subregpb.GetSubscriberResponse{
				Subscriber: &cgenukama.Subscriber{},
			}, nil)

		networkClient.On("Get", mock.Anything).
			Return(&creg.NetworkInfo{}, nil)

		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			ItemId:   packageId.String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte(fmt.Sprintf(`{"sim": "%s"}`, simId.String())),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			packageClient, subscriberRegistryProvider, networkClient, orgClient,
			userClient, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)
	})

	t.Run("AddFirstPackageIsQueuedNotSetInUseDirectly", func(t *testing.T) {
		localMsgbusClient := &cmocks.MsgBusServiceClient{}
		localMsgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).
			Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		packageClient := &cmocks.PackageClient{}
		orgClient := &cmocks.OrgClient{}
		userClient := &cmocks.UserClient{}
		networkClient := &cmocks.NetworkClient{}
		subscriberRegistryProvider := &mocks.SubscriberRegistryClientProvider{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simRepo.On("Get", mock.Anything).Return(&sims.Sim{
			Id:   simId,
			Type: ukama.SimTypeUkamaData,
		}, nil)

		packageRepo.On("Add", mock.MatchedBy(func(p *sims.Package) bool {
			return !p.IsCurrentlyInUse
		}), mock.Anything).Return(nil)

		packageClient.On("GetIncludingDeleted", mock.Anything).
			Return(&cdplan.PackageInfo{
				Duration:   1,
				IsActive:   true,
				SimType:    ukama.SimTypeUkamaData.String(),
				DataVolume: 10,
				DataUnit:   "GB",
				Name:       "Ukama Package",
				Amount:     100,
			}, nil)

		orgClient.On("Get", mock.Anything).
			Return(&cnucl.OrgInfo{}, nil)

		userClient.On("GetById", mock.Anything).
			Return(&cnucl.UserInfo{}, nil)

		subscriberRegistryClient := subscriberRegistryProvider.On("GetClient",
			mock.Anything).Return(&subregpbmocks.RegistryServiceClient{}, nil).Once().
			ReturnArguments.Get(0).(*subregpbmocks.RegistryServiceClient)

		subscriberRegistryClient.On("Get", mock.Anything, mock.Anything).
			Return(&subregpb.GetSubscriberResponse{
				Subscriber: &cgenukama.Subscriber{},
			}, nil)

		networkClient.On("Get", mock.Anything).
			Return(&creg.NetworkInfo{}, nil)

		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			ItemId:   packageId.String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte(fmt.Sprintf(`{"sim": "%s"}`, simId.String())),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			packageClient, subscriberRegistryProvider, networkClient, orgClient,
			userClient, localMsgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		packageRepo.AssertExpectations(t)
		localMsgbusClient.AssertExpectations(t)
	})

	t.Run("ProvisionedPaymentSkipsPackageAdd", func(t *testing.T) {
		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		packageClient := &cmocks.PackageClient{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		// A payment recorded by sim allocation is marked provisioned; the handler
		// must skip adding the package (it was already added at allocation) and
		// must not touch the repos/clients.
		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			ItemId:   packageId.String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte(fmt.Sprintf(`{"sim": "%s", "provisioned": "true"}`,
				simId.String())),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			packageClient, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)
		packageRepo.AssertNotCalled(t, "Add", mock.Anything, mock.Anything)
		packageClient.AssertNotCalled(t, "Get", mock.Anything)
	})

	t.Run("AddPackageError", func(t *testing.T) {
		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		packageClient := &cmocks.PackageClient{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simRepo.On("Get", mock.Anything).Return(&sims.Sim{
			Id: simId,
			Package: sims.Package{
				Id: packageId,
			},
			Type: ukama.SimTypeUkamaData,
		}, nil)

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Package{}, nil)

		packageRepo.On("Add", mock.Anything, mock.Anything).
			Return(errors.New("failed to add package to sim"))

		packageClient.On("GetIncludingDeleted", mock.Anything).
			Return(&cdplan.PackageInfo{
				IsActive: true,
				SimType:  ukama.SimTypeUkamaData.String(),
			}, nil)

		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			ItemId:   packageId.String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte(fmt.Sprintf(`{"sim": "%s"}`, simId.String())),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			packageClient, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimPackagesListError", func(t *testing.T) {
		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		packageClient := &cmocks.PackageClient{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simRepo.On("Get", mock.Anything).Return(&sims.Sim{
			Id: simId,
			Package: sims.Package{
				Id: packageId,
			},
			Type: ukama.SimTypeUkamaData,
		}, nil)

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return(nil, errors.New("failed to list current packages on sim"))

		packageClient.On("GetIncludingDeleted", mock.Anything).
			Return(&cdplan.PackageInfo{
				IsActive: true,
				SimType:  ukama.SimTypeUkamaData.String(),
			}, nil)

		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			ItemId:   packageId.String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte(fmt.Sprintf(`{"sim": "%s"}`, simId.String())),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			packageClient, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimTypeAndPackageTypeMismatch", func(t *testing.T) {
		repo := mocks.SimRepo{}
		packageClient := &cmocks.PackageClient{}
		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		repo.On("Get", mock.Anything).Return(&sims.Sim{
			Id: simId,
			Package: sims.Package{
				Id: packageId,
			},
			Type: ukama.SimTypeUkamaData,
		}, nil)

		packageClient.On("GetIncludingDeleted", mock.Anything).
			Return(&cdplan.PackageInfo{
				IsActive: true,
				SimType:  ukama.SimTypeOperatorData.String(),
			}, nil)

		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			ItemId:   packageId.String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte(fmt.Sprintf(`{"sim": "%s"}`, simId.String())),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil,
			packageClient, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	settledSaleTests := []struct {
		name     string
		isActive bool
	}{
		{name: "PackageRetiredAfterPaymentIsStillAdded", isActive: false},
		{name: "PackageDeletedAfterPaymentIsStillAdded", isActive: true},
	}

	for _, tc := range settledSaleTests {
		t.Run(tc.name, func(t *testing.T) {
			localMsgbusClient := &cmocks.MsgBusServiceClient{}
			localMsgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).
				Once()

			simRepo := mocks.SimRepo{}
			packageRepo := mocks.PackageRepo{}
			packageClient := &cmocks.PackageClient{}
			orgClient := &cmocks.OrgClient{}
			userClient := &cmocks.UserClient{}
			networkClient := &cmocks.NetworkClient{}
			subscriberRegistryProvider := &mocks.SubscriberRegistryClientProvider{}

			simId := uuid.NewV4()
			packageId := uuid.NewV4()

			simRepo.On("Get", mock.Anything).Return(&sims.Sim{
				Id:   simId,
				Type: ukama.SimTypeUkamaData,
			}, nil)

			packageRepo.On("Add", mock.MatchedBy(func(p *sims.Package) bool {
				return p.PackageId == packageId && p.SimId == simId
			}), mock.Anything).Return(nil).Once()

			packageClient.On("Get", mock.Anything).Return(nil,
				errors.New("rest api GET failure: 404")).Maybe()
			packageClient.On("GetIncludingDeleted", mock.Anything).
				Return(&cdplan.PackageInfo{
					Duration:   1,
					IsActive:   tc.isActive,
					SimType:    ukama.SimTypeUkamaData.String(),
					DataVolume: 10,
					DataUnit:   "GB",
					Name:       tc.name,
					Amount:     1,
				}, nil).Once()

			orgClient.On("Get", mock.Anything).
				Return(&cnucl.OrgInfo{}, nil)

			userClient.On("GetById", mock.Anything).
				Return(&cnucl.UserInfo{}, nil)

			subscriberRegistryClient := subscriberRegistryProvider.On("GetClient",
				mock.Anything).Return(&subregpbmocks.RegistryServiceClient{}, nil).Once().
				ReturnArguments.Get(0).(*subregpbmocks.RegistryServiceClient)

			subscriberRegistryClient.On("Get", mock.Anything, mock.Anything).
				Return(&subregpb.GetSubscriberResponse{
					Subscriber: &cgenukama.Subscriber{},
				}, nil)

			networkClient.On("Get", mock.Anything).
				Return(&creg.NetworkInfo{}, nil)

			evt := &epb.Payment{
				Id:       uuid.NewV4().String(),
				ItemId:   packageId.String(),
				Status:   ukama.StatusTypeCompleted.String(),
				ItemType: ukama.ItemTypePackage.String(),
				Metadata: []byte(fmt.Sprintf(`{"sim": "%s"}`, simId.String())),
			}

			anyE, err := anypb.New(evt)
			assert.NoError(t, err)

			msg := &epb.Event{
				RoutingKey: routingKey,
				Msg:        anyE,
			}

			s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
				packageClient, subscriberRegistryProvider, networkClient, orgClient,
				userClient, localMsgbusClient, "")
			_, err = s.EventNotification(context.TODO(), msg)

			assert.NoError(t, err)

			packageRepo.AssertExpectations(t)
			packageClient.AssertExpectations(t)
			localMsgbusClient.AssertExpectations(t)
		})
	}

	t.Run("FailedToGetPackageClient", func(t *testing.T) {
		repo := mocks.SimRepo{}
		packageClient := &cmocks.PackageClient{}
		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		repo.On("Get", mock.Anything).Return(&sims.Sim{
			Id: simId,
			Package: sims.Package{
				Id: packageId,
			},
		}, nil)

		packageClient.On("GetIncludingDeleted", mock.Anything).
			Return(nil, errors.New("failed to get package client"))

		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			ItemId:   packageId.String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte(fmt.Sprintf(`{"sim": "%s"}`, simId.String())),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil,
			packageClient, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("InvalidPackageId", func(t *testing.T) {
		repo := mocks.SimRepo{}
		simId := uuid.NewV4()
		repo.On("Get", mock.Anything).Return(&sims.Sim{
			Id:      simId,
			Package: sims.Package{},
		}, nil)

		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte(fmt.Sprintf(`{"sim": "%s"}`, simId.String())),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimNotFound", func(t *testing.T) {
		repo := mocks.SimRepo{}
		repo.On("Get", mock.Anything).Return(nil, errors.New("sim not found"))

		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte(`{"sim": "03cb753f-5e03-4c97-8e47-625115476c72"}`),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("PaymentMetadataSimKeyMissing", func(t *testing.T) {
		repo := mocks.SimRepo{}
		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte("{}"),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("InvalidPaymentMetadata", func(t *testing.T) {
		repo := mocks.SimRepo{}
		evt := &epb.Payment{
			Id:       uuid.NewV4().String(),
			Status:   ukama.StatusTypeCompleted.String(),
			ItemType: ukama.ItemTypePackage.String(),
			Metadata: []byte("+++"),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("InvalidPaymentTypeOrStatus", func(t *testing.T) {
		repo := mocks.SimRepo{}
		evt := &epb.Payment{
			Id: uuid.NewV4().String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("InvalidEventTypeSent", func(t *testing.T) {
		repo := mocks.SimRepo{}
		evt := &epb.EventSimAllocation{
			Id: uuid.NewV4().String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})
}

func TestSimManagerEventServer_HandleProcessorPaymentSuccessEvent_PaymentId(
	t *testing.T) {
	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.payments.processor.payment.success")

	paymentId := uuid.NewV4()
	otherPaymentId := uuid.NewV4()
	existingId := uuid.NewV4()

	tests := []struct {
		name       string
		paymentId  string
		queue      []sims.Package
		wantInsert bool
		wantCount  string
		wantCode   codes.Code
	}{
		{name: "NewPaymentRecordedOnPackage", paymentId: paymentId.String(),
			wantInsert: true, wantCount: "1"},
		{name: "OtherPaymentInQueueStillAdds", paymentId: paymentId.String(),
			queue:      []sims.Package{{Id: existingId, PaymentId: &otherPaymentId}},
			wantInsert: true, wantCount: "2"},
		{name: "DuplicatePaymentSkipsInsertAndRepublishes",
			paymentId: paymentId.String(),
			queue: []sims.Package{{Id: uuid.NewV4()},
				{Id: existingId, PaymentId: &paymentId}},
			wantCount: "2"},
		{name: "EmptyPaymentId", wantCode: codes.InvalidArgument},
		{name: "MalformedPaymentId", paymentId: "not-a-uuid",
			wantCode: codes.InvalidArgument},
		{name: "NilPaymentId", paymentId: uuid.Nil.String(),
			wantCode: codes.InvalidArgument},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			simRepo := &mocks.SimRepo{}
			packageRepo := &mocks.PackageRepo{}
			packageClient := &cmocks.PackageClient{}
			msgbusClient := &cmocks.MsgBusServiceClient{}
			networkClient := &cmocks.NetworkClient{}
			orgClient := &cmocks.OrgClient{}
			subscriberProvider := &mocks.SubscriberRegistryClientProvider{}

			simId := uuid.NewV4()
			dataPlanId := uuid.NewV4()

			var inserted *sims.Package
			var published *epb.EventSimAddPackage

			if tt.wantCode == codes.OK {
				simRepo.On("Get", simId).Return(&sims.Sim{Id: simId,
					Type: ukama.SimTypeUkamaData}, nil).Once()

				packageClient.On("GetIncludingDeleted", dataPlanId.String()).
					Return(&cdplan.PackageInfo{IsActive: true, Duration: 1,
						SimType: ukama.SimTypeUkamaData.String(), DataVolume: 10,
						DataUnit: "GB"}, nil).Once()

				packageRepo.On("Add", mock.Anything, mock.Anything).
					Return(func(pkg *sims.Package, nested func(*sims.Package,
						[]sims.Package, *gorm.DB) error) error {
						err := nested(pkg, tt.queue, nil)
						if err == nil {
							inserted = pkg
						}

						return err
					}).Once()

				subscriberProvider.On("GetClient").
					Return(nil, errors.New("registry unavailable")).Once()
				networkClient.On("Get", mock.Anything).
					Return(nil, errors.New("network unavailable")).Once()
				orgClient.On("Get", OrgName).
					Return(nil, errors.New("org unavailable")).Once()
				msgbusClient.On("PublishRequest", mock.Anything,
					mock.AnythingOfType("*events.EventSimAddPackage")).
					Run(func(args mock.Arguments) {
						published = args.Get(1).(*epb.EventSimAddPackage)
					}).Return(nil).Once()
			}

			anyE, err := anypb.New(&epb.Payment{
				Id:       tt.paymentId,
				ItemId:   dataPlanId.String(),
				Status:   ukama.StatusTypeCompleted.String(),
				ItemType: ukama.ItemTypePackage.String(),
				Metadata: []byte(fmt.Sprintf(`{"sim": "%s"}`, simId.String())),
			})
			assert.NoError(t, err)

			s := server.NewSimManagerEventServer(OrgName, orgId, simRepo, packageRepo,
				nil, packageClient, subscriberProvider, networkClient, orgClient, nil,
				msgbusClient, "")
			_, err = s.EventNotification(context.TODO(), &epb.Event{
				RoutingKey: routingKey,
				Msg:        anyE,
			})

			if tt.wantCode != codes.OK {
				assert.Equal(t, tt.wantCode, status.Code(err))
				packageRepo.AssertNotCalled(t, "Add", mock.Anything, mock.Anything)
				msgbusClient.AssertNotCalled(t, "PublishRequest", mock.Anything,
					mock.Anything)

				return
			}

			assert.NoError(t, err)

			if tt.wantInsert {
				assert.NotNil(t, inserted)
				assert.NotNil(t, inserted.PaymentId)
				assert.Equal(t, paymentId, *inserted.PaymentId)
			} else {
				assert.Nil(t, inserted)
			}

			assert.NotNil(t, published)
			assert.Equal(t, simId.String(), published.Id)
			assert.Equal(t, tt.wantCount, published.PackagesCount)

			simRepo.AssertExpectations(t)
			packageRepo.AssertExpectations(t)
			packageClient.AssertExpectations(t)
			msgbusClient.AssertExpectations(t)
		})
	}
}

func TestSimManagerEventServer_HandleOperatorCdrCreateEvent(t *testing.T) {
	msgbusClient := &cmocks.MsgBusServiceClient{}

	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.operator.cdr.cdr.create")

	msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

	t.Run("MultipleSimIccidFound", func(t *testing.T) {
		repo := mocks.SimRepo{}

		simId := uuid.NewV4()
		subscriberId := uuid.NewV4()

		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{
					Id:           simId,
					SubscriberId: subscriberId,
					Type:         ukama.SimTypeOperatorData,
				},
			}, nil)

		evt := &epb.EventOperatorCdrReport{
			Iccid: testIccid,
			Type:  ukama.CdrTypeData.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)
	})

	t.Run("MultipleSimIccidFound", func(t *testing.T) {
		repo := mocks.SimRepo{}
		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{},
				sims.Sim{},
			}, nil)

		evt := &epb.EventOperatorCdrReport{
			Iccid: testIccid,
			Type:  ukama.CdrTypeData.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimIccidNotFound", func(t *testing.T) {
		repo := mocks.SimRepo{}
		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{}, nil)

		evt := &epb.EventOperatorCdrReport{
			Iccid: testIccid,
			Type:  ukama.CdrTypeData.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimIccidListError", func(t *testing.T) {
		repo := mocks.SimRepo{}
		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return(nil, errors.New("failed to list sim by Iccid"))

		evt := &epb.EventOperatorCdrReport{
			Iccid: testIccid,
			Type:  ukama.CdrTypeData.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("UnsupportedCDRType", func(t *testing.T) {
		repo := mocks.SimRepo{}
		evt := &epb.EventOperatorCdrReport{
			Type: ukama.CdrTypeSms.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("InvalidEventTypeSent", func(t *testing.T) {
		repo := mocks.SimRepo{}
		evt := &epb.EventArtifactChunkReady{}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})
}

func TestSimManagerEventServer_HandleUkamaAgentCdrCreateEvent(t *testing.T) {
	msgbusClient := &cmocks.MsgBusServiceClient{}
	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.ukamaagent.cdr.cdr.create")

	msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

	t.Run("SimFound", func(t *testing.T) {
		repo := mocks.SimRepo{}

		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{
					Type: ukama.SimTypeUkamaData,
				},
			}, nil)

		evt := &epb.CDRReported{}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)
	})

	t.Run("MultipleSimsFound", func(t *testing.T) {
		repo := mocks.SimRepo{}

		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{},
				sims.Sim{},
			}, nil)

		evt := &epb.CDRReported{}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimNotFound", func(t *testing.T) {
		repo := mocks.SimRepo{}

		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{}, nil)

		evt := &epb.CDRReported{}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimListError", func(t *testing.T) {
		repo := mocks.SimRepo{}

		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return(nil, errors.New("failed to list sim by Iccid"))

		evt := &epb.CDRReported{}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("InvalidEventTypeSent", func(t *testing.T) {
		repo := mocks.SimRepo{}
		evt := &epb.Customer{}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})
}

func TestSimManagerEventServer_HandleUkamaAgentAsrProfileCreateEvent(t *testing.T) {
	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.ukamaagent.asr.activesubscriber.create")
	errDb := errors.New("connection refused")

	tests := []struct {
		name      string
		listErr   error
		noSim     bool
		simType   ukama.SimType
		status    ukama.SimStatus
		reason    sims.ServiceOffReason
		get       bool
		getErr    error
		update    bool
		updateErr error
		publish   bool
		imsi      string
		simImsi   string
		saveImsi  bool
		saveErr   error
		wantErr   bool
	}{
		{name: "NewSimTurnsOn", simType: ukama.SimTypeUkamaData,
			status: ukama.SimStatusServiceOff, reason: sims.ServiceOffReasonNoPackage,
			get: true, update: true, publish: true},
		{name: "OperatorPausedSimStaysOff", simType: ukama.SimTypeUkamaData,
			status: ukama.SimStatusServiceOff, reason: sims.ServiceOffReasonOperator,
			get: true},
		{name: "SimAlreadyOnResendsServiceOn", simType: ukama.SimTypeUkamaData,
			status: ukama.SimStatusServiceOn, get: true, publish: true},
		{name: "SimAlreadyOnGetError", simType: ukama.SimTypeUkamaData,
			status: ukama.SimStatusServiceOn, get: true, getErr: errDb, wantErr: true},
		{name: "ResumeLosesRace", simType: ukama.SimTypeUkamaData,
			status: ukama.SimStatusServiceOff, reason: sims.ServiceOffReasonNoPackage,
			get: true, update: true, updateErr: gorm.ErrRecordNotFound},
		{name: "ResumeDbError", simType: ukama.SimTypeUkamaData,
			status: ukama.SimStatusServiceOff, reason: sims.ServiceOffReasonNoPackage,
			get: true, update: true, updateErr: errDb, wantErr: true},
		{name: "ResumeSimGetError", simType: ukama.SimTypeUkamaData,
			status: ukama.SimStatusServiceOff, reason: sims.ServiceOffReasonNoPackage,
			get: true, getErr: errDb, wantErr: true},
		{name: "SavesImsi", simType: ukama.SimTypeUkamaData,
			status: ukama.SimStatusServiceOff, reason: sims.ServiceOffReasonNoPackage,
			imsi: testImsi, saveImsi: true, get: true, update: true, publish: true},
		{name: "KnownImsiNotSaved", simType: ukama.SimTypeUkamaData,
			status: ukama.SimStatusServiceOff, reason: sims.ServiceOffReasonNoPackage,
			imsi: testImsi, simImsi: testImsi, get: true, update: true, publish: true},
		{name: "SaveImsiError", simType: ukama.SimTypeUkamaData,
			status: ukama.SimStatusServiceOff, reason: sims.ServiceOffReasonNoPackage,
			imsi: testImsi, saveImsi: true, saveErr: errDb, wantErr: true},
		{name: "SimListError", listErr: errDb, wantErr: true},
		{name: "SimNotFound", noSim: true, wantErr: true},
		{name: "SimNotUkamaData", simType: ukama.SimTypeTest,
			status: ukama.SimStatusServiceOff, reason: sims.ServiceOffReasonNoPackage,
			wantErr: true},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			simRepo := &mocks.SimRepo{}
			msgbusClient := &cmocks.MsgBusServiceClient{}
			simId := uuid.NewV4()

			sim := sims.Sim{
				Id:               simId,
				Iccid:            testIccid,
				Imsi:             tt.simImsi,
				Type:             tt.simType,
				Status:           tt.status,
				ServiceOffReason: tt.reason,
				Package:          sims.Package{Id: uuid.NewV4()},
			}

			inUse := sim
			inUse.Package = sims.Package{Id: uuid.NewV4()}

			found := []sims.Sim{sim}
			if tt.noSim {
				found = []sims.Sim{}
			}

			simRepo.On("List", testIccid, "", "", "", ukama.SimTypeUnknown,
				ukama.SimStatusUnknown, uint32(0), false, uint32(0), false).
				Return(found, tt.listErr).Once()

			if tt.saveImsi {
				simRepo.On("Update", &sims.Sim{Id: simId, Imsi: tt.imsi}, mock.Anything).
					Return(tt.saveErr).Once()
			}

			if tt.get {
				var got *sims.Sim
				if tt.getErr == nil {
					got = &inUse
				}

				simRepo.On("Get", simId).Return(got, tt.getErr).Once()
			}

			if tt.update {
				simRepo.On("UpdateWithPackageInUseGuard",
					mock.MatchedBy(func(s *sims.Sim) bool {
						return s.Id == simId && s.Status == ukama.SimStatusServiceOn
					}), ukama.SimStatusServiceOff, tt.reason).
					Return(tt.updateErr).Once()
			}

			if tt.update && tt.updateErr == nil {
				simRepo.On("List", mock.Anything, mock.Anything, mock.Anything,
					mock.Anything, mock.Anything, mock.Anything, mock.Anything,
					mock.Anything, mock.Anything, mock.Anything).
					Return([]sims.Sim{}, nil).Once()
			}

			if tt.publish {
				msgbusClient.On("PublishRequest", mock.Anything,
					mock.MatchedBy(func(m protoreflect.ProtoMessage) bool {
						e, ok := m.(*epb.EventSimServiceOn)

						return ok && e.Id == simId.String() && e.Iccid == testIccid &&
							e.PackageId == inUse.Package.Id.String()
					})).Return(nil).Once()
			}

			anyE, err := anypb.New(&epb.AsrProfileCreated{
				Subscriber: &epb.Subscriber{Iccid: testIccid, Imsi: tt.imsi}})
			assert.NoError(t, err)

			s := server.NewSimManagerEventServer(OrgName, orgId, simRepo, nil, nil, nil,
				nil, nil, nil, nil, msgbusClient, "")
			_, err = s.EventNotification(context.TODO(),
				&epb.Event{RoutingKey: routingKey, Msg: anyE})

			if tt.wantErr {
				assert.Error(t, err)
			} else {
				assert.NoError(t, err)
			}

			simRepo.AssertExpectations(t)
			msgbusClient.AssertExpectations(t)
			if !tt.saveImsi {
				simRepo.AssertNotCalled(t, "Update", mock.Anything, mock.Anything)
			}

			if !tt.publish {
				msgbusClient.AssertNotCalled(t, "PublishRequest", mock.Anything,
					mock.Anything)
			}
		})
	}
}

func TestSimManagerEventServer_HandleUkamaAgentAsrProfileDeleteEvent(t *testing.T) {
	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.ukamaagent.asr.activesubscriber.delete")

	t.Run("NextPackagesFound", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{
					Id:     simId,
					Status: ukama.SimStatusServiceOn,
					Type:   ukama.SimTypeUkamaData,
				},
			}, nil)

		simRepo.On("Get", mock.Anything).
			Return(&sims.Sim{
				Id:     simId,
				Status: ukama.SimStatusServiceOn,
				Type:   ukama.SimTypeUkamaData,
			}, nil)

		packageRepo.On("Update", mock.Anything, mock.Anything, mock.Anything).
			Return(nil)

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:               packageId,
					SimId:            simId,
					IsCurrentlyInUse: false,
					IsExpired:        true,
				},
				sims.Package{
					Id:               uuid.NewV4(),
					SimId:            simId,
					IsCurrentlyInUse: true,
					IsExpired:        false,
				},
			}, nil)

		simRepo.On("Update",
			&sims.Sim{
				Id:     simId,
				Status: ukama.SimStatusTerminated,
			},
			mock.Anything).Return(nil).Once()

		evt := &epb.AsrProfileDeleted{
			Subscriber: &epb.Subscriber{
				SimPackage: packageId.String(),
			}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)
	})

	t.Run("SimCountsRefreshed", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil)

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		networkId := uuid.NewV4()

		simRepo.On("List", testIccid, "", "", "", ukama.SimTypeUnknown,
			ukama.SimStatusUnknown, uint32(0), false, uint32(0), false).
			Return([]sims.Sim{{Id: simId, NetworkId: networkId, Iccid: testIccid,
				Status: ukama.SimStatusServiceOn, Type: ukama.SimTypeUkamaData}}, nil).
			Once()

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{{Id: uuid.NewV4(), SimId: simId,
				IsCurrentlyInUse: true}}, nil)

		packageRepo.On("Update", mock.Anything, mock.Anything, mock.Anything).Return(nil)

		simRepo.On("Update", &sims.Sim{Id: simId, Status: ukama.SimStatusTerminated},
			mock.Anything).Return(nil).Once()

		simRepo.On("List", "", "", "", networkId.String(), ukama.SimTypeUnknown,
			ukama.SimStatusUnknown, uint32(0), false, uint32(0), false).
			Return([]sims.Sim{}, nil).
			Once()

		anyE, err := anypb.New(&epb.AsrProfileDeleted{
			Subscriber: &epb.Subscriber{Iccid: testIccid}})
		assert.NoError(t, err)

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		})

		assert.NoError(t, err)
		simRepo.AssertExpectations(t)
	})

	t.Run("NextPackagesListError", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{
					Id:     simId,
					Status: ukama.SimStatusServiceOn,
					Type:   ukama.SimTypeUkamaData,
				},
			}, nil)

		packageRepo.On("Get", mock.Anything).
			Return(&sims.Package{
				SimId:            simId,
				IsCurrentlyInUse: true,
				IsExpired:        false,
			}, nil)

		simRepo.On("Get", mock.Anything).
			Return(&sims.Sim{
				Id:     simId,
				Status: ukama.SimStatusServiceOn,
				Type:   ukama.SimTypeUkamaData,
			}, nil)

		packageRepo.On("Update", mock.Anything, mock.Anything, mock.Anything).
			Return(nil)

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return(nil, errors.New("failed to list next packages"))

		evt := &epb.AsrProfileDeleted{
			Subscriber: &epb.Subscriber{
				SimPackage: packageId.String(),
			}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("ExpirePackagesError", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{
					Id:     simId,
					Iccid:  testIccid,
					Status: ukama.SimStatusServiceOn,
					Type:   ukama.SimTypeUkamaData,
				},
			}, nil)

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:               packageId,
					SimId:            simId,
					IsCurrentlyInUse: false,
					IsExpired:        true,
				},
				sims.Package{
					Id:               uuid.NewV4(),
					SimId:            simId,
					IsCurrentlyInUse: true,
					IsExpired:        false,
				},
			}, nil)

		packageRepo.On("Update", mock.Anything, mock.Anything, mock.Anything).
			Return(errors.New("package expired update failure"))

		evt := &epb.AsrProfileDeleted{
			Subscriber: &epb.Subscriber{
				Iccid:      testIccid,
				SimPackage: packageId.String(),
			}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimGetError", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{
					Id: simId,
				},
			}, nil)

		packageRepo.On("Get", mock.Anything).
			Return(&sims.Package{
				SimId:            simId,
				IsCurrentlyInUse: true,
				IsExpired:        false,
			}, nil)

		simRepo.On("Get", mock.Anything).
			Return(nil, errors.New("failed to get sim"))

		evt := &epb.AsrProfileDeleted{
			Subscriber: &epb.Subscriber{
				SimPackage: packageId.String(),
			}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimAndPackageIdsMismatch", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{
					Id: simId,
				},
			}, nil)

		packageRepo.On("Get", mock.Anything).
			Return(&sims.Package{
				SimId: uuid.NewV4(),
			}, nil)

		evt := &epb.AsrProfileDeleted{
			Subscriber: &epb.Subscriber{
				SimPackage: packageId.String(),
			}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("PackageNotFound", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		packageId := uuid.NewV4()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{},
			}, nil)

		packageRepo.On("Get", mock.Anything).
			Return(nil, errors.New("error while looking up package"))

		evt := &epb.AsrProfileDeleted{
			Subscriber: &epb.Subscriber{
				SimPackage: packageId.String(),
			}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("PackageIdNotValid", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		repo := mocks.SimRepo{}

		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{},
			}, nil)

		evt := &epb.AsrProfileDeleted{
			Subscriber: &epb.Subscriber{
				SimPackage: "lol",
			}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("MultipleSimsFound", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		repo := mocks.SimRepo{}

		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{},
				sims.Sim{},
			}, nil)

		evt := &epb.AsrProfileDeleted{Subscriber: &epb.Subscriber{}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimNotFound", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		repo := mocks.SimRepo{}

		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{}, nil)

		evt := &epb.AsrProfileDeleted{Subscriber: &epb.Subscriber{}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("SimListError", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		repo := mocks.SimRepo{}

		repo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return(nil, errors.New("failed to list sim by Iccid"))

		evt := &epb.AsrProfileDeleted{Subscriber: &epb.Subscriber{}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})

	t.Run("InvalidEventTypeSent", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		repo := mocks.SimRepo{}
		evt := &epb.AsrProfileCreated{Subscriber: &epb.Subscriber{}}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &repo, nil, nil, nil, nil,
			nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.Error(t, err)
	})
}

func TestSimManagerEventServer_HandleUkamaAgentAsrPolicyViolationEvent(t *testing.T) {
	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.ukamaagent.asr.policy.violation")

	t.Run("DataCapExceededDrainsPackageNoNextQueued", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simd := &sims.Sim{
			Id:      simId,
			Type:    ukama.SimTypeUkamaData,
			Package: sims.Package{Id: packageId},
		}

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{*simd}, nil)

		simRepo.On("Get", simId).Return(simd, nil).Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{
				Id:               packageId,
				SimId:            simId,
				IsCurrentlyInUse: true,
				InitialData:      500,
				UsedDataAtExpiry: 0,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{packageId},
			&sims.Package{IsCurrentlyInUse: false, UsedDataAtExpiry: uint64(500)},
			mock.Anything).Return(nil).Once()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:   simId,
			Type: ukama.SimTypeUkamaData,
		}, nil).Once()

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:               packageId,
					SimId:            simId,
					IsCurrentlyInUse: false,
					InitialData:      500,
					UsedDataAtExpiry: 500,
				},
			}, nil)

		evt := &epb.PolicyViolation{
			Profile: &epb.Profile{
				SimPackage:     packageId.String(),
				TotalDataBytes: 500,
			},
			Reason: ukama.PolicyViolationReasonDataCapExceeded.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("DataCapExceededRecordsRealOverCapUsageNotClipped", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simd := &sims.Sim{
			Id:      simId,
			Type:    ukama.SimTypeUkamaData,
			Package: sims.Package{Id: packageId},
		}

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{*simd}, nil)

		simRepo.On("Get", simId).Return(simd, nil).Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{
				Id:               packageId,
				SimId:            simId,
				IsCurrentlyInUse: true,
				InitialData:      500,
				UsedDataAtExpiry: 0,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{packageId},
			&sims.Package{IsCurrentlyInUse: false, UsedDataAtExpiry: uint64(550)},
			mock.Anything).Return(nil).Once()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:   simId,
			Type: ukama.SimTypeUkamaData,
		}, nil).Once()

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:               packageId,
					SimId:            simId,
					IsCurrentlyInUse: false,
					InitialData:      500,
					UsedDataAtExpiry: 550,
				},
			}, nil)

		evt := &epb.PolicyViolation{
			Profile: &epb.Profile{
				SimPackage:     packageId.String(),
				TotalDataBytes: 550,
			},
			Reason: ukama.PolicyViolationReasonDataCapExceeded.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("DataCapExceededDrainsPackage_RealRepo", func(t *testing.T) {
		mockSql, gdb := prepareTestDb(t)
		ukamaDb := ukamaDbMock{GormDb: gdb}

		simRepo := sims.NewSimRepo(ukamaDb)
		packageRepo := sims.NewPackageRepo(ukamaDb)

		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		mockSql.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs().
			WillReturnRows(sqlmock.NewRows([]string{"id", "type"}).
				AddRow(simId, ukama.SimTypeUkamaData))
		mockSql.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnRows(sqlmock.NewRows([]string{"id", "sim_id"}).
				AddRow(packageId, simId))

		mockSql.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(packageId, sqlmock.AnyArg()).
			WillReturnRows(sqlmock.NewRows([]string{"id", "sim_id", "is_currently_in_use",
				"initial_data", "used_data_at_expiry"}).
				AddRow(packageId, simId, true, 500, 0))

		mockSql.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs(simId, sqlmock.AnyArg()).
			WillReturnRows(sqlmock.NewRows([]string{"id"}).AddRow(simId))
		mockSql.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnRows(sqlmock.NewRows([]string{"id", "sim_id"}).
				AddRow(packageId, simId))

		mockSql.ExpectBegin()
		mockSql.ExpectExec(`UPDATE "packages" SET`).
			WithArgs(sqlmock.AnyArg(), false, false, uint64(500), sqlmock.AnyArg(),
				packageId).WillReturnResult(sqlmock.NewResult(0, 1))
		mockSql.ExpectCommit()

		mockSql.ExpectQuery(`^SELECT.*sims.*`).
			WithArgs(simId, sqlmock.AnyArg()).
			WillReturnRows(sqlmock.NewRows([]string{"id"}).AddRow(simId))
		mockSql.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId).
			WillReturnRows(sqlmock.NewRows([]string{"id", "sim_id"}))

		mockSql.ExpectQuery(`^SELECT.*packages.*`).
			WithArgs(simId, false, false).
			WillReturnRows(sqlmock.NewRows([]string{"id", "sim_id"}))

		evt := &epb.PolicyViolation{
			Profile: &epb.Profile{
				SimPackage:     packageId.String(),
				TotalDataBytes: 500,
			},
			Reason: ukama.PolicyViolationReasonDataCapExceeded.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, simRepo, packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		assert.NoError(t, mockSql.ExpectationsWereMet())
		msgbusClient.AssertExpectations(t)
	})

	t.Run("PackageExpiredRollsOverToNextPackage", func(t *testing.T) {
		const usedData = uint64(1000)

		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).
			Twice()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()
		nextPackageId := uuid.NewV4()
		dataPlanId := uuid.NewV4()

		simd := &sims.Sim{
			Id:      simId,
			Type:    ukama.SimTypeUkamaData,
			Package: sims.Package{Id: packageId},
		}

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{*simd}, nil)

		simRepo.On("Get", simId).Return(simd, nil).Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{
				Id:               packageId,
				SimId:            simId,
				IsCurrentlyInUse: true,
				IsExpired:        false,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{packageId},
			&sims.Package{IsCurrentlyInUse: false, IsExpired: true,
				UsedDataAtExpiry: usedData}, mock.Anything).
			Return(nil).Once()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:   simId,
			Type: ukama.SimTypeUkamaData,
		}, nil).Times(3)

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:              nextPackageId,
					SimId:           simId,
					PackageId:       dataPlanId,
					DefaultDuration: 1,
				},
			}, nil)

		packageRepo.On("Get", nextPackageId).Return(
			&sims.Package{
				Id:              nextPackageId,
				SimId:           simId,
				PackageId:       dataPlanId,
				DefaultDuration: 1,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{nextPackageId},
			mock.MatchedBy(func(p *sims.Package) bool {
				return p.IsCurrentlyInUse && !p.StartDate.IsZero() &&
					!p.EndDate.IsZero() && p.EndDate.After(p.StartDate)
			}), mock.Anything).
			Return(nil).Once()

		agentAdapter := agentFactory.On("GetAgentAdapter", ukama.SimTypeUkamaData).
			Return(&mocks.AgentAdapter{}, true).
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("UpdatePackage", mock.Anything, mock.Anything).Return(nil).Once()

		evt := &epb.PolicyViolation{
			Profile: &epb.Profile{
				SimPackage:     packageId.String(),
				TotalDataBytes: usedData,
			},
			Reason: ukama.PolicyViolationReasonPackageExpired.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo,
			agentFactory, nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		packageRepo.AssertExpectations(t)
		agentAdapter.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("PackageExpiredNoNextPackageQueued", func(t *testing.T) {
		const usedData = uint64(1000)

		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simd := &sims.Sim{
			Id:      simId,
			Type:    ukama.SimTypeUkamaData,
			Package: sims.Package{Id: packageId},
		}

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{*simd}, nil)

		simRepo.On("Get", simId).Return(simd, nil).Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{
				Id:               packageId,
				SimId:            simId,
				IsCurrentlyInUse: true,
				IsExpired:        false,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{packageId},
			&sims.Package{IsCurrentlyInUse: false, IsExpired: true,
				UsedDataAtExpiry: usedData}, mock.Anything).
			Return(nil).Once()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:   simId,
			Type: ukama.SimTypeUkamaData,
		}, nil).Once()

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Package{}, nil)

		evt := &epb.PolicyViolation{
			Profile: &epb.Profile{
				SimPackage:     packageId.String(),
				TotalDataBytes: usedData,
			},
			Reason: ukama.PolicyViolationReasonPackageExpired.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("PackageExpiredWithNoQueuedPackageTurnsSimOff", func(t *testing.T) {
		const usedData = uint64(1000)

		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).
			Twice()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simd := &sims.Sim{
			Id:      simId,
			Type:    ukama.SimTypeUkamaData,
			Status:  ukama.SimStatusServiceOn,
			Package: sims.Package{Id: packageId},
		}

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{*simd}, nil).Once()

		simRepo.On("Get", simId).Return(simd, nil).Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{
				Id:               packageId,
				SimId:            simId,
				IsCurrentlyInUse: true,
				IsExpired:        false,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{packageId},
			&sims.Package{IsCurrentlyInUse: false, IsExpired: true,
				UsedDataAtExpiry: usedData}, mock.Anything).
			Return(nil).Once()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:     simId,
			Type:   ukama.SimTypeUkamaData,
			Status: ukama.SimStatusServiceOn,
		}, nil).Once()

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Package{}, nil)

		simRepo.On("UpdateWithStatusGuard",
			mock.MatchedBy(func(s *sims.Sim) bool {
				return s.Status == ukama.SimStatusServiceOff &&
					s.ServiceOffReason == sims.ServiceOffReasonNoPackage
			}), ukama.SimStatusServiceOn, mock.Anything).Return(nil).Once()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{}, nil).Once()

		evt := &epb.PolicyViolation{
			Profile: &epb.Profile{
				SimPackage:     packageId.String(),
				TotalDataBytes: usedData,
			},
			Reason: ukama.PolicyViolationReasonPackageExpired.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("StaleViolationForNoLongerCurrentPackageIsNoOp", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		stalePackageId := uuid.NewV4()
		currentPackageId := uuid.NewV4()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{
					Id:      simId,
					Type:    ukama.SimTypeUkamaData,
					Package: sims.Package{Id: currentPackageId},
				},
			}, nil)

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:      simId,
			Type:    ukama.SimTypeUkamaData,
			Status:  ukama.SimStatusServiceOn,
			Package: sims.Package{Id: currentPackageId},
		}, nil).Twice()

		evt := &epb.PolicyViolation{
			Profile: &epb.Profile{
				SimPackage:     stalePackageId.String(),
				TotalDataBytes: 500,
			},
			Reason: ukama.PolicyViolationReasonPackageExpired.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("DuplicateViolationAfterRolloverHasNoFurtherEffect", func(t *testing.T) {
		const usedData = uint64(1000)

		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).
			Twice()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()
		nextPackageId := uuid.NewV4()
		dataPlanId := uuid.NewV4()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{
					Id:      simId,
					Type:    ukama.SimTypeUkamaData,
					Package: sims.Package{Id: packageId},
				},
			}, nil).Once()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:      simId,
			Type:    ukama.SimTypeUkamaData,
			Package: sims.Package{Id: packageId},
		}, nil).Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{
				Id:               packageId,
				SimId:            simId,
				IsCurrentlyInUse: true,
				IsExpired:        false,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{packageId},
			&sims.Package{IsCurrentlyInUse: false, IsExpired: true,
				UsedDataAtExpiry: usedData}, mock.Anything).
			Return(nil).Once()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:   simId,
			Type: ukama.SimTypeUkamaData,
		}, nil).Once()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:   simId,
			Type: ukama.SimTypeUkamaData,
		}, nil).Twice()

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:              nextPackageId,
					SimId:           simId,
					PackageId:       dataPlanId,
					DefaultDuration: 1,
				},
			}, nil)

		packageRepo.On("Get", nextPackageId).Return(
			&sims.Package{
				Id:              nextPackageId,
				SimId:           simId,
				PackageId:       dataPlanId,
				DefaultDuration: 1,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{nextPackageId},
			mock.MatchedBy(func(p *sims.Package) bool {
				return p.IsCurrentlyInUse && !p.StartDate.IsZero() &&
					!p.EndDate.IsZero() && p.EndDate.After(p.StartDate)
			}), mock.Anything).
			Return(nil).Once()

		agentAdapter := agentFactory.On("GetAgentAdapter", ukama.SimTypeUkamaData).
			Return(&mocks.AgentAdapter{}, true).
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("UpdatePackage", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Sim{
				sims.Sim{
					Id:      simId,
					Type:    ukama.SimTypeUkamaData,
					Package: sims.Package{Id: nextPackageId},
				},
			}, nil).Once()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:      simId,
			Type:    ukama.SimTypeUkamaData,
			Status:  ukama.SimStatusServiceOn,
			Package: sims.Package{Id: nextPackageId},
		}, nil).Twice()

		evt := &epb.PolicyViolation{
			Profile: &epb.Profile{
				SimPackage:     packageId.String(),
				TotalDataBytes: usedData,
			},
			Reason: ukama.PolicyViolationReasonPackageExpired.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo,
			agentFactory, nil, nil, nil, nil, nil, msgbusClient, "")

		_, err = s.EventNotification(context.TODO(), msg)
		assert.NoError(t, err)

		_, err = s.EventNotification(context.TODO(), msg)
		assert.NoError(t, err)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		agentAdapter.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})
}

func TestSimManagerEventServer_HandleUkamaAgentAsrPolicyViolationEvent_EndRefused(
	t *testing.T) {
	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.ukamaagent.asr.policy.violation")
	expired := ukama.PolicyViolationReasonPackageExpired
	drained := ukama.PolicyViolationReasonDataCapExceeded

	tests := []struct {
		name      string
		reason    ukama.PolicyViolationReason
		otherSim  bool
		inUse     bool
		isExpired bool
		used      uint64
		update    bool
		updateErr error
	}{
		{name: "PackageOfOtherSim", reason: expired, otherSim: true, inUse: true},
		{name: "ExpiredPackageNotInUse", reason: expired},
		{name: "DrainedPackageNotInUse", reason: drained},
		{name: "PackageAlreadyExpired", reason: expired, inUse: true, isExpired: true},
		{name: "PackageAlreadyDrained", reason: drained, inUse: true, used: 10},
		{name: "PackageUpdateError", reason: expired, inUse: true, update: true,
			updateErr: errors.New("update failure")},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			simRepo := &mocks.SimRepo{}
			packageRepo := &mocks.PackageRepo{}
			msgbusClient := &cmocks.MsgBusServiceClient{}

			simId := uuid.NewV4()
			packageId := uuid.NewV4()
			sim := &sims.Sim{Id: simId, Type: ukama.SimTypeUkamaData,
				Package: sims.Package{Id: packageId}}

			packageSimId := simId
			if tt.otherSim {
				packageSimId = uuid.NewV4()
			}

			simRepo.On("List", testIccid, "", "", "", ukama.SimTypeUnknown,
				ukama.SimStatusUnknown, uint32(0), false, uint32(0), false).
				Return([]sims.Sim{*sim}, nil).Once()
			simRepo.On("Get", simId).Return(sim, nil).Maybe()

			packageRepo.On("Get", packageId).Return(&sims.Package{Id: packageId,
				SimId: packageSimId, IsCurrentlyInUse: tt.inUse, IsExpired: tt.isExpired,
				InitialData: 10, UsedDataAtExpiry: tt.used}, nil).Once()

			if tt.update {
				packageRepo.On("Update", []uuid.UUID{packageId}, mock.Anything,
					mock.Anything).Return(tt.updateErr).Once()
			}

			anyE, err := anypb.New(&epb.PolicyViolation{
				Profile: &epb.Profile{Iccid: testIccid, SimPackage: packageId.String(),
					TotalDataBytes: 10},
				Reason: tt.reason.String(),
			})
			assert.NoError(t, err)

			s := server.NewSimManagerEventServer(OrgName, orgId, simRepo, packageRepo,
				nil, nil, nil, nil, nil, nil, msgbusClient, "")
			_, err = s.EventNotification(context.TODO(),
				&epb.Event{RoutingKey: routingKey, Msg: anyE})

			assert.Error(t, err)
			simRepo.AssertExpectations(t)
			packageRepo.AssertExpectations(t)
			if !tt.update {
				packageRepo.AssertNotCalled(t, "Update", mock.Anything, mock.Anything,
					mock.Anything)
			}

			msgbusClient.AssertNotCalled(t, "PublishRequest", mock.Anything,
				mock.Anything)
		})
	}
}

func TestSimManagerEventServer_HandleSimManagerSimAddPackageEvent(t *testing.T) {
	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.subscriber.simmanager.sim.addpackage")

	t.Run("IdleSimSetsQueuedPackageInUse", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()
		dataPlanId := uuid.NewV4()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:   simId,
			Type: ukama.SimTypeTest,
		}, nil).Once()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:   simId,
			Type: ukama.SimTypeTest,
		}, nil).Twice()

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:              packageId,
					SimId:           simId,
					PackageId:       dataPlanId,
					DefaultDuration: 1,
				},
			}, nil)

		packageRepo.On("Get", packageId).Return(
			&sims.Package{
				Id:              packageId,
				SimId:           simId,
				PackageId:       dataPlanId,
				DefaultDuration: 1,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{packageId},
			mock.MatchedBy(func(p *sims.Package) bool {
				return p.IsCurrentlyInUse && !p.StartDate.IsZero() &&
					!p.EndDate.IsZero() && p.EndDate.After(p.StartDate)
			}), mock.Anything).
			Return(nil).Once()

		agentAdapter := agentFactory.On("GetAgentAdapter", ukama.SimTypeTest).
			Return(&mocks.AgentAdapter{}, true).
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("UpdatePackage", mock.Anything, mock.Anything).Return(nil).Once()

		evt := &epb.EventSimAddPackage{
			Id:        simId.String(),
			PackageId: dataPlanId.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo,
			agentFactory, nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		agentAdapter.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("IdleSimResumesServiceWhenPackageActivated", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).
			Twice()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()
		dataPlanId := uuid.NewV4()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:     simId,
			Type:   ukama.SimTypeTest,
			Status: ukama.SimStatusServiceOff,
		}, nil).Twice()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:      simId,
			Type:    ukama.SimTypeTest,
			Status:  ukama.SimStatusServiceOff,
			Package: sims.Package{Id: packageId},
		}, nil).Once()

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:              packageId,
					SimId:           simId,
					PackageId:       dataPlanId,
					DefaultDuration: 1,
				},
			}, nil)

		packageRepo.On("Get", packageId).Return(
			&sims.Package{
				Id:              packageId,
				SimId:           simId,
				PackageId:       dataPlanId,
				DefaultDuration: 1,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{packageId},
			mock.MatchedBy(func(p *sims.Package) bool {
				return p.IsCurrentlyInUse && !p.StartDate.IsZero() &&
					!p.EndDate.IsZero() && p.EndDate.After(p.StartDate)
			}), mock.Anything).
			Return(nil).Once()

		agentAdapter := agentFactory.On("GetAgentAdapter", ukama.SimTypeTest).
			Return(&mocks.AgentAdapter{}, true).
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("UpdatePackage", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo.On("UpdateWithPackageInUseGuard", mock.Anything,
			ukama.SimStatusServiceOff, sims.ServiceOffReasonUnknown).Return(nil).Once()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{}, nil).Once()

		evt := &epb.EventSimAddPackage{
			Id:        simId.String(),
			PackageId: dataPlanId.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo,
			agentFactory, nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		agentAdapter.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("OperatorPausedSimStaysOffWhenPackageActivated", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()
		dataPlanId := uuid.NewV4()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:               simId,
			Type:             ukama.SimTypeTest,
			Status:           ukama.SimStatusServiceOff,
			ServiceOffReason: sims.ServiceOffReasonOperator,
		}, nil).Times(3)

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:              packageId,
					SimId:           simId,
					PackageId:       dataPlanId,
					DefaultDuration: 1,
				},
			}, nil)

		packageRepo.On("Get", packageId).Return(
			&sims.Package{
				Id:              packageId,
				SimId:           simId,
				PackageId:       dataPlanId,
				DefaultDuration: 1,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{packageId},
			mock.MatchedBy(func(p *sims.Package) bool {
				return p.IsCurrentlyInUse && !p.StartDate.IsZero() &&
					!p.EndDate.IsZero() && p.EndDate.After(p.StartDate)
			}), mock.Anything).
			Return(nil).Once()

		agentAdapter := agentFactory.On("GetAgentAdapter", ukama.SimTypeTest).
			Return(&mocks.AgentAdapter{}, true).
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("UpdatePackage", mock.Anything, mock.Anything).Return(nil).Once()

		evt := &epb.EventSimAddPackage{
			Id:        simId.String(),
			PackageId: dataPlanId.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo,
			agentFactory, nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		simRepo.AssertNotCalled(t, "UpdateWithPackageInUseGuard", mock.Anything,
			mock.Anything, mock.Anything)
		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		agentAdapter.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("SimPausedDuringActivationStaysOff", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()
		dataPlanId := uuid.NewV4()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:               simId,
			Type:             ukama.SimTypeTest,
			Status:           ukama.SimStatusServiceOff,
			ServiceOffReason: sims.ServiceOffReasonNoPackage,
		}, nil).Twice()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:               simId,
			Type:             ukama.SimTypeTest,
			Status:           ukama.SimStatusServiceOff,
			ServiceOffReason: sims.ServiceOffReasonOperator,
			Package:          sims.Package{Id: packageId},
		}, nil).Once()

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).
			Return([]sims.Package{
				sims.Package{
					Id:              packageId,
					SimId:           simId,
					PackageId:       dataPlanId,
					DefaultDuration: 1,
				},
			}, nil)

		packageRepo.On("Get", packageId).Return(
			&sims.Package{
				Id:              packageId,
				SimId:           simId,
				PackageId:       dataPlanId,
				DefaultDuration: 1,
			}, nil)

		packageRepo.On("Update", []uuid.UUID{packageId},
			mock.MatchedBy(func(p *sims.Package) bool {
				return p.IsCurrentlyInUse && !p.StartDate.IsZero() &&
					!p.EndDate.IsZero() && p.EndDate.After(p.StartDate)
			}), mock.Anything).
			Return(nil).Once()

		agentAdapter := agentFactory.On("GetAgentAdapter", ukama.SimTypeTest).
			Return(&mocks.AgentAdapter{}, true).
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("UpdatePackage", mock.Anything, mock.Anything).Return(nil).Once()

		evt := &epb.EventSimAddPackage{
			Id:        simId.String(),
			PackageId: dataPlanId.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo,
			agentFactory, nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		simRepo.AssertNotCalled(t, "UpdateWithPackageInUseGuard", mock.Anything,
			mock.Anything, mock.Anything)
		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		agentAdapter.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})

	t.Run("NonIdleSimIsNoOp", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}

		simRepo := mocks.SimRepo{}
		packageRepo := mocks.PackageRepo{}

		simId := uuid.NewV4()
		currentPackageId := uuid.NewV4()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:      simId,
			Type:    ukama.SimTypeUkamaData,
			Status:  ukama.SimStatusServiceOn,
			Package: sims.Package{Id: currentPackageId},
		}, nil).Twice()

		evt := &epb.EventSimAddPackage{
			Id: simId.String(),
		}

		anyE, err := anypb.New(evt)
		assert.NoError(t, err)

		msg := &epb.Event{
			RoutingKey: routingKey,
			Msg:        anyE,
		}

		s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo, nil,
			nil, nil, nil, nil, nil, msgbusClient, "")
		_, err = s.EventNotification(context.TODO(), msg)

		assert.NoError(t, err)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
	})
	resumeTests := []struct {
		name    string
		reason  sims.ServiceOffReason
		resumed bool
	}{
		{name: "InUsePackageResumesSimLeftOff", reason: sims.ServiceOffReasonNoPackage,
			resumed: true},
		{name: "InUsePackageOperatorPausedSimStaysOff",
			reason: sims.ServiceOffReasonOperator},
	}

	for _, tt := range resumeTests {
		t.Run(tt.name, func(t *testing.T) {
			msgbusClient := &cmocks.MsgBusServiceClient{}
			simRepo := mocks.SimRepo{}
			packageRepo := mocks.PackageRepo{}

			simId := uuid.NewV4()

			simRepo.On("Get", simId).Return(&sims.Sim{
				Id:               simId,
				Type:             ukama.SimTypeUkamaData,
				Status:           ukama.SimStatusServiceOff,
				ServiceOffReason: tt.reason,
				Package:          sims.Package{Id: uuid.NewV4()},
			}, nil).Twice()

			if tt.resumed {
				simRepo.On("UpdateWithPackageInUseGuard",
					mock.MatchedBy(func(u *sims.Sim) bool {
						return u.Status == ukama.SimStatusServiceOn
					}), ukama.SimStatusServiceOff, tt.reason).Return(nil).Once()

				simRepo.On("List", mock.Anything, mock.Anything, mock.Anything,
					mock.Anything, mock.Anything, mock.Anything, mock.Anything,
					mock.Anything, mock.Anything, mock.Anything).
					Return([]sims.Sim{}, nil).Once()

				msgbusClient.On("PublishRequest", mock.Anything,
					mock.AnythingOfType("*events.EventSimServiceOn")).Return(nil).Once()
			}

			anyE, err := anypb.New(&epb.EventSimAddPackage{Id: simId.String()})
			assert.NoError(t, err)

			s := server.NewSimManagerEventServer(OrgName, orgId, &simRepo, &packageRepo,
				nil, nil, nil, nil, nil, nil, msgbusClient, "")
			_, err = s.EventNotification(context.TODO(), &epb.Event{
				RoutingKey: routingKey,
				Msg:        anyE,
			})

			assert.NoError(t, err)

			if !tt.resumed {
				simRepo.AssertNotCalled(t, "UpdateWithPackageInUseGuard", mock.Anything,
					mock.Anything, mock.Anything)
			}

			simRepo.AssertExpectations(t)
			packageRepo.AssertExpectations(t)
			msgbusClient.AssertExpectations(t)
		})
	}
}

func restStatusError(code int) error {
	return fmt.Errorf("GetPackage failure: %w", fmt.Errorf("rest api failure: %w",
		&client.ErrorStatus{StatusCode: code, RawError: errors.New("remote error")}))
}

func transportError() error {
	return fmt.Errorf("GetPackage failure: %w", &url.Error{Op: "Get",
		URL: "http://dataplan", Err: errors.New("connection refused")})
}

func connectError(t *testing.T) error {
	t.Helper()

	config, err := pgconn.ParseConfig("host=127.0.0.1 port=5432 user=sim")
	assert.NoError(t, err)

	config.DialFunc = func(ctx context.Context, network, addr string) (net.Conn, error) {
		client, server := net.Pipe()

		go func() {
			defer func() { _ = server.Close() }()

			backend := pgproto3.NewBackend(server, server)
			if _, err := backend.ReceiveStartupMessage(); err != nil {
				return
			}

			backend.Send(&pgproto3.ErrorResponse{Severity: "FATAL", Code: "55000",
				Message: "database is not currently accepting connections"})
			_ = backend.Flush()
		}()

		return client, nil
	}

	_, err = pgconn.ConnectConfig(context.TODO(), config)
	assert.Error(t, err)

	return err
}

func TestSimManagerEventServer_HandleProcessorPaymentSuccessEvent_ErrorCodes(
	t *testing.T) {
	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.payments.processor.payment.success")

	tests := []struct {
		name       string
		simErr     error
		planErr    error
		addErr     error
		publishErr error
		wantCode   codes.Code
	}{
		{name: "SimStoreConnectionLost", simErr: &pgconn.PgError{Code: "08006"},
			wantCode: codes.Unavailable},
		{name: "SimStoreAdminShutdown", simErr: &pgconn.PgError{Code: "57P01"},
			wantCode: codes.Unavailable},
		{name: "SimStoreTooManyConnections", simErr: &pgconn.PgError{Code: "53300"},
			wantCode: codes.Unavailable},
		{name: "SimStoreDialFailed", simErr: &net.OpError{Op: "dial", Net: "tcp",
			Err: errors.New("connection refused")}, wantCode: codes.Unavailable},
		{name: "SimStoreBadConn", simErr: driver.ErrBadConn,
			wantCode: codes.Unavailable},
		{name: "SimStoreConnectFailed", simErr: connectError(t),
			wantCode: codes.Unavailable},
		{name: "SimNotFound", simErr: gorm.ErrRecordNotFound, wantCode: codes.NotFound},
		{name: "SimStoreCheckViolation", simErr: &pgconn.PgError{Code: "23514"},
			wantCode: codes.Internal},
		{name: "PlanServerError",
			planErr:  restStatusError(http.StatusInternalServerError),
			wantCode: codes.Unavailable},
		{name: "PlanServiceUnavailable",
			planErr:  restStatusError(http.StatusServiceUnavailable),
			wantCode: codes.Unavailable},
		{name: "PlanTooManyRequests",
			planErr:  restStatusError(http.StatusTooManyRequests),
			wantCode: codes.Unavailable},
		{name: "PlanTransportError", planErr: transportError(),
			wantCode: codes.Unavailable},
		{name: "PlanNotFound", planErr: restStatusError(http.StatusNotFound),
			wantCode: codes.Internal},
		{name: "PlanBadRequest", planErr: restStatusError(http.StatusBadRequest),
			wantCode: codes.Internal},
		{name: "PackageStoreDeadlock", addErr: &pgconn.PgError{Code: "40P01"},
			wantCode: codes.Unavailable},
		{name: "PackageStoreSerializationFailure", addErr: &pgconn.PgError{Code: "40001"},
			wantCode: codes.Unavailable},
		{name: "PackageAlreadyExists", addErr: &pgconn.PgError{Code: "23505"},
			wantCode: codes.AlreadyExists},
		{name: "PublishFails", publishErr: errors.New("msgbus unavailable"),
			wantCode: codes.Unavailable},
		{name: "AllSucceed", wantCode: codes.OK},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			simRepo := &mocks.SimRepo{}
			packageRepo := &mocks.PackageRepo{}
			packageClient := &cmocks.PackageClient{}
			msgbusClient := &cmocks.MsgBusServiceClient{}
			networkClient := &cmocks.NetworkClient{}
			orgClient := &cmocks.OrgClient{}
			subscriberProvider := &mocks.SubscriberRegistryClientProvider{}

			simId := uuid.NewV4()
			dataPlanId := uuid.NewV4()

			simRepo.On("Get", simId).Return(&sims.Sim{Id: simId,
				Type: ukama.SimTypeUkamaData}, tt.simErr).Once()
			packageClient.On("GetIncludingDeleted", dataPlanId.String()).
				Return(&cdplan.PackageInfo{IsActive: true, Duration: 1,
					SimType: ukama.SimTypeUkamaData.String(), DataVolume: 10,
					DataUnit: "GB"}, tt.planErr).Maybe()
			packageRepo.On("Add", mock.Anything, mock.Anything).
				Return(func(pkg *sims.Package, nested func(*sims.Package,
					[]sims.Package, *gorm.DB) error) error {
					if tt.addErr != nil {
						return tt.addErr
					}

					return nested(pkg, nil, nil)
				}).Maybe()
			subscriberProvider.On("GetClient").
				Return(nil, errors.New("registry unavailable")).Maybe()
			networkClient.On("Get", mock.Anything).
				Return(nil, errors.New("network unavailable")).Maybe()
			orgClient.On("Get", OrgName).
				Return(nil, errors.New("org unavailable")).Maybe()
			msgbusClient.On("PublishRequest", mock.Anything,
				mock.AnythingOfType("*events.EventSimAddPackage")).
				Return(tt.publishErr).Maybe()

			anyE, err := anypb.New(&epb.Payment{
				Id:       uuid.NewV4().String(),
				ItemId:   dataPlanId.String(),
				Status:   ukama.StatusTypeCompleted.String(),
				ItemType: ukama.ItemTypePackage.String(),
				Metadata: []byte(fmt.Sprintf(`{"sim": "%s"}`, simId.String())),
			})
			assert.NoError(t, err)

			s := server.NewSimManagerEventServer(OrgName, orgId, simRepo, packageRepo,
				nil, packageClient, subscriberProvider, networkClient, orgClient, nil,
				msgbusClient, "")
			_, err = s.EventNotification(context.TODO(), &epb.Event{
				RoutingKey: routingKey,
				Msg:        anyE,
			})

			assert.Equal(t, tt.wantCode, status.Code(err))
			simRepo.AssertExpectations(t)
		})
	}
}

func TestSimManagerEventServer_HandleSimManagerSimAddPackageEvent_ErrorCodes(
	t *testing.T) {
	routingKey := msgbus.PrepareRoute(OrgName,
		"event.cloud.local.{{ .Org}}.subscriber.simmanager.sim.addpackage")

	tests := []struct {
		name           string
		simErr         error
		listErr        error
		packageErr     error
		agentErr       error
		updateErr      error
		guardErr       error
		activeErr      error
		serviceOnErr   error
		wantCode       codes.Code
		wantServiceOn  bool
		wantGuardCalls int
		wantActivePubs int
	}{
		{name: "SimStoreConnectionLost", simErr: &pgconn.PgError{Code: "08003"},
			wantCode: codes.Unavailable},
		{name: "PackageListStoreDown", listErr: &net.OpError{Op: "read", Net: "tcp",
			Err: errors.New("connection reset by peer")}, wantCode: codes.Unavailable},
		{name: "PackageListStoreError", listErr: errors.New("syntax error"),
			wantCode: codes.Internal},
		{name: "PackageStoreDown", packageErr: &pgconn.PgError{Code: "57P03"},
			wantCode: codes.Unavailable},
		{name: "AgentServerError", agentErr: fmt.Errorf(
			"update sim's package failure: %w", &client.ErrorStatus{
				StatusCode: http.StatusInternalServerError,
				RawError:   errors.New("asr db down")}), wantCode: codes.Unavailable},
		{name: "AgentGatewayTimeout", agentErr: fmt.Errorf(
			"update sim's package failure: %w", &client.ErrorStatus{
				StatusCode: http.StatusGatewayTimeout, RawError: errors.New("timeout")}),
			wantCode: codes.Unavailable},
		{name: "AgentTransportTimeout", agentErr: fmt.Errorf(
			"update sim's package failure: %w", &url.Error{Op: "Patch",
				URL: "http://asr", Err: context.DeadlineExceeded}),
			wantCode: codes.Unavailable},
		{name: "AgentBadRequest", agentErr: fmt.Errorf("update sim's package failure: %w",
			&client.ErrorStatus{StatusCode: http.StatusBadRequest,
				RawError: errors.New("invalid iccid")}), wantCode: codes.Internal},
		{name: "PackageUpdateStoreDown", updateErr: io.ErrUnexpectedEOF,
			wantCode: codes.Unavailable},
		{name: "PackageUpdateStoreError", updateErr: &pgconn.PgError{Code: "23514"},
			wantCode: codes.Internal},
		{name: "ServiceOnStoreDown", guardErr: &pgconn.PgError{Code: "08006"},
			wantCode: codes.Unavailable, wantGuardCalls: 1, wantActivePubs: 1},
		{name: "ActivePackagePublishFailsAfterCommit",
			activeErr: errors.New("msgbus unavailable"), wantCode: codes.OK,
			wantServiceOn: true, wantActivePubs: 1},
		{name: "ServiceOnPublishFailsAfterCommit",
			serviceOnErr: errors.New("msgbus unavailable"), wantCode: codes.OK,
			wantServiceOn: true, wantActivePubs: 1},
		{name: "AllSucceed", wantCode: codes.OK, wantServiceOn: true,
			wantActivePubs: 1},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			simRepo := &mocks.SimRepo{}
			packageRepo := &mocks.PackageRepo{}
			agentFactory := &mocks.AgentFactory{}
			agentAdapter := &mocks.AgentAdapter{}
			msgbusClient := &cmocks.MsgBusServiceClient{}

			simId := uuid.NewV4()
			packageId := uuid.NewV4()
			dataPlanId := uuid.NewV4()
			queued := sims.Package{Id: packageId, SimId: simId, PackageId: dataPlanId,
				DefaultDuration: 1}

			simRepo.On("Get", simId).Return(&sims.Sim{Id: simId,
				Type: ukama.SimTypeTest, Status: ukama.SimStatusServiceOff},
				tt.simErr).Twice()
			simRepo.On("Get", simId).Return(&sims.Sim{Id: simId,
				Type: ukama.SimTypeTest, Status: ukama.SimStatusServiceOff,
				Package: queued}, nil).Maybe()
			packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything,
				mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
				mock.Anything, mock.Anything).
				Return([]sims.Package{queued}, tt.listErr).Maybe()
			packageRepo.On("Get", packageId).Return(&queued, tt.packageErr).Maybe()
			agentFactory.On("GetAgentAdapter", ukama.SimTypeTest).
				Return(agentAdapter, true).Maybe()
			agentAdapter.On("UpdatePackage", mock.Anything, mock.Anything).
				Return(tt.agentErr).Maybe()
			packageRepo.On("Update", []uuid.UUID{packageId}, mock.Anything,
				mock.Anything).Return(tt.updateErr).Maybe()
			simRepo.On("UpdateWithPackageInUseGuard", mock.Anything,
				ukama.SimStatusServiceOff, sims.ServiceOffReasonUnknown).
				Return(tt.guardErr).Maybe()
			simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
				mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
				mock.Anything).Return([]sims.Sim{}, nil).Maybe()
			msgbusClient.On("PublishRequest", mock.Anything,
				mock.AnythingOfType("*events.EventSimActivePackage")).
				Return(tt.activeErr).Maybe()
			msgbusClient.On("PublishRequest", mock.Anything,
				mock.AnythingOfType("*events.EventSimServiceOn")).
				Return(tt.serviceOnErr).Maybe()

			anyE, err := anypb.New(&epb.EventSimAddPackage{Id: simId.String(),
				PackageId: dataPlanId.String()})
			assert.NoError(t, err)

			s := server.NewSimManagerEventServer(OrgName, orgId, simRepo, packageRepo,
				agentFactory, nil, nil, nil, nil, nil, msgbusClient, "")
			_, err = s.EventNotification(context.TODO(), &epb.Event{
				RoutingKey: routingKey,
				Msg:        anyE,
			})

			assert.Equal(t, tt.wantCode, status.Code(err))

			serviceOnCalls, guardCalls := 0, tt.wantGuardCalls
			if tt.wantServiceOn {
				serviceOnCalls, guardCalls = 1, 1
			}

			simRepo.AssertNumberOfCalls(t, "UpdateWithPackageInUseGuard", guardCalls)
			msgbusClient.AssertNumberOfCalls(t, "PublishRequest",
				tt.wantActivePubs+serviceOnCalls)
		})
	}
}
