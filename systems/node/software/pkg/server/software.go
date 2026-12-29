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
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"strings"
	"time"

	log "github.com/sirupsen/logrus"
	mb "github.com/ukama/ukama/systems/common/msgBusServiceClient"
	"github.com/ukama/ukama/systems/common/msgbus"
	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
	hubclient "github.com/ukama/ukama/systems/common/rest/client/hub"
	copr "github.com/ukama/ukama/systems/common/rest/client/operation"
	creg "github.com/ukama/ukama/systems/common/rest/client/registry"

	"github.com/ukama/ukama/systems/common/ukama"
	uuid "github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/common/validation"
	healthpb "github.com/ukama/ukama/systems/node/health/pb/gen"
	opmonpb "github.com/ukama/ukama/systems/node/operation-monitor/pb/gen"
	pb "github.com/ukama/ukama/systems/node/software/pb/gen"
	"github.com/ukama/ukama/systems/node/software/pkg"
	swclient "github.com/ukama/ukama/systems/node/software/pkg/client"
	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"github.com/ukama/ukama/systems/node/software/providers"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
	"google.golang.org/protobuf/reflect/protoreflect"
	"google.golang.org/protobuf/types/known/timestamppb"
	"gorm.io/gorm"
)

const DefaultUpdateWatchInterval = 32 * time.Second
const DefaultUpdateWatchExpiry = 5 * time.Minute

type SoftwareServer struct {
	pb.UnimplementedSoftwareServiceServer
	pb.UnimplementedNodeReportsServer
	hubHost              string
	managed              *gorm.DB
	sRepo                db.SoftwareRepo
	appRepo              db.AppRepo
	nodeRepo             db.NodeRepo
	releaseRepo          db.ReleaseRepo
	hub                  hubclient.HubClient
	nodeFeederRoutingKey msgbus.RoutingKeyBuilder
	msgbus               mb.MsgBusServiceClient
	healthClient         providers.HealthClientProvider
	debug                bool
	orgName              string
	nodeGwIPs            []string
	opManager            copr.ManagerClient
	opMonitor            swclient.OperationMonitor
	opLeaseSecs          uint32
	opDeadlineSecs       uint32
	nodeClient           creg.NodeClient
	startWatch           func(recordID uuid.UUID, nodeID, appName, version string)
}

func NewSoftwareServer(orgName string, sRepo db.SoftwareRepo, appRepo db.AppRepo,
	nodeRepo db.NodeRepo, releaseRepo db.ReleaseRepo, hub hubclient.HubClient,
	healthClient providers.HealthClientProvider, msgBus mb.MsgBusServiceClient, debug bool,
	nodeGwIP []string, opMgr copr.ManagerClient, opMon swclient.OperationMonitor,
	leaseSecs, deadlineSecs uint32, nodeClient creg.NodeClient) *SoftwareServer {
	routingKey := msgbus.NewRoutingKeyBuilder().SetCloudSource().SetSystem(pkg.SystemName).
		SetOrgName(orgName).SetService(pkg.ServiceName)
	s := &SoftwareServer{
		sRepo:                sRepo,
		debug:                debug,
		msgbus:               msgBus,
		appRepo:              appRepo,
		nodeRepo:             nodeRepo,
		releaseRepo:          releaseRepo,
		hub:                  hub,
		healthClient:         healthClient,
		orgName:              orgName,
		nodeGwIPs:            nodeGwIP,
		nodeFeederRoutingKey: routingKey,
		opManager:            opMgr,
		opMonitor:            opMon,
		opLeaseSecs:          leaseSecs,
		opDeadlineSecs:       deadlineSecs,
		nodeClient:           nodeClient,
	}
	s.startWatch = func(recordID uuid.UUID, nodeID, appName, version string) {
		expiry := time.Now().Add(DefaultUpdateWatchExpiry)
		go s.watchSoftwareUpdate(recordID, nodeID, appName, version, expiry,
			DefaultUpdateWatchInterval)
	}
	return s
}

const DefaultReconcileInterval = 5 * time.Minute

