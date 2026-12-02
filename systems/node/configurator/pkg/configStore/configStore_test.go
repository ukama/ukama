/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package configstore_test

import (
	"context"
	"database/sql"
	"encoding/json"
	"errors"
	"io/fs"
	"strings"
	"testing"
	"testing/fstest"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/mock"
	"github.com/stretchr/testify/require"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/node/configurator/mocks"
	"github.com/ukama/ukama/systems/node/configurator/pkg/db"
	"github.com/ukama/ukama/systems/node/configurator/pkg/providers"

	mbmocks "github.com/ukama/ukama/systems/common/mocks"
	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
	configstore "github.com/ukama/ukama/systems/node/configurator/pkg/configStore"
)

const (
	OrgName    = "testorg"
	currentVer = "1111111111111111111111111111111111111111"
	latestVer  = "2222222222222222222222222222222222222222"
)

var (
	testNode1 = "uk-000000-hnode-0000"
	testNode2 = "uk-000000-hnode-0001"

	node1Epc    = "networkABC/siteXYZ/" + testNode1 + "/epc/epc.json"
	node1Sctp   = "networkABC/siteXYZ/" + testNode1 + "/epc/sctp.json"
	node1Device = "networkABC/siteXYZ/" + testNode1 + "/deviced/device.json"
	node2Epc    = "networkABC/siteXYZ/" + testNode2 + "/epc/epc.json"

	errUnknownVersion = errors.New("unknown version")
)

type fakeRevisions struct {
	latest    string
	latestErr error
	snapshots map[string]fstest.MapFS
}

func (f *fakeRevisions) Latest() (string, error) {
	return f.latest, f.latestErr
}

func (f *fakeRevisions) Snapshot(version string) (fs.FS, error) {
	s, ok := f.snapshots[version]
	if !ok {
		return nil, errUnknownVersion
	}

	return s, nil
}

type listingRevisions struct {
	*fakeRevisions
	changed []string
	from    string
	to      string
}

func (l *listingRevisions) ChangedFiles(from string, to string) ([]string, error) {
	l.from, l.to = from, to

	return l.changed, nil
}

type fakeSource struct {
	revs providers.Revisions
	err  error
}

func (f fakeSource) Open(ctx context.Context) (providers.Revisions, error) {
	return f.revs, f.err
}

func file(data string) *fstest.MapFile {
	return &fstest.MapFile{Data: []byte(data)}
}

func twoVersions() *fakeRevisions {
	return &fakeRevisions{
		latest: latestVer,
		snapshots: map[string]fstest.MapFS{
			currentVer: {
				node1Epc:    file(`{"mcc":"001","mnc":"01"}`),
				node1Sctp:   file(`{"port":36412}`),
				node1Device: file(`{"name":"tower"}`),
			},
			latestVer: {
				node1Epc:  file(`{"mcc":"001","mnc":"02"}`),
				node1Sctp: file(`{ "port": 36412 }`),
				node2Epc:  file(`{"mcc":"001"}`),
			},
		},
	}
}

type deps struct {
	msgbus     *mbmocks.MsgBusServiceClient
	configRepo *mocks.ConfigurationRepo
	commitRepo *mocks.CommitRepo
}

func newConfigStore(src providers.Source) (*configstore.ConfigStore, *deps) {
	d := &deps{
		msgbus:     &mbmocks.MsgBusServiceClient{},
		configRepo: &mocks.ConfigurationRepo{},
		commitRepo: &mocks.CommitRepo{},
	}

	return configstore.NewConfigStore(d.msgbus, nil, nil, nil, d.configRepo,
		d.commitRepo, OrgName, src, 10*time.Second), d
}

func publishedConfigs(t *testing.T, d *deps) map[string]configstore.ConfigData {
	sent := map[string]configstore.ConfigData{}
	d.msgbus.On("PublishRequest", mock.Anything, mock.Anything).
		Run(func(args mock.Arguments) {
			m := args.Get(1).(*epb.NodeFeederMessage)
			var cd configstore.ConfigData
			require.NoError(t, json.Unmarshal(m.Msg, &cd))
			node := m.Target[strings.LastIndex(m.Target, ".")+1:]
			sent[node+"/"+cd.App+"/"+cd.FileName] = cd
		}).Return(nil)

	return sent
}

