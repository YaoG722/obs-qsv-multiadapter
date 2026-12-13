"""Short paced run. Invoke from the repo root with a dedicated Portable copy."""
from pathlib import Path
import ctypes
import math
import os
import secrets, subprocess, sys, time, json
sys.path.insert(0,str(Path("tests/integration").resolve()))
import run_portable_obs_suite as t

base=Path("_sandbox/stage-portable").resolve()
root=t.assert_portable_obs_root(Path(os.environ.get("STAGE_OBS_ROOT",str(base/"obs"))))
clip=base/"marker-yuv.mkv"
# Ten vertical bits, black/white limited-range luma. Scale nearest-neighbour.
if not clip.exists():
    subprocess.run([str(t.DEFAULT_FFMPEG),"-v","error","-f","lavfi","-i",
        "nullsrc=s=20x16:r=60,geq=lum='75+102*bitand(floor(N/pow(2,floor(X/2))),1)':cb='108+12*mod(N,4)':cr='145-10*mod(floor(N/4),4)',scale=2560:1440:flags=neighbor",
        "-frames:v","600","-c:v","libx264","-preset","ultrafast","-threads","4",str(clip)],check=True)
order=os.environ.get("STAGE_ORDER","01")
if order not in ("00","01","10","11"): raise ValueError("use STAGE_ORDER 00, 01, 10 or 11")
idle_seconds=float(os.environ.get("STAGE_IDLE_SECONDS","5"))
if idle_seconds < 0: raise ValueError("STAGE_IDLE_SECONDS cannot be negative")
cycles=int(os.environ.get("STAGE_CYCLES","2"))
if cycles not in (1,2): raise ValueError("STAGE_CYCLES must be 1 or 2")
record_seconds=float(os.environ.get("STAGE_RECORD_SECONDS","7"))
if record_seconds < 1: raise ValueError("STAGE_RECORD_SECONDS must be at least one second")
smart_mover=os.environ.get("STAGE_SMART_MOVER","0")=="1"
name="StagingTrial"
encoder_id=os.environ.get("STAGE_ENCODER_ID","obs_qsv_ma_stage_trial")
adapter_id=os.environ.get("STAGE_ADAPTER_ID","pci:8086:a780:d0001458@0000:00:02.0")
out=base/("run-"+str(int(time.time())))
trial_env={**os.environ,"STAGE_TRACE":str(out/"trace.txt"),
           "STAGE_STATS":str(out/"stage-stats.txt"),"STAGE_ORDER":order}
if encoder_id == "obs_qsv_ma_stage_trial" and "STAGE_FULL_WAIT_MS" not in trial_env:
    trial_env["STAGE_FULL_WAIT_MS"]="100"
port=t.pick_free_localhost_port()
pw=secrets.token_urlsafe(20)
t.prepare_portable_profile(root,out,encoder_id,
    {**({"adapter_id":adapter_id} if adapter_id else {}),"rate_control":"ICQ","icq_quality":28,"bframes":2,"keyint_sec":2},
    port,pw,name,clip)
exe=root/"bin/64bit/obs64.exe"
p=subprocess.Popen([str(exe),"--portable","--multi","--disable-updater","--disable-shutdown-check","--profile",name,"--collection",name],cwd=exe.parent,env=trial_env)
ws=t.ObsWsClient("127.0.0.1",port,pw)
try:
    ws.connect(p,name,30)
    log=max((root/"config/obs-studio/logs").glob("*.txt"),key=lambda f:f.stat().st_mtime)
    stats=[]
    starts=[]
    freq=ctypes.c_longlong()
    ctypes.windll.kernel32.QueryPerformanceFrequency(ctypes.byref(freq))
    def start_replay_with_retry():
        for attempt in range(4 if smart_mover else 1):
            try:
                ws.call("StartReplayBuffer")
            except RuntimeError:
                if attempt==3 or not smart_mover: raise
            else:
                try:
                    t.wait_rb_state(ws,True,2.0 if smart_mover else 10.0)
                    return
                except TimeoutError:
                    if attempt==3 or not smart_mover: raise
            time.sleep(2)
    for cycle in range(cycles):
        before=set(out.glob("*.mp4"))
        stop_count=log.read_text("utf8",errors="replace").count("Replay Buffer Stop")
        idle=time.monotonic()
        time.sleep(idle_seconds)
        waited=time.monotonic()-idle
        tick=ctypes.c_longlong()
        ctypes.windll.kernel32.QueryPerformanceCounter(ctypes.byref(tick))
        start_replay_with_retry()
        starts.append(dict(request=tick.value,frequency=freq.value,idle=waited,prepare=int(order[cycle])))
        (out/"starts.json").write_text(json.dumps(starts))
        if cycle==0:
            ws.call("StartRecord")
            time.sleep(record_seconds)
            ws.call("StopRecord")
            t.require(ws.call("GetReplayBufferStatus")["outputActive"],"shared replay stopped")
        time.sleep(3)
        before=set(out.glob("*.mp4"))
        ws.call("SaveReplayBuffer")
        replay=t.wait_new_mp4(out,before,10)
        stats.append(ws.call("GetStats"))
        if smart_mover:
            size_mb=replay.stat().st_size/(1024*1024)
            restart_delay_ms=max(2000,min(15000,int(2000+math.sqrt(size_mb)*150)))
            time.sleep(restart_delay_ms/1000)
        ws.call("StopReplayBuffer")
        t.wait_rb_state(ws,False,10)
        deadline=time.monotonic()+10
        while log.read_text("utf8",errors="replace").count("Replay Buffer Stop")==stop_count:
            if time.monotonic()>deadline: raise RuntimeError("stop log timeout")
            time.sleep(.1)
        deadline=time.monotonic()+10
        if encoder_id == "obs_qsv_ma_stage_trial":
            while not (out/"trace.txt").exists() or (out/"trace.txt").read_text().count("session ")<=cycle:
                if time.monotonic()>deadline: raise RuntimeError("destroy timeout")
                time.sleep(.1)
        if smart_mover and cycle+1<cycles:
            time.sleep(.5)

finally:
    ws.close()
    rc=t.close_obs_gracefully(p)
    t.disable_ws_config(root)
t.require(rc==0,f"exit {rc}")
(out/"starts.json").write_text(json.dumps(starts))
(out/"stats.json").write_text(json.dumps(stats))
print(out,log)
for f in out.glob("*.mp4"):
    t.verify_mp4(t.DEFAULT_FFMPEG,t.DEFAULT_FFPROBE,f,4,f.name)
