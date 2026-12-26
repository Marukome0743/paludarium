# stat.py <package>: has its coordinator count its reads and print them.
import sys
p=sys.argv[1]+'/coordinator.mjs'; s=open(p).read()
def r(a,b):
    global s
    assert s.count(a)==1,a; s=s.replace(a,b)
s='import { writeSync as statWrite } from "node:fs";\nconst stat = { reads: 0, one: 0, shortFull: 0, shortPart: 0, longFull: 0, longPart: 0, drops: 0, pause: 0 };\n'+s
r("{ long = undefined; e.net_expect(id, 0); }","{ stat.drops++; long = undefined; e.net_expect(id, 0); }")
r("      burst = now - last < QUIET_MS","      stat.reads++; if (count === 1) stat.one++; else stat[(asked > SHORT_READ ? 'long' : 'short') + (count === asked ? 'Full' : 'Part')]++;\n      burst = now - last < QUIET_MS")
r("  if (entry.pending) { entry.socket.pause(); return; }","  if (entry.pending) { stat.pause++; entry.socket.pause(); return; }")
r("  entry.released = true; sockets.delete(entry.id);","  statWrite(2, JSON.stringify(stat) + '\\n');\n  entry.released = true; sockets.delete(entry.id);")
open(p,'w').write(s)