// RunReleaseReconcile periodically pulls the Hub catalog (via api-gateway) and
// backfills the Release Catalog — recovering availability signals missed while this
// service was down. Runs until ctx is cancelled.
func (s *SoftwareServer) RunReleaseReconcile(ctx context.Context,
	interval time.Duration) {
	if s.hub == nil {
		log.Warn("hub client not configured; release reconcile disabled")
		return
	}
	if interval <= 0 {
		interval = DefaultReconcileInterval
	}
	t := time.NewTicker(interval)
	defer t.Stop()
	log.Infof("Release reconcile running every %s", interval)
	for {
		select {
		case <-ctx.Done():
			return
		case <-t.C:
			s.reconcileCatalogOnce()
		}
	}
}

func (s *SoftwareServer) reconcileCatalogOnce() {
	for _, aType := range []string{"app", "cert"} {
		names, err := s.hub.ListApps(aType)
		if err != nil {
			log.Errorf("reconcile: list apps %s: %v", aType, err)
			continue
		}
		for _, name := range names {
			versions, err := s.hub.ListVersions(name, aType)
			if err != nil {
				log.Errorf("reconcile: list versions %s/%s: %v", aType, name, err)
				continue
			}
			for _, v := range versions {
				if err := s.releaseRepo.Upsert(&db.ReleaseCatalog{
					Name: name, Type: aType, Version: v.Version,
					SizeBytes: v.SizeBytes, Available: true,
				}); err != nil {
					log.Errorf("reconcile: upsert %s/%s@%s: %v", aType, name, v.Version, err)
					continue
				}
				if v.Chunked {
					_ = s.releaseRepo.SetChunked(name, aType, v.Version)
				}
			}
		}
	}
}

// recomputeDesiredForApp copies the fleet-wide desired version onto every node's
// software row for this app and flags UpdateAvailable where the node lags.
func (s *SoftwareServer) recomputeDesiredForApp(name, desired string) {
	// In-flight rows keep their target for the watcher, including after a restart.
	// Completion picks up the latest promotion from the release catalog.
	n, err := s.sRepo.SetDesiredForApp(name, desired)
	if err != nil {
		log.Errorf("recompute: set desired %s=%s: %v", name, desired, err)
		return
	}
	log.Infof("recompute: set desired %s=%s on %d rows", name, desired, n)
}

// ResumeInProgressUpdates re-attaches watchers for updates that were mid-flight when
// the service last stopped, so a restart doesn't strand them in UpdateInProgress.
func (s *SoftwareServer) ResumeInProgressUpdates() {
	rows, err := s.sRepo.List("", ukama.SoftwareStatusType(ukama.UpdateInProgress), "")
	if err != nil {
		log.Errorf("resume watches: list in-progress: %v", err)
		return
	}
	for _, sw := range rows {
		// A managed trial may report the new version before rollback.
		if s.managed != nil {
			var count int64
			err = s.managed.Model(&db.ManagedUpdate{}).
				Where("software_id = ? AND active_node IS NOT NULL", sw.Id).
				Count(&count).Error
			if err != nil || count != 0 {
				continue
			}
		}
		expiry := time.Now().Add(DefaultUpdateWatchExpiry)
		log.Infof("resume watch for record=%s node=%s app=%s -> %s", sw.Id, sw.NodeId,
			sw.AppName, sw.DesiredVersion)
		go s.watchSoftwareUpdate(sw.Id, sw.NodeId, sw.AppName, sw.DesiredVersion, expiry,
			DefaultUpdateWatchInterval)
	}
}

func (s *SoftwareServer) PromoteRelease(ctx context.Context,
	req *pb.PromoteReleaseRequest) (*pb.PromoteReleaseResponse, error) {
	rtype := req.Type
	if rtype == "" {
		rtype = "app"
	}
	log.Infof("PromoteRelease app=%s version=%s type=%s", req.Name, req.Version, rtype)

	// Availability is separate from desired: only promote versions that actually exist
	// in the Hub.
	if s.hub != nil {
		ok, err := s.hub.VersionExists(req.Name, rtype, req.Version)
		if err != nil {
			return nil, status.Errorf(codes.Internal, "hub existence check failed: %v", err)
		}
		if !ok {
			return nil, status.Errorf(codes.NotFound, "version %s of %s not found in hub",
				req.Version, req.Name)
		}
	}

	_ = s.releaseRepo.Upsert(&db.ReleaseCatalog{Name: req.Name, Type: rtype,
		Version: req.Version, Available: true})
	if err := s.releaseRepo.SetDesired(&db.AppDesiredRelease{
		Name: req.Name, Type: rtype, DesiredVersion: req.Version,
		PromotedAt: time.Now(), PromotedBy: pkg.ServiceName,
	}); err != nil {
		return nil, status.Errorf(codes.Internal, "failed to set desired: %v", err)
	}

	s.recomputeDesiredForApp(req.Name, req.Version)
	s.publishReleasePromoted(req.Name, rtype, req.Version)

	return &pb.PromoteReleaseResponse{
		Message:        "Release promoted",
		Name:           req.Name,
		DesiredVersion: req.Version,
	}, nil
}

