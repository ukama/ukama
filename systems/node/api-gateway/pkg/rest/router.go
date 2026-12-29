/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package rest

import (
	"context"
	"fmt"
	"io"
	"net/http"
	"strconv"

	"github.com/gin-gonic/gin"
	"github.com/loopfz/gadgeto/tonic"
	"github.com/wI2L/fizz"
	"github.com/wI2L/fizz/openapi"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"

	"github.com/ukama/ukama/systems/common/config"
	ukamaPb "github.com/ukama/ukama/systems/common/pb/gen/ukama"
	"github.com/ukama/ukama/systems/common/rest"
	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/node/api-gateway/cmd/version"
	"github.com/ukama/ukama/systems/node/api-gateway/pkg"
	"github.com/ukama/ukama/systems/node/api-gateway/pkg/client"

	log "github.com/sirupsen/logrus"
	cfgPb "github.com/ukama/ukama/systems/node/configurator/pb/gen"
	contPb "github.com/ukama/ukama/systems/node/controller/pb/gen"
	healthPb "github.com/ukama/ukama/systems/node/health/pb/gen"
	sitepb "github.com/ukama/ukama/systems/node/site-controller/pb/gen"
	spb "github.com/ukama/ukama/systems/node/software/pb/gen"
	nspb "github.com/ukama/ukama/systems/node/state/pb/gen"
	umpb "github.com/ukama/ukama/systems/node/update-manager/pb/gen"
)

type Router struct {
	f       *fizz.Fizz
	clients *Clients
	config  *RouterConfig
}

type RouterConfig struct {
	metricsConfig config.Metrics
	httpEndpoints *pkg.HttpEndpoints
	debugMode     bool
	serverConf    *rest.HttpConfig
	auth          *config.Auth
	grpcEndpoints *pkg.GrpcEndpoints
	descriptions  *pkg.ServiceDescriptions
}

type Clients struct {
	Controller      controller
	Configurator    configurator
	SoftwareManager softwareManager
	State           state
	SiteController  siteController
	Health          health
	UpdateManager   updateManager
}

type updateManager interface {
	SetWindow(req *umpb.SetWindowRequest) (*umpb.SetWindowResponse, error)
	GetWindow(networkId string) (*umpb.GetWindowResponse, error)
	GetLatestRun(networkId string) (*umpb.GetLatestRunResponse, error)
}

type health interface {
	ListReports(nodeId, reportId string, reportedAt int64, timeframe ukamaPb.FilterTimeframesType) (*healthPb.ListReportsResponse, error)
	ListApps(nodeId, reportId, appName string) (*healthPb.ListAppsResponse, error)
	ListInterfaces(nodeId, reportId string) (*healthPb.ListInterfacesResponse, error)
}

type state interface {
	GetStates(nodeId string) (*nspb.GetStatesResponse, error)
	GetLatestState(context.Context, *nspb.GetLatestStateRequest) (*nspb.GetLatestStateResponse, error)
	GetStatesHistory(nodeId string, pageSize int32, pageNumber int32, startTime, endTime string) (*nspb.GetStatesHistoryResponse, error)
	EnforeTransition(nodeId string, event string) (*nspb.EnforceStateTransitionResponse, error)
}
type controller interface {
	RestartNode(nodeId string) (*contPb.RestartNodeResponse, error)
	ToggleSwitchPort(status bool, port int32, nodeId string) (*contPb.ToggleSwitchPortResponse, error)
	PingNode(nodeId string) (*contPb.PingNodeResponse, error)
	ToggleRadio(nodeId string, state string) (*contPb.ToggleRadioResponse, error)
	ToggleService(nodeId string, state string) (*contPb.ToggleServiceResponse, error)
	ConfigNode(context.Context, *contPb.ConfigNodeRequest) (*contPb.ConfigNodeResponse, error)
	DeleteNodeConfig(context.Context, *contPb.DeleteNodeConfigRequest) (*contPb.DeleteNodeConfigResponse, error)
}

