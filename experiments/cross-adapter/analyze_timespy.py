"""Summarize a paired screen using workload clocks, successful capture and OBS deltas."""
import csv
import hashlib
import json
import re
import statistics
import subprocess
import sys
import xml.etree.ElementTree as ET
import zipfile
from datetime import datetime, timedelta, timezone
from pathlib import Path

root = Path(sys.argv[1])
ffmpeg = sys.argv[2]
sensors = []
with (root / "hwinfo.csv").open(encoding="utf-8-sig") as stream:
    for row in csv.reader(stream):
        try:
            stamp = datetime.strptime(" ".join(row[:2]), "%d.%m.%Y %H:%M:%S.%f")
        except ValueError:
            continue
        sensors.append((stamp, row))

def quantiles(values):
    ordered = sorted(values)
    return [round(ordered[int((len(ordered)-1)*q)], 2) for q in (.1,.5,.9)]

paired = []
for group in ("A", "B"):
    out = root / ("timespy-" + group)
    ready = json.loads((out / "ready.json").read_text())
    log_path = Path(ready["log"])
    log = log_path.read_text(encoding="utf-8-sig")
    def local_log_time(clock):
        return datetime.fromisoformat(log_path.name[:10] + "T" + clock)
    replay_start = local_log_time(re.search(r"([\d:.]+): ==== Replay Buffer Start", log)[1])
    hooks = [(local_log_time(a),local_log_time(b)) for a,b in zip(
        re.findall(r"([\d:.]+): .*?d3d12 shared texture capture successful", log),
        re.findall(r"([\d:.]+): .*?d3d12 capture freed", log), strict=True)]
    stats = []
    for line in (out / "obs-stats.jsonl").read_text().splitlines():
        r = json.loads(line)
        stats.append((datetime.fromisoformat(r["utc"]).astimezone(timezone(timedelta(hours=8))).replace(tzinfo=None),r["stats"]))
    media = next(out.glob("*.mp4"))
    result = next(out.glob("*.3dmark-result"))
    print(group, "result SHA256", hashlib.sha256(result.read_bytes()).hexdigest())
    with zipfile.ZipFile(result) as archive:
        xml = ET.fromstring(archive.read("Result.xml"))
        print("score / graphics FPS",*[xml.findtext(".//TimeSpyPerformance"+key) for key in ("GraphicsScore","GraphicsTest1","GraphicsTest2")])
        events = archive.read("product-info-level.log").decode()
    series = []
    for i, match in enumerate(list(re.finditer("reading workload result ", events))[:2]):
        j = json.JSONDecoder().raw_decode(events[match.end():])[0]
        origin = datetime.fromisoformat(j["startTime"]["utcTime"]).replace(tzinfo=timezone.utc).astimezone(timezone(timedelta(hours=8))).replace(tzinfo=None)
        a,b = [e["msSinceStart"]/1000 for e in j["events"] if e["eventType"] in ("WORKLOAD_STARTED","WORKLOAD_COMPLETED")]
        start,end = origin+timedelta(seconds=a), origin+timedelta(seconds=b)
        obs = [r for t,r in stats if start<=t<=end]
        hw = [r for t,r in sensors if start<=t<=end]
        data = next(o for o in j["outputs"] if o["outputType"]=="TIME_SERIES")
        fps = [(x-a,y) for x,y in zip(data["times"],data["values"]) if a<=x<=b and y>0]
        hook,free = next((h,f) for h,f in hooks if h<end and f>start)
        left,right = max(0,(hook-start).total_seconds()),(min(end,free)-start).total_seconds()
        series.append((fps,left,right))
        print("GT",i+1,"capture offsets",left,right,"FPS",quantiles([y for _,y in fps]),"OBS",
              [obs[-1][k]-obs[0][k] for k in ("renderSkippedFrames","renderTotalFrames","outputSkippedFrames","outputTotalFrames")])
        # Indices checked against this paired export's header, both runs share one CSV.
        print("HW samples / medians TBP B580 MHz D3D copy UHD watts media",len(hw),
              [statistics.median(float(r[k]) for r in hw) for k in (443,445,448,452,408,413)])
        offset = (start-replay_start).total_seconds() + (30,40)[i]
        probe = str(Path(ffmpeg).with_name("ffprobe.exe"))
        packets = json.loads(subprocess.check_output([probe,"-v","error","-select_streams","v:0",
            "-show_packets","-show_entries","packet=pts_time,size","-of","json",str(media)]))["packets"]
        sample = [int(pkt["size"]) for pkt in packets if offset<=float(pkt["pts_time"])<offset+3]
        print("video packets and Mbps over 3s motion window", len(sample), round(8*sum(sample)/3e6,3))
        pixels = subprocess.check_output([ffmpeg,"-v","error","-ss",str(offset),"-i",str(media),"-frames:v","180","-an","-vf","scale=160:90,format=yuv420p,extractplanes=y","-fps_mode","passthrough","-pix_fmt","gray","-f","rawvideo","-"])
        size=160*90
        assert len(pixels)==180*size
        print("equal adjacent luma samples /179",sum(pixels[k-size:k]==pixels[k:k+size] for k in range(size,len(pixels),size)))
    paired.append(series)
for a,b in zip(*paired):
    left,right = max(a[1],b[1]),min(a[2],b[2])
    print("common hook offsets and FPS",left,right,*[quantiles([y for x,y in item[0] if left<=x<=right]) for item in (a,b)])
