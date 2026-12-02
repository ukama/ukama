/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package configstore

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"path"
	"sort"
	"strings"
	"time"

	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/msgbus"
	"github.com/ukama/ukama/systems/node/configurator/pkg"
	"github.com/ukama/ukama/systems/node/configurator/pkg/db"
	"github.com/ukama/ukama/systems/node/configurator/pkg/providers"

	log "github.com/sirupsen/logrus"
	mb "github.com/ukama/ukama/systems/common/msgBusServiceClient"
	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
	creg "github.com/ukama/ukama/systems/common/rest/client/registry"
	utils "github.com/ukama/ukama/systems/node/configurator/pkg/utils"
)

var ErrVersionAlreadyUsed = errors.New("already used")

type ConfigStore struct {
	Source               providers.Source
	msgbus               mb.MsgBusServiceClient
	networkClient        creg.NetworkClient
	siteClient           creg.SiteClient
	nodeClient           creg.NodeClient
	NodeFeederRoutingKey msgbus.RoutingKeyBuilder
	configRepo           db.ConfigurationRepo
	commitRepo           db.CommitRepo
	OrgName              string
}

type FilesToUpdate struct {
	Name   string
	Reason int
}

type ConfigStoreProvider interface {
	PlanConfigStoreEvent(ctx context.Context) (*CommitPlan, error)
	PlanConfigCommit(ctx context.Context, rVer string) (*CommitPlan, error)
	Apply(plan *CommitPlan) map[string]error
}

type CommitPlan struct {
	Version   string
	configs   map[string]*ConfigData
	NodeFiles map[string][]string
	metaData  map[string]*ConfigMetaData
}

func (p *CommitPlan) Nodes() []string {
	if p == nil {
		return nil
	}
	nodes := make([]string, 0, len(p.NodeFiles))
	for n := range p.NodeFiles {
		nodes = append(nodes, n)
	}
	sort.Strings(nodes)
	return nodes
}

const (
	REASON_UNKNOWN = iota
	REASON_ADDED   = 1
	REASON_DELETED = 2
	REASON_UPDATED = 3
)

type ConfigData struct {
	FileName  string `json:"file_name"`
	App       string `json:"app"`
	Version   string `json:"version"`
	Data      []byte `json:"data"`
	Reason    int    `json:"reason"`
	Timestamp uint32 `json:"timestamp"`
	FileCount int    `json:"file_count"`
}

type ConfigMetaData struct {
	network  string
	site     string
	node     string
	app      string
	fileName string
}

func NewConfigStore(msgB mb.MsgBusServiceClient, cnet creg.NetworkClient,
	csite creg.SiteClient, cnode creg.NodeClient, cfgDb db.ConfigurationRepo,
	cmtDb db.CommitRepo, orgName string, s providers.Source,
	t time.Duration) *ConfigStore {
	//Need to have something same to other routes
	routingKey := msgbus.NewRoutingKeyBuilder().SetRequestType().SetCloudSource().
		SetSystem(pkg.SystemName).SetOrgName(orgName).SetService(pkg.ServiceName)

	return &ConfigStore{
		Source:               s,
		networkClient:        cnet,
		siteClient:           csite,
		nodeClient:           cnode,
		msgbus:               msgB,
		NodeFeederRoutingKey: routingKey,
		OrgName:              orgName,
		configRepo:           cfgDb,
		commitRepo:           cmtDb,
	}
}

func (c *ConfigStore) PlanConfigStoreEvent(ctx context.Context) (*CommitPlan, error) {
	log.Infof("PlanConfigStoreEvent")

	revs, err := c.Source.Open(ctx)
	if err != nil {
		log.Errorf("Failed to open config store: %v", err)
		return nil, err
	}

	lVer, err := revs.Latest()
	if err != nil {
		log.Errorf("Failed to get latest remote configs: %v", err)
		return nil, err
	}

	cVerRec, err := c.commitRepo.GetLatest()
	if err != nil {
		log.Errorf("Failed to get latest commit: %v", err)
		return nil, err
	}

	if lVer == cVerRec.Hash {
		log.Infof("HandleConfigStoreEvent remote config and current commit are same %s",
			cVerRec.Hash)
		return nil, nil
	}

	files, snapshot, err := c.LookingForChanges(revs, cVerRec.Hash, lVer)
	if err != nil {
		log.Errorf("Failed to get change list for version %s from version %s.", lVer,
			cVerRec.Hash)
		return nil, err
	}

	return c.PlanCommit(files, lVer, snapshot), nil
}