type siteController interface {
	SetSite(siteID, state, reason, requestedBy string) (*sitepb.SetSiteResponse, error)
	SetService(siteID, state string) (*sitepb.SetServiceResponse, error)
	SetRadio(siteID, state string) (*sitepb.SetRadioResponse, error)
	GetSiteState(siteID string) (*sitepb.GetSiteStateResponse, error)
	UpsertPortMap(siteID, cnodeID string, ports []*sitepb.PortMapEntry) (*sitepb.UpsertPortMapResponse, error)
	GetPortMap(siteID string) (*sitepb.GetPortMapResponse, error)
	ApplySwitchPolicy(siteID string) (*sitepb.ApplySwitchPolicyResponse, error)
	PowerCycleNode(siteID, role, reason, requestedBy string) (*sitepb.PowerCycleNodeResponse, error)
	RestartSite(siteID string) (*sitepb.RestartSiteResponse, error)
	ToggleInternetSwitch(siteID string, status bool, port int32) (*sitepb.ToggleInternetSwitchResponse, error)
}

type configurator interface {
	ConfigEvent(b []byte) (*cfgPb.ConfigStoreEventResponse, error)
	ApplyConfig(commit string) (*cfgPb.ApplyConfigResponse, error)
	GetConfigVersion(nodeId string) (*cfgPb.ConfigVersionResponse, error)
}

type softwareManager interface {
	ListApps() (*spb.GetAppListResponse, error)
	ListSoftware(nodeId string, status string, appName string) (*spb.GetSoftwareListResponse, error)
	UpdateSoftware(nodeId string, name string, tag string) (*spb.UpdateSoftwareResponse, error)
	PromoteRelease(name string, version string, atype string) (*spb.PromoteReleaseResponse, error)
	GetReleaseCatalog(name string, atype string) (*spb.GetReleaseCatalogResponse, error)
}

func NewClientsSet(endpoints *pkg.GrpcEndpoints) *Clients {
	c := &Clients{}
	c.Controller = client.NewController(endpoints.Controller, endpoints.Timeout)
	c.Configurator = client.NewConfigurator(endpoints.Configurator, endpoints.Timeout)
	c.SoftwareManager = client.NewSoftwareManager(endpoints.Software, endpoints.Timeout)
	c.State = client.NewState(endpoints.State, endpoints.Timeout)
	c.SiteController = client.NewSiteController(endpoints.SiteController, endpoints.Timeout)
	c.Health = client.NewHealth(endpoints.Health, endpoints.Timeout)
	c.UpdateManager = client.NewUpdateManager(endpoints.UpdateManager, endpoints.Timeout)
	return c
}

func NewRouter(clients *Clients, config *RouterConfig, authfunc func(*gin.Context, string) error) *Router {
	r := &Router{
		clients: clients,
		config:  config,
	}

	if !config.debugMode {
		gin.SetMode(gin.ReleaseMode)
	}

	r.init(authfunc)
	return r
}

func NewRouterConfig(svcConf *pkg.Config) *RouterConfig {
	return &RouterConfig{
		metricsConfig: svcConf.Metrics,
		httpEndpoints: &svcConf.Http,
		serverConf:    &svcConf.Server,
		grpcEndpoints: &svcConf.Services,
		descriptions:  &svcConf.Descriptions,
		debugMode:     svcConf.DebugMode,
		auth:          svcConf.Auth,
	}
}

func (rt *Router) Run() {
	log.Info("Listening on port ", rt.config.serverConf.Port)
	err := rt.f.Engine().Run(fmt.Sprint(":", rt.config.serverConf.Port))
	if err != nil {
		panic(err)
	}
}