func (s *SoftwareServer) publishReleasePromoted(name, rtype, version string) {
	pending, err := s.sRepo.List("", ukama.SoftwareStatusType(ukama.UpdateAvailable), name)
	if err != nil {
		log.Errorf("promote: count nodes pending %s=%s: %v", name, version, err)
		return
	}
	nodes := make(map[string]struct{}, len(pending))
	for _, sw := range pending {
		nodes[sw.NodeId] = struct{}{}
	}

	s.publishEvent("release", "promoted", &epb.SoftwareReleasePromotedEvent{
		Name:      name,
		Type:      rtype,
		Version:   version,
		NodeCount: uint32(len(nodes)),
	})
}

func (s *SoftwareServer) publishUpdateResult(nodeID, appName, version string,
	newStatus ukama.SoftwareStatusType) {
	var action string
	switch newStatus {
	case ukama.UpToDate:
		action = "completed"
	case ukama.UpdateFailed:
		action = "failed"
	default:
		return
	}

	s.publishEvent("update", action, &epb.SoftwareUpdateResultEvent{
		NodeId:  nodeID,
		Name:    appName,
		Version: version,
	})
}

// A lost event costs one notification, so it never fails the caller.
func (s *SoftwareServer) publishEvent(object, action string, msg protoreflect.ProtoMessage) {
	if s.msgbus == nil {
		return
	}
	route := s.nodeFeederRoutingKey.SetObject(object).SetAction(action).MustBuild()
	if err := s.msgbus.PublishRequest(route, msg); err != nil {
		log.Errorf("failed to publish %s: %v", route, err)
	}
}

func (s *SoftwareServer) GetReleaseCatalog(ctx context.Context,
	req *pb.GetReleaseCatalogRequest) (*pb.GetReleaseCatalogResponse, error) {
	rows, err := s.releaseRepo.List(req.Name, req.Type)
	if err != nil {
		return nil, status.Errorf(codes.Internal, "failed to list catalog: %v", err)
	}
	desiredByKey := map[string]string{}
	if ds, err := s.releaseRepo.ListDesired(); err == nil {
		for _, d := range ds {
			desiredByKey[d.Name+"|"+d.Type] = d.DesiredVersion
		}
	}
	out := make([]*pb.Release, 0, len(rows))
	for i := range rows {
		r := rows[i]
		out = append(out, &pb.Release{
			Name:       r.Name,
			Type:       r.Type,
			Version:    r.Version,
			Available:  r.Available,
			Chunked:    r.Chunked,
			Desired:    desiredByKey[r.Name+"|"+r.Type] == r.Version,
			UploadedAt: r.UploadedAt.Format(time.RFC3339),
		})
	}
	return &pb.GetReleaseCatalogResponse{Releases: out}, nil
}

