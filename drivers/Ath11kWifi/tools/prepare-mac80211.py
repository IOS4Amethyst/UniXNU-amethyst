#!/usr/bin/env python3
"""Stage locked mac80211 sources, remove tracing instrumentation and space the authentication retries (space_auth_retries)."""
from pathlib import Path
import argparse
import json
import re
import subprocess

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--subsystem", choices=("mac80211", "cfg80211"), default="mac80211")
args = parser.parse_args()
subprocess.run(["python3", str(root / "tools/fetch-sources.py"), "--check"], check=True)
subprocess.run(["bash", str(root / "tools/pin-headers.sh")], check=True)
source = root / "deps/linux"
source_tree = "net/mac80211" if args.subsystem == "mac80211" else "net/wireless"
output = root / "out" / args.subsystem
output.mkdir(parents=True, exist_ok=True)
paths = sorted((source / source_tree).glob("*.[ch]"))
# An authentication frame the access point did not acknowledge is sent again at once, so all three tries were over in 8 ms and the join
# went on with a full scan of 6 s (kaud41: 5320 MHz, then 2412 MHz; kaud17w too), while a later attempt was answered within 8 ms.
# Tries more than a beacon interval (102 ms) apart also reach a channel on which nothing may be sent before a beacon was heard.
AUTH_COPY = "/* Ath11kWifi: generated copy, see tools/prepare-mac80211.py. */\n"
def space_auth_retries(text):
    old = "\t\t\t\tifmgd->auth_data->timeout = jiffies - 1;\n"
    if text.count(old) != 1: raise SystemExit("mlme.c: authentication status mark")
    return AUTH_COPY + text.replace(old, """\t\t\t\tsdata_info(sdata, "auth try %d not acknowledged, %u MHz signal %d\\n",
\t\t\t\t\t   ifmgd->auth_data->tries, ifmgd->auth_data->bss->channel->center_freq,
\t\t\t\t\t   ifmgd->auth_data->bss->signal / 100);
\t\t\t\tifmgd->auth_data->timeout = jiffies + msecs_to_jiffies(110);
""")

trace_names = set()
for path in paths:
    if path.name in ("trace.h", "trace_msg.h"):
        continue
    destination = output / path.name
    if destination.is_symlink() or (destination.is_file() and destination.read_text().startswith(AUTH_COPY)):
        destination.unlink()
    elif destination.exists():
        raise SystemExit(f"preserve non-generated source: {destination}")
    if args.subsystem == "mac80211" and path.name == "mlme.c":
        destination.write_text(space_auth_retries(path.read_text()))
    else:
        destination.symlink_to(path)
    trace_names.update(re.findall(r"\b(trace_[a-zA-Z0-9_]+)\s*\(", path.read_text()))
trace = "/* Tracing is disabled; protocol sources are unchanged. */\n"
trace += "\n".join(f"#define {name}(...) ((void)0)" for name in sorted(trace_names)) + "\n"
(output / "trace.h").write_text(trace)
(output / "trace_msg.h").write_text(trace)
(output / "source.json").write_text(json.dumps({
    "linux_commit": json.loads((root / "tools/source-lock.json").read_text())["linux"]["commit"],
    "source_files": [str(path.relative_to(source)) for path in paths],
    "instrumentation_only": ["trace.h", "trace_msg.h"],
    "changed": ["mlme.c"] if args.subsystem == "mac80211" else [],
}, indent=2) + "\n")
print(f"staged {len(paths)} {args.subsystem} source/header files: {output}")