func (r *Router) init(f func(*gin.Context, string) error) {
	r.f = rest.NewFizzRouter(r.config.serverConf, pkg.SystemName, version.Version, r.config.debugMode, r.config.auth.AuthAppUrl+"?redirect=true")

	desc := r.config.descriptions
	if desc == nil {
		desc = &pkg.ServiceDescriptions{}
	}

	if r.config.grpcEndpoints != nil {
		rest.RegisterStatusEndpoint(r.f, pkg.SystemName, map[string]rest.StatusTarget{
			"controller":        {Host: r.config.grpcEndpoints.Controller, Description: desc.Controller},
			"configurator":      {Host: r.config.grpcEndpoints.Configurator, Description: desc.Configurator},
			"software":          {Host: r.config.grpcEndpoints.Software, Description: desc.Software},
			"state":             {Host: r.config.grpcEndpoints.State, Description: desc.State},
			"site-controller":   {Host: r.config.grpcEndpoints.SiteController, Description: desc.SiteController},
			"operation-monitor": {Host: r.config.grpcEndpoints.OperationMonitor, Description: desc.OperationMonitor},
			"health":            {Host: r.config.grpcEndpoints.Health, Description: desc.Health},
			"update-manager":    {Host: r.config.grpcEndpoints.UpdateManager, Description: desc.UpdateManager},
		}, r.config.grpcEndpoints.Timeout)
	}

	auth := r.f.Group("/v1", "API gateway", "node system version v1", func(ctx *gin.Context) {
		if r.config.auth.BypassAuthMode {
			log.Info("Bypassing auth")
			return
		}
		s := fmt.Sprintf("%s, %s, %s", pkg.SystemName, ctx.Request.Method, ctx.Request.URL.Path)
		ctx.Request.Header.Set("Meta", s)
		err := f(ctx, r.config.auth.AuthAPIGW)
		if err != nil {
			ctx.AbortWithStatusJSON(http.StatusUnauthorized, err.Error())
		}
	})
	auth.Use()
	{
		const cont = "/controller"
		controller := auth.Group(cont, "Controller", "Operations on controllers")
		controller.POST("/nodes/:node_id/restart", formatDoc("Restart a node", "Restarting a node"), tonic.Handler(r.postRestartNodeHandler, http.StatusOK))
		controller.POST("/nodes/:node_id/switch-port", formatDoc("Toggle switch port", "Toggle switch port"), tonic.Handler(r.postToggleSwitchPortHandler, http.StatusOK))
		controller.POST("/nodes/:node_id/radio/:state", formatDoc("Toggle radio", "Toggle radio"), tonic.Handler(r.postToggleNodeRadioHandler, http.StatusOK))
		controller.POST("/nodes/:node_id/service/:state", formatDoc("Toggle service", "Toggle service"), tonic.Handler(r.postToggleNodeServiceHandler, http.StatusOK))
		controller.POST("/nodes/:node_id/config", formatDoc("Config a node", "Send config to a node"), tonic.Handler(r.postConfigNodeHandler, http.StatusOK))
		controller.DELETE("/nodes/:node_id/config", formatDoc("Delete node config", "Delete config from a node"), tonic.Handler(r.deleteNodeConfigHandler, http.StatusOK))
		controller.GET("/nodes/:node_id/ping", formatDoc("Ping a node", "Ping a node"), tonic.Handler(r.getPingNodeHandler, http.StatusAccepted))

		const sites = "/sites"
		siteS := auth.Group(sites, "Site Controller", "Operations on sites")
		siteS.POST("/:site_id/:state", formatDoc("Turn site on/off", "Make site customer-serving/non-serving"), tonic.Handler(r.toggleSiteStateHandler, http.StatusOK))
		siteS.POST("/:site_id/service/:state", formatDoc("Turn site service on/off", "Start/Stop digital cellular service"), tonic.Handler(r.postToggleServiceHandler, http.StatusOK))
		siteS.POST("/:site_id/radio/:state", formatDoc("Turn site radio on/off", "Enable/Disable RF chain"), tonic.Handler(r.postToggleRadioHandler, http.StatusOK))
		siteS.GET("/:site_id/state", formatDoc("Get site state", "Get desired and derived site state"), tonic.Handler(r.getSiteStateHandler, http.StatusOK))
		siteS.GET("/:site_id/ports", formatDoc("Get site port map", "Get static site switch port map"), tonic.Handler(r.getSitePortMapHandler, http.StatusOK))
		siteS.PUT("/:site_id/ports", formatDoc("Update site port map", "Update static site switch port map"), tonic.Handler(r.putSitePortMapHandler, http.StatusOK))
		siteS.POST("/:site_id/switch-policy", formatDoc("Apply switch policy", "Generate and push switch.d policy"), tonic.Handler(r.postApplySwitchPolicyHandler, http.StatusOK))
		siteS.POST("/:site_id/nodes/:role/power-cycle", formatDoc("Power-cycle site node", "Power-cycle a site node through CNode switch.d"), tonic.Handler(r.postPowerCycleNodeHandler, http.StatusOK))
		siteS.POST("/:site_id/internet-port", formatDoc("Toggle site internet port", "Turn the site internet switch port on/off"), tonic.Handler(r.postToggleInternetSwitchHandler, http.StatusOK))
		siteS.POST("/:site_id/restart", formatDoc("Restart site", "Restart the site"), tonic.Handler(r.postRestartSiteHandler, http.StatusOK))

		const cfg = "/configurator"
		cfgS := auth.Group(cfg, "Configurator", "Config for nodes")
		cfgS.POST("/config", formatDoc("Event in config store", "push event has happened in config store"), tonic.Handler(r.postConfigEventHandler, http.StatusAccepted))
		cfgS.POST("/config/apply/:commit", formatDoc("Apply config version ", "Updated nodes to version"), tonic.Handler(r.postConfigApplyVersionHandler, http.StatusAccepted))
		cfgS.GET("/config/node/:node_id", formatDoc("Current ruunning config", "Read the cuurrent running version and status"), tonic.Handler(r.getRunningConfigVersionHandler, http.StatusOK))

		const soft = "/software"
		softS := auth.Group(soft, "Software manager", "Operations on software")
		softS.GET("/apps", formatDoc("List apps", "List apps"), tonic.Handler(r.getListAppsHandler, http.StatusOK))
		softS.GET("", formatDoc("List software", "List software"), tonic.Handler(r.getListSoftwareHandler, http.StatusOK))
		softS.GET("/releases", formatDoc("Release catalog", "List published releases and the desired version per app"), tonic.Handler(r.getReleaseCatalogHandler, http.StatusOK))
		softS.POST("/update/:name/:tag/:node_id", formatDoc("Update software", "Update software"), tonic.Handler(r.postUpdateSoftwareHandler, http.StatusOK))
		softS.POST("/promote/:name/:version", formatDoc("Promote release", "Mark a version already in the Hub as the desired release"), tonic.Handler(r.postPromoteReleaseHandler, http.StatusOK))

		const upd = "/updates"
		updS := auth.Group(upd, "Update manager", "Scheduled software updates")
		updS.PUT("/windows/:network_id", formatDoc("Set update window", "Set the update window of a network"), tonic.Handler(r.putUpdateWindowHandler, http.StatusOK))
		updS.GET("/windows/:network_id", formatDoc("Get update window", "Get the update window of a network"), tonic.Handler(r.getUpdateWindowHandler, http.StatusOK))
		updS.GET("/runs/:network_id", formatDoc("Get latest update run", "Get the latest update run of a network with task counts per app"), tonic.Handler(r.getLatestUpdateRunHandler, http.StatusOK))

		const state = "/state"
		stateS := auth.Group(state, "State", "Operations on state")
		stateS.POST("/:node_id", formatDoc("Get states", "Get states"), tonic.Handler(r.getStatesHandler, http.StatusOK))
		stateS.GET("/:node_id/history", formatDoc("Get state history", "Get state history"), tonic.Handler(r.getStatesHistoryHandler, http.StatusOK))
		stateS.GET("/:node_id/latest", formatDoc("Get latest state", "Get the latest state record of a node"), tonic.Handler(r.getLatestStateHandler, http.StatusOK))
		stateS.POST("/:node_id/enforce/:event", formatDoc("Enforce state transition", "Enforce state transition"), tonic.Handler(r.enforceStateTransitionHandler, http.StatusOK))

		const hlth = "/health"
		healthS := auth.Group(hlth, "Health", "Node health reports")
		healthS.GET("/nodes/:node_id/reports", formatDoc("List node health reports", "List stored health reports for a node. timeframe=latest returns only the newest report."), tonic.Handler(r.getNodeHealthReportsHandler, http.StatusOK))
		healthS.GET("/nodes/:node_id/apps", formatDoc("List node apps", "List app status and resource usage from the node's latest health report"), tonic.Handler(r.getNodeAppsHandler, http.StatusOK))
		healthS.GET("/nodes/:node_id/interfaces", formatDoc("Get node interfaces", "Get interface status from the node's latest health report"), tonic.Handler(r.getNodeInterfacesHandler, http.StatusOK))
	}
}

