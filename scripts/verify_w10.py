#!/usr/bin/env python3
"""Validate W10 benchmark artifacts and print their Markdown tables."""

import argparse
import csv
import math
import statistics
from collections import defaultdict
from pathlib import Path


WORKLOAD = dict(seed="724", samples="1000000", batch="500",
                warmup_samples="50000", rounds="3", queries_per_kind="100")
COUNTS = {"commit": 2000, "single": 100, "multi": 100}
ROUNDS = {1, 2, 3}
ENV_KEYS = ("os", "kernel", "arch", "logical_cpus", "filesystem", "build",
            "compiler", "qt")
PERCENTILES = {"commit_p95_ms": ("commit", 95),
               "single_p50_ms": ("single", 50), "single_p95_ms": ("single", 95),
               "multi_p50_ms": ("multi", 50), "multi_p95_ms": ("multi", 95)}
METRICS = ("write_ms", "points_per_s", *PERCENTILES, "reopen_ms", "db_bytes",
           "wal_bytes", "aux_bytes", "bytes_per_point", "peak_rss_mib")
QUEUE_METRIC = "acquisition_to_commit_p95_ms"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_csv(path, fields):
    with path.open(encoding="utf-8-sig", newline="") as source:
        reader = csv.DictReader(source)
        require(reader.fieldnames == list(fields), f"{path}: unexpected CSV header")
        for row in reader:
            require(len(row) == len(fields) and all(row.values()),
                    f"{path}:{reader.line_num}: incomplete CSV row")
            yield row


def read_environment(path, filesystem, group):
    env = {}
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        key, sep, value = line.partition("=")
        require(sep and key and value and key not in env, f"{path}: invalid field {line!r}")
        env[key] = value
    expected = {**WORKLOAD, "build": "Release"}
    if group == "sqlite":
        expected.update(storage="sqlite", journal="WAL", synchronous="FULL")
        require(env.get("sqlite"), f"{path}: missing SQLite version")
    else:
        expected.update(storage="chunk", format="IMC1", block_size="256",
                        synchronous="QFile::flush")
    for key, value in expected.items():
        require(env.get(key) == value, f"{path}: expected {key}={value}")
    require(all(env.get(key) for key in (*ENV_KEYS, "utc")), f"{path}: missing environment fields")
    require(env["filesystem"].lower() == filesystem and int(env["logical_cpus"]) > 0,
            f"{path}: invalid filesystem or CPU count")
    return env


def nonnegative(value):
    number = float(value)
    require(math.isfinite(number) and number >= 0, f"invalid measurement {value!r}")
    return number


def read_benchmark(directory, group):
    timings = defaultdict(dict)
    for row in read_csv(directory / "timings.csv", ("round", "operation", "index", "elapsed_ms")):
        round_no, kind, index = int(row["round"]), row["operation"], int(row["index"])
        require(round_no in ROUNDS and kind in COUNTS and 1 <= index <= COUNTS[kind],
                f"{directory}: unexpected timing key {(round_no, kind, index)}")
        values = timings[round_no, kind]
        require(index not in values, f"{directory}: duplicate timing {(round_no, kind, index)}")
        values[index] = nonnegative(row["elapsed_ms"])
    for round_no in ROUNDS:
        for kind, count in COUNTS.items():
            require(len(timings[round_no, kind]) == count,
                    f"{directory}: wrong {kind} timing count in round {round_no}")

    summaries = {}
    workload_fields = ("samples", "batch", "queries_per_kind")
    for row in read_csv(directory / "summary.csv", ("round", *workload_fields, *METRICS, "verified")):
        round_no = int(row["round"])
        context = f"{directory}: round {round_no}"
        require(round_no in ROUNDS and round_no not in summaries, f"{context}: unexpected round")
        require(all(row[key] == WORKLOAD[key] for key in workload_fields) and
                row["verified"] == WORKLOAD["samples"], f"{context}: invalid counts")
        metrics = {key: nonnegative(row[key]) for key in METRICS}
        for key in ("db_bytes", "wal_bytes", "aux_bytes"):
            metrics[key] = int(row[key])
            require(metrics[key] >= 0, f"{context}: invalid {key}")
        require(metrics["db_bytes"] > 0 and metrics["peak_rss_mib"] > 0 and
                metrics["write_ms"] > 0, f"{context}: invalid file size, RSS or write time")
        if group != "sqlite":
            require(metrics["wal_bytes"] == 0, f"{context}: unexpected chunk WAL")
        sample_count = int(row["samples"])
        disk_bytes = sum(metrics[key] for key in ("db_bytes", "wal_bytes", "aux_bytes"))
        require(math.isclose(metrics["bytes_per_point"], disk_bytes / sample_count, rel_tol=1e-10),
                f"{context}: bytes per point disagrees with file sizes")
        require(math.isclose(metrics["points_per_s"], sample_count * 1000 / metrics["write_ms"],
                             rel_tol=1e-10), f"{context}: throughput disagrees with write time")
        commit_values = timings[round_no, "commit"].values()
        require(metrics["write_ms"] + len(commit_values) * 0.0000005 + 1e-6 >= sum(commit_values),
                f"{context}: write time is less than total commit time")
        for key, (kind, percent) in PERCENTILES.items():
            ordered = sorted(timings[round_no, kind].values())
            rank = (len(ordered) * percent + 99) // 100
            # Raw timings round to six decimal places in milliseconds.
            require(math.isclose(metrics[key], ordered[rank - 1], abs_tol=0.00000051, rel_tol=1e-10),
                    f"{context}: {key} disagrees with raw timings")
        summaries[round_no] = metrics

    require(set(summaries) == ROUNDS, f"{directory}: missing summary rounds")
    return {key: statistics.median(row[key] for row in summaries.values()) for key in METRICS}