func TestConfigStore_PlanConfigStoreEvent(t *testing.T) {
	t.Run("SameVersion", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{revs: &fakeRevisions{latest: currentVer}})
		d.commitRepo.On("GetLatest").Return(&db.Commit{Hash: currentVer}, nil).Once()

		plan, err := cS.PlanConfigStoreEvent(context.Background())

		assert.NoError(t, err)
		assert.Empty(t, plan.Nodes())
	})

	t.Run("OpenFailure", func(t *testing.T) {
		cS, _ := newConfigStore(fakeSource{err: errors.New("clone failed")})

		_, err := cS.PlanConfigStoreEvent(context.Background())

		assert.ErrorContains(t, err, "clone failed")
	})

	t.Run("LatestFailure", func(t *testing.T) {
		cS, _ := newConfigStore(fakeSource{
			revs: &fakeRevisions{latestErr: errors.New("no head")}})

		_, err := cS.PlanConfigStoreEvent(context.Background())

		assert.ErrorContains(t, err, "no head")
	})

	t.Run("CurrentCommitUnknown", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{revs: twoVersions()})
		d.commitRepo.On("GetLatest").Return(nil, sql.ErrNoRows).Once()

		_, err := cS.PlanConfigStoreEvent(context.Background())

		assert.ErrorIs(t, err, sql.ErrNoRows)
	})

	t.Run("ChangesArePlannedAndApplied", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{revs: twoVersions()})
		d.commitRepo.On("GetLatest").Return(&db.Commit{Hash: currentVer}, nil).Once()
		d.configRepo.On("Get", testNode1).
			Return(&db.Configuration{NodeId: testNode1}, nil)
		d.configRepo.On("Get", testNode2).
			Return(&db.Configuration{NodeId: testNode2}, nil)
		d.commitRepo.On("Get", latestVer).Return(nil, sql.ErrNoRows)
		d.configRepo.On("Update", mock.Anything,
			lastCommitIs(db.Published)).
			Return(nil)
		sent := publishedConfigs(t, d)

		plan, err := cS.PlanConfigStoreEvent(context.Background())
		require.NoError(t, err)

		assert.Equal(t, latestVer, plan.Version)
		assert.Equal(t, []string{testNode1, testNode2}, plan.Nodes())
		assert.Equal(t, []string{node1Device, node1Epc}, plan.NodeFiles[testNode1])
		assert.Equal(t, []string{node2Epc}, plan.NodeFiles[testNode2])

		results := cS.Apply(plan)

		assert.Equal(t, map[string]error{testNode1: nil, testNode2: nil}, results)
		assert.Equal(t, configstore.REASON_DELETED,
			sent[testNode1+"/deviced/device.json"].Reason)
		assert.Empty(t, sent[testNode1+"/deviced/device.json"].Data)
		assert.Equal(t, configstore.REASON_UPDATED,
			sent[testNode1+"/epc/epc.json"].Reason)
		assert.JSONEq(t, `{"mcc":"001","mnc":"02"}`,
			string(sent[testNode1+"/epc/epc.json"].Data))
		assert.Equal(t, configstore.REASON_UPDATED,
			sent[testNode2+"/epc/epc.json"].Reason)
		assert.NotContains(t, sent, testNode1+"/epc/sctp.json")
		assert.Contains(t, sent, testNode1+"/configd/version.json")
		assert.Contains(t, sent, testNode2+"/configd/version.json")
	})

	t.Run("InvalidJsonFails", func(t *testing.T) {
		revs := twoVersions()
		revs.snapshots[latestVer][node1Epc] = file(`{"mcc":`)
		cS, d := newConfigStore(fakeSource{revs: revs})
		d.commitRepo.On("GetLatest").Return(&db.Commit{Hash: currentVer}, nil).Once()

		_, err := cS.PlanConfigStoreEvent(context.Background())

		assert.ErrorContains(t, err, "error comparing json content")
	})

	t.Run("CurrentVersionMissingFromStore", func(t *testing.T) {
		revs := twoVersions()
		delete(revs.snapshots, currentVer)
		cS, d := newConfigStore(fakeSource{revs: revs})
		d.commitRepo.On("GetLatest").Return(&db.Commit{Hash: currentVer}, nil).Once()

		_, err := cS.PlanConfigStoreEvent(context.Background())

		assert.ErrorIs(t, err, errUnknownVersion)
	})
}