func (r *Router) getPingNodeHandler(c *gin.Context, req *PingNodeRequest) (*contPb.PingNodeResponse, error) {
	return r.clients.Controller.PingNode(req.NodeId)
}

func (r *Router) postRestartNodeHandler(c *gin.Context, req *RestartNodeRequest) (*contPb.RestartNodeResponse, error) {
	return r.clients.Controller.RestartNode(req.NodeId)
}

func (r *Router) postToggleSwitchPortHandler(c *gin.Context, req *ToggleSwitchPortRequest) (*contPb.ToggleSwitchPortResponse, error) {
	return r.clients.Controller.ToggleSwitchPort(req.Status, req.Port, req.NodeId)
}

func (r *Router) postToggleNodeRadioHandler(c *gin.Context, req *ToggleStateRequest) (*contPb.ToggleRadioResponse, error) {
	return r.clients.Controller.ToggleRadio(req.NodeId, req.State)
}

func (r *Router) postToggleNodeServiceHandler(c *gin.Context, req *ToggleStateRequest) (*contPb.ToggleServiceResponse, error) {
	return r.clients.Controller.ToggleService(req.NodeId, req.State)
}

func (r *Router) postConfigNodeHandler(c *gin.Context, req *ConfigNodeRequest) (*contPb.ConfigNodeResponse, error) {
	return r.clients.Controller.ConfigNode(c.Request.Context(), &contPb.ConfigNodeRequest{NodeId: req.NodeId, RequestId: req.RequestId, SiteId: req.SiteId, NetworkId: req.NetworkId})
}