def read_queue_benchmark(directory, backend):
    frames_per_round = 200
    points_per_frame = 16
    period_ms = 50
    timings = defaultdict(dict)
    for row in read_csv(directory / "timings.csv", ("round", "frame", "points", "collected_ms",
                                                   "committed_ms", "latency_ms")):
        round_no, frame = int(row["round"]), int(row["frame"])
        context = f"{directory}: round {round_no} frame {frame}"
        require(round_no in ROUNDS and 1 <= frame <= frames_per_round and
                frame not in timings[round_no], f"{context}: unexpected frame")
        require(int(row["points"]) == points_per_frame, f"{context}: wrong frame point count")
        collected = nonnegative(row["collected_ms"])
        committed = nonnegative(row["committed_ms"])
        latency = nonnegative(row["latency_ms"])
        # Each of the three timestamps is rounded independently to six decimal places.
        require(committed >= collected and
                math.isclose(committed - collected, latency, abs_tol=0.00000151, rel_tol=0),
                f"{context}: latency disagrees with collection and commit times")
        require(collected >= frame * period_ms - 0.00000051,
                f"{context}: frame collected before scheduled time")
        timings[round_no][frame] = (collected, latency)

    p95 = {}
    for row in read_csv(directory / "summary.csv", ("storage", "round", "frames", "committed_points",
                                                   "period_ms", "latency_p95_ms")):
        round_no = int(row["round"])
        context = f"{directory}: round {round_no}"
        require(round_no in ROUNDS and round_no not in p95, f"{context}: unexpected summary round")
        require(row["storage"] == backend and int(row["frames"]) == frames_per_round and
                int(row["committed_points"]) == frames_per_round * points_per_frame and
                int(row["period_ms"]) == period_ms, f"{context}: invalid summary workload")
        frames = sorted(timings[round_no].items())
        require(len(frames) == frames_per_round, f"{context}: missing frame timings")
        collection_times = [measurement[0] for _, measurement in frames]
        require(collection_times == sorted(collection_times), f"{context}: unordered collection times")
        latencies = sorted(measurement[1] for _, measurement in frames)
        rank = (frames_per_round * 95 + 99) // 100
        reported = nonnegative(row["latency_p95_ms"])
        require(math.isclose(reported, latencies[rank - 1], abs_tol=0.00000051, rel_tol=1e-10),
                f"{context}: latency P95 disagrees with raw timings")
        p95[round_no] = reported

    require(set(p95) == ROUNDS, f"{directory}: missing summary rounds")
    return statistics.median(p95.values())


