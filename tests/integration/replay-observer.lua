-- SPDX-License-Identifier: GPL-2.0-or-later
-- Observe the full mover script without controlling its restart sequence.
local obs = obslua
local function event(e)
    local names = {
        [obs.OBS_FRONTEND_EVENT_REPLAY_BUFFER_SAVED] = "saved",
        [obs.OBS_FRONTEND_EVENT_REPLAY_BUFFER_STOPPED] = "stopped",
        [obs.OBS_FRONTEND_EVENT_REPLAY_BUFFER_STARTED] = "started",
    }
    if names[e] then
        obs.script_log(obs.LOG_INFO, "replay-observer " .. names[e])
    end
end
function script_load(settings)
    obs.obs_frontend_add_event_callback(event)
end
function script_unload()
    obs.obs_frontend_remove_event_callback(event)
end