func (r *Router) deleteNodeConfigHandler(c *gin.Context, req *DeleteNodeConfigRequest) (*contPb.DeleteNodeConfigResponse, error) {
	return r.clients.Controller.DeleteNodeConfig(c.Request.Context(), &contPb.DeleteNodeConfigRequest{NodeId: req.NodeId, RequestId: req.RequestId, SiteId: req.SiteId, NetworkId: req.NetworkId})
}

func (r *Router) getListAppsHandler(c *gin.Context, req *ListAppsRequest) (*spb.GetAppListResponse, error) {
	return r.clients.SoftwareManager.ListApps()
}

func (r *Router) getListSoftwareHandler(c *gin.Context, req *ListSoftwareRequest) (*spb.GetSoftwareListResponse, error) {
	return r.clients.SoftwareManager.ListSoftware(req.NodeId, req.Status, req.AppName)
}

func (r *Router) postUpdateSoftwareHandler(c *gin.Context, req *UpdateSoftwareRequest) (*spb.UpdateSoftwareResponse, error) {
	return r.clients.SoftwareManager.UpdateSoftware(req.NodeId, req.Name, req.Tag)
}

func (r *Router) postPromoteReleaseHandler(c *gin.Context, req *PromoteReleaseRequest) (*spb.PromoteReleaseResponse, error) {
	return r.clients.SoftwareManager.PromoteRelease(req.Name, req.Version, req.Type)
}

func (r *Router) getReleaseCatalogHandler(c *gin.Context, req *GetReleaseCatalogRequest) (*spb.GetReleaseCatalogResponse, error) {
	return r.clients.SoftwareManager.GetReleaseCatalog(req.Name, req.Type)
}

func (r *Router) putUpdateWindowHandler(c *gin.Context, req *SetUpdateWindowRequest) (*umpb.SetWindowResponse, error) {
	if req.Enabled == nil {
		return nil, status.Errorf(codes.InvalidArgument, "enabled is required")
	}
	if *req.Enabled && len(req.Days) == 0 {
		return nil, status.Errorf(codes.InvalidArgument,
			"at least one day is required to turn updates on")
	}

	days := make([]umpb.Weekday, 0, len(req.Days))
	for _, day := range req.Days {
		value, ok := umpb.Weekday_value[day]
		if !ok {
			return nil, status.Errorf(codes.InvalidArgument, "invalid day %q", day)
		}
		days = append(days, umpb.Weekday(value))
	}

	return r.clients.UpdateManager.SetWindow(&umpb.SetWindowRequest{
		NetworkId:       req.NetworkId,
		Enabled:         *req.Enabled,
		Days:            days,
		StartTime:       req.StartTime,
		DurationMinutes: req.DurationMinutes,
		Timezone:        req.Timezone,
	})
}

