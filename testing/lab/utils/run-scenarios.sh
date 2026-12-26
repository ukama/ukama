#!/usr/bin/env bash
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

# Run a selected scenario suite sequentially and aggregate its reports.
#
# Usage:
#   ./utils/run-scenarios.sh p0 --list
#   ./utils/run-scenarios.sh resilience/allocation --factory-nodes auto
#   ./utils/run-scenarios.sh resilience billing sim --fail-fast
#
# The execution and report implementation below is retained from the P0 runner.

set -uo pipefail

# Credentials must be supplied by the caller. Non-secret service URLs retain
# useful udev defaults.
export UKAMA_IDENTIFIER="${UKAMA_IDENTIFIER:-}"
export UKAMA_PASSWORD="${UKAMA_PASSWORD:-}"
export PAUTH_URL="${PAUTH_URL:-https://pauth.udev.ukama.com}"
export BFF_BASE_URL="${BFF_BASE_URL:-https://bff.udev.ukama.com}"
export UKAMA_LAB_DUMP_BFF_CURL="${UKAMA_LAB_DUMP_BFF_CURL:-1}"
export ULAB_CDR_WAIT_SEC="${ULAB_CDR_WAIT_SEC:-60}"
export ULAB_UKAMA_AGENT_NODE_GW_URL="${ULAB_UKAMA_AGENT_NODE_GW_URL:-https://ukamaagent-nodegateway-ukama.udev.ukama.com:8080/}"
export ULAB_UKAMA_AGENT_API_GW_URL="${ULAB_UKAMA_AGENT_API_GW_URL:-https://ukamaagent-ukama.udev.ukama.com:8080/}"
export ULAB_CDR_DIAG_STRICT="${ULAB_CDR_DIAG_STRICT:-0}"
export ULAB_OVS_ALLOW_UNMETERED_FALLBACK="${ULAB_OVS_ALLOW_UNMETERED_FALLBACK:-1}"
export ULAB_CDR_DIAG_DISABLE="${ULAB_CDR_DIAG_DISABLE:-1}"

usage() {
    cat <<EOF_USAGE
usage: $0 <smoke|p0|resilience|resilience-hooks|webapp>[/selector] [options] [selector ...]

Select a suite first, optionally with a category or YAML path after a slash.
Examples: resilience/allocation, p0/billing, webapp/p0/session,
or resilience billing sim. Webapp batches support --mode local.
With no selectors, all ordinary scenarios below SCENARIO_ROOT are run.
Select a recovery YAML explicitly with --hardware for a board test.
Selectors are paths relative to SCENARIO_ROOT and may name a top-level
category, a nested directory, or one scenario YAML file. Examples:
  console
  console/sites
  data-package/allocation
  site/operations
  software-update/tc-045-software-app-fields.yaml
Use "all" to select the complete selected suite.

Options:
  --mode local|aws           Execution mode (default: local)
  --provider virtual|hardware Override scenario provider (local functional batches)
  --hardware FILE            Physical rack inventory JSON (hardware provider only)
  --preflight-only           Check the selected hardware batch offline, then exit
  --workers N                AWS worker count (default: 1; sequential scenarios per worker)
  --metrics                  Save cluster KPI history and reports for this batch
  --dashboard                Open the dashboard after reporting (implies --metrics)
  --aws-config FILE          AWS settings (default: utils/runner/aws.json)
  --resume BATCH_DIR         Reattach to an AWS batch; never reruns scenarios
  --cleanup BATCH_DIR        Collect available results and terminate that AWS batch
  --factory-nodes auto       Ensure enough complete bundles for runnable scenarios
  --factory-nodes N          Ensure at least N complete unprovisioned bundles
  --scenario-list FILE       Run exact scenario paths listed in FILE
  --batch-id ID              Use ID instead of a generated batch timestamp
  --prepare-only             Prepare factory nodes, then exit
  --list                     List selected scenarios and exit
  --fail-fast                Stop after the first failed scenario
  -h, --help                 Show this help

Metrics (with --metrics):
  PROMETHEUS_URL              Server (default: https://prometheus.udev.ukama.com)
  PROMETHEUS_TOKEN            Optional bearer token; never saved or sent to workers
  ULAB_RUNNER_METRICS_NAMESPACE  Namespace regex (default: ukama-.*)
  ULAB_RUNNER_METRICS_SERVICE    Workload name regex (default: .*)
  ULAB_RUNNER_METRICS_BEFORE     Baseline seconds (default: 600)
  ULAB_RUNNER_METRICS_AFTER      Recovery seconds to observe (default: 600)
  ULAB_RUNNER_METRICS_STEP       Query step seconds (default: 30)
  ULAB_RUNNER_METRICS_TIMEOUT    Per-query timeout seconds (default: 15)
  ULAB_DASHBOARD_COMMAND      Browser command (default: xdg-open; arguments allowed)
  Reports: BATCH_DIR/metrics/report.txt, report.html, report.json, timeline.csv.
  Historical collection runs on the controller after scenarios finish.
  Standalone refresh/compare: python3 utils/runner/cluster_metrics.py --help

Environment overrides:
  UKAMA_REPO                 Ukama repository root (not required for hardware)
  UKAMA_IDENTIFIER           Account login (also used for automatic webapp login)
  UKAMA_PASSWORD             Account password
  UKAMA_LAB_BFF              BFF GraphQL URL
  UKAMA_LAB_WAREHOUSE_URL    Warehouse API URL
  UKAMA_LAB_FACTORY_URL      Factory API URL used by ukama-lab
  UKAMA_LAB_SIM_TYPE         SIM type (default: ukama_data)
  ULAB_FACTORY_NODE_COUNT    Default factory target: auto or N (default: 0/off)
  ULAB_FACTORY_HEADROOM_PERCENT
                             Auto-mode safety margin (default: 10)
  ULAB_FACTORY_SEED_URL      Factory URL used to generate node sets
  P0_RUNS_DIR                Parent directory for batch results
  SCENARIO_ROOT              Scenario root (webapp: scenarios/webapp/p0;
                             other suites: scenarios/<suite>)
  LAB_BIN                    ukama-lab executable (default: ./bin/ukama-lab)
  ULAB_SOFTWARE_TARGET_VERSION  Exact example release on the lab Hub
  ULAB_SOFTWARE_NEXT_VERSION    Second release for TC-064
  ULAB_SOFTWARE_BAD_VERSION     Available but invalid lab package for retry
  ULAB_RECOVERY_ARM             Physical node ID for recovery testing
  ULAB_RECOVERY_ADAPTER         Absolute path to the isolated bench adapter
  P0_STATUS_FILE             Optional live worker status TSV
  ULAB_WEBAPP_BASE_URL        Console URL (default: https://app.udev.ukama.com)
  ULAB_WEBAPP_BROWSER         chromium (default), firefox or webkit
  ULAB_WEBAPP_HEADLESS        true (default) or false
  ULAB_WEBAPP_AUTH_ORIGIN     Explicit password-app origin, if outside the deployment
EOF_USAGE
}

require_env() {
    local name="$1"

    if [[ -z "${!name:-}" ]]; then
        printf 'error: required environment variable %s is not set\n' \
            "$name" >&2
        return 1
    fi
}

# Select the scenario tree before parsing the existing runner options.
# Both "resilience allocation" and "resilience/allocation" are accepted.
case "${1:-}" in
    -h|--help)
        usage
        exit 0
        ;;

    smoke|p0|p1|resilience|resilience-hooks|webapp)
        suite="$1"
        shift
        ;;

    smoke/*|p0/*|p1/*|resilience/*|resilience-hooks/*|webapp/*)
        selection="$1"
        suite="${selection%%/*}"
        selector="${selection#*/}"
        if [[ "$suite" == webapp ]]; then
            [[ "$selector" == p0 ]] && selector=""
            selector="${selector#p0/}"
        fi
        shift

        if [[ -n "$selector" ]]; then
            set -- "$selector" "$@"
        fi
        ;;

    *)
        usage >&2
        exit 2
        ;;
