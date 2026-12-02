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
	"io/fs"
)

type Source interface {
	Open(ctx context.Context) (Revisions, error)
}

type Revisions interface {
	Latest() (string, error)
	Snapshot(version string) (fs.FS, error)
}

type ChangeLister interface {
	ChangedFiles(from string, to string) ([]string, error)
}