func (s *SoftwareServer) acquireAndRegister(actionType, resourceKey, siteID,
	completionRule string) (*copr.OperationInfo, error) {
	if s.opManager == nil || s.opMonitor == nil {
		log.Warnf("%s running without operation manager/monitor for %s", actionType,
			resourceKey)
		return &copr.OperationInfo{Id: "", ResourceKey: resourceKey}, nil
	}

	siblings, err := s.siteNodeKeys(siteID)
	if err != nil {
		return nil, err
	}
	resp, err := s.opManager.Start(copr.StartRequest{
		Type:         actionType,
		System:       "node",
		RequestedBy:  pkg.ServiceName,
		LeaseSeconds: s.opLeaseSecs,
		ResourceKeys: []string{resourceKey},
		MustBeFree:   siblings,
	})
	if err == nil && (resp == nil || len(resp.Operations) != 1 || resp.Operations[0] == nil) {
		err = fmt.Errorf("start returned no operations")
	}
	if errors.Is(err, copr.ErrBusy) {
		log.Warnf("%s rejected for %s: %v", actionType, resourceKey, err)
		return nil, status.Errorf(codes.AlreadyExists, "%s rejected: %v", actionType, err)
	}
	if err != nil {
		log.Errorf("%s lock for %s failed: %v", actionType, resourceKey, err)
		return nil, status.Errorf(codes.Unavailable, "%s: lock node: %v", actionType, err)
	}
	op := resp.Operations[0]
	if s.managed != nil && (op.Id == "" || op.FencingToken == 0 || op.ResourceKey != resourceKey ||
		!op.LeaseExpiresAt.After(time.Now())) {
		return nil, status.Error(codes.Unavailable, "invalid update operation")
	}
	registered, err := s.opMonitor.Register(&opmonpb.RegisterIntentRequest{
		OperationId:     op.Id,
		ResourceKey:     resourceKey,
		ActionType:      actionType,
		FencingToken:    op.FencingToken,
		CompletionRule:  completionRule,
		DeadlineSeconds: s.opDeadlineSecs,
	})
	if err != nil {
		log.Errorf("%s register intent for op %s failed: %v", actionType, op.Id, err)
		s.markFailed(op, actionType, fmt.Sprintf("register intent failed: %v", err))
		return nil, status.Errorf(codes.Internal, "register intent: %v", err)
	}
	if s.managed != nil {
		intent := registered.GetIntent()
		if intent == nil || intent.OperationId != op.Id || intent.ResourceKey != resourceKey ||
			intent.FencingToken != op.FencingToken || !intent.Deadline.IsValid() ||
			!intent.Deadline.AsTime().After(time.Now()) {
			s.failOperation(op, actionType, "invalid update intent")
			return nil, status.Error(codes.Unavailable, "invalid update intent")
		}
		if intent.Deadline.AsTime().Before(op.LeaseExpiresAt) {
			// Bound delivery and result acceptance by the earlier deadline.
			bounded := *op
			bounded.LeaseExpiresAt = intent.Deadline.AsTime()
			op = &bounded
		}
	}
	log.Infof("%s acquired lock op=%s token=%d for %s", actionType, op.Id, op.FencingToken,
		resourceKey)
	return op, nil
}

func (s *SoftwareServer) heldLock(req *pb.UpdateSoftwareRequest,
	node string) (*copr.OperationInfo, error) {
	op, err := s.opManager.Get(req.OperationId)
	if err != nil {
		log.Errorf("lock %s lookup for node %s failed: %v", req.OperationId, node, err)
		return nil, status.Errorf(codes.Unavailable, "check lock: %v", err)
	}
	now := time.Now()
	if op == nil || op.Id != req.OperationId || op.FencingToken != req.FencingToken ||
		op.ResourceKey != "node:"+node || op.Type != copr.TypeUpdateSoftware ||
		op.Status != copr.StatusRunning || !op.LeaseExpiresAt.After(now) {
		return nil, status.Error(codes.FailedPrecondition,
			"lock does not hold the node for a software update")
	}

	lock := *op
	deadline := now.Add(time.Duration(s.opDeadlineSecs) * time.Second)
	if s.opDeadlineSecs != 0 && deadline.Before(lock.LeaseExpiresAt) {
		lock.LeaseExpiresAt = deadline
	}
	return &lock, nil
}

func (s *SoftwareServer) markRunning(op *copr.OperationInfo, actionType string) error {
	if s.opManager == nil || op == nil || op.Id == "" {
		return nil
	}

	if _, err := s.opManager.MarkRunning(op.Id, op.FencingToken,
		pkg.ServiceName); err != nil {
		log.Warnf("%s mark running failed for op %s: %v", actionType, op.Id, err)
		return err
	}
	return nil
}

func markRunningCode(err error) codes.Code {
	switch {
	case errors.Is(err, copr.ErrNotRunnable):
		return codes.Aborted
	case errors.Is(err, copr.ErrUnavailable):
		return codes.Unavailable
	default:
		return codes.Internal
	}
}

func (s *SoftwareServer) failOperation(op *copr.OperationInfo, actionType,
	reason string) {
	if s.markFailed(op, actionType, reason) {
		s.cancelIntent(op, actionType)
	}
}

func (s *SoftwareServer) markFailed(op *copr.OperationInfo, actionType,
	reason string) bool {
	if s.opManager == nil || op == nil || op.Id == "" {
		return false
	}
	if _, err := s.opManager.Fail(op.Id, op.FencingToken, pkg.ServiceName,
		reason); err != nil {
		log.Errorf("%s failed to fail operation %s: %v", actionType, op.Id, err)
		return false
	}
	return true
}