func (c *ConfigStore) PlanConfigCommit(ctx context.Context,
	rVer string) (*CommitPlan, error) {
	log.Infof("PlanConfigCommit")

	revs, err := c.Source.Open(ctx)
	if err != nil {
		log.Errorf("Failed to open config store: %v", err)
		return nil, err
	}

	cVerRec, err := c.commitRepo.GetLatest()
	if err != nil {
		log.Errorf("Failed to get latest commit: %v", err)
		return nil, err
	}

	if rVer == cVerRec.Hash {
		log.Infof("HandleConfigCommitReq remote config and requested commit are same %s",
			cVerRec.Hash)
		return nil, nil
	}

	if err := c.checkNotUsed(rVer); err != nil {
		log.Errorf("Failed to accept requested version %s: %v", rVer, err)
		return nil, err
	}

	files, snapshot, err := c.LookingForChanges(revs, cVerRec.Hash, rVer)
	if err != nil {
		log.Errorf("Failed to get change list for version %s from version %s.", rVer,
			cVerRec.Hash)
		return nil, err
	}

	return c.PlanCommit(files, rVer, snapshot), nil
}

func (c *ConfigStore) checkNotUsed(version string) error {
	_, err := c.commitRepo.Get(version)
	if errors.Is(err, gorm.ErrRecordNotFound) {
		return nil
	}

	if err != nil {
		return fmt.Errorf("error checking if version %s was used: %w", version, err)
	}

	return fmt.Errorf("version %s was %w; to go back, revert the change in the "+
		"config store", version, ErrVersionAlreadyUsed)
}

func (c *ConfigStore) LookingForChanges(revs providers.Revisions, cVer string,
	rVer string) ([]FilesToUpdate, fs.FS, error) {
	log.Infof("Looking for changes in config")

	current, err := revs.Snapshot(cVer)
	if err != nil {
		log.Errorf("Failed to get current remote configs: %v", err)
		return nil, nil, err
	}

	requested, err := revs.Snapshot(rVer)
	if err != nil {
		log.Errorf("Failed to get requested remote configs: %v", err)
		return nil, nil, err
	}

	filesUpdated, err := changedFiles(revs, current, requested, cVer, rVer)
	if err != nil {
		log.Errorf("Failed to get diff remote configs: %v", err)
		return nil, nil, err
	}

	var filesToUpdate []FilesToUpdate
	for _, file := range filesUpdated {
		source, err := readSnapshotFile(current, file)
		if err != nil {
			return nil, nil, err
		}

		target, err := readSnapshotFile(requested, file)
		if err != nil {
			return nil, nil, err
		}

		_, change, reason, err := utils.JsonDiff(source, target)
		if err != nil {
			log.Errorf("Failed to get json diff of %s between %s and %s: %v", file, cVer,
				rVer, err)
			return nil, nil, err
		}

		if change {
			filesToUpdate = append(filesToUpdate, FilesToUpdate{Name: file,
				Reason: reason})
		}
	}

	log.Infof("Files to be updated %+v", filesToUpdate)
	return filesToUpdate, requested, nil
}

func changedFiles(revs providers.Revisions, current fs.FS, requested fs.FS, cVer string,
	rVer string) ([]string, error) {
	if lister, ok := revs.(providers.ChangeLister); ok {
		return lister.ChangedFiles(cVer, rVer)
	}

	currentFiles, err := snapshotFiles(current)
	if err != nil {
		return nil, err
	}

	requestedFiles, err := snapshotFiles(requested)
	if err != nil {
		return nil, err
	}

	var files []string
	for name, data := range requestedFiles {
		if old, ok := currentFiles[name]; !ok || string(old) != string(data) {
			files = append(files, name)
		}
	}
	for name := range currentFiles {
		if _, ok := requestedFiles[name]; !ok {
			files = append(files, name)
		}
	}
	sort.Strings(files)

	return files, nil
}

func snapshotFiles(snapshot fs.FS) (map[string][]byte, error) {
	files := make(map[string][]byte)

	err := fs.WalkDir(snapshot, ".", func(name string, d fs.DirEntry, err error) error {
		if err != nil || d.IsDir() {
			return err
		}

		data, err := fs.ReadFile(snapshot, name)
		if err != nil {
			return err
		}
		files[name] = data

		return nil
	})
	if err != nil {
		return nil, fmt.Errorf("error listing config files: %w", err)
	}

	return files, nil
}

func readSnapshotFile(snapshot fs.FS, name string) ([]byte, error) {
	data, err := fs.ReadFile(snapshot, name)
	if errors.Is(err, fs.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, fmt.Errorf("error reading config file %s: %w", name, err)
	}

	return data, nil
}