func (r *Router) getUpdateWindowHandler(c *gin.Context, req *NetworkUpdateRequest) (*umpb.GetWindowResponse, error) {
	return r.clients.UpdateManager.GetWindow(req.NetworkId)
}

func (r *Router) getLatestUpdateRunHandler(c *gin.Context, req *NetworkUpdateRequest) (*umpb.GetLatestRunResponse, error) {
	return r.clients.UpdateManager.GetLatestRun(req.NetworkId)
}

func (r *Router) getStatesHandler(c *gin.Context, req *GetStatesRequest) (*nspb.GetStatesResponse, error) {
	return r.clients.State.GetStates(req.NodeId)
}

func (r *Router) getLatestStateHandler(c *gin.Context, req *GetLatestStateRequest) (*nspb.GetLatestStateResponse, error) {
	return r.clients.State.GetLatestState(c.Request.Context(), &nspb.GetLatestStateRequest{NodeId: req.NodeId, RequestId: req.RequestId})
}

func (r *Router) postConfigEventHandler(c *gin.Context) error {
	body, err := io.ReadAll(c.Request.Body)
	if err != nil {
		log.Errorf("Failed to decode config event.Error %s", err.Error())
		return err
	}
	log.Infof("received config event with %+v", string(body))

	_, err = r.clients.Configurator.ConfigEvent(body)
	if err != nil {
		log.Errorf("Failed to configure nodes.Error %s", err.Error())
		return err
	}

	return nil
}

func (r *Router) postConfigApplyVersionHandler(c *gin.Context, req *ApplyConfigRequest) error {

	log.Infof("received apply config with %+v", req)

	_, err := r.clients.Configurator.ApplyConfig(req.Commit)
	if err != nil {
		log.Errorf("Failed to apply config version %s to nodes.Error %s", req.Commit, err.Error())
		return err
	}

	return nil
}

func (r *Router) getRunningConfigVersionHandler(c *gin.Context, req *GetConfigVersionRequest) (*cfgPb.ConfigVersionResponse, error) {

	log.Infof("Received get running config version.")

	cfg, err := r.clients.Configurator.GetConfigVersion(req.NodeId)
	if err != nil {
		log.Errorf("Failed to get config version for node %s.Error %s", req.NodeId, err.Error())
		return nil, err
	}

	return cfg, nil
}

func (r *Router) getStatesHistoryHandler(c *gin.Context, req *GetStatesHistoryRequest) (*nspb.GetStatesHistoryResponse, error) {
	nodeId := c.Param("node_id")

	pageSizeStr := c.DefaultQuery("page_size", "10")
	pageNumberStr := c.DefaultQuery("page_number", "1")
	startTime := c.DefaultQuery("start_time", "")
	endTime := c.DefaultQuery("end_time", "")

	pageSize, err := strconv.Atoi(pageSizeStr)
	if err != nil {
		c.JSON(http.StatusBadRequest, gin.H{"error": "Invalid page_size parameter"})
		return nil, err
	}

	pageNumber, err := strconv.Atoi(pageNumberStr)
	if err != nil {
		c.JSON(http.StatusBadRequest, gin.H{"error": "Invalid page_number parameter"})
		return nil, err
	}

	return r.clients.State.GetStatesHistory(nodeId, int32(pageSize), int32(pageNumber), startTime, endTime)
}

func (r *Router) postRestartSiteHandler(c *gin.Context, req *SiteStateRequest) (*sitepb.RestartSiteResponse, error) {
	return r.clients.SiteController.RestartSite(req.SiteId)
}

func (r *Router) toggleSiteStateHandler(c *gin.Context, req *SiteActionRequest) (*sitepb.SetSiteResponse, error) {
	return r.clients.SiteController.SetSite(req.SiteId, req.State, req.Reason, req.RequestedBy)
}

func (r *Router) postToggleServiceHandler(c *gin.Context, req *SiteToggleActionRequest) (*sitepb.SetServiceResponse, error) {
	return r.clients.SiteController.SetService(req.SiteId, req.State)
}

