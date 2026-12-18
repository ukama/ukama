/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package policy_test

import (
	"errors"
	"sync"
	"testing"
	"testing/synctest"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/mock"

	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/ukama-agent/asr/mocks"
	"github.com/ukama/ukama/systems/ukama-agent/asr/pkg/db"

	cmocks "github.com/ukama/ukama/systems/common/mocks"
	ip "github.com/ukama/ukama/systems/ukama-agent/asr/pkg/policy"
)

const (
	checkPeriod    = 3 * time.Second
	violationRoute = "event.cloud.local.ukama.ukamaagent.asr.policy.violation"
)

func newProfile(simPackageId uuid.UUID, expired, usedUp bool) db.Asr {
	now := time.Now()

	profile := sub
	profile.SimPackageId = simPackageId
	profile.LastStatusChangeAt = now
	profile.AllowedTimeOfService = int64((24 * time.Hour).Seconds())
	profile.Policy.StartTime = uint64(now.Add(-2 * time.Hour).Unix())
	profile.Policy.EndTime = uint64(now.Add(2 * time.Hour).Unix())

	if expired {
		profile.Policy.EndTime = uint64(now.Add(-time.Hour).Unix())
	}

	if usedUp {
		profile.Policy.ConsumedData = profile.Policy.TotalData
	}

	return profile
}

func TestController_ViolationReports(t *testing.T) {
	firstPackage, secondPackage := uuid.NewV4(), uuid.NewV4()

	tests := []struct {
		name         string
		duration     int
		profiles     func(second int) []db.Asr
		failedChecks int
		reportedAt   []int
	}{
		{
			name:     "WaitsLongerEachTimeUpToTheLimit",
			duration: 1000,
			profiles: func(int) []db.Asr {
				return []db.Asr{newProfile(firstPackage, true, false)}
			},
			reportedAt: []int{3, 6, 12, 24, 48, 96, 192, 384, 684, 984},
		},
		{
			name:     "NewPackageIsReportedAtOnce",
			duration: 40,
			profiles: func(second int) []db.Asr {
				if second < 30 {
					return []db.Asr{newProfile(firstPackage, true, false)}
				}

				return []db.Asr{newProfile(secondPackage, true, false)}
			},
			reportedAt: []int{3, 6, 12, 24, 30, 33, 39},
		},
		{
			name:     "ValidAgainStartsOver",
			duration: 40,
			profiles: func(second int) []db.Asr {
				return []db.Asr{newProfile(firstPackage, second != 27, false)}
			},
			reportedAt: []int{3, 6, 12, 24, 30, 33, 39},
		},
		{
			name:     "RemovedSimIsForgotten",
			duration: 40,
			profiles: func(second int) []db.Asr {
				if second == 27 {
					return nil
				}

				return []db.Asr{newProfile(firstPackage, true, false)}
			},
			reportedAt: []int{3, 6, 12, 24, 30, 33, 39},
		},
		{
			name:     "FailedPublishIsRetriedAtTheNextCheck",
			duration: 20,
			profiles: func(int) []db.Asr {
				return []db.Asr{newProfile(firstPackage, true, false)}
			},
			failedChecks: 3,
			reportedAt:   []int{3, 6, 9, 12, 15},
		},
		{
			name:     "SlowCheckDoesNotSkipTheNextReport",
			duration: 20,
			profiles: func(second int) []db.Asr {
				if second == 3 {
					time.Sleep(time.Second)
				}

				return []db.Asr{newProfile(firstPackage, true, false)}
			},
			reportedAt: []int{4, 6, 12},
		},
		{
			name:     "EachReasonHasItsOwnDelay",
			duration: 20,
			profiles: func(second int) []db.Asr {
				return []db.Asr{newProfile(firstPackage, second >= 9, true)}
			},
			reportedAt: []int{3, 6, 9, 12, 12, 18},
		},
		{
			name:     "ValidSimIsNotReported",
			duration: 20,
			profiles: func(int) []db.Asr {
				return []db.Asr{newProfile(firstPackage, false, false)}
			},
		},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			synctest.Test(t, func(t *testing.T) {
				start := time.Now()
				elapsed := func() int { return int(time.Since(start).Seconds()) }

				asrRepo := &mocks.AsrRecordRepo{}
				asrRepo.On("List").Return(func() ([]db.Asr, error) {
					return tt.profiles(elapsed()), nil
				})

				var reportedAt []int
				record := func(mock.Arguments) {
					reportedAt = append(reportedAt, elapsed())
				}

				mbC := &cmocks.MsgBusServiceClient{}

				if tt.failedChecks > 0 {
					mbC.On("PublishRequest", violationRoute, mock.Anything).Run(record).
						Return(errors.New("message bus down")).Times(tt.failedChecks)
				}

				mbC.On("PublishRequest", violationRoute, mock.Anything).Run(record).
					Return(nil)

				pc := ip.NewPolicyController(asrRepo, mbC, OrgName, OrgId, Reroute,
					checkPeriod, true)

				time.Sleep(time.Duration(tt.duration) * time.Second)
				pc.StopPolicyControllerRoutine()

				assert.Equal(t, tt.reportedAt, reportedAt)
			})
		})
	}
}

func TestController_SimultaneousChecksReportOnce(t *testing.T) {
	synctest.Test(t, func(t *testing.T) {
		const callers = 20

		profile := newProfile(uuid.NewV4(), true, false)

		asrRepo := &mocks.AsrRecordRepo{}
		asrRepo.On("GetByImsi", Imsi).Return(&profile, nil)

		mbC := &cmocks.MsgBusServiceClient{}
		mbC.On("PublishRequest", violationRoute, mock.Anything).After(time.Second).
			Return(nil)

		pc := ip.NewPolicyController(asrRepo, mbC, OrgName, OrgId, Reroute, checkPeriod,
			false)

		var wg sync.WaitGroup
		for range callers {
			wg.Go(func() {
				err, _ := pc.RunPolicyControl(Imsi, true)
				assert.NoError(t, err)
			})
		}

		wg.Wait()

		mbC.AssertNumberOfCalls(t, "PublishRequest", 1)
	})
}