func (c *ConfigStore) PlanCommit(filesToUpdate []FilesToUpdate, rVer string,
	snapshot fs.FS) *CommitPlan {
	plan := &CommitPlan{
		Version:   rVer,
		configs:   make(map[string]*ConfigData, len(filesToUpdate)),
		NodeFiles: make(map[string][]string),
		metaData:  make(map[string]*ConfigMetaData),
	}

	if len(filesToUpdate) > 0 {
		for _, file := range filesToUpdate {
			/* Get the meta information about config from the path of the filename
			  networkABC/site123/uk-sa1000-HNODE-2145/epc/sctp.json
				Org:ukama
				Network: networkABC
				Site:site123
				Node: uk-sa1000-HNODE-2145
				App: epc
			*/
			cMetaData, err := ParseConfigStoreFilePath(file.Name)
			if err != nil {
				log.Errorf("Failed to parse file %s. Error: %v", file.Name, err)
				continue
			}

			/* This will filter out invalid network, site and nodes
			Also reads the file store the config */
			configToCommit, err := c.PrepareConfigCommit(cMetaData, snapshot, file.Name,
				file.Reason)
			if err != nil {
				log.Errorf("Failed to prepare config commit for file %s and "+
					"metadata %v. Error: %v", file.Name, c, err)
				continue
			}
			configToCommit.Reason = file.Reason
			configToCommit.Version = rVer

			plan.metaData[file.Name] = cMetaData
			plan.configs[file.Name] = configToCommit
			plan.NodeFiles[cMetaData.node] = append(plan.NodeFiles[cMetaData.node],
				file.Name)
		}

		for n := range plan.NodeFiles {
			if _, err := c.configRepo.Get(n); err != nil {
				log.Errorf("Failed to get configuration data for node %s: %v", n, err)
				delete(plan.NodeFiles, n)
			}
		}
	} else {
		log.Info("No changes to commit.")
	}

	return plan
}

/* Parse ukama/networkABC/site123/uk-sa1000-HNODE-2145/epc/sctp.json */
func ParseConfigStoreFilePath(path string) (*ConfigMetaData, error) {

	c := &ConfigMetaData{}
	p := strings.Split(path, "/")
	log.Infof("Creating metadata for file path %s {%+v}", path, p)
	fnPos := len(p) - 1

	if fnPos > 5 {
		log.Errorf("Invalid path length %s", path)
		return nil, fmt.Errorf("invalid path length %s", path)
	}

	fn := p[fnPos]
	if !IfFileName(fn) {
		log.Errorf("Invalid path for config %s", path)
		return nil, fmt.Errorf("invalid path for config file %s", path)
	}

	for i, pe := range p {
		switch i {
		case 0:
			c.network = pe
		case 1:
			c.site = pe
		case 2:
			c.node = pe
		case 3:
			c.app = pe
		case 4:
			c.fileName = pe
		default:
			return nil, fmt.Errorf("invalid path element at %d of %s", i, path)
		}
	}

	return c, nil

}

var ExpectedConfigExt = []string{"json"}

func IfFileName(f string) bool {
	fileName := false
	fp := strings.Split(f, ".")
	fe := fp[len(fp)-1]
	for _, e := range ExpectedConfigExt {
		if fe == e {
			fileName = true
			break
		}
	}
	return fileName
}

func (c *ConfigStore) PrepareConfigCommit(d *ConfigMetaData, snapshot fs.FS, file string,
	reason int) (*ConfigData, error) {

	log.Infof("Preparing commit config %s for node %+v", file, d)
	// var netId uuid.UUID
	var err error

	// netId, err = uuid.FromString(d.network)
	// if err != nil {
	// return nil, status.Errorf(codes.InvalidArgument, "invalid network ID format: %s",
	// err.Error())
	// }

	// if err := c.registrySystem.ValidateNetwork(netId.String(), d.org); err != nil {
	// return nil, status.Errorf(codes.InvalidArgument, "invalid network ID: %s",
	// err.Error())
	// }

	// if err := c.registrySystem.ValidateSite(d.network, d.site, d.org); err != nil {
	// 	return nil, status.Errorf(codes.InvalidArgument, "invalid site %s", err.Error())
	// }

	// if err := c.registrySystem.ValidateNode(d.node, d.org); err != nil {
	// 	return nil, status.Errorf(codes.InvalidArgument, "invalid node: %s", err.Error())
	// }

	var data []byte
	if reason != REASON_DELETED {
		data, err = fs.ReadFile(snapshot, file)
		if err != nil {
			log.Errorf("unable to read file %s. Error %v", file, err)
			return nil, err
		}
	}

	configReq := &ConfigData{
		FileName: path.Base(file), /* filename with path */
		App:      d.app,
		Data:     data,
	}

	return configReq, nil
}