esac

LAB_BIN="${LAB_BIN:-./bin/ukama-lab}"
if [[ "$suite" == webapp ]]; then
    umask 077
    SCENARIO_ROOT="${SCENARIO_ROOT:-scenarios/webapp/p0}"
else
    SCENARIO_ROOT="${SCENARIO_ROOT:-scenarios/$suite}"
fi
UKAMA_REPO="${UKAMA_REPO:-}"
BFF_GRAPHQL_URL="${UKAMA_LAB_BFF:-${BFF_BASE_URL%/}/gateway/graphql}"
WAREHOUSE_URL="${UKAMA_LAB_WAREHOUSE_URL:-http://warehouse-ukama.udev.ukama.com}"
FACTORY_URL_FOR_LAB="${UKAMA_LAB_FACTORY_URL:-http://factory-ukama.udev.ukama.com}"
FACTORY_SEED_URL="${ULAB_FACTORY_SEED_URL:-https://factory-ukama.udev.ukama.com}"
SIM_TYPE="${UKAMA_LAB_SIM_TYPE:-ukama_data}"
P0_RUNS_DIR="${P0_RUNS_DIR:-runs/$suite-batches}"
FACTORY_NODE_TARGET="${ULAB_FACTORY_NODE_COUNT:-0}"
FACTORY_NODE_TARGET_SET=0
FACTORY_HEADROOM_PERCENT="${ULAB_FACTORY_HEADROOM_PERCENT:-10}"
LIST_ONLY=0
FAIL_FAST=0
PREPARE_ONLY=0
SCENARIO_LIST_FILE=""
BATCH_ID_OVERRIDE=""
STATUS_FILE="${P0_STATUS_FILE:-}"
RUN_MODE=local
COLLECT_METRICS=0
OPEN_DASHBOARD=0
AWS_WORKERS=1
AWS_WORKERS_SET=0
AWS_CONFIG="utils/runner/aws.json"
AWS_RESUME=""
AWS_CLEANUP=""
PROVIDER=""
HARDWARE_CONFIG=""
HARDWARE_BATCH=0
PREFLIGHT_ONLY=0

requested_selectors=()
while (($#)); do
    case "$1" in
        --metrics)
            COLLECT_METRICS=1
            shift
            ;;
        --dashboard)
            COLLECT_METRICS=1
            OPEN_DASHBOARD=1
            shift
            ;;
        --provider|--hardware)
            if (($# < 2)) || [[ -z "$2" || "$2" == --* ]]; then
                printf 'error: %s requires a value\n' "$1" >&2
                exit 2
            fi
            case "$1" in
                --provider) PROVIDER="$2" ;;
                --hardware) HARDWARE_CONFIG="$2" ;;
            esac
            shift 2
            ;;
        --provider=*|--hardware=*)
            option="${1%%=*}"
            value="${1#*=}"
            [[ -n "$value" ]] || { printf 'error: %s requires a value\n' "$option" >&2; exit 2; }
            case "$option" in
                --provider) PROVIDER="$value" ;;
                --hardware) HARDWARE_CONFIG="$value" ;;
            esac
            shift
            ;;
        --preflight-only)
            PREFLIGHT_ONLY=1
            shift
            ;;
        --mode|--workers|--aws-config|--resume|--cleanup)
            if (($# < 2)) || [[ -z "$2" ]]; then
                printf 'error: %s requires a value\n' "$1" >&2
                exit 2
            fi
            case "$1" in
                --mode) RUN_MODE="$2" ;;
                --workers) AWS_WORKERS="$2"; AWS_WORKERS_SET=1 ;;
                --aws-config) AWS_CONFIG="$2" ;;
                --resume) AWS_RESUME="$2" ;;
                --cleanup) AWS_CLEANUP="$2" ;;
            esac
            shift 2
            ;;
        --mode=*|--workers=*|--aws-config=*|--resume=*|--cleanup=*)
            option="${1%%=*}"
            value="${1#*=}"
            [[ -n "$value" ]] || { printf 'error: %s requires a value\n' "$option" >&2; exit 2; }
            case "$option" in
                --mode) RUN_MODE="$value" ;;
                --workers) AWS_WORKERS="$value"; AWS_WORKERS_SET=1 ;;
                --aws-config) AWS_CONFIG="$value" ;;
                --resume) AWS_RESUME="$value" ;;
                --cleanup) AWS_CLEANUP="$value" ;;
            esac
            shift
            ;;
        --factory-nodes)
            if (($# < 2)); then
                printf 'error: --factory-nodes requires auto or a number\n' >&2
                exit 2
            fi
            FACTORY_NODE_TARGET="$2"
            FACTORY_NODE_TARGET_SET=1
            shift 2
            ;;
        --factory-nodes=*)
            FACTORY_NODE_TARGET="${1#*=}"
            FACTORY_NODE_TARGET_SET=1
            shift
            ;;
        --scenario-list)
            if (($# < 2)); then
                printf 'error: --scenario-list requires a file\n' >&2
                exit 2
            fi
            SCENARIO_LIST_FILE="$2"
            shift 2
            ;;
        --scenario-list=*)
            SCENARIO_LIST_FILE="${1#*=}"
            shift
            ;;
        --batch-id)
            if (($# < 2)); then
                printf 'error: --batch-id requires a value\n' >&2
                exit 2
            fi
            BATCH_ID_OVERRIDE="$2"
            shift 2
            ;;
        --batch-id=*)
            BATCH_ID_OVERRIDE="${1#*=}"
            shift
            ;;
        --prepare-only)
            PREPARE_ONLY=1
            shift
            ;;
        --list)
            LIST_ONLY=1
            shift
            ;;
        --fail-fast)
            FAIL_FAST=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        --)
            shift
            requested_selectors+=("$@")
            break
            ;;
        -*)
            printf 'error: unknown option: %s\n' "$1" >&2
            usage >&2
            exit 2
            ;;
        *)
            requested_selectors+=("$1")
            shift
            ;;
    esac
