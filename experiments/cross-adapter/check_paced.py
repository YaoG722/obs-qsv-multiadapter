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
        else:
            _,count,tail,waits,forced,attempts=values
        groups.append((int(count),int(tail),int(waits),int(forced),int(attempts),[]))
    else:
        groups[-1][5].append(list(map(int,line.split())))
sequences=[]
colors=[]
for count,tail,waits,forced,attempts,rows in groups:
    consumed=[r for r in rows if r[7]>=0]
    if len(rows)!=count:
        raise ValueError("callback accounting mismatch")
    if [r[7] for r in consumed]!=[r[0] for r in rows[:count-tail]]:
        raise ValueError("FIFO mismatch")
    if (attempts and forced>attempts) or waits>count:
        raise ValueError("invalid deterministic readiness counters")
    colors.append({r[7]:r[15:17] for r in consumed if len(r)>=18})
    markers={r[7]:r[9] for r in consumed}
    pts=sorted(r[8] for r in rows if r[8]>=0)
    if len(set(pts))!=len(pts): raise ValueError("duplicate packet timestamp")
    sequences.append({p:markers[p] for p in pts})
    full_waits=[r[18] for r in rows if len(r)>18]
    print("calls/tail/full waits/forced maps/packets/max depth/max wait ms",count,tail,waits,forced,len(pts),max(r[6] for r in rows),max(full_waits,default=0)/1000)
    print("consecutive repeated input marker",sum(a[9]==b[9] for a,b in zip(consumed,consumed[1:])))
    print("first target us",consumed[0][5],consumed[0][10:])
    for column in [2,3,4,5,10,11,12,13,14]:
        values=sorted(r[column] for r in consumed if r[7]>=60)
        print(column,statistics.median(values), values[math.ceil(len(values)*.99)-1],max(values))
    print("distinct handles",len(set(r[1] for r in rows)))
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
    matches=[(session,offset) for session,seq in enumerate(sequences) for offset in seq
             if all(seq.get(offset+t-ticks[0])==m for t,m in zip(ticks,decoded))]
    if not decoded or not matches: raise ValueError(f"display PTS/content mismatch: {path.name}")
    if colors[0]:
        # Nearest-neighbour reduction; chroma is spatially uniform in this clip.
        planar=subprocess.check_output([sys.argv[2],"-v","error","-xerror","-i",str(path),"-an",
            "-vf","scale=20:4:flags=neighbor,format=yuv420p","-fps_mode","passthrough","-f","rawvideo","-"])
        if len(planar)!=len(decoded)*120: raise ValueError("chroma frame count")
        errors=[]
        for session,offset in matches:
            src=[colors[session][offset+t-ticks[0]] for t in ticks]
            if min(len(set(plane)) for plane in zip(*src))<4: raise ValueError("static chroma")
            err=max(abs(pair[c]-planar[i*120+80+c*20+15])
                    for i,pair in enumerate(src) for c in (0,1))
            errors.append(err)
        if min(errors)>4: raise ValueError(f"chroma mismatch: {errors}")
        print("peak sampled U/V error",min(errors))
    print(path.name,len(decoded),"match",matches,"missing display slots",int(ticks[-1]-ticks[0]+1)-len(ticks))