func (r *Router) postToggleRadioHandler(c *gin.Context, req *SiteToggleActionRequest) (*sitepb.SetRadioResponse, error) {
	return r.clients.SiteController.SetRadio(req.SiteId, req.State)
}

func (r *Router) getSiteStateHandler(c *gin.Context, req *SiteStateRequest) (*sitepb.GetSiteStateResponse, error) {
	return r.clients.SiteController.GetSiteState(req.SiteId)
}

func (r *Router) getSitePortMapHandler(c *gin.Context, req *SiteStateRequest) (*sitepb.GetPortMapResponse, error) {
	return r.clients.SiteController.GetPortMap(req.SiteId)
}

func (r *Router) putSitePortMapHandler(c *gin.Context, req *SitePortMapRequest) (*sitepb.UpsertPortMapResponse, error) {
	ports := make([]*sitepb.PortMapEntry, 0, len(req.Ports))
	for _, p := range req.Ports {
		ports = append(ports, &sitepb.PortMapEntry{Port: p.Port, Role: p.Role, NodeId: p.NodeId, Class: p.Class, Policy: p.Policy, CnodeId: p.CnodeId})
	}
	return r.clients.SiteController.UpsertPortMap(req.SiteId, req.CNodeId, ports)
}

func (r *Router) postApplySwitchPolicyHandler(c *gin.Context, req *SiteStateRequest) (*sitepb.ApplySwitchPolicyResponse, error) {
	return r.clients.SiteController.ApplySwitchPolicy(req.SiteId)
}

func (r *Router) postPowerCycleNodeHandler(c *gin.Context, req *PowerCycleNodeRequest) (*sitepb.PowerCycleNodeResponse, error) {
	return r.clients.SiteController.PowerCycleNode(req.SiteId, req.Role, req.Reason, req.RequestedBy)
}

func (r *Router) postToggleInternetSwitchHandler(c *gin.Context, req *ToggleInternetSwitchRequest) (*sitepb.ToggleInternetSwitchResponse, error) {
	return r.clients.SiteController.ToggleInternetSwitch(req.SiteId, req.Status, req.Port)
}

func (r *Router) getNodeHealthReportsHandler(c *gin.Context, req *GetNodeHealthReportsRequest) (*healthPb.ListReportsResponse, error) {
	nodeId, err := validateHealthNodeId(req.NodeId)
	if err != nil {
		return nil, err
	}

	timeframe := ukamaPb.FilterTimeframesType(ukama.ReturnFilterTimeframesType(ukama.ParseFilterTimeframesType(req.Timeframe)))

	return r.clients.Health.ListReports(nodeId, req.ReportId, req.ReportedAt, timeframe)
}

func (r *Router) getNodeAppsHandler(c *gin.Context, req *GetNodeAppsRequest) (*healthPb.ListAppsResponse, error) {
	nodeId, err := validateHealthNodeId(req.NodeId)
	if err != nil {
		return nil, err
	}

	return r.clients.Health.ListApps(nodeId, req.ReportId, req.AppName)
}

func (r *Router) getNodeInterfacesHandler(c *gin.Context, req *GetNodeInterfacesRequest) (*healthPb.ListInterfacesResponse, error) {
	nodeId, err := validateHealthNodeId(req.NodeId)
	if err != nil {
		return nil, err
	}

	return r.clients.Health.ListInterfaces(nodeId, req.ReportId)
}

// Health reports are stored under the lowercase node id, so lookups must use the same form.
func validateHealthNodeId(id string) (string, error) {
	nId, err := ukama.ValidateNodeId(id)
	if err != nil {
		return "", status.Errorf(codes.InvalidArgument, "invalid format of node id. Error %s", err.Error())
	}

	return nId.StringLowercase(), nil
}

func (r *Router) enforceStateTransitionHandler(c *gin.Context, req *EnforceStateTransitionRequest) (*nspb.EnforceStateTransitionResponse, error) {

	return r.clients.State.EnforeTransition(req.NodeId, req.Event)
}
func formatDoc(summary string, description string) []fizz.OperationOption {
	return []fizz.OperationOption{func(info *openapi.OperationInfo) {
		info.Summary = summary
		info.Description = description
	}}
}
