#!/usr/bin/env python3
"""Check the ordinary pull request runner budget across workflow files."""

from pathlib import Path
import sys

import yaml


PR_EVENTS = {"pull_request", "pull_request_target"}
EXTENDED_CONDITION = "github.event_name == 'schedule' || github.event_name == 'workflow_dispatch'"
MAX_PR_RUNNERS = 8


def runner_jobs(path):
    with path.open() as stream:
        workflow = yaml.load(stream, Loader=yaml.BaseLoader)
    events = workflow.get("on", {})
    if isinstance(events, str):
        events = [events]
    counts = []
    for event in sorted(PR_EVENTS.intersection(events)):
        counts.extend((event, job, count) for job, count in event_runner_jobs(path, workflow, event))
    return counts


def event_runner_jobs(path, workflow, event):
    for name, job in workflow["jobs"].items():
        condition = job.get("if", "").removeprefix("${{").removesuffix("}}").strip()
        if condition in (EXTENDED_CONDITION, f"github.event_name != '{event}'"):
            continue
        if "runs-on" not in job:
            raise ValueError(f"{path}: cannot count the runners for {name}")
        matrix = job.get("strategy", {}).get("matrix")
        if matrix is None:
            yield name, 1
            continue
        if not isinstance(matrix, dict) or set(matrix) != {"include"} or not isinstance(matrix["include"], list):
            raise ValueError(f"{path}: {name} needs an expanded PR runner count")
        yield name, len(matrix["include"])


def main():
    total = 0
    for path in sorted(Path(".github/workflows").glob("*.y*ml")):
        for event, job, count in runner_jobs(path):
            print(f"{path.name} / {event} / {job}: {count}")
            total += count
    print(f"Ordinary PR runners: {total} (maximum {MAX_PR_RUNNERS})")
    return total > MAX_PR_RUNNERS


if __name__ == "__main__":
    try:
        sys.exit(main())
    except ValueError as exc:
        sys.exit(str(exc))