func (s *SoftwareServer) cancelIntent(op *copr.OperationInfo, actionType string) {
	if s.opMonitor == nil {
		return
	}
	if _, err := s.opMonitor.Cancel(&opmonpb.CancelIntentRequest{
		OperationId: op.Id,
	}); err != nil {
		log.Warnf("%s failed to cancel intent for operation %s: %v",
			actionType, op.Id, err)
	}
}

func (s *SoftwareServer) CreateApp(ctx context.Context,
	req *pb.CreateAppRequest) (*pb.CreateAppResponse, error) {
	log.Infof("Creating app with name: %s, space: %s, notes: %s, metricsKeys: %v",
		req.Name, req.Space, req.Notes, req.MetricsKeys)
	app := db.App{
		Name:        req.Name,
		Space:       req.Space,
		Notes:       req.Notes,
		MetricsKeys: req.MetricsKeys,
	}
	err := s.appRepo.Create(app)
	if err != nil {
		return nil, status.Errorf(codes.Internal, "Failed to create app: %v", err)
	}
	return &pb.CreateAppResponse{Message: "App created successfully"}, nil
}

func (s *SoftwareServer) GetAppList(ctx context.Context,
	req *pb.GetAppListRequest) (*pb.GetAppListResponse, error) {
	log.Infof("Getting apps list")
	apps, err := s.appRepo.GetAll()
	if err != nil {
		return nil, status.Errorf(codes.Internal, "Failed to get app list: %v", err)
	}
	appsPb := make([]*pb.App, len(apps))
	for i, app := range apps {
		appsPb[i] = dbAppToPbApp(&app)
	}
	return &pb.GetAppListResponse{Apps: appsPb}, nil
}

func (s *SoftwareServer) GetSoftwareList(ctx context.Context,
	req *pb.GetSoftwareListRequest) (*pb.GetSoftwareListResponse, error) {
	log.Infof("Getting software list with args: %s, %d, %s", req.NodeId, req.Status,
		req.AppName)
	var nId string
	if req.NodeId != "" {
		ukamaNodeId, err := ukama.ValidateNodeId(req.NodeId)
		if err != nil {
			return nil, status.Errorf(codes.InvalidArgument,
				"invalid format of node id. Error %s", err.Error())
		}
		nId = ukamaNodeId.String()
	}

	log.Infof("List req for args: %s, %d, %s", nId, ukama.SoftwareStatusType(req.Status),
		req.AppName)

	software, err := s.sRepo.List(nId, ukama.SoftwareStatusType(req.Status), req.AppName)
	if err != nil {
		return nil, status.Errorf(codes.Internal, "Failed to get software list: %v", err)
	}
	softwarePb := make([]*pb.Software, len(software))
	for i, software := range software {
		softwarePb[i] = dbSoftwareToPbSoftware(software)
	}
	return &pb.GetSoftwareListResponse{Software: softwarePb}, nil
}

func (s *SoftwareServer) updatableNode(nodeID string) (*creg.NodeInfo, error) {
	node, err := s.nodeClient.Get(nodeID)
	if err != nil {
		return nil, status.Errorf(codes.Internal, "failed to resolve node %s: %v",
			nodeID, err)
	}

	if !strings.EqualFold(node.Status.Connectivity,
		ukama.NodeConnectivityOnline.String()) {
		return nil, status.Errorf(codes.NotFound,
			"node %s is not available for updates: connectivity is %s",
			nodeID, node.Status.Connectivity)
	}

	state := ukama.ParseNodeState(node.Status.State)
	if !updatableState(state) {
		return nil, status.Errorf(codes.FailedPrecondition,
			"node %s is not available for updates: state is %s, must be %s, %s or %s",
			nodeID, state, ukama.NodeStateReady, ukama.NodeStateOperational,
			ukama.NodeStateFaulty)
	}

	return node, nil
}

func updatableState(state ukama.NodeState) bool {
	switch state {
	case ukama.NodeStateReady, ukama.NodeStateOperational, ukama.NodeStateFaulty:
		return true
	}

	return false
}

