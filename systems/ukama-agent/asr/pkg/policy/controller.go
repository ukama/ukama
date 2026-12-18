/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package policy

import (
	"encoding/json"
	"fmt"
	"sync"
	"time"

	"google.golang.org/protobuf/proto"
	"google.golang.org/protobuf/reflect/protoreflect"

	"github.com/ukama/ukama/systems/common/msgbus"
	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/ukama-agent/asr/pkg"
	"github.com/ukama/ukama/systems/ukama-agent/asr/pkg/db"
	"github.com/ukama/ukama/systems/ukama-agent/asr/pkg/utils"

	log "github.com/sirupsen/logrus"
	mb "github.com/ukama/ukama/systems/common/msgBusServiceClient"
	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
)

type policyController struct {
	Rules            []Rule
	asrRepo          db.AsrRecordRepo
	period           time.Duration
	pR               chan bool
	monitorMu        sync.Mutex
	monitorRunning   bool
	msgbus           mb.MsgBusServiceClient
	MsgBusRoutingKey msgbus.RoutingKeyBuilder
	OrgName          string
	OrgId            string
	reroute          string
	violations       *violationBackoff
}

const (
	ADD    = "POST"
	UPDATE = "POST"
	DELETE = "DELETE"
)

type SimInfo struct {
	Imsi      string `path:"imsi" validate:"required" json:"-"`
	Iccid     string
	PackageId uuid.UUID
	NetworkId uuid.UUID
	Visitor   bool
	ID        uint
}

type SimPackageUpdate struct {
	Imsi      string `path:"imsi" validate:"required" json:"-"`
	PackageId uuid.UUID
}

type MsgPolicy struct {
	Uuid         string `json:"uuid"`
	Burst        uint64 `json:"burst"`
	TotalData    uint64 `json:"total_data"`
	ConsumedData uint64 `json:"consumed_data"`
	Dlbr         uint64 `json:"dlbr"`
	Ulbr         uint64 `json:"ulbr"`
	StartTime    uint64 `json:"start_time"`
	EndTime      uint64 `json:"end_time"`
}

type MsgSubscriber struct {
	Policy      MsgPolicy `json:"policy"`
	Reroute     string    `json:"reroute"`
	IsServiceOn bool      `json:"is_service_on"`
}

type Controller interface {
	InitPolicyController()
	NewPolicy(in PolicyInput) (*db.Policy, error)
	SyncProfile(s *SimInfo, as *db.Asr, action string, object string, event bool) error
	RunPolicyControl(imsi string, event bool) (error, bool)
}

func NewPolicyController(asrRepo db.AsrRecordRepo, msgB mb.MsgBusServiceClient, orgName string, orgId string, reroute string, period time.Duration, monitor bool) *policyController {
	p := &policyController{
		asrRepo:          asrRepo,
		msgbus:           msgB,
		MsgBusRoutingKey: msgbus.NewRoutingKeyBuilder().SetEventType().SetCloudSource().SetSystem(pkg.SystemName).SetOrgName(orgName).SetService(pkg.ServiceName),
		OrgName:          orgName,
		OrgId:            orgId,
		reroute:          reroute,
		period:           period,
		violations:       newViolationBackoff(period),
	}
	p.InitPolicyController()

	p.pR = make(chan bool)

	if monitor {
		p.StartPolicyControllerRoutine()
	}

	return p
}

func createMessage(p *db.Policy, reroute string, isServiceOn bool) *MsgSubscriber {
	return &MsgSubscriber{
		Policy: MsgPolicy{
			Uuid:         p.Id.String(),
			Burst:        p.Burst,
			Ulbr:         p.Ulbr,
			Dlbr:         p.Dlbr,
			TotalData:    p.TotalData,
			ConsumedData: p.ConsumedData,
			StartTime:    p.StartTime,
			EndTime:      p.EndTime,
		},
		Reroute:     reroute,
		IsServiceOn: isServiceOn,
	}
}

func (p *policyController) InitPolicyController() {
	// This could be populated as a part of config
	p.Rules = []Rule{
		{
			Name:   "DataCap",
			ID:     1,
			Check:  DataCapCheck,
			Action: NotifyDataCapExceeded,
			Reason: ukama.PolicyViolationReasonDataCapExceeded,
		},
		{
			Name:  "AllowedServiceTime",
			ID:    2,
			Check: AllowedTimeOfServiceCheck,
			// Action intentionally left nil (was RemoveProfile) - this
			// check's clock (LastStatusChangeAt) runs regardless of the
			// subscriber's service on/off status, so it fires just from a
			// sim being left off longer than AllowedTimeOfService, with no
			// regard for the package's own validity. RemoveProfile's actual
			// effect is deleting the ASR profile entirely, which cascades to
			// sim-manager terminating the whole sim - not what's wanted for
			// "sim has been off a while". Left as a detected-but-no-action
			// violation (still logged) until the correct behavior for this
			// scenario is decided.
			Action: nil,
		},
		{
			Name:   "ValidityCheck",
			ID:     3,
			Check:  ValidityCheck,
			Action: NotifyPackageExpired,
			Reason: ukama.PolicyViolationReasonPackageExpired,
		},
	}
}