done

if [[ -n "$PROVIDER" && "$PROVIDER" != virtual && "$PROVIDER" != hardware ]]; then
    printf 'error: --provider must be virtual or hardware\n' >&2
    exit 2
fi
if [[ -n "$PROVIDER$HARDWARE_CONFIG" ]] || ((PREFLIGHT_ONLY)); then
    if [[ "$RUN_MODE" != local || "$suite" == webapp ]]; then
        printf 'error: --provider, --hardware and --preflight-only require a local functional batch\n' >&2
        exit 2
    fi
fi
if [[ "$PROVIDER" == hardware || -n "$HARDWARE_CONFIG" ]]; then
    if [[ "$PROVIDER" == virtual ]]; then
        printf 'error: --hardware cannot be combined with --provider virtual\n' >&2
        exit 2
    fi
    if [[ -z "$HARDWARE_CONFIG" ]]; then
        printf 'error: hardware provider requires --hardware <rack.json>\n' >&2
        exit 2
    fi
    HARDWARE_BATCH=1
    umask 077
    if ((PREPARE_ONLY)) || { ((FACTORY_NODE_TARGET_SET)) && [[ "$FACTORY_NODE_TARGET" != 0 ]]; }; then
        printf 'error: hardware batches use configured physical nodes; factory preparation is not supported\n' >&2
        exit 2
    fi
    # A virtual-runner environment default must never generate hardware nodes.
    FACTORY_NODE_TARGET=0
fi
if ((PREFLIGHT_ONLY && (! HARDWARE_BATCH || LIST_ONLY))); then
    printf 'error: --preflight-only requires a hardware batch and cannot be combined with --list\n' >&2
    exit 2
fi
provider_args=()
[[ -n "$PROVIDER" ]] && provider_args+=(--provider "$PROVIDER")
[[ -n "$HARDWARE_CONFIG" ]] && provider_args+=(--hardware "$HARDWARE_CONFIG")

# Catalog rename scenarios need one suffix across preflight and execution.
# A hardware scenario list can include resilience files under any suite label.
if [[ ( "$suite" == resilience* || "$HARDWARE_BATCH" == 1 ) &&
      -z "${ULAB_RESILIENCE_NAME_SUFFIX:-}" ]]; then
    name_timestamp="$(date -u +%Y%m%dt%H%M%Sz)"
    export ULAB_RESILIENCE_NAME_SUFFIX="${name_timestamp}-$$-$RANDOM"
fi

if [[ "$RUN_MODE" != local && "$RUN_MODE" != aws ]]; then
    printf 'error: --mode must be local or aws\n' >&2
    exit 2