func (s *SoftwareServer) siteNodeKeys(siteID string) ([]string, error) {
	if siteID == "" {
		return nil, nil
	}
	resp, err := s.nodeClient.GetNodesBySite(siteID)
	if err != nil {
		return nil, status.Errorf(codes.Unavailable, "read nodes of site %s: %v",
			siteID, err)
	}
	keys := make([]string, 0, len(resp.Nodes))
	for _, n := range resp.Nodes {
		id := n.Id
		if nId, err := ukama.ValidateNodeId(n.Id); err == nil {
			id = nId.String()
		}
		keys = append(keys, "node:"+id)
	}
	return keys, nil
}

func (s *SoftwareServer) UpdateSoftware(ctx context.Context,
	req *pb.UpdateSoftwareRequest) (*pb.UpdateSoftwareResponse, error) {
	log.Infof("Updating software for node %s app %s to tag %s", req.NodeId, req.Name,
		req.Tag)

	nId, err := ukama.ValidateNodeId(req.NodeId)
	if err != nil {
		return nil, status.Errorf(codes.InvalidArgument, "invalid node id: %s", err.Error())
	}
	id := nId.String()
	held := req.OperationId != "" || req.FencingToken != 0
	if held && s.managed == nil {
		return nil, status.Error(codes.FailedPrecondition, "update backend unavailable")
	}
	if s.managed != nil {
		if !token.MatchString(req.Name) || !exactTag(req.Tag) {
			return nil, status.Error(codes.InvalidArgument, "invalid app or tag")
		}
		if _, err := uuid.FromString(req.OperationId); held &&
			(err != nil || req.FencingToken == 0) {
			return nil, status.Error(codes.InvalidArgument, "invalid lock")
		}
		if s.opManager == nil || s.opMonitor == nil {
			return nil, status.Error(codes.Unavailable, "operation services unavailable")
		}
		if running, err := s.activeUpdate(ctx, id, req); err != nil || running != nil {
			return running, err
		}
	}

	node, err := s.updatableNode(id)
	if err != nil {
		return nil, err
	}

	list, err := s.sRepo.List(id, ukama.UpdateAvailable, req.Name)
	if err == nil && len(list) == 0 && s.managed != nil {
		// A new operator request can retry an earlier failed update.
		list, err = s.sRepo.List(id, ukama.UpdateFailed, req.Name)
	}
	if err != nil {
		return nil, status.Errorf(codes.Internal, "failed to get software: %v", err)
	}
	if len(list) == 0 {
		return nil, status.Errorf(codes.NotFound, "software not found or already up to date")
	}

	sw := list[0]
	if validation.IsVersionMismatch(sw.DesiredVersion, req.Tag) {
		return nil, status.Errorf(codes.InvalidArgument,
			"tag %s does not match desired version %s", req.Tag, sw.DesiredVersion)
	}
	if !validation.IsVersionMismatch(sw.CurrentVersion, req.Tag) ||
		(s.managed != nil && packageTag(sw.CurrentVersion) == packageTag(req.Tag)) {
		return &pb.UpdateSoftwareResponse{Message: "Software is already up to date"}, nil
	}

	if len(s.nodeGwIPs) == 0 {
		return nil, status.Errorf(codes.Internal,
			"failed to get node gw ip: no node gw ip found")
	}
	cmd := starterCommand{Name: req.Name, Tag: req.Tag}
	for _, host := range s.nodeGwIPs {
		if s.managed != nil && (len(s.nodeGwIPs) > 8 ||
			(net.ParseIP(host) == nil && !token.MatchString(host))) {
			return nil, status.Error(codes.FailedPrecondition, "invalid gateway addresses")
		}
		cmd.Hub = append(cmd.Hub, "http://"+net.JoinHostPort(host, "8080"))
	}

	rule := "app." + req.Name + "=" + req.Tag
	if s.managed != nil {
		cmd.Digest, err = s.releaseDigest(ctx, id, req.Name, req.Tag)
		if err != nil || !digest.MatchString(cmd.Digest) {
			return nil, status.Error(codes.FailedPrecondition, "release digest unavailable")
		}
		// A version observed during a trial cannot satisfy this intent.
		rule = "update." + req.Name + "=" + req.Tag
	}

	var op *copr.OperationInfo
	if held {
		op, err = s.heldLock(req, id)
	} else {
		op, err = s.acquireAndRegister(copr.TypeUpdateSoftware, "node:"+id,
			node.Site.SiteId, rule)
	}
	if err != nil {
		return nil, err
	}
	fail := func(reason string) {
		if !held {
			s.failOperation(op, copr.TypeUpdateSoftware, reason)
		}
	}
	if !held {
		if err = s.markRunning(op, copr.TypeUpdateSoftware); err != nil {
			fail(fmt.Sprintf("mark running failed: %v", err))
			return nil, status.Errorf(markRunningCode(err), "mark running: %v", err)
		}
	}

	cmd.OperationId = op.Id
	if held {
		cmd.OperationId = uuid.NewV4().String()
	}
	data, err := json.Marshal(cmd)
	if err != nil {
		fail("cannot marshal update")
		return nil, status.Errorf(codes.Internal, "failed to marshal update request: %v", err)
	}

	var job *db.ManagedUpdate
	if s.managed != nil {
		job, err = s.recordUpdate(ctx, id, sw, op, cmd, data)
		if err != nil {
			fail("cannot record update")
			return nil, err
		}
	}

	// Publish once. Node Feeder owns delivery, backoff and retries.
	target := fmt.Sprintf("%s...%s", s.orgName, id)
	if err = s.publishMessage(target, "POST", starterUpdatePath, id, data, job); err != nil {
		log.Errorf("Failed to publish update message: %v", err)
		if job != nil {
			if stopErr := s.stopUpdate(id, job.OperationId, op.FencingToken, "publish failed", true); stopErr != nil {
				log.Errorf("Failed to retire update %s: %v", job.OperationId, stopErr)
			}
		}
		fail(fmt.Sprintf("publish failed: %v", err))
		return nil, status.Errorf(codes.Internal, "failed to publish update message: %v", err)
	}

	if job == nil {
		sw.ChangeLogs = append(sw.ChangeLogs, "Updating app "+req.Name+" to version "+req.Tag)
		sw.Status = ukama.SoftwareStatusType(ukama.UpdateInProgress)
		if err := s.sRepo.Update(sw); err != nil {
			log.Errorf("Failed to persist in-progress status for software %s on node %s: %v",
				req.Name, id, err)
		}
		s.startWatch(sw.Id, id, req.Name, req.Tag)
	}
	log.Infof("Software %s update to %s dispatched for node %s", req.Name, req.Tag, id)
	return dispatched(op.Id, op.ResourceKey), nil
}