func (c *ConfigStore) Apply(plan *CommitPlan) map[string]error {
	results := make(map[string]error, len(plan.Nodes()))
	for _, n := range plan.Nodes() {
		results[n] = c.commitNode(plan, n)
	}
	return results
}

func (c *ConfigStore) commitNode(plan *CommitPlan, n string) error {
	state, pubErr := c.publishNode(plan, n)
	if err := c.recordState(n, plan.Version, state); err != nil {
		log.Errorf("Failed to update latest commit for node %s: %v", n, err)
		return errors.Join(pubErr, err)
	}
	return pubErr
}

func (c *ConfigStore) publishNode(plan *CommitPlan, n string) (db.CommitState, error) {
	route := c.NodeFeederRoutingKey.SetObject("node").SetAction("publish").MustBuild()
	files := plan.NodeFiles[n]
	state := db.Failed
	metaData := &ConfigMetaData{}
	t := (uint32)(time.Now().Unix())
	count := len(files) + 1
	log.Infof("Pushing configs %+v for node %s with timestamp %d", files, n, t)
	for _, f := range files {
		metaData = plan.metaData[f]

		cd := plan.configs[f]
		cd.Timestamp = t
		cd.FileCount = count

		jd, err := json.Marshal(cd)
		if err != nil {
			log.Errorf("Failed to marshal configdata %+v. Errors %s", cd, err.Error())
			return state, fmt.Errorf("marshal %s: %w", f, err)
		}

		msg := &epb.NodeFeederMessage{
			Target: c.OrgName + "." + metaData.network + "." + metaData.site +
				"." + n,
			HttpMethod: "POST",
			Path:       "configd/v1/config",
			Msg:        jd,
		}

		err = c.msgbus.PublishRequest(route, msg)
		if err != nil {
			log.Errorf("Failed to publish message %+v with key %+v. Errors %s",
				cd, route, err.Error())
			return state, fmt.Errorf("publish %s: %w", f, err)
		}
		log.Infof("Published config %s  with timestamp %d on route %s for node %s ",
			msg, t, route, n)

		state = db.Partial
	}

	err := c.PublishCommitInfo(metaData, route, plan.Version, t, count)
	if err != nil {
		log.Errorf("Failed to pusblish the config version info.Erorr: %s", err.Error())
		return state, fmt.Errorf("publish version: %w", err)
	}

	return db.Published, nil
}

func (c *ConfigStore) recordState(n string, commit string, state db.CommitState) error {
	cRec, err := c.configRepo.Get(n)
	if err != nil {
		return err
	}

	last := &db.Commit{Hash: commit}

	cmt, err := c.commitRepo.Get(commit)
	if err == nil {
		last = cmt
	}

	return c.configRepo.Update(*cRec, db.ConfigurationUpdate{LastCommit: last,
		LastCommitState: &state})
}

func (c *ConfigStore) PublishCommitInfo(m *ConfigMetaData, route string, ver string,
	t uint32, count int) error {
	m.app = "configd"
	m.fileName = "version.json"

	cdata := ConfigData{
		FileName:  m.fileName, /* filename with path */
		App:       m.app,
		Data:      []byte(""),
		Reason:    REASON_UPDATED,
		Timestamp: t,
		Version:   ver,
		FileCount: count,
	}

	jd, err := json.Marshal(&cdata)
	if err != nil {
		log.Errorf("Failed to marshal config version data %+v. Errors %s", cdata,
			err.Error())
		return err
	}

	cdata.Data = jd
	jsonMsg, err := json.Marshal(&cdata)
	if err != nil {
		log.Errorf("Failed to marshal configdata %+v. Errors %s", cdata, err.Error())
		return err
	}

	msg := &epb.NodeFeederMessage{
		Target:     c.OrgName + "." + m.network + "." + m.site + "." + m.node,
		HttpMethod: "POST",
		Path:       "configd/v1/config",
		Msg:        jsonMsg,
	}

	err = c.msgbus.PublishRequest(route, msg)
	if err != nil {
		log.Errorf("Failed to publish message %+v with key %+v. Errors %s", jsonMsg,
			route, err.Error())
		return err
	}

	log.Infof("Published config %s on route %s for node %s ", msg, route, m.node)
	return nil
}