fi
if [[ ! "$AWS_WORKERS" =~ ^[1-9][0-9]*$ ]] || ((${#AWS_WORKERS} > 3)) || ((AWS_WORKERS > 100)); then
    printf 'error: --workers must be between 1 and 100\n' >&2
    exit 2
fi
if [[ "$RUN_MODE" == local ]] && ((AWS_WORKERS_SET)) ||
   { [[ "$RUN_MODE" == local ]] && [[ -n "$AWS_RESUME$AWS_CLEANUP" ]]; }; then
    printf 'error: --workers, --resume and --cleanup require --mode aws\n' >&2
    exit 2
fi
AWS_HELPER="$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)/runner/controller.py"
if [[ "$suite" == webapp && "$RUN_MODE" != local ]]; then
    printf 'error: webapp batches currently support --mode local only\n' >&2
    exit 2
fi
metrics_args=()
((COLLECT_METRICS)) && metrics_args+=(--metrics)
((OPEN_DASHBOARD)) && metrics_args+=(--dashboard)
if [[ -n "$AWS_RESUME$AWS_CLEANUP" ]]; then
    if [[ -n "$AWS_RESUME" && -n "$AWS_CLEANUP" ]] || ((LIST_ONLY || PREPARE_ONLY)) ||
       ((${#requested_selectors[@]})) || [[ -n "$SCENARIO_LIST_FILE" ]]; then
        printf 'error: resume/cleanup cannot be combined with selection, list or preparation\n' >&2
        exit 2
    fi
    if [[ -n "$AWS_RESUME" ]]; then
        exec python3 "$AWS_HELPER" resume --batch-dir "$AWS_RESUME" "${metrics_args[@]}"
    else
        exec python3 "$AWS_HELPER" cleanup --batch-dir "$AWS_CLEANUP" "${metrics_args[@]}"
    fi
fi

if [[ "$FACTORY_NODE_TARGET" != "auto" &&
      ! "$FACTORY_NODE_TARGET" =~ ^[0-9]+$ ]]; then
    printf 'error: --factory-nodes must be auto or a non-negative integer\n' >&2
    exit 2
fi
if (( ! HARDWARE_BATCH )) && [[ ! "$FACTORY_HEADROOM_PERCENT" =~ ^[0-9]+$ ]]; then
    printf 'error: ULAB_FACTORY_HEADROOM_PERCENT must be a non-negative integer\n' >&2
    exit 2
fi
if [[ ! -d "$SCENARIO_ROOT" ]]; then
    printf 'error: scenario root does not exist: %s\n' "$SCENARIO_ROOT" >&2
    exit 2
fi
SCENARIO_ROOT_ABS="$(CDPATH= cd -- "$SCENARIO_ROOT" && pwd)"

categories=()
selected_scenarios=()
selected_selectors=()

add_scenario() {
    local scenario="$1"

    if [[ -z "${seen_scenarios[$scenario]+x}" ]]; then
        selected_scenarios+=("$scenario")
        seen_scenarios[$scenario]=1
    fi
}

add_category_for_scenario() {
    local scenario="$1"
    local scenario_abs relative category

    scenario_abs="$(readlink -f -- "$scenario")"
    relative="${scenario_abs#${SCENARIO_ROOT_ABS%/}/}"
    category="${relative%%/*}"
    [[ "$relative" == */* ]] || category="_root"
    if [[ -n "$category" && -z "${seen_categories[$category]+x}" ]]; then
        categories+=("$category")
        seen_categories[$category]=1
    fi
}

declare -A seen_scenarios=()
declare -A seen_categories=()

if [[ -n "$SCENARIO_LIST_FILE" ]]; then
    if ((${#requested_selectors[@]} > 0)); then
        printf 'error: selectors cannot be combined with --scenario-list\n' >&2
        exit 2
    fi
    if [[ ! -r "$SCENARIO_LIST_FILE" ]]; then
        printf 'error: scenario list is not readable: %s\n' \
            "$SCENARIO_LIST_FILE" >&2
        exit 2
    fi

    while IFS= read -r scenario || [[ -n "$scenario" ]]; do
        scenario="${scenario%%#*}"
        scenario="$(sed 's/^[[:space:]]*//;s/[[:space:]]*$//' <<<"$scenario")"
        [[ -n "$scenario" ]] || continue
        if [[ "$scenario" != /* ]]; then
            scenario="$(pwd)/$scenario"
        fi
        if [[ ! -f "$scenario" || ! "$scenario" =~ \.ya?ml$ ]]; then
            printf 'error: invalid scenario in %s: %s\n' \
                "$SCENARIO_LIST_FILE" "$scenario" >&2
            exit 2
        fi
        add_scenario "$scenario"
    done <"$SCENARIO_LIST_FILE"

    selected_selectors+=("scenario-list:$SCENARIO_LIST_FILE")
else
    selectors=()
    if ((${#requested_selectors[@]} == 0)); then
        selectors=("all")
    else
        selectors=("${requested_selectors[@]}")
    fi

    for selector in "${selectors[@]}"; do
        if [[ "$selector" == "all" ]]; then
            selected_selectors=("all")
            selected_scenarios=()
            seen_scenarios=()
            while IFS= read -r -d '' scenario; do
                # Faults on real boards always need an explicit selection.
                if [[ $scenario == */resilience/recovery/* ]]; then
                    continue
                fi
                add_scenario "$scenario"
            done < <(
                find "$SCENARIO_ROOT" -type f \
                    \( -name '*.yaml' -o -name '*.yml' \) \
                    -print0 | sort -z
            )
            break
        fi

        # Selectors are always relative to SCENARIO_ROOT. Reject path traversal
        # rather than allowing a selector to escape the P0 tree.
        selector="${selector#./}"
        if [[ -z "$selector" || "$selector" == /* ||
              "$selector" == ".." || "$selector" == ../* ||
              "$selector" == */../* || "$selector" == */.. ]]; then
            printf 'error: invalid P0 selector: %s\n' "$selector" >&2
            exit 2
        fi

        target="${SCENARIO_ROOT%/}/$selector"
        if [[ -d "$target" ]]; then
            selected_selectors+=("$selector")
            while IFS= read -r -d '' scenario; do
                add_scenario "$scenario"
            done < <(
                find "$target" -type f \
                    \( -name '*.yaml' -o -name '*.yml' \) \
                    -print0 | sort -z
            )
        elif [[ -f "$target" && "$target" =~ \.ya?ml$ ]]; then
            selected_selectors+=("$selector")
            add_scenario "$target"
        else
            printf 'error: unknown or missing P0 selector: %s\n' \
                "$selector" >&2
            exit 2
        fi
    done
fi

# Derive top-level categories from the final de-duplicated scenario set.
for scenario in "${selected_scenarios[@]}"; do
    add_category_for_scenario "$scenario"
done

if ((${#selected_scenarios[@]} == 0)); then
    printf 'error: no scenario YAML files selected\n' >&2
    exit 2
fi

list_scenarios() {
    python3 - "$SCENARIO_ROOT" "${selected_scenarios[@]}" <<'PY'
import collections
import pathlib
import sys

root = pathlib.Path(sys.argv[1]).resolve()
counts = collections.Counter()

for value in sys.argv[2:]:
    path = pathlib.Path(value)
    status = "active"
    name = ""
    try:
        with path.open(encoding="utf-8") as stream:
            for raw in stream:
                line = raw.split("#", 1)[0].rstrip()
                if not line or line[0].isspace() or ":" not in line:
                    continue
                key, value = line.split(":", 1)
                key = key.strip()
                value = value.strip().strip("\"'")
                if key == "name":
                    name = value
                elif key == "status":
                    status = value or status
                if name and status != "active":
                    # We have both values needed for the common non-active case.
                    pass
    except OSError as exc:
        print(f"error\t{path}\t{exc}")
        counts["error"] += 1
        continue

    try:
        relative = path.resolve().relative_to(root)
    except ValueError:
        relative = path
    category = relative.parts[0] if len(relative.parts) > 1 else "_root"
    counts[status] += 1
    print(f"{status:<7}  {category:<16}  {relative}  {name}")

print("-" * 96)
print(
    "total={} active={} xfail={} wip={} skip={} error={}".format(
        sum(counts.values()),
        counts["active"],
        counts["xfail"],
        counts["wip"],
        counts["skip"],
        counts["error"],
    )
)
PY
}

if ((LIST_ONLY)); then
    printf '%s selectors:' "${suite^^}"
    printf ' %s' "${selected_selectors[@]}"
    printf '\n%s categories:' "${suite^^}"
    printf ' %s' "${categories[@]}"
    printf '\n\n'
    list_scenarios
    exit 0
fi

for scenario in "${selected_scenarios[@]}"; do
    if [[ $scenario == */resilience/recovery/* ]] && (( ! HARDWARE_BATCH ))
    then
        echo "recovery scenarios require --hardware and a bench adapter" >&2
        exit 2
    fi
    [[ $RUN_MODE == local ]] || continue
    if [[ $scenario == */software-update/tc-064-* ]]; then
        require_env ULAB_SOFTWARE_NEXT_VERSION || exit 2
    fi
    if [[ $scenario == */software-update/software-update-controller-failure-* ]]
    then
        require_env ULAB_SOFTWARE_BAD_VERSION || exit 2
    fi
done

if [[ "$RUN_MODE" == aws ]]; then
    # Select once here. Workers call this same script with an exact list in local mode.
    aws_args=(launch --suite "$suite" --workers "$AWS_WORKERS" --config "$AWS_CONFIG"
        --lab-dir "$(pwd)" --repo "$UKAMA_REPO" --lab-bin "$LAB_BIN"
        --scenario-root "$SCENARIO_ROOT" --out "$P0_RUNS_DIR"
        --factory-nodes "$FACTORY_NODE_TARGET" --batch-id "$BATCH_ID_OVERRIDE")
    aws_args+=("${metrics_args[@]}")
    ((FAIL_FAST)) && aws_args+=(--fail-fast)
    ((PREPARE_ONLY)) && aws_args+=(--prepare-only)
    export UKAMA_LAB_BFF="$BFF_GRAPHQL_URL" UKAMA_LAB_WAREHOUSE_URL="$WAREHOUSE_URL"
    export UKAMA_LAB_FACTORY_URL="$FACTORY_URL_FOR_LAB" UKAMA_LAB_SIM_TYPE="$SIM_TYPE"
    printf '%s\0' "${selected_scenarios[@]}" | python3 "$AWS_HELPER" "${aws_args[@]}"
    exit "${PIPESTATUS[1]}"
fi

if ((HARDWARE_BATCH)); then
    if [[ ! -x "$LAB_BIN" ]]; then
        printf 'error: ukama-lab is not executable: %s\n' "$LAB_BIN" >&2
        exit 2
    fi
    if [[ ! -f "$HARDWARE_CONFIG" || ! -r "$HARDWARE_CONFIG" ]]; then
        printf 'error: hardware inventory is not readable: %s\n' "$HARDWARE_CONFIG" >&2
        exit 2
    fi
    printf '\n== Hardware preflight (offline) ==\n'
    preflight_failed=0
    for scenario in "${selected_scenarios[@]}"; do
        printf 'checking: %s\n' "$scenario"
        # Use the native parser/capability checks. Do not print SIM inventory,
        # create run directories, generate factory nodes, or contact the rack.
        if ! "$LAB_BIN" preflight "$scenario" "${provider_args[@]}" >/dev/null; then
            printf 'error: hardware preflight failed: %s\n' "$scenario" >&2
            preflight_failed=1
        fi
    done
    if ((preflight_failed)); then
        printf 'error: no scenarios executed; fix the selected batch or inventory\n' >&2
        exit 2
    fi
    printf 'hardware preflight passed: %s scenario(s)\n' "${#selected_scenarios[@]}"
    ((PREFLIGHT_ONLY)) && exit 0
fi

require_env UKAMA_IDENTIFIER || exit 2
require_env UKAMA_PASSWORD || exit 2
require_env PAUTH_URL || exit 2
require_env BFF_BASE_URL || exit 2

if [[ ! -x "$LAB_BIN" ]]; then
    printf 'error: ukama-lab is not executable: %s\n' "$LAB_BIN" >&2
    exit 2
fi
if (( ! HARDWARE_BATCH )) && [[ ! -d "$UKAMA_REPO" ]]; then
    printf 'error: Ukama repository does not exist: %s\n' "$UKAMA_REPO" >&2
    exit 2
fi

if [[ -n "$BATCH_ID_OVERRIDE" ]]; then
    if [[ ! "$BATCH_ID_OVERRIDE" =~ ^[A-Za-z0-9._-]+$ ]]; then
        printf 'error: invalid --batch-id: %s\n' "$BATCH_ID_OVERRIDE" >&2
        exit 2
    fi
    BATCH_STAMP="$BATCH_ID_OVERRIDE"
else
    BATCH_STAMP="$(date -u +%Y%m%dt%H%M%Sz)"
fi
BATCH_DIR="${P0_RUNS_DIR%/}/${BATCH_STAMP}"
RUNS_DIR="${BATCH_DIR}/runs"
LOGS_DIR="${BATCH_DIR}/logs"
SUMMARY_TSV="${BATCH_DIR}/scenarios.tsv"

if ((HARDWARE_BATCH)); then
    mkdir -p -- "$P0_RUNS_DIR" || exit 2
    if ! mkdir -- "$BATCH_DIR"; then
        printf 'error: hardware batch requires a new directory: %s\n' "$BATCH_DIR" >&2
        exit 2
    fi
elif [[ "$suite" == webapp && -e "$BATCH_DIR" ]]; then
    printf 'error: webapp batch directory already exists: %s\n' "$BATCH_DIR" >&2
    exit 2
fi
mkdir -p "$RUNS_DIR" "$LOGS_DIR"
printf 'category\tscenario\trun_id\texit_code\treport\tlog\n' \
    >"$SUMMARY_TSV"

factory_scenario_plan() {
    python3 - "$@" <<'PY'
import sys


def scenario_values(path):
    status = "active"
    networks = 0
    sites_per_network = 0
    nodes = {"tower": 0, "amplifier": 0, "controller": 0}
    section = ""
    in_nodes = False

    with open(path, encoding="utf-8") as stream:
        for raw in stream:
            line = raw.split("#", 1)[0].rstrip()
            if not line.strip() or ":" not in line:
                continue

            indent = len(line) - len(line.lstrip(" "))
            key, value = line.strip().split(":", 1)
            key = key.strip()
            value = value.strip().strip("\"'")

            if indent == 0:
                section = key if not value else ""
                in_nodes = False
                if key == "status" and value:
                    status = value
                continue

            if section != "world":
                continue

            if indent == 2:
                in_nodes = key == "nodes_per_site"
                if key == "networks" and value:
                    networks = int(value)
                elif key == "sites_per_network" and value:
                    sites_per_network = int(value)
                continue

            if in_nodes and indent == 4 and key in nodes and value:
                nodes[key] = int(value)

    return status, networks, sites_per_network, nodes


required = 0
runnable = 0
ignored = 0
for scenario in sys.argv[1:]:
    try:
        status, networks, sites, nodes = scenario_values(scenario)
    except (OSError, ValueError) as exc:
        print(
            f"error: cannot calculate factory nodes for {scenario}: {exc}",
            file=sys.stderr,
        )
        sys.exit(2)

    if status not in {"active", "xfail"}:
        ignored += 1
        continue

    runnable += 1
    bundles_per_site = max(nodes.values())
    required += networks * sites * bundles_per_site

print(required, runnable, ignored)
PY
}

factory_available_bundles() {
    local response
    local rc

    response="$(mktemp)" || return 1
    if ! curl -fsS \
        -H 'accept: application/json' \
        "${FACTORY_SEED_URL%/}/v1/nodefactory/nodes?isProvisioned=false" \
        -o "$response"; then
        rm -f "$response"
        return 1
    fi

    python3 - "$response" <<'PY'
import json
import sys


def find_list(value):
    if isinstance(value, list):
        return value
    if isinstance(value, dict):
        for key in (
            "nodes",
            "Nodes",
            "data",
            "Data",
            "items",
            "Items",
            "results",
            "Results",
        ):
            if key in value:
                result = find_list(value[key])
                if result is not None:
                    return result
    return None


def get(record, *keys):
    for key in keys:
        if isinstance(record, dict) and record.get(key) not in (None, ""):
            return record[key]
    return ""


def node_type(value, node_id):
    value = str(value).lower()
    node_id = str(node_id).lower()
    if value in {"tnode", "tower", "tower_node"} or "-tnode-" in node_id:
        return "tnode"
    if value in {"cnode", "controller", "controller_node"} or "-cnode-" in node_id:
        return "cnode"
    if value in {"anode", "amplifier", "access", "amplifier_node"} or "-anode-" in node_id:
        return "anode"
    return value


with open(sys.argv[1], encoding="utf-8") as stream:
    data = json.load(stream)

nodes = find_list(data)
if nodes is None:
    print("error: factory response does not contain a node list", file=sys.stderr)
    sys.exit(2)

by_id = {}
tnodes = []
for record in nodes:
    node_id = str(get(record, "id", "Id", "nodeId", "NodeId", "node_id"))
    if not node_id:
        continue
    kind = node_type(
        get(record, "type", "Type", "nodeType", "NodeType", "node_type"),
        node_id,
    )
    by_id[node_id] = kind
    if kind == "tnode":
        tnodes.append(node_id)

complete = 0
for tower_id in tnodes:
    controller_id = tower_id.replace("-tnode-", "-cnode-")
    amplifier_id = tower_id.replace("-tnode-", "-anode-")
    if by_id.get(controller_id) == "cnode" and by_id.get(amplifier_id) == "anode":
        complete += 1

print(complete)
PY
    rc=$?
    rm -f "$response"
    return "$rc"
}

if [[ "$FACTORY_NODE_TARGET" != "0" ]]; then
    if ! command -v curl >/dev/null 2>&1; then
        printf 'error: curl is required for factory preparation\n' >&2
        exit 2
    fi

    if ! read -r required_bundles runnable_scenarios ignored_scenarios < <(
        factory_scenario_plan "${selected_scenarios[@]}"
    ); then
        printf 'error: unable to calculate the factory requirement\n' >&2
        exit 2
    fi

    if [[ "$FACTORY_NODE_TARGET" == "auto" ]]; then
        if ((required_bundles > 0)); then
            headroom=$(((required_bundles * FACTORY_HEADROOM_PERCENT + 99) / 100))
            if ((headroom < 2)); then
                headroom=2
            fi
            target_bundles=$((required_bundles + headroom))
        else
            headroom=0
            target_bundles=0
        fi
    else
        headroom=0
        target_bundles=$FACTORY_NODE_TARGET
        if ((target_bundles < required_bundles)); then
            target_bundles=$required_bundles
        fi
    fi

    printf '\n== Factory preparation ==\n'
    printf 'selected=%s runnable=%s ignored=%s required=%s headroom=%s target=%s\n' \
        "${#selected_scenarios[@]}" "$runnable_scenarios" \
        "$ignored_scenarios" "$required_bundles" "$headroom" \
        "$target_bundles"

    if ((target_bundles > 0)); then
        if ! available_bundles="$(factory_available_bundles)"; then
            printf 'error: failed to query available factory bundles\n' >&2
            exit 1
        fi
        printf 'available=%s\n' "$available_bundles"

        if ((available_bundles < target_bundles)); then
            deficit=$((target_bundles - available_bundles))
            FACTORY_NODE_SCRIPT="${FACTORY_NODE_SCRIPT:-./generate-factory-nodes.sh}"
            if [[ ! -x "$FACTORY_NODE_SCRIPT" &&
                  -x ./scripts/generate-factory-nodes.sh ]]; then
                FACTORY_NODE_SCRIPT=./scripts/generate-factory-nodes.sh
            fi
            if [[ ! -x "$FACTORY_NODE_SCRIPT" ]]; then
                printf 'error: factory node generator is not executable\n' >&2
                exit 2
            fi

            printf 'generating=%s complete node bundles\n' "$deficit"
            if ! PROVISION=false \
                 ALLOCATE=false \
                 FACTORY_URL="$FACTORY_SEED_URL" \
                 OUT="${BATCH_DIR}/generated-factory-nodes.csv" \
                 "$FACTORY_NODE_SCRIPT" "$deficit"; then
                printf 'error: factory node generation failed\n' >&2
                exit 1
            fi

            if ! available_bundles="$(factory_available_bundles)"; then
                printf 'error: failed to verify factory bundles\n' >&2
                exit 1
            fi
            if ((available_bundles < target_bundles)); then
                printf 'error: factory has %s bundles after generation; need %s\n' \
                    "$available_bundles" "$target_bundles" >&2
                exit 1
            fi
            printf 'available_after_generation=%s\n' "$available_bundles"
        else
            printf 'factory pool already satisfies the target\n'
        fi
    else
        printf 'no runnable scenarios require factory bundles\n'
    fi
fi

if ((PREPARE_ONLY)); then
    printf 'factory preparation complete; no scenarios executed\n'
    exit 0
fi

if [[ "$suite" == webapp ]]; then
    WEBAPP_UTILS="$(dirname -- "$AWS_HELPER")/../webapp"
    source "$WEBAPP_UTILS/setup.sh"
    webapp_setup || exit 2
    export ULAB_WEBAPP_BASE_URL="${ULAB_WEBAPP_BASE_URL:-https://app.udev.ukama.com}"
    export ULAB_WEBAPP_BROWSER="${ULAB_WEBAPP_BROWSER:-chromium}"
    export ULAB_WEBAPP_HEADLESS="${ULAB_WEBAPP_HEADLESS:-true}"
    WEBAPP_AUTH_DIR="$(mktemp -d "${TMPDIR:-/tmp}/ukama-lab-webapp-auth.XXXXXX")" || exit 2
    trap 'rm -rf -- "$WEBAPP_AUTH_DIR"' EXIT
    export ULAB_WEBAPP_BATCH_AUTH_STATE="$WEBAPP_AUTH_DIR/owner.json"
    "$WEBAPP_NODE" adapters/webapp/dist/cli.js auth --automatic \
        --base-url "$ULAB_WEBAPP_BASE_URL" --browser "$ULAB_WEBAPP_BROWSER" \
        --out "$ULAB_WEBAPP_BATCH_AUTH_STATE" \
        --metadata "$WEBAPP_AUTH_DIR/profile.json" || exit 2
    export ULAB_AUTH_OWNER_STATE="${ULAB_AUTH_OWNER_STATE:-$ULAB_WEBAPP_BATCH_AUTH_STATE}"
    if [[ -z "${ULAB_WEBAPP_AUTH_ORIGIN:-}" ]]; then
        ULAB_WEBAPP_AUTH_ORIGIN="$(python3 -c \
            'import json,sys; print(json.load(open(sys.argv[1]))["auth_origin"])' \
            "$WEBAPP_AUTH_DIR/profile.json")" || exit 2
        export ULAB_WEBAPP_AUTH_ORIGIN
    fi
    mkdir -p "$BATCH_DIR/scenarios"
fi

common_args=(
    --sim-type "$SIM_TYPE"
    --warehouse-url "$WAREHOUSE_URL"
    --factory-url "$FACTORY_URL_FOR_LAB"
    --bff "$BFF_GRAPHQL_URL"
    --out "$RUNS_DIR"
    --verbose
)
if (( ! HARDWARE_BATCH )); then
    common_args+=(--repo "$UKAMA_REPO")
fi
common_args+=("${provider_args[@]}")

if [[ -n "${UKAMA_LAB_ASR_URL:-}" ]]; then
    common_args+=(--asr-url "$UKAMA_LAB_ASR_URL")
fi

write_status() {
    local state="$1"
    local current="${2:--}"
    local message="${3:-}"

    [[ -n "$STATUS_FILE" ]] || return 0
    mkdir -p "$(dirname -- "$STATUS_FILE")"
    {
        printf 'state\t%s\n' "$state"
        printf 'total\t%s\n' "${#selected_scenarios[@]}"
        printf 'completed\t%s\n' "$completed_count"
        printf 'passed\t%s\n' "$passed_count"
        printf 'failed\t%s\n' "$failed_count"
        printf 'skipped\t%s\n' "$skipped_count"
        printf 'current\t%s\n' "$current"
        printf 'message\t%s\n' "$message"
        printf 'started_at\t%s\n' "$STATUS_STARTED_AT"
        printf 'updated_at\t%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    } >"$STATUS_FILE.tmp"
    mv "$STATUS_FILE.tmp" "$STATUS_FILE"
}

scenario_outcome() {
    local report_path="$1"
    local rc="$2"

    python3 - "$report_path" "$rc" <<'PY_STATUS'
import json
import pathlib
import sys

path = pathlib.Path(sys.argv[1])
rc = int(sys.argv[2])
report = {}
if path.is_file():
    try:
        report = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError):
        pass
status = report.get("status", "")
if rc == 0 and status in {"wip", "skip"}:
    print("SKIP")
elif rc == 0 and report.get("passed") is True:
    print("PASS")
else:
    print("FAIL")
PY_STATUS
}

# Resolve before validate parses ${ULAB_SOFTWARE_CURRENT_VERSION}. A child
# build script cannot export a value back into this runner's environment.
if (( ! HARDWARE_BATCH )); then
    software_version_file="$BATCH_DIR/software-version.json"
    version_helper_dir="$(dirname -- "$AWS_HELPER")"
    version_lab_dir="$(CDPATH= cd -- "$version_helper_dir/../.." && pwd)"
    python3 "$version_helper_dir/software_version.py" \
        --lab-dir "$version_lab_dir" \
        --repo "$UKAMA_REPO" --output "$software_version_file" \
        "${selected_scenarios[@]}" || exit 2
    if [[ -f "$software_version_file" ]]; then
        software_current="$(python3 - "$software_version_file" <<'PY_VERSION'
import json
import sys
with open(sys.argv[1]) as stream:
    print(json.load(stream)["version"])
PY_VERSION
        )" || exit 2
        export ULAB_SOFTWARE_CURRENT_VERSION="$software_current"
    fi
fi

printf '\n============================================================\n'
printf '%s batch: %s\n' "${suite^^}" "$BATCH_STAMP"
printf 'Selectors (%s):' "${#selected_selectors[@]}"
printf ' %s' "${selected_selectors[@]}"
printf '\nCategories (%s):' "${#categories[@]}"
printf ' %s' "${categories[@]}"
printf '\nScenarios selected: %s\n' "${#selected_scenarios[@]}"
((HARDWARE_BATCH)) && printf 'Provider: hardware (one rack, sequential scenarios)\n'
printf '============================================================\n'

batch_failed=0
completed_count=0
passed_count=0
failed_count=0
skipped_count=0
STATUS_STARTED_AT="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
write_status RUNNING - 'starting batch'
if ((COLLECT_METRICS)); then
    python3 "$(dirname -- "$AWS_HELPER")/cluster_metrics.py" start \
        "$BATCH_DIR" --suite "$suite" --binary "$LAB_BIN" \
        --scenarios "${selected_scenarios[@]}" || true
fi

runner_hook_failed=0
for scenario in "${selected_scenarios[@]}"; do
    # The worker sets this internal hook. Ordinary local runs never invoke it.
    if [[ -n "${ULAB_RUNNER_HOOK:-}" ]]; then
        "$ULAB_RUNNER_HOOK" before
        hook_rc=$?
        if ((hook_rc == 10)); then
            break
        elif ((hook_rc != 0)); then
            runner_hook_failed=1
            break
        fi
    fi
    scenario_abs="$(readlink -f -- "$scenario")"
    relative="${scenario_abs#${SCENARIO_ROOT_ABS%/}/}"
    category="${relative%%/*}"
    [[ "$relative" == */* ]] || category="_root"
    slug="${relative%.yaml}"
    slug="${slug%.yml}"
    slug="${slug//\//-}"
    slug="${slug,,}"
    slug="${slug//[^a-z0-9-]/-}"
    run_id="p0-${BATCH_STAMP}-${slug}"
    scenario_input="$scenario"
    if ((HARDWARE_BATCH)); then
        # Long or equivalent sanitized scenario paths must not reuse a run ID.
        hardware_batch_hash="$(printf '%s' "$BATCH_STAMP" | sha256sum)"
        run_id="hw-${hardware_batch_hash:0:16}-${completed_count}"
    fi
    if [[ "$suite" == webapp ]]; then
        webapp_batch_hash="$(printf '%s' "$BATCH_STAMP" | sha256sum)"
        run_id="web-${webapp_batch_hash:0:16}-${completed_count}"
        scenario_input="$BATCH_DIR/scenarios/$run_id.yaml"
        python3 "$WEBAPP_UTILS/profile.py" "$scenario" "$scenario_input"
        profile_rc=$?
    else
        profile_rc=0
    fi
    report_path="${RUNS_DIR}/${run_id}/report.json"
    log_path="${LOGS_DIR}/${slug}.log"
    ((HARDWARE_BATCH)) && log_path="${LOGS_DIR}/${run_id}.log"

    write_status RUNNING "$relative" 'scenario started'
    printf '\n-- Running: %s --\n' "$relative"
    if ((profile_rc == 0)); then
        "$LAB_BIN" validate "$scenario_input" \
            "${common_args[@]}" \
            --run-id "$run_id" 2>&1 | tee "$log_path"
        rc=${PIPESTATUS[0]}
    else
        printf 'error: cannot prepare webapp profile for %s\n' "$relative" | tee "$log_path"
        rc=2
    fi

    printf '%s\t%s\t%s\t%s\t%s\t%s\n' \
        "$category" "$relative" "$run_id" "$rc" \
        "$report_path" "$log_path" >>"$SUMMARY_TSV"

    outcome="$(scenario_outcome "$report_path" "$rc")"
    completed_count=$((completed_count + 1))
    case "$outcome" in
        PASS) passed_count=$((passed_count + 1)) ;;
        SKIP) skipped_count=$((skipped_count + 1)) ;;
        *)
            failed_count=$((failed_count + 1))
            batch_failed=1
            ;;
    esac
    write_status RUNNING - "last=$outcome $relative"

    if [[ -n "${ULAB_RUNNER_HOOK:-}" ]]; then
        "$ULAB_RUNNER_HOOK" after "$rc"
        if (($? != 0)); then
            runner_hook_failed=1
            break
        fi
    fi

    if ((rc != 0 && FAIL_FAST)); then
        printf 'stopping after failed scenario (--fail-fast): %s\n' \
            "$relative" >&2
        break
    fi
done

write_status FINALIZING - 'building batch report'

python3 - "$SUMMARY_TSV" "$BATCH_DIR" "$(dirname -- "$AWS_HELPER")" "$suite" "$HARDWARE_BATCH" <<'PY'
import csv
import json
import sys
from collections import Counter
from pathlib import Path

summary_path = Path(sys.argv[1])
batch_dir = Path(sys.argv[2])
sys.path.insert(0, sys.argv[3])
from batch_summary import format_summary, summarize

results = []

with summary_path.open(newline="", encoding="utf-8") as stream:
    for row in csv.DictReader(stream, delimiter="\t"):
        exit_code = int(row["exit_code"])
        report_path = Path(row["report"])
        report = None
        report_error = ""

        if report_path.is_file():
            try:
                report = json.loads(report_path.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError) as exc:
                report_error = str(exc)

        scenario_status = report.get("status", "") if report else ""
        if scenario_status in {"wip", "skip"} and exit_code == 0:
            outcome = "SKIP"
        elif exit_code == 0 and report and report.get("passed") is True:
            outcome = "PASS"
        else:
            outcome = "FAIL"

        results.append(
            {
                "category": row["category"],
                "scenario": row["scenario"],
                "run_id": row["run_id"],
                "outcome": outcome,
                "scenario_status": scenario_status,
                "exit_code": exit_code,
                "duration_sec": report.get("duration_sec", 0) if report else 0,
                "events": report.get("events", {}) if report else {},
                "checks": report.get("checks", {}) if report else {},
                "cleanup": report.get("cleanup", "unknown") if report else "unknown",
                "report": row["report"],
                "log": row["log"],
                "report_error": report_error,
            }
        )

counts = Counter(item["outcome"] for item in results)
payload = {
    "total": len(results),
    "passed": counts["PASS"],
    "failed": counts["FAIL"],
    "skipped": counts["SKIP"],
    "duration_sec": sum(item["duration_sec"] for item in results),
    "results": results,
}
payload.update(summarize(results))
if sys.argv[5] == "1":
    payload["provider"] = "hardware"
category_summary = format_summary(payload, sys.argv[4])

json_path = batch_dir / "batch-report.json"
text_path = batch_dir / "batch-report.txt"
json_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")

lines = [
    f"{sys.argv[4].upper()} scenario batch report",
    "",
    f"total={payload['total']} pass={payload['passed']} "
    f"fail={payload['failed']} skip={payload['skipped']} "
    f"duration_sec={payload['duration_sec']}",
    "",
]
for item in results:
    lines.append(
        f"{item['outcome']:<4}  {item['category']:<18}  "
        f"{item['scenario']}  ({item['duration_sec']}s)"
    )
lines += ["", category_summary]
text_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

print("\n============================================================")
print(f"{sys.argv[4].upper()} batch summary")
print("============================================================")
print(f"{'RESULT':<7} {'CATEGORY':<19} SCENARIO")
for item in results:
    print(f"{item['outcome']:<7} {item['category']:<19} {item['scenario']}")
print("------------------------------------------------------------")
print(
    f"total={payload['total']} pass={payload['passed']} "
    f"fail={payload['failed']} skip={payload['skipped']} "
    f"duration_sec={payload['duration_sec']}"
)
print(f"text report: {text_path}")
print(f"json report: {json_path}")
print("\n" + category_summary)

sys.exit(1 if payload["failed"] else 0)
PY
report_rc=$?
write_status DONE - "batch_report_exit_code=$report_rc"
if ((COLLECT_METRICS)); then
    metrics_finish=(collect "$BATCH_DIR" --wait)
    ((OPEN_DASHBOARD)) && metrics_finish+=(--dashboard)
    ((runner_hook_failed)) && metrics_finish+=(--partial)
    python3 "$(dirname -- "$AWS_HELPER")/cluster_metrics.py" \
        "${metrics_finish[@]}" || true
fi
if ((runner_hook_failed)); then
    exit 70
fi
exit "$report_rc"