func dbSoftwareToPbSoftware(software *db.Software) *pb.Software {
	return &pb.Software{
		Id:             software.Id.String(),
		ReleaseDate:    software.ReleaseDate.Format(time.RFC3339),
		Status:         ukama.SoftwareStatusType(software.Status).String(),
		CurrentVersion: software.CurrentVersion,
		DesiredVersion: software.DesiredVersion,
		Name:           software.App.Name,
		Space:          software.App.Space,
		Notes:          software.App.Notes,
		MetricsKeys:    software.App.MetricsKeys,
		NodeId:         software.NodeId,
		ChangeLog:      software.ChangeLogs,
		CreatedAt:      software.CreatedAt.Format(time.RFC3339),
		UpdatedAt:      software.UpdatedAt.Format(time.RFC3339),
	}
}

func dbAppToPbApp(app *db.App) *pb.App {
	return &pb.App{
		Name:        app.Name,
		Space:       app.Space,
		Notes:       app.Notes,
		MetricsKeys: app.MetricsKeys,
	}
}

func (s *SoftwareServer) watchSoftwareUpdate(recordID uuid.UUID, nodeID, appName,
	desiredVersion string, expiry time.Time, interval time.Duration) {
	ticker := time.NewTicker(interval)
	defer ticker.Stop()

	log.Infof("watchSoftwareUpdate: started for record=%s node=%s app=%s "+
		"desiredVersion=%s expiry=%s", recordID, nodeID, appName, desiredVersion,
		expiry.Format(time.RFC3339))

watch:
	for {
		<-ticker.C

		healthClient, err := s.healthClient.GetClient()
		if err != nil {
			log.Errorf("watchSoftwareUpdate: failed to get health client for node=%s: %v",
				nodeID, err)
		} else {
			resp, err := healthClient.ListApps(context.Background(), &healthpb.ListAppsRequest{
				NodeId:  nodeID,
				AppName: appName,
			})
			if err != nil {
				log.Errorf("watchSoftwareUpdate: ListApps failed for node=%s app=%s: %v",
					nodeID, appName, err)
			} else {
				for _, app := range resp.GetApps() {
					log.Infof("watchSoftwareUpdate: app=%s, version=%s, desiredVersion=%s, "+
						"isMismatch=%v", app.GetName(), app.GetVersion(), desiredVersion,
						validation.IsVersionMismatch(app.GetVersion(), desiredVersion))
					if app.GetName() == appName &&
						!validation.IsVersionMismatch(app.GetVersion(), desiredVersion) {
						log.Infof("watchSoftwareUpdate: record=%s node=%s app=%s reached target version %s",
							recordID, nodeID, appName, desiredVersion)
						if !s.persistSoftwareStatus(recordID, nodeID, appName,
							app.GetVersion(), desiredVersion, ukama.UpToDate,
							fmt.Sprintf("Software successfully updated to version %s",
								app.GetVersion())) {
							continue watch
						}
						return
					}
				}
			}
		}

		// Version not confirmed yet — fail if the deadline has now passed.
		if time.Now().After(expiry) {
			log.Warnf("watchSoftwareUpdate: deadline reached for record=%s node=%s app=%s, "+
				"marking update failed", recordID, nodeID, appName)
			if !s.persistSoftwareStatus(recordID, nodeID, appName, "", desiredVersion,
				ukama.UpdateFailed,
				fmt.Sprintf("Update timed out waiting for version %s", desiredVersion)) {
				continue
			}
			return
		}

		log.Debugf("watchSoftwareUpdate: node=%s app=%s not yet at version %s, waiting %s",
			nodeID, appName, desiredVersion, interval)
	}
}

