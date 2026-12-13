"""Compare decoded marker sequences with delivered packet PTS in display order."""
import json, math, statistics, subprocess, sys
from fractions import Fraction
from pathlib import Path

out=Path(sys.argv[1])
groups=[]
for line in (out/"trace.txt").read_text().splitlines():
    if line.startswith("session"):
        values=line.split()
        if len(values)==3:
            _,count,tail=values
            waits=forced=attempts=0
            trace_rows=int(count)
            trace_every=1
            consumed_total=packet_total=0
            schedule="legacy"
        elif len(values)==6:
            _,count,tail,waits,forced,attempts=values
            trace_rows=int(count)
            trace_every=1
            consumed_total=packet_total=0
            schedule="fifo"
        elif len(values)==10:
            _,count,tail,waits,forced,attempts,trace_rows,consumed_total,packet_total,schedule=values
            trace_every=1
        else:
            _,count,tail,waits,forced,attempts,trace_rows,trace_every,consumed_total,packet_total,schedule=values
        groups.append((int(count),int(tail),int(waits),int(forced),int(attempts),
                       int(trace_rows),int(trace_every),int(consumed_total),int(packet_total),schedule,[]))
    else:
        groups[-1][10].append(list(map(int,line.split())))
sequences=[]
colors=[]
for count,tail,waits,forced,attempts,trace_rows,trace_every,consumed_total,packet_total,schedule,rows in groups:
    consumed=[r for r in rows if r[7]>=0]
    expected_rows=min((count+trace_every-1)//trace_every,trace_rows)
    if len(rows)!=trace_rows or trace_rows>count or expected_rows!=trace_rows:
        raise ValueError("trace row accounting mismatch")
    consumed_pts=[r[7] for r in consumed]
    if trace_every==1:
        if consumed_pts!=[r[0] for r in rows[:len(consumed)]]:
            raise ValueError("FIFO mismatch")
    else:
        consumed_set=set(consumed_pts)
        if len(consumed_pts)!=len(consumed_set):
            raise ValueError("sampled consumed PTS repeated")
        if any(a[7]>=0 and b[7]>=0 and a[7]>=b[7] for a,b in zip(rows,rows[1:])):
            raise ValueError("sampled consumed PTS order mismatch")
        if any(row[7]<0 and row[8]>=0 for row in rows):
            raise ValueError("packet returned without consuming the current source slot")
    if (attempts and forced>attempts) or waits>count:
        raise ValueError("invalid deterministic readiness counters")
    if consumed_total and consumed_total<len(consumed):
        raise ValueError("consumed-frame counter mismatch")
    if packet_total and packet_total<sum(r[8]>=0 for r in rows):
        raise ValueError("returned-packet counter mismatch")
    colors.append({r[7]:r[15:17] for r in consumed if len(r)>=18})
    markers={r[7]:r[9] for r in consumed}
    pts=sorted(r[8] for r in rows if r[8]>=0)
    if len(set(pts))!=len(pts): raise ValueError("duplicate packet timestamp")
    sequences.append({p:markers[p] for p in pts if p in markers})
    full_waits=[r[18] for r in rows if len(r)>18]
    callbacks=[r[19] for r in rows if len(r)>19]
    callback_sorted=sorted(callbacks)
    callback_p99=callback_sorted[math.ceil(len(callback_sorted)*.99)-1] if callback_sorted else 0
    print("schedule/calls/trace rows/tail/full waits/forced maps/packets/max depth/max wait ms/max callback ms",
          schedule,count,trace_rows,tail,waits,forced,len(pts),max(r[6] for r in rows),
          max(full_waits,default=0)/1000,max(callbacks,default=0)/1000)
    if callbacks:
        print("callback median/p99/max ms",statistics.median(callbacks)/1000,callback_p99/1000,max(callbacks)/1000)
    print("consecutive repeated input marker",sum(a[9]==b[9] for a,b in zip(consumed,consumed[1:])))
    print("first target us",consumed[0][5],consumed[0][10:])
    for column in [2,3,4,5,10,11,12,13,14]:
        values=sorted(r[column] for r in consumed if r[7]>=60)
        print(column,statistics.median(values), values[math.ceil(len(values)*.99)-1],max(values))
    print("distinct handles",len(set(r[1] for r in rows)))
    if trace_every>1 and consumed_total:
        print("untraced consumed frames",consumed_total-len(consumed),
              "untraced returned packets",packet_total-sum(r[8]>=0 for r in rows))
for path in sorted(out.glob("*.mp4")):
    # Samples at the centre of each uniform bit region.
    data=subprocess.check_output([sys.argv[2],"-v","error","-xerror","-i",str(path),"-an",
        "-vf","scale=10:2:flags=neighbor,format=gray","-fps_mode","passthrough","-f","rawvideo","-"])
    if len(data)%20: raise ValueError("short image")
    decoded=[sum((v>128)<<bit for bit,v in enumerate(data[i:i+10])) for i in range(0,len(data),20)]
    probe=Path(sys.argv[2]).with_name("ffprobe.exe")
    info=json.loads(subprocess.check_output([str(probe),"-v","error","-select_streams","v",
        "-show_frames","-show_streams","-show_entries","stream=time_base:frame=pts","-of","json",str(path)]))
    ticks=[int(f["pts"])*Fraction(info["streams"][0]["time_base"])*60 for f in info["frames"]]
    if len(ticks)!=len(decoded) or any(t.denominator!=1 for t in ticks):
        raise ValueError("invalid display timing")
    matches=[]
    best_coverage=0.0
    for session,seq in enumerate(sequences):
        for offset in seq:
            observed=[(seq.get(offset+t-ticks[0]),marker) for t,marker in zip(ticks,decoded)
                      if offset+t-ticks[0] in seq]
            coverage=len(observed)/len(decoded) if decoded else 0.0
            best_coverage=max(best_coverage,coverage)
            if coverage>=0.5 and all(expected==actual for expected,actual in observed):
                matches.append((session,offset))
    if not decoded or (best_coverage>=0.5 and not matches):
        raise ValueError(f"display PTS/content mismatch: {path.name}")
    if best_coverage<0.5:
        print(path.name,"content check limited by trace sampling coverage")
    print(path.name,"trace content coverage",round(best_coverage*100,1),"%")
    if colors[0] and matches:
        # Nearest-neighbour reduction; chroma is spatially uniform in this clip.
        planar=subprocess.check_output([sys.argv[2],"-v","error","-xerror","-i",str(path),"-an",
            "-vf","scale=20:4:flags=neighbor,format=yuv420p","-fps_mode","passthrough","-f","rawvideo","-"])
        if len(planar)!=len(decoded)*120: raise ValueError("chroma frame count")
        errors=[]
        for session,offset in matches:
            selected=[(i,colors[session][offset+t-ticks[0]]) for i,t in enumerate(ticks)
                      if offset+t-ticks[0] in colors[session]]
            src=[pair for _,pair in selected]
            if min(len(set(plane)) for plane in zip(*src))<4: raise ValueError("static chroma")
            err=max(abs(pair[c]-planar[i*120+80+c*20+15])
                    for i,pair in selected for c in (0,1))
            errors.append(err)
        if min(errors)>4: raise ValueError(f"chroma mismatch: {errors}")
        print("peak sampled U/V error",min(errors))
    print(path.name,len(decoded),"match",matches,"missing display slots",int(ticks[-1]-ticks[0]+1)-len(ticks))