type PolicyInput struct {
	TotalData uint64 // bytes
	Dlbr      uint64
	Ulbr      uint64
	StartTime uint64 // unix seconds
	EndTime   uint64 // unix seconds
}

func (p *policyController) NewPolicy(in PolicyInput) (*db.Policy, error) {
	log.Infof("Creating new policy from input %+v", in)

	if in.TotalData == 0 {
		return nil, fmt.Errorf("invalid policy input: total data must be greater than 0")
	}

	if in.EndTime <= in.StartTime {
		return nil, fmt.Errorf("invalid policy input: end time (%d) must be after start time (%d)",
			in.EndTime, in.StartTime)
	}

	policy := db.Policy{
		Id:           uuid.NewV4(),
		Burst:        1500,
		TotalData:    in.TotalData,
		ConsumedData: 0,
		Dlbr:         in.Dlbr,
		Ulbr:         in.Ulbr,
		StartTime:    in.StartTime,
		EndTime:      in.EndTime,
	}

	log.Infof("Returning new policy object %v", policy)

	return &policy, nil
}

func (p *policyController) SyncProfile(s *SimInfo, as *db.Asr, action string, object string, event bool) error {
	log.Infof("Syncing profile for subscriber %s based on action %s", as.Imsi, action)

	var httpMethod string

	subscriber := &epb.Subscriber{
		Imsi:       as.Imsi,
		Iccid:      as.Iccid,
		Network:    as.NetworkId.String(),
		Package:    as.PackageId.String(),
		SimPackage: as.SimPackageId.String(),
		Org:        p.OrgId,
		Policy:     as.Policy.Id.String(),
	}

	var msg protoreflect.ProtoMessage
	/* Create event */
	switch action {

	case "create":
		e := &epb.AsrProfileCreated{
			Subscriber: subscriber,
		}
		httpMethod = "POST"
		msg = e
	case "delete":
		e := &epb.AsrProfileDeleted{
			Subscriber: subscriber,
		}
		msg = e
		httpMethod = "DELETE"
	case "update":
		e := &epb.AsrUpdated{
			Subscriber: subscriber,
		}
		msg = e
		httpMethod = "PATCH"
	default:
		log.Errorf("Invalid action %s to sync subscriber profile called.", action)
		return nil
	}

	isServiceOn := as.ServiceStatus == ukama.SimStatusServiceOn

	err := p.syncSubscriberPolicy(httpMethod, s.Imsi, s.NetworkId.String(), &as.Policy, isServiceOn)
	if err != nil {
		return fmt.Errorf("error while syncing subscriber policy for imsi %s. Error: %w", s.Imsi, err)
	}

	if event {
		return utils.PublishEvent(p.OrgName, action, object, msg, p.msgbus)
	} else {
		return nil
	}
}

func (p *policyController) publishPolicyViolation(pf db.Asr, reason ukama.PolicyViolationReason) error {
	if !p.violations.isDue(pf, reason) {
		return nil
	}

	log.Infof("Reporting policy violation (%s) for subscriber %s", reason, pf.Imsi)

	e := &epb.PolicyViolation{
		Profile: &epb.Profile{
			Imsi:                 pf.Imsi,
			Iccid:                pf.Iccid,
			Network:              pf.NetworkId.String(),
			Package:              pf.PackageId.String(),
			SimPackage:           pf.SimPackageId.String(),
			Org:                  p.OrgId,
			AllowedTimeOfService: pf.AllowedTimeOfService,
			TotalDataBytes:       pf.Policy.ConsumedData,
		},
		Reason: reason.String(),
	}

	err := utils.PublishEvent(p.OrgName, "violation", "policy", e, p.msgbus)
	if err != nil {
		return err
	}

	p.violations.recordReport(pf, reason)

	return nil
}

func (p *policyController) RunPolicyControl(imsi string, event bool) (error, bool) {
	pf, err := p.asrRepo.GetByImsi(imsi)
	if err != nil {
		log.Errorf("failed to read profile for %s. Error %s", imsi, err.Error())

		return fmt.Errorf("failed to read profile for %s. Error %s", imsi, err), false
	}

	return p.runPolicyControlForProfile(*pf, event)
}

