"""Reconcile one Old 3DS live-stats.txt with a Windows frame trace."""

import argparse
from collections import Counter
import json
from pathlib import Path


def analyze(stats_file, trace_file):
    stats = dict(line.split("=", 1) for line in stats_file.read_text().splitlines()
                 if "=" in line)
    session = int(stats["session"], 16)
    complete, incomplete, obsolete, late = set(), set(), set(), set()
    missing_fragments = Counter()
    with trace_file.open("rb") as trace:
        for line in trace:
            event = json.loads(line)
            if event.get("session") != session:
                continue
            kind, seq = event["event"], event["sequence"]
            if kind == "arrive_top":
                complete.add(seq)
            elif kind == "incomplete":
                incomplete.add(seq)
                missing_fragments[event["missing_fragments"]] += 1
            elif kind == "top_obsolete_complete":
                obsolete.add(seq)
            elif kind == "top_late_datagram":
                late.add(seq)
    observed = complete | incomplete | obsolete | late
    layout = stats.get("source_layout", "")
    if not observed or not (layout.startswith("rgb565_200x120_")
                            or layout.startswith("gray4_200x120_")
                            or layout.startswith("gray4_400x240_")):
        raise ValueError("Expected a matching Old 3DS top-only session and frame trace")
    last = int(stats.get("top_published_last_seq", stats["screen0_jpeg"]))
    if max(observed) > last:
        raise ValueError("Trace exceeds the published sequence count")
    unseen = set(range(1, last + 1)) - observed
    partial_only = incomplete - complete - obsolete
    obsolete_only = obsolete - complete
    late_only = late - incomplete - obsolete - complete
    result = {
        "session": stats["session"], "published": last,
        "socket_complete": int(stats["sent_top"]), "pc_complete": len(complete),
        "net_frame_difference": int(stats["sent_top"]) - len(complete),
        "pc_partial_only": len(partial_only),
        "pc_obsolete_complete_only": len(obsolete_only),
        "pc_late_datagram_only": len(late_only),
        "pc_no_frame_event": len(unseen),
        "retired_frames_by_missing_fragment_count": dict(sorted(missing_fragments.items())),
    }
    if "top_submit_tracked_through" in stats:
        last_tracked = int(stats["top_submit_tracked_through"])
        def listed(key):
            return {int(seq) for seq in stats[key].split(",") if seq}
        none = listed("top_submit_none_sequences")
        partial = listed("top_submit_partial_sequences")
        covered = set(range(1, last_tracked + 1))
        submitted = covered - none - partial
        result["exact_comparison"] = {
            "through_sequence": last_tracked,
            "socket_complete_pc_complete": len(submitted & complete),
            "socket_complete_pc_partial_only": len(submitted & partial_only),
            "socket_complete_pc_obsolete_only": len(submitted & obsolete_only),
            "socket_complete_pc_late_datagram_only": len(submitted & late_only),
            "socket_complete_pc_no_event": len(submitted & unseen),
            "socket_partial_pc_complete": len(partial & complete),
            "socket_none_pc_complete": len(none & complete),
        }
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stats", type=Path)
    parser.add_argument("trace", type=Path)
    args = parser.parse_args()
    print(json.dumps(analyze(args.stats, args.trace), indent=2))