def benchmark_tables(root):
    for platform, fs in (("windows", "ntfs"), ("wsl-ext4", "ext4")):
        results = {}
        environments = {}
        for group in ("sqlite", "before", "after"):
            directory = root / platform / group
            environments[group] = read_environment(directory / "environment.txt", fs, group)
            results[group] = read_benchmark(directory, group)
            backend = "sqlite" if group == "sqlite" else "chunk"
            results[group][QUEUE_METRIC] = read_queue_benchmark(directory / "queue", backend)
        for key in ENV_KEYS:
            require(len({env[key] for env in environments.values()}) == 1,
                    f"{platform}: mismatched environment field {key}")

        yield f"### {platform}（三轮中位数）"
        yield ""
        yield "| 指标 | SQLite | 优化前 | 优化后 | 优化增益 |"
        yield "|---|---:|---:|---:|---:|"
        for key in (*METRICS, QUEUE_METRIC):
            baseline, before, after = (results[group][key] for group in results)
            gain = None
            if before:
                gain = (after - before if key == "points_per_s" else before - after) / before
            change = f"{gain:+.2%}" if gain is not None else "—"
            yield f"| {key} | {baseline:,.8g} | {before:,.8g} | {after:,.8g} | {change} |"
        yield ""
        reverse = {}
        for group in ("after", "before"):
            directory = root / platform / "reverse" / group
            env = read_environment(directory / "environment.txt", fs, group)
            require(all(env[key] == environments[group][key] for key in ENV_KEYS),
                    f"{directory}: reverse run used a different environment")
            reverse[group] = read_benchmark(directory, group)
        yield "| 反序复测（ms） | 优化前 | 优化后 |"
        yield "|---|---:|---:|"
        for key in ("single_p50_ms", "single_p95_ms", "multi_p50_ms", "multi_p95_ms"):
            yield f"| {key} | {reverse['before'][key]:.6f} | {reverse['after'][key]:.6f} |"
        yield ""


def soak_table(path):
    counters = ("agent_batches", "motor_batches", "agent_samples", "motor_samples",
                "rendered_frames", "committed")
    writer = ("queued", "inflight", "rejected", "failed")
    elapsed = 0
    prior = dict.fromkeys(counters, 0)
    rss_values = []
    max_queue = 0
    drained = False
    for row in read_csv(path, ("phase", "elapsed_ms", *counters[:-1], "rss_mib",
                               "queued", "inflight", "committed", "rejected", "failed")):
        phase = row["phase"]
        current = int(row["elapsed_ms"])
        rss = nonnegative(row["rss_mib"])
        counts = {key: int(row[key]) for key in (*counters, *writer)}
        require(not drained and current >= elapsed and rss > 0 and
                all(counts[key] >= prior[key] for key in counters) and
                all(counts[key] >= 0 for key in writer), f"{path}: invalid {phase} row at {current} ms")
        require(counts["failed"] == counts["rejected"] == 0, f"{path}: failed or rejected samples")
        require(counts["agent_samples"] >= counts["agent_batches"] > 0 and
                counts["motor_samples"] >= counts["motor_batches"] > 0 and
                counts["rendered_frames"] > 0, f"{path}: missing node or frame counts")
        received = counts["agent_samples"] + counts["motor_samples"]
        if phase == "running":
            minute = len(rss_values) + 1
            require(minute <= 120 and minute * 60000 <= current < (minute + 1) * 60000,
                    f"{path}: invalid elapsed time for minute {minute}")
            require(all(counts[key] > prior[key] for key in counters),
                    f"{path}: stalled counter at minute {minute}")
            rss_values.append(rss)
        else:
            require(phase == "drained" and len(rss_values) == 120 and
                    counts["queued"] == counts["inflight"] == 0 and counts["committed"] == received,
                    f"{path}: expected a complete final drain after 120 minutes")
            drained = True
        elapsed = current
        prior = counts
        max_queue = max(max_queue, counts["queued"])

    require(drained, f"{path}: missing final drain")
    return [
        "### 两小时 SQLite 稳态测试",
        "",
        "| 指标 | 值 |",
        "|---|---:|",
        f"| 分钟采样行 | {len(rss_values)} |",
        f"| 排空时累计提交点数 | {prior['committed']:,} |",
        f"| RSS 最小值（MiB） | {min(rss_values):.3f} |",
        f"| RSS 最大值（MiB） | {max(rss_values):.3f} |",
        f"| 首 15 分钟 RSS 中位数（MiB） | {statistics.median(rss_values[:15]):.3f} |",
        f"| 末 15 分钟 RSS 中位数（MiB） | {statistics.median(rss_values[-15:]):.3f} |",
        f"| 分钟采样最大排队点数 | {max_queue:,} |",
    ]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--soak", type=Path, help="also validate the specified two-hour soak CSV")
    args = parser.parse_args()
    try:
        lines = list(benchmark_tables(Path("docs/w10")))
        if args.soak:
            lines.extend(soak_table(args.soak))
    except (OSError, ValueError, csv.Error) as error:
        parser.exit(1, f"verify_w10: {error}\n")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
