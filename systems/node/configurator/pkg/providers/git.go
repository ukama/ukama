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
	"fmt"
	"io/fs"
	"sort"

	"github.com/go-git/go-billy/v5/helper/iofs"
	"github.com/go-git/go-billy/v5/memfs"
	"github.com/go-git/go-billy/v5/util"
	"github.com/go-git/go-git/v5/plumbing"
	"github.com/go-git/go-git/v5/plumbing/object"
	"github.com/go-git/go-git/v5/plumbing/transport/http"
	"github.com/go-git/go-git/v5/storage/memory"

	git "github.com/go-git/go-git/v5"
)

const snapshotFileMode = 0o644

type gitSource struct {
	url   string
	user  string
	pat   string
	clone func(ctx context.Context) (*git.Repository, error)
}

type gitRevisions struct {
	repo *git.Repository
}

func NewGitSource(url string, user string, pat string) Source {
	g := &gitSource{url: url, user: user, pat: pat}
	g.clone = g.cloneRemote

	return g
}

func (g *gitSource) cloneRemote(ctx context.Context) (*git.Repository, error) {
	return git.CloneContext(ctx, memory.NewStorage(), nil, &git.CloneOptions{
		Auth: &http.BasicAuth{Username: g.user, Password: g.pat},
		URL:  g.url,
	})
}

func (g *gitSource) Open(ctx context.Context) (Revisions, error) {
	repo, err := g.clone(ctx)
	if err != nil {
		return nil, fmt.Errorf("error cloning config store from %s: %w", g.url, err)
	}

	return &gitRevisions{repo: repo}, nil
}

func (r *gitRevisions) Latest() (string, error) {
	ref, err := r.repo.Head()
	if err != nil {
		return "", fmt.Errorf("error getting head revision: %w", err)
	}

	return ref.Hash().String(), nil
}

func (r *gitRevisions) Snapshot(version string) (fs.FS, error) {
	tree, err := r.tree(version)
	if err != nil {
		return nil, err
	}

	snapshot := memfs.New()

	err = tree.Files().ForEach(func(f *object.File) error {
		data, err := f.Contents()
		if err != nil {
			return err
		}

		return util.WriteFile(snapshot, f.Name, []byte(data), snapshotFileMode)
	})
	if err != nil {
		return nil, fmt.Errorf("error reading version %s: %w", version, err)
	}

	return iofs.New(snapshot), nil
}

func (r *gitRevisions) ChangedFiles(from string, to string) ([]string, error) {
	fromTree, err := r.tree(from)
	if err != nil {
		return nil, err
	}

	toTree, err := r.tree(to)
	if err != nil {
		return nil, err
	}

	changes, err := object.DiffTree(fromTree, toTree)
	if err != nil {
		return nil, fmt.Errorf("error comparing version %s to %s: %w", from, to, err)
	}

	seen := make(map[string]bool, len(changes))
	for _, change := range changes {
		for _, name := range []string{change.From.Name, change.To.Name} {
			if name != "" {
				seen[name] = true
			}
		}
	}

	files := make([]string, 0, len(seen))
	for name := range seen {
		files = append(files, name)
	}
	sort.Strings(files)

	return files, nil
}

func (r *gitRevisions) tree(version string) (*object.Tree, error) {
	commit, err := r.repo.CommitObject(plumbing.NewHash(version))
	if err != nil {
		return nil, fmt.Errorf("error getting version %s: %w", version, err)
	}

	tree, err := commit.Tree()
	if err != nil {
		return nil, fmt.Errorf("error getting tree of version %s: %w", version, err)
	}

	return tree, nil
}
