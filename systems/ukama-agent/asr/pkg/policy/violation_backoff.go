/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package policy

import (
	"sync"
	"time"

	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/ukama-agent/asr/pkg/db"
)

const maxViolationRetryDelay = 5 * time.Minute

type violationKey struct {
	imsi   string
	reason ukama.PolicyViolationReason
}

type violationReport struct {
	simPackageId uuid.UUID
	delay        time.Duration
	nextAt       time.Time
}

type violationBackoff struct {
	mu          sync.Mutex
	checkPeriod time.Duration
	reports     map[violationKey]violationReport
}

func newViolationBackoff(checkPeriod time.Duration) *violationBackoff {
	return &violationBackoff{
		checkPeriod: checkPeriod,
		reports:     make(map[violationKey]violationReport),
	}
}

func (b *violationBackoff) isDue(pf db.Asr, reason ukama.PolicyViolationReason) bool {
	b.mu.Lock()
	defer b.mu.Unlock()

	last, ok := b.reports[violationKey{pf.Imsi, reason}]

	return !ok || last.simPackageId != pf.SimPackageId || !time.Now().Before(last.nextAt)
}

func (b *violationBackoff) recordReport(pf db.Asr, reason ukama.PolicyViolationReason) {
	b.mu.Lock()
	defer b.mu.Unlock()

	key := violationKey{pf.Imsi, reason}
	delay := b.checkPeriod

	last, ok := b.reports[key]
	if ok && last.simPackageId == pf.SimPackageId {
		delay = min(last.delay*2, maxViolationRetryDelay)
	}

	tickTolerance := b.checkPeriod / 2

	b.reports[key] = violationReport{
		simPackageId: pf.SimPackageId,
		delay:        delay,
		nextAt:       time.Now().Add(delay - tickTolerance),
	}
}

func (b *violationBackoff) reset(imsi string, reason ukama.PolicyViolationReason) {
	b.mu.Lock()
	defer b.mu.Unlock()

	delete(b.reports, violationKey{imsi, reason})
}

func (b *violationBackoff) keepOnly(profiles []db.Asr) {
	existing := make(map[string]struct{}, len(profiles))
	for i := range profiles {
		existing[profiles[i].Imsi] = struct{}{}
	}

	b.mu.Lock()
	defer b.mu.Unlock()

	for key := range b.reports {
		if _, ok := existing[key.imsi]; !ok {
			delete(b.reports, key)
		}
	}
}
