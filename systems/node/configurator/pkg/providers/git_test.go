/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package providers

import (
	"context"
	"errors"
	"io/fs"
	"testing"
	"time"

	"github.com/go-git/go-billy/v5/memfs"
	"github.com/go-git/go-billy/v5/util"
	"github.com/go-git/go-git/v5/plumbing/object"
	"github.com/go-git/go-git/v5/storage/memory"
	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"

	git "github.com/go-git/go-git/v5"
)

const (
	epcFile    = "networkABC/siteXYZ/uk-000000-hnode-0000/epc/epc.json"
	deviceFile = "networkABC/siteXYZ/uk-000000-hnode-0000/deviced/device.json"
	newFile    = "networkABC/siteXYZ/uk-000000-hnode-0001/epc/epc.json"
	testUrl    = "https://store.example/configs.git"
)

type testRepo struct {
	repo  *git.Repository
	first string
	last  string
}

func commitFiles(t *testing.T, repo *git.Repository, write map[string]string,
	remove []string) string {
	wt, err := repo.Worktree()
	require.NoError(t, err)

	for name, data := range write {
		require.NoError(t, util.WriteFile(wt.Filesystem, name, []byte(data),
			snapshotFileMode))
		_, err = wt.Add(name)
		require.NoError(t, err)
	}
	for _, name := range remove {
		_, err = wt.Remove(name)
		require.NoError(t, err)
	}

	hash, err := wt.Commit("update", &git.CommitOptions{
		Author: &object.Signature{Name: "test", Email: "test@example.com",
			When: time.Unix(0, 0)},
	})
	require.NoError(t, err)

	return hash.String()
}

func newTestRepo(t *testing.T) *testRepo {
	repo, err := git.Init(memory.NewStorage(), memfs.New())
	require.NoError(t, err)

	first := commitFiles(t, repo, map[string]string{
		epcFile:    `{"mnc":"01"}`,
		deviceFile: `{"name":"tower"}`,
	}, nil)
	last := commitFiles(t, repo, map[string]string{
		epcFile: `{"mnc":"02"}`,
		newFile: `{"mnc":"03"}`,
	}, []string{deviceFile})

	return &testRepo{repo: repo, first: first, last: last}
}

func openTestRepo(t *testing.T, r *testRepo) *gitRevisions {
	g := &gitSource{url: testUrl, clone: func(ctx context.Context) (*git.Repository,
		error) {
		return r.repo, nil
	}}

	revs, err := g.Open(context.Background())
	require.NoError(t, err)

	return revs.(*gitRevisions)
}

func TestNewGitSource(t *testing.T) {
	g := NewGitSource(testUrl, "user", "token").(*gitSource)

	assert.Equal(t, testUrl, g.url)
	assert.Equal(t, "user", g.user)
	assert.Equal(t, "token", g.pat)
	assert.NotNil(t, g.clone)
}

func TestGitSource_Open(t *testing.T) {
	t.Run("CloneFailure", func(t *testing.T) {
		g := &gitSource{url: testUrl, clone: func(ctx context.Context) (*git.Repository,
			error) {
			return nil, errors.New("auth failed")
		}}

		_, err := g.Open(context.Background())

		assert.ErrorContains(t, err, "auth failed")
		assert.ErrorContains(t, err, testUrl)
	})
}

func TestGitRevisions_Latest(t *testing.T) {
	t.Run("HeadCommit", func(t *testing.T) {
		r := newTestRepo(t)

		latest, err := openTestRepo(t, r).Latest()

		assert.NoError(t, err)
		assert.Equal(t, r.last, latest)
	})

	t.Run("EmptyRepository", func(t *testing.T) {
		repo, err := git.Init(memory.NewStorage(), memfs.New())
		require.NoError(t, err)

		_, err = openTestRepo(t, &testRepo{repo: repo}).Latest()

		assert.ErrorContains(t, err, "error getting head revision")
	})
}

func TestGitRevisions_Snapshot(t *testing.T) {
	r := newTestRepo(t)
	revs := openTestRepo(t, r)

	t.Run("FirstVersion", func(t *testing.T) {
		snapshot, err := revs.Snapshot(r.first)
		require.NoError(t, err)

		data, err := fs.ReadFile(snapshot, epcFile)
		assert.NoError(t, err)
		assert.Equal(t, `{"mnc":"01"}`, string(data))

		_, err = fs.ReadFile(snapshot, newFile)
		assert.ErrorIs(t, err, fs.ErrNotExist)
	})

	t.Run("LastVersion", func(t *testing.T) {
		snapshot, err := revs.Snapshot(r.last)
		require.NoError(t, err)

		data, err := fs.ReadFile(snapshot, epcFile)
		assert.NoError(t, err)
		assert.Equal(t, `{"mnc":"02"}`, string(data))

		_, err = fs.ReadFile(snapshot, deviceFile)
		assert.ErrorIs(t, err, fs.ErrNotExist)
	})

	t.Run("UnknownVersion", func(t *testing.T) {
		_, err := revs.Snapshot("0000000000000000000000000000000000000001")

		assert.ErrorContains(t, err, "error getting version")
	})
}

func TestGitRevisions_ChangedFiles(t *testing.T) {
	r := newTestRepo(t)
	revs := openTestRepo(t, r)

	t.Run("AddedDeletedAndUpdated", func(t *testing.T) {
		files, err := revs.ChangedFiles(r.first, r.last)

		assert.NoError(t, err)
		assert.Equal(t, []string{deviceFile, epcFile, newFile}, files)
	})

	t.Run("SameVersion", func(t *testing.T) {
		files, err := revs.ChangedFiles(r.last, r.last)

		assert.NoError(t, err)
		assert.Empty(t, files)
	})

	t.Run("UnknownFromVersion", func(t *testing.T) {
		_, err := revs.ChangedFiles("0000000000000000000000000000000000000001", r.last)

		assert.ErrorContains(t, err, "error getting version")
	})

	t.Run("UnknownToVersion", func(t *testing.T) {
		_, err := revs.ChangedFiles(r.first, "0000000000000000000000000000000000000001")

		assert.ErrorContains(t, err, "error getting version")
	})
}
