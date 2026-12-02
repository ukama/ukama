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

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/mock"
	"google.golang.org/protobuf/types/known/anypb"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/node/configurator/mocks"
	"github.com/ukama/ukama/systems/node/configurator/pkg"
	"github.com/ukama/ukama/systems/node/configurator/pkg/db"

	mbmocks "github.com/ukama/ukama/systems/common/mocks"
	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
	eCfgPb "github.com/ukama/ukama/systems/common/pb/gen/ukama"
)

var testNode = ukama.NewVirtualNodeId("HomeNode")
var orgId = uuid.NewV4()

func TestConfiguratorServer_EventNotification(t *testing.T) {
	// Arrange
	msgbusClient := &mbmocks.MsgBusServiceClient{}
	commitRepo := &mocks.CommitRepo{}
	configRepo := &mocks.ConfigurationRepo{}
	configStore := &mocks.ConfigStoreProvider{}

	s := NewConfiguratorServer(msgbusClient, configRepo, commitRepo, configStore,
		testOrgName, pkg.IsDebugMode,
		nil,
		0,
	)

	eventServer := NewConfiguratorEventServer(testOrgName, s)

	t.Run("AddNode", func(t *testing.T) {
		/* Node Cretaed event */
		evt := epb.EventRegistryNodeCreate{
			NodeId: testNode.String(),
			Name:   "testnode",
			Type:   "hnode",
			Org:    orgId.String(),
		}

		any, err := anypb.New(&evt)
		assert.NoError(t, err)

		configRepo.On("Add", testNode.String()).Return(nil).Once()
		_, err = eventServer.EventNotification(context.Background(), &epb.Event{
			RoutingKey: "event.cloud.local.testorg.registry.node.node.create",
			Msg:        any,
		})

		assert.NoError(t, err)
		configStore.AssertExpectations(t)
		assert.NoError(t, err)
	})

	t.Run("DeleteNode", func(t *testing.T) {
		any, err := anypb.New(&epb.EventRegistryNodeDelete{NodeId: testNode.String()})
		assert.NoError(t, err)

		configRepo.On("Delete", testNode.String()).Return(nil).Once()
		_, err = eventServer.EventNotification(context.Background(), &epb.Event{
			RoutingKey: "event.cloud.local.testorg.registry.node.node.delete",
			Msg:        any,
		})

		assert.NoError(t, err)
		configRepo.AssertCalled(t, "Delete", testNode.String())
	})

	t.Run("DeleteNodeWithoutId", func(t *testing.T) {
		any, err := anypb.New(&epb.EventRegistryNodeDelete{})
		assert.NoError(t, err)

		_, err = eventServer.EventNotification(context.Background(), &epb.Event{
			RoutingKey: "event.cloud.local.testorg.registry.node.node.delete",
			Msg:        any,
		})

		assert.Error(t, err)
		configRepo.AssertNotCalled(t, "Delete", "")
	})

	t.Run("UpdateNodeConfigSuccess", func(t *testing.T) {
		/* Node Cretaed event */
		evt := eCfgPb.NodeConfigUpdateEvent{
			NodeId: testNode.String(),
			Commit: "commithash",
			Status: eCfgPb.UpdateStatus_Success,
		}

		any, err := anypb.New(&evt)
		assert.NoError(t, err)
		cfg := db.Configuration{
			NodeId:          "node-id",
			State:           db.Published,
			Commit:          db.Commit{Hash: "commit"},
			LastCommitState: db.Published,
			LastCommit:      db.Commit{Hash: "lastcommit"},
		}

		cmt := db.Commit{Model: gorm.Model{ID: 2}, Hash: "commithash"}
		configRepo.On("Get", testNode.String()).Return(&cfg, nil).Once()

		commitRepo.On("Get", evt.Commit).Return(&cmt, nil).Once()
		cfg.Commit = cmt

		configRepo.On("Update", mock.Anything,
			mock.MatchedBy(func(ch db.ConfigurationUpdate) bool {
				return ch.LastCommit == nil && ch.LastCommitState == nil &&
					ch.Commit.Hash == evt.Commit &&
					*ch.State == db.CommitState(evt.Status)
			})).Return(nil).Once()

		_, err = eventServer.EventNotification(context.Background(), &epb.Event{
			RoutingKey: "event.node.local.testorg.messaging.mesh.config.create",
			Msg:        any,
		})

		assert.NoError(t, err)
		// Assert
		configStore.AssertExpectations(t)
		assert.NoError(t, err)
	})

	t.Run("UpdateNodeConfigFailed", func(t *testing.T) {
		/* Node Cretaed event */
		evt := eCfgPb.NodeConfigUpdateEvent{
			NodeId: testNode.String(),
			Commit: "commithash",
			Status: eCfgPb.UpdateStatus_Failed,
		}

		any, err := anypb.New(&evt)
		assert.NoError(t, err)
		cfg := db.Configuration{
			NodeId:          "node-id",
			State:           db.Published,
			Commit:          db.Commit{Hash: "commit"},
			LastCommitState: db.Published,
			LastCommit:      db.Commit{Hash: "lastcommit"},
		}

		cmt := db.Commit{Model: gorm.Model{ID: 2}, Hash: "commithash"}
		configRepo.On("Get", testNode.String()).Return(&cfg, nil).Once()

		commitRepo.On("Get", evt.Commit).Return(&cmt, nil).Once()

		configRepo.On("Update", mock.Anything,
			mock.MatchedBy(func(ch db.ConfigurationUpdate) bool {
				return ch.Commit == nil && ch.State == nil &&
					ch.LastCommit.Hash == evt.Commit &&
					*ch.LastCommitState == db.CommitState(evt.Status)
			})).Return(nil).Once()

		_, err = eventServer.EventNotification(context.Background(), &epb.Event{
			RoutingKey: "event.node.local.testorg.messaging.mesh.config.create",
			Msg:        any,
		})

		assert.NoError(t, err)
		// Assert
		configStore.AssertExpectations(t)
		assert.NoError(t, err)
	})
}

