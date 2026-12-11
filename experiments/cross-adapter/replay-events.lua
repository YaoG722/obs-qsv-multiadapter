-- SPDX-License-Identifier: GPL-2.0-or-later
-- Portable test fixture for the v2.21.1 restart sequence. Loaded by run_replay_events.py.
local obs = obslua
local restarting = false
local retries = 0

local function mark(event)
    obs.script_log(obs.LOG_INFO, "replay-probe " .. event)
end

local function verify()
    obs.timer_remove(verify)
    if obs.obs_frontend_replay_buffer_active() then
        mark("verified")
    elseif retries < 3 then
        retries = retries + 1
        mark("retry")
        obs.obs_frontend_replay_buffer_start()
        obs.timer_add(verify, 2000)
    else
        mark("failed")
    end
end

local function start()
    obs.timer_remove(start)
    retries = 0
    mark("start request")
    obs.obs_frontend_replay_buffer_start()
    obs.timer_add(verify, 2000)
end

local function safety()
    obs.timer_remove(safety)
    if restarting then
        restarting = false
        mark("safety timeout")
        start()
    end
end

local function stop()
    obs.timer_remove(stop)
    if not restarting then return end
    mark("stop request")
    obs.obs_frontend_replay_buffer_stop()
    obs.timer_add(safety, 5000)
end

local function saved_size()
    local output = obs.obs_frontend_get_replay_buffer_output()
    if not output then return 0 end
    local data = obs.calldata_create()
    obs.proc_handler_call(obs.obs_output_get_proc_handler(output), "get_last_replay", data)
    local path = obs.calldata_string(data, "path")
    obs.calldata_destroy(data)
    obs.obs_output_release(output)
    local file = path and io.open(path, "rb")
    if not file then return 0 end
    local bytes = file:seek("end")
    file:close()
    return bytes or 0
end

local function event(e)
    if e == obs.OBS_FRONTEND_EVENT_REPLAY_BUFFER_SAVED then
        local bytes = saved_size()
        local delay = 3000
        if bytes > 0 then
            delay = math.min(15000, math.floor(2000 + math.sqrt(bytes / 1048576) * 150))
        end
        mark("saved bytes=" .. bytes .. " delay_ms=" .. delay)
        restarting = true
        obs.timer_add(stop, delay)
    elseif e == obs.OBS_FRONTEND_EVENT_REPLAY_BUFFER_STOPPED then
        mark("stopped")
        if restarting then
            restarting = false
            obs.timer_remove(safety)
            obs.timer_add(start, 500)
        end
    elseif e == obs.OBS_FRONTEND_EVENT_REPLAY_BUFFER_STARTED then
        mark("started")
    end
end

function script_load(settings)
    obs.obs_frontend_add_event_callback(event)
    mark("loaded")
end