// persistSoftwareStatus fetches the software record by its primary key and writes the
// new status and a changelog entry directly, avoiding an extra List query.
func (s *SoftwareServer) persistSoftwareStatus(recordID uuid.UUID, nodeID, appName,
	confirmedVersion, targetVersion string, newStatus ukama.SoftwareStatusType,
	changeLog string) bool {
	sw, err := s.sRepo.Get(recordID)
	if errors.Is(err, gorm.ErrRecordNotFound) {
		// The node was deleted mid-update; retrying would never succeed.
		log.Warnf("persistSoftwareStatus: record %s for node=%s app=%s no longer exists, "+
			"stopping watch", recordID, nodeID, appName)
		return true
	}
	if err != nil {
		log.Errorf("persistSoftwareStatus: failed to get record %s for node=%s app=%s: %v",
			recordID, nodeID, appName, err)
		return false
	}

	if s.releaseRepo != nil {
		desired, err := s.releaseRepo.GetDesired(appName, "app")
		if err != nil {
			log.Errorf("persistSoftwareStatus: failed to get desired release for app=%s: %v",
				appName, err)
			return false
		}
		if desired != nil {
			sw.DesiredVersion = desired.DesiredVersion
		}
	}

	sw.Status = newStatus
	sw.ChangeLogs = append(sw.ChangeLogs, changeLog)
	if newStatus == ukama.UpToDate {
		sw.CurrentVersion = confirmedVersion
		if validation.IsVersionMismatch(sw.CurrentVersion, sw.DesiredVersion) {
			sw.Status = ukama.UpdateAvailable
		}
	}

	log.Infof("persistSoftwareStatus: node %s, current version %s, desired version %s, "+
		"status %s", nodeID, sw.CurrentVersion, sw.DesiredVersion, sw.Status)
	if err := s.sRepo.Update(&sw); err != nil {
		log.Errorf("persistSoftwareStatus: failed to update status to %s for node=%s "+
			"app=%s: %v", sw.Status, nodeID, appName, err)
		return false
	}
	s.publishUpdateResult(nodeID, appName, targetVersion, newStatus)

	return true
}

const starterUpdatePath = "/starter/v1/update"

func (c *SoftwareServer) publishMessage(target string, method string, path string,
	nodeId string, data []byte, job *db.ManagedUpdate) error {
	route := "request.cloud.local" + "." + c.orgName + "." + pkg.SystemName + "." +
		pkg.ServiceName + "." + "nodefeeder" + "." + "publish"
	msg := &epb.NodeFeederMessage{
		Target:     target,
		HttpMethod: method,
		Path:       path,
		Msg:        data,
		NodeId:     nodeId,
	}
	if job != nil {
		msg.OperationId = job.OperationId
		msg.FencingToken = job.Fence
		msg.ExpiresAt = timestamppb.New(job.ExpiresAt)
	}
	return c.msgbus.PublishRequest(route, msg)
}