func (p *policyController) runPolicyControlForProfile(pf db.Asr, event bool) (error, bool) {
	log.Infof("Running policy control for subscriber %s", pf.Imsi)

	removed := false

	for _, pt := range p.Rules {
		if pt.Check != nil {

			valid := pt.Check(pf)
			if valid {
				p.violations.reset(pf.Imsi, pt.Reason)

				continue
			}
			log.Infof("Policy Controller found profile %s has failed to comply policy type %s", pf.Imsi, pt.Name)
			/* if policy check failed, try the action */
			if pt.Action != nil {
				var err error
				err, removed = pt.Action(p, pf, event)
				if err != nil {
					log.Errorf("Error while applying action for failing policy compliance (%s, %s). Error: %v",
						pf.Imsi, pt.Name, err)

					return fmt.Errorf("error while applying action for failing policy compliance (%s, %s). Error: %w",
						pf.Imsi, pt.Name, err), removed
				}

				/* if profile is removed then just stop checking polices further*/
				if removed {
					break
				}
			}
		}
	}

	return nil, removed
}

func (p *policyController) syncSubscriberPolicy(method string, imsi string, network string, policy *db.Policy, isServiceOn bool) error {
	log.Infof("Syncing policy for subscriber %s", imsi)

	route := p.MsgBusRoutingKey.SetObject("policies").SetAction("publish").MustBuild()
	pMsg := createMessage(policy, p.reroute, isServiceOn)

	jd, err := json.Marshal(pMsg)
	if err != nil {
		log.Errorf("Failed to marshal policy %+v for subscriber %s. Error: %s", pMsg, imsi, err.Error())

		return fmt.Errorf("failed to marshal policy %+v for subscriber %s. Error: %s", pMsg, imsi, err)
	}

	path := "/pcrf/v1/subscriber/imsi/" + imsi

	msg := &epb.NodeFeederMessage{
		Target:     p.OrgName + "." + network + "." + "*" + "." + "*",
		HttpMethod: method,
		Path:       path,
		Msg:        jd,
	}

	msgBytes, err := proto.Marshal(msg)
	if err != nil {
		log.Errorf("Failed to protobuf marshal message %+v. Errors: %s", msg, err.Error())

		return fmt.Errorf("failed to protobuf marshal message %+v. Errors: %w", msg, err)
	}

	broadcasterMsg := &epb.BroadcasterEvent{
		Msg:        msgBytes,
		RoutingKey: "request.cloud.local" + "." + p.OrgName + "." + pkg.SystemName + "." + pkg.ServiceName + "." + "nodefeeder" + "." + "publish",
		Type:       epb.BroadcastType_NODE_BROADCAST,
		Scope:      epb.BroadcastScope_NETWORK_SCOPE,
		TargetId:   network,
		NodeType:   epb.NodeType_TNODE,
	}

	err = p.msgbus.PublishRequest(route, broadcasterMsg)
	if err != nil {
		log.Errorf("Failed to publish request message %+v with key %+v. Error: %s", pMsg, route, err.Error())

		return fmt.Errorf("failed to publish request message %+v with key %+v. Error: %w", pMsg, route, err)
	}

	log.Infof("Published Policy %s  for imsi %s on route %s.", msg, imsi, route)
	return nil
}

func (p *policyController) StartPolicyControllerRoutine() {
	log.Infof("Starting policy check routine with period %s.", p.period)

	p.monitorMu.Lock()
	p.monitorRunning = true
	p.monitorMu.Unlock()

	p.monitor()
}

func (p *policyController) StopPolicyControllerRoutine() {
	p.monitorMu.Lock()
	defer p.monitorMu.Unlock()

	if !p.monitorRunning {
		log.Infof("Policy check routine was never started; nothing to stop.")
		return
	}

	log.Infof("Stoping policy check routine with period %s.", p.period)
	p.pR <- true
	p.monitorRunning = false
}

func (p *policyController) doPolicyCheck() error {
	pf, err := p.asrRepo.List()
	log.Infof("Policy check routine started at %s for %d profiles.", time.Now().String(), len(pf))
	if err != nil {
		log.Errorf("Failed to list profiles: %s.", err.Error())

		return fmt.Errorf("failed to list profiles: %w", err)
	}

	p.violations.keepOnly(pf)

	for _, profile := range pf {
		_, _ = p.runPolicyControlForProfile(profile, true)
	}

	log.Infof("Policy check routine ended at %s.", time.Now().String())

	return nil
}

func (p *policyController) monitor() {
	t := time.NewTicker(p.period)

	go func() {
		for {
			select {
			case <-t.C:
				_ = p.doPolicyCheck()
			case <-p.pR:
				t.Stop()
				return
			}
		}
	}()
}