func TestConfigStore_PlanConfigCommit(t *testing.T) {
	t.Run("SameVersion", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{revs: twoVersions()})
		d.commitRepo.On("GetLatest").Return(&db.Commit{Hash: latestVer}, nil).Once()

		plan, err := cS.PlanConfigCommit(context.Background(), latestVer)

		assert.NoError(t, err)
		assert.Empty(t, plan.Nodes())
	})

	t.Run("OpenFailure", func(t *testing.T) {
		cS, _ := newConfigStore(fakeSource{err: errors.New("clone failed")})

		_, err := cS.PlanConfigCommit(context.Background(), latestVer)

		assert.ErrorContains(t, err, "clone failed")
	})

	t.Run("CurrentCommitUnknown", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{revs: twoVersions()})
		d.commitRepo.On("GetLatest").Return(nil, sql.ErrNoRows).Once()

		_, err := cS.PlanConfigCommit(context.Background(), latestVer)

		assert.ErrorIs(t, err, sql.ErrNoRows)
	})

	t.Run("AlreadyUsedVersionIsRefused", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{revs: twoVersions()})
		d.commitRepo.On("GetLatest").Return(&db.Commit{Hash: latestVer}, nil).Once()
		d.commitRepo.On("Get", currentVer).
			Return(&db.Commit{Hash: currentVer}, nil).Once()

		plan, err := cS.PlanConfigCommit(context.Background(), currentVer)

		assert.ErrorIs(t, err, configstore.ErrVersionAlreadyUsed)
		assert.ErrorContains(t, err, currentVer)
		assert.Nil(t, plan)
	})

	t.Run("UsedVersionLookupFailure", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{revs: twoVersions()})
		d.commitRepo.On("GetLatest").Return(&db.Commit{Hash: currentVer}, nil).Once()
		d.commitRepo.On("Get", latestVer).Return(nil, sql.ErrConnDone).Once()

		plan, err := cS.PlanConfigCommit(context.Background(), latestVer)

		assert.ErrorIs(t, err, sql.ErrConnDone)
		assert.NotErrorIs(t, err, configstore.ErrVersionAlreadyUsed)
		assert.Nil(t, plan)
	})

	t.Run("RequestedVersionMissingFromStore", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{revs: twoVersions()})
		d.commitRepo.On("GetLatest").Return(&db.Commit{Hash: currentVer}, nil).Once()
		d.commitRepo.On("Get", "unknown").Return(nil, gorm.ErrRecordNotFound).Once()

		_, err := cS.PlanConfigCommit(context.Background(), "unknown")

		assert.ErrorIs(t, err, errUnknownVersion)
	})

	t.Run("UsesBackendChangeList", func(t *testing.T) {
		revs := &listingRevisions{fakeRevisions: twoVersions(),
			changed: []string{node2Epc}}
		cS, d := newConfigStore(fakeSource{revs: revs})
		d.commitRepo.On("GetLatest").Return(&db.Commit{Hash: currentVer}, nil).Once()
		d.commitRepo.On("Get", latestVer).Return(nil, gorm.ErrRecordNotFound).Once()
		d.configRepo.On("Get", testNode2).
			Return(&db.Configuration{NodeId: testNode2}, nil)

		plan, err := cS.PlanConfigCommit(context.Background(), latestVer)
		require.NoError(t, err)

		assert.Equal(t, currentVer, revs.from)
		assert.Equal(t, latestVer, revs.to)
		assert.Equal(t, []string{testNode2}, plan.Nodes())
	})
}

func deletedFiles() []configstore.FilesToUpdate {
	return []configstore.FilesToUpdate{
		{Name: node1Epc, Reason: configstore.REASON_DELETED},
		{Name: node2Epc, Reason: configstore.REASON_DELETED},
	}
}

