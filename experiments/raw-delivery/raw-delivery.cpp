// Isolated OBS 33.0.3 diagnostic. Set QSV_MA_RAW_PROBE=capture or raw in the child environment.
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <cstdlib>
#include <cstring>
#include <cinttypes>

OBS_DECLARE_MODULE()

namespace {
bool raw, attached, started;
uint32_t total_start, lag_start;
// Only the video-output thread writes these. Read after synchronous disconnect.
uint64_t calls, bad, last_ts;

void consume(void *, video_data *frame)
{
	if (!frame->data[0] || !frame->data[1] || frame->linesize[0] < 2560 ||
	    frame->linesize[1] < 2560 || (calls && frame->timestamp <= last_ts))
		++bad;
	last_ts = frame->timestamp;
	++calls;
}

void frontend_event(obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		obs_video_info info{};
		if (!obs_get_video_info(&info) || obs_video_active() ||
		    info.base_width != 2560 || info.base_height != 1440 ||
		    info.output_width != 2560 || info.output_height != 1440 ||
		    info.output_format != VIDEO_FORMAT_NV12 || info.fps_num != 60 ||
		    info.fps_den != 1 || info.colorspace != VIDEO_CS_709 ||
		    info.range != VIDEO_RANGE_PARTIAL) {
			blog(LOG_ERROR, "[raw-probe] invalid baseline");
			return;
		}
		if (raw) {
			obs_add_raw_video_callback(nullptr, consume, nullptr);
			attached = obs_video_active();
			if (!attached) {
				blog(LOG_ERROR, "[raw-probe] register failed");
				return;
			}
		}
		total_start = obs_get_total_frames();
		lag_start = obs_get_lagged_frames();
		started = true;
		blog(LOG_INFO, "[raw-probe] ready raw=%d", int(raw));
	} else if (started && (event == OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN ||
			       event == OBS_FRONTEND_EVENT_EXIT)) {
		if (attached) {
			obs_remove_raw_video_callback(consume, nullptr);
			attached = false;
		}
		blog(LOG_INFO, "[raw-probe] stop calls=%" PRIu64 " invalid=%" PRIu64
		     " renderTotal=%u renderSkipped=%u activeAfter=%d",
		     calls, bad, obs_get_total_frames() - total_start,
		     obs_get_lagged_frames() - lag_start, int(obs_video_active()));
		started = false;
	}
}
}

bool obs_module_load(void)
{
	const char *mode = std::getenv("QSV_MA_RAW_PROBE");
	if (!mode || (std::strcmp(mode, "raw") && std::strcmp(mode, "capture")))
		return false;
	raw = std::strcmp(mode, "raw") == 0;
	obs_frontend_add_event_callback(frontend_event, nullptr);
	return true;
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(frontend_event, nullptr);
}
