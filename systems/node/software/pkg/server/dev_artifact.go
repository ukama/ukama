/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"time"

	hub "github.com/ukama/ukama/systems/common/rest/client/hub"
)

// The Hub version list does not include the archive's content digest.
// Hash the original tarball once, without buffering it in Software.
func (s *SoftwareServer) artifactDigest(ctx context.Context,
	name, tag string) (string, error) {

	const limit = 512 << 20
	client := http.Client{
		Timeout: 30 * time.Second,
		CheckRedirect: func(*http.Request, []*http.Request) error {
			return http.ErrUseLastResponse
		},
	}
	path, err := url.JoinPath(s.hubHost, hub.HubEndpoint,
		"app", name, tag+".tar.gz")
	if err != nil {
		return "", err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, path, nil)
	if err != nil {
		return "", err
	}
	req.Header.Set("Accept-Encoding", "identity")
	resp, err := client.Do(req)
	if err != nil {
		return "", err
	}
	defer func() { _ = resp.Body.Close() }()
	if resp.StatusCode != http.StatusOK {
		return "", fmt.Errorf("hub returned %s", resp.Status)
	}
	hash := sha256.New()
	n, err := io.Copy(hash, io.LimitReader(resp.Body, limit+1))
	if err != nil {
		return "", err
	}
	if n < 1 || n > limit {
		return "", errInvalid
	}
	return hex.EncodeToString(hash.Sum(nil)), nil
}