const (
	nodeCreateRoute   = "event.cloud.local.testorg.registry.node.node.create"
	nodeDeleteRoute   = "event.cloud.local.testorg.registry.node.node.delete"
	configUpdateRoute = "event.node.local.testorg.messaging.mesh.config.create"
	testCommitHash    = "commithash"
)

func configUpdate(t *testing.T, status eCfgPb.UpdateStatus) *anypb.Any {
	msg, err := anypb.New(&eCfgPb.NodeConfigUpdateEvent{NodeId: testNode.String(),
		Commit: testCommitHash, Status: status})
	assert.NoError(t, err)

	return msg
}

func TestConfiguratorEventServer_EventNotificationErrors(t *testing.T) {
	errRepo := errors.New("repo down")
	wrongPayload, err := anypb.New(&epb.Notification{})
	assert.NoError(t, err)
	nodeCreate, err := anypb.New(&epb.EventRegistryNodeCreate{NodeId: testNode.String()})
	assert.NoError(t, err)
	nodeDelete, err := anypb.New(&epb.EventRegistryNodeDelete{NodeId: testNode.String()})
	assert.NoError(t, err)

	tests := []struct {
		name    string
		route   string
		msg     *anypb.Any
		setup   func(cfg *mocks.ConfigurationRepo, cmt *mocks.CommitRepo)
		wantErr bool
	}{
		{name: "NodeCreateWrongPayload", route: nodeCreateRoute, msg: wrongPayload,
			wantErr: true},
		{name: "NodeDeleteWrongPayload", route: nodeDeleteRoute, msg: wrongPayload,
			wantErr: true},
		{name: "ConfigUpdateWrongPayload", route: configUpdateRoute, msg: wrongPayload,
			wantErr: true},
		{name: "UnknownRoute", route: "event.cloud.local.testorg.foo.bar.baz.buz",
			msg: wrongPayload},
		{name: "NodeCreateRepoFailure", route: nodeCreateRoute, msg: nodeCreate,
			setup: func(cfg *mocks.ConfigurationRepo, cmt *mocks.CommitRepo) {
				cfg.On("Add", testNode.String()).Return(errRepo).Once()
			}, wantErr: true},
		{name: "NodeDeleteRepoFailure", route: nodeDeleteRoute, msg: nodeDelete,
			setup: func(cfg *mocks.ConfigurationRepo, cmt *mocks.CommitRepo) {
				cfg.On("Delete", testNode.String()).Return(errRepo).Once()
			}, wantErr: true},
		{name: "ConfigUpdateUnknownNode", route: configUpdateRoute,
			msg: configUpdate(t, eCfgPb.UpdateStatus_Success),
			setup: func(cfg *mocks.ConfigurationRepo, cmt *mocks.CommitRepo) {
				cfg.On("Get", testNode.String()).Return(nil, errRepo).Once()
			}, wantErr: true},
		{name: "ConfigUpdateUnknownCommit", route: configUpdateRoute,
			msg: configUpdate(t, eCfgPb.UpdateStatus_Success),
			setup: func(cfg *mocks.ConfigurationRepo, cmt *mocks.CommitRepo) {
				cfg.On("Get", testNode.String()).Return(&db.Configuration{}, nil).Once()
				cmt.On("Get", testCommitHash).Return(nil, errRepo).Once()
			}, wantErr: true},
		{name: "ConfigUpdateCurrentCommitFailure", route: configUpdateRoute,
			msg: configUpdate(t, eCfgPb.UpdateStatus_Success),
			setup: func(cfg *mocks.ConfigurationRepo, cmt *mocks.CommitRepo) {
				cfg.On("Get", testNode.String()).Return(&db.Configuration{}, nil).Once()
				cmt.On("Get", testCommitHash).Return(&db.Commit{}, nil).Once()
				cfg.On("Update", mock.Anything, mock.Anything).
					Return(errRepo).Once()
			}, wantErr: true},
		{name: "ConfigUpdateLastCommitFailure", route: configUpdateRoute,
			msg: configUpdate(t, eCfgPb.UpdateStatus_Failed),
			setup: func(cfg *mocks.ConfigurationRepo, cmt *mocks.CommitRepo) {
				cfg.On("Get", testNode.String()).Return(&db.Configuration{}, nil).Once()
				cmt.On("Get", testCommitHash).Return(&db.Commit{}, nil).Once()
				cfg.On("Update", mock.Anything, mock.Anything).
					Return(errRepo).Once()
			}, wantErr: true},
		{name: "ConfigUpdateUnwantedState", route: configUpdateRoute,
			msg: configUpdate(t, eCfgPb.UpdateStatus_Partial),
			setup: func(cfg *mocks.ConfigurationRepo, cmt *mocks.CommitRepo) {
				cfg.On("Get", testNode.String()).Return(&db.Configuration{}, nil).Once()
				cmt.On("Get", testCommitHash).Return(&db.Commit{}, nil).Once()
			}},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			configRepo := &mocks.ConfigurationRepo{}
			commitRepo := &mocks.CommitRepo{}
			if tt.setup != nil {
				tt.setup(configRepo, commitRepo)
			}
			s := NewConfiguratorServer(&mbmocks.MsgBusServiceClient{}, configRepo,
				commitRepo, &mocks.ConfigStoreProvider{}, testOrgName, pkg.IsDebugMode,
				nil, 0)

			_, err := NewConfiguratorEventServer(testOrgName, s).EventNotification(
				context.Background(), &epb.Event{RoutingKey: tt.route, Msg: tt.msg})

			if tt.wantErr {
				assert.Error(t, err)
			} else {
				assert.NoError(t, err)
			}
			configRepo.AssertExpectations(t)
			commitRepo.AssertExpectations(t)
		})
	}
}