func TestConfigStore_PlanCommit(t *testing.T) {
	t.Run("DropsNodesWithoutConfiguration", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{})
		d.configRepo.On("Get", testNode1).
			Return(&db.Configuration{NodeId: testNode1}, nil)
		d.configRepo.On("Get", testNode2).Return(nil, sql.ErrNoRows)

		plan := cS.PlanCommit(deletedFiles(), latestVer, nil)

		assert.Equal(t, []string{testNode1}, plan.Nodes())
		assert.Equal(t, latestVer, plan.Version)
	})

	t.Run("NoFilesGivesNoNodes", func(t *testing.T) {
		cS, _ := newConfigStore(fakeSource{})

		plan := cS.PlanCommit(nil, latestVer, nil)

		assert.Empty(t, plan.Nodes())
	})

	t.Run("SkipsInvalidPathsAndUnreadableFiles", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{})
		d.configRepo.On("Get", testNode2).
			Return(&db.Configuration{NodeId: testNode2}, nil)
		files := []configstore.FilesToUpdate{
			{Name: "networkABC/siteXYZ/" + testNode1 + "/epc/extra/epc.json",
				Reason: configstore.REASON_UPDATED},
			{Name: "networkABC/siteXYZ/" + testNode1 + "/epc/epc.txt",
				Reason: configstore.REASON_UPDATED},
			{Name: node1Epc, Reason: configstore.REASON_UPDATED},
			{Name: node2Epc, Reason: configstore.REASON_UPDATED},
		}

		plan := cS.PlanCommit(files, latestVer, fstest.MapFS{node2Epc: file(`{}`)})

		assert.Equal(t, []string{testNode2}, plan.Nodes())
	})
}

func TestConfigStore_Apply(t *testing.T) {
	t.Run("PublishFailureFailsOnlyThatNode", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{})
		d.configRepo.On("Get", testNode1).
			Return(&db.Configuration{NodeId: testNode1}, nil)
		d.configRepo.On("Get", testNode2).
			Return(&db.Configuration{NodeId: testNode2}, nil)
		d.commitRepo.On("Get", latestVer).Return(nil, sql.ErrNoRows)
		d.msgbus.On("PublishRequest", mock.Anything,
			mock.MatchedBy(func(m *epb.NodeFeederMessage) bool {
				return strings.HasSuffix(m.Target, testNode1)
			})).Return(nil)
		d.msgbus.On("PublishRequest", mock.Anything,
			mock.MatchedBy(func(m *epb.NodeFeederMessage) bool {
				return strings.HasSuffix(m.Target, testNode2)
			})).Return(errors.New("bus down"))
		d.configRepo.On("Update",
			mock.MatchedBy(func(c db.Configuration) bool {
				return c.NodeId == testNode1
			}),
			lastCommitIs(db.Published)).
			Return(nil).Once()
		d.configRepo.On("Update",
			mock.MatchedBy(func(c db.Configuration) bool {
				return c.NodeId == testNode2
			}),
			lastCommitIs(db.Failed)).
			Return(nil).Once()

		plan := cS.PlanCommit(deletedFiles(), latestVer, nil)
		results := cS.Apply(plan)

		assert.NoError(t, results[testNode1])
		assert.ErrorContains(t, results[testNode2], "bus down")
		d.configRepo.AssertExpectations(t)
	})

	t.Run("RecordFailureIsReported", func(t *testing.T) {
		cS, d := newConfigStore(fakeSource{})
		d.configRepo.On("Get", testNode1).
			Return(&db.Configuration{NodeId: testNode1}, nil)
		d.configRepo.On("Get", testNode2).Return(nil, sql.ErrNoRows).Once()
		d.commitRepo.On("Get", latestVer).Return(nil, sql.ErrNoRows)
		d.msgbus.On("PublishRequest", mock.Anything, mock.Anything).Return(nil)
		d.configRepo.On("Update", mock.Anything, mock.Anything).
			Return(errors.New("db down")).Once()

		plan := cS.PlanCommit(deletedFiles(), latestVer, nil)
		results := cS.Apply(plan)

		assert.Len(t, results, 1)
		assert.ErrorContains(t, results[testNode1], "db down")
	})
}

func lastCommitIs(state db.CommitState) any {
	return mock.MatchedBy(func(ch db.ConfigurationUpdate) bool {
		return ch.Commit == nil && ch.State == nil && ch.LastCommit != nil &&
			ch.LastCommit.Hash == latestVer && *ch.LastCommitState == state
	})
}
