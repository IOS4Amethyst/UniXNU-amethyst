#!/usr/bin/env python3
"""NBCommandBuffer must not take its own public ObjC monitor (UniXNU/AdrenoMetal 545f65b).

A consumer (Unity, and possibly any framework) may hold @synchronized(commandBuffer) while it waits for
scheduling or completion. If didSchedule/finish/handler registration take the same monitor, the runtime's
callback thread blocks and the waiter never returns.
"""
import re
import sys
from pathlib import Path

source = Path(sys.argv[1]).read_text()
start = source.index('@implementation NBCommandBuffer')
body = source[start:source.index('\n@end', start)]
bad = [m.start() for m in re.finditer(r'@synchronized\(\s*self\s*\)|objc_sync_enter\(\s*self', body)]
if bad:
    sys.exit(f'FAIL: NBCommandBuffer takes its own monitor at {len(bad)} site(s)')
for method in ('- (void)didSchedule {', '- (void)finish {', '- (void)fireEarly {', '- (id)userDictionary {'):
    i = body.index(method)
    if '_callbackLock' not in body[i:body.index('\n- (', i + 1)]:
        sys.exit('FAIL: missing private callback lock in ' + method)
if not re.search(r'std::atomic<bool> _schedulingDelivered;', source[:start]):
    sys.exit('FAIL: _schedulingDelivered is not atomic')
print('PASS: NBCommandBuffer callback bookkeeping uses a private lock, never the public monitor')
