// SPDX-License-Identifier: GPL-2.0-or-later
#include <obs-module.h>
#include <obs-hevc.h>
#include <obs-nal.h>
#include <util/platform.h>
#include <util/windows/device-enum.h>

#include "vpl-encoder.hpp"
#include "vpl-runtime.hpp"

#include <cstring>
#include <algorithm>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace qsv_ma {
namespace {

constexpr const char *kLogPrefix = "[obs-qsv-ma:hevc]";
constexpr const char *kAdapterKey = "adapter_id";

void LogCallbackException(const char *fnName, const std::exception *e) noexcept
{
	if (e && e->what())
		blog(LOG_ERROR, "%s Unhandled C++ exception in %s: %s", kLogPrefix, fnName,
		     e->what());
	else
		blog(LOG_ERROR, "%s Unknown C++ exception in %s", kLogPrefix, fnName);
}

struct RenderLuidQuery {
	uint32_t targetIdx = 0;
	bool found = false;
	uint64_t luid = 0;
};

bool RenderLuidCallback(void *param, uint32_t idx, uint64_t luid)
{
	auto *q = static_cast<RenderLuidQuery *>(param);
	if (idx == q->targetIdx) {
		q->found = true;
		q->luid = luid;
		return false;
	}
	return true;
}

std::optional<uint64_t> GetObsRenderAdapterLuid()
{
	struct obs_video_info ovi{};
	if (!obs_get_video_info(&ovi))
		return std::nullopt;

	RenderLuidQuery q{};
	q.targetIdx = ovi.adapter;
	enum_graphics_device_luids(RenderLuidCallback, &q);
	if (!q.found || q.luid == 0)
		return std::nullopt;
	return q.luid;
}

std::string FormatLocalizedMessage(const char *localeKey, const std::string &arg1)
{
	const char *tmpl = obs_module_text(localeKey);
	if (!tmpl || !*tmpl)
		return arg1;
	std::string msg(tmpl);
	const size_t pos = msg.find("%1");
	if (pos != std::string::npos)
		msg.replace(pos, 2, arg1);
	return msg;
}

bool IsSupportedSdrFormat(enum video_format fmt) noexcept
{
	switch (fmt) {
	case VIDEO_FORMAT_I420:
	case VIDEO_FORMAT_NV12:
	case VIDEO_FORMAT_YVYU:
	case VIDEO_FORMAT_YUY2:
	case VIDEO_FORMAT_UYVY:
	case VIDEO_FORMAT_RGBA:
	case VIDEO_FORMAT_BGRA:
	case VIDEO_FORMAT_BGRX:
	case VIDEO_FORMAT_Y800:
	case VIDEO_FORMAT_I444:
	case VIDEO_FORMAT_BGR3:
	case VIDEO_FORMAT_I422:
	case VIDEO_FORMAT_I40A:
	case VIDEO_FORMAT_I42A:
	case VIDEO_FORMAT_YUVA:
	case VIDEO_FORMAT_AYUV:
		return true;
	default:
		return false;
	}
}

bool IsUnsupportedHdrColorspace(enum video_colorspace cs) noexcept
{
	return cs == VIDEO_CS_2100_PQ || cs == VIDEO_CS_2100_HLG;
}

ColorVuiParams MapObsColorVui(const struct video_output_info *voi) noexcept
{
	ColorVuiParams c{};
	c.videoFormat = 5;
	c.videoFullRange = (voi->range == VIDEO_RANGE_FULL) ? 1 : 0;
	c.chromaSampleLocTop = 0;
	c.chromaSampleLocBottom = 0;

	switch (voi->colorspace) {
	case VIDEO_CS_601:
		c.colourPrimaries = 6;
		c.transferCharacteristics = 6;
		c.matrixCoefficients = 6;
		break;
	case VIDEO_CS_SRGB:
		c.colourPrimaries = 1;
		c.transferCharacteristics = 13;
		c.matrixCoefficients = 1;
		break;
	case VIDEO_CS_DEFAULT:
	case VIDEO_CS_709:
	default:
		c.colourPrimaries = 1;
		c.transferCharacteristics = 1;
		c.matrixCoefficients = 1;
		break;
	}
	return c;
}

RateControlMode ParseRateControl(const char *rc) noexcept
{
	if (!rc)
		return RateControlMode::CBR;
	if (_stricmp(rc, "VBR") == 0)
		return RateControlMode::VBR;
	if (_stricmp(rc, "CQP") == 0)
		return RateControlMode::CQP;
	if (_stricmp(rc, "ICQ") == 0)
		return RateControlMode::ICQ;
	return RateControlMode::CBR;
}

LatencyMode ParseLatency(const char *lat) noexcept
{
	if (!lat)
		return LatencyMode::Normal;
	if (_stricmp(lat, "ultra-low") == 0)
		return LatencyMode::UltraLow;
	if (_stricmp(lat, "low") == 0)
		return LatencyMode::Low;
	return LatencyMode::Normal;
}

LowPowerMode ParseLowPower(const char *lp) noexcept
{
	if (!lp)
		return LowPowerMode::Auto;
	if (_stricmp(lp, "on") == 0)
		return LowPowerMode::On;
	if (_stricmp(lp, "off") == 0)
		return LowPowerMode::Off;
	return LowPowerMode::Auto;
}

uint16_t ParseTargetUsage(const char *tu) noexcept
{
	if (!tu)
		return MFX_TARGETUSAGE_4;
	if (_stricmp(tu, "TU1") == 0)
		return MFX_TARGETUSAGE_1;
	if (_stricmp(tu, "TU2") == 0)
		return MFX_TARGETUSAGE_2;
	if (_stricmp(tu, "TU3") == 0)
		return MFX_TARGETUSAGE_3;
	if (_stricmp(tu, "TU4") == 0)
		return MFX_TARGETUSAGE_4;
	if (_stricmp(tu, "TU5") == 0)
		return MFX_TARGETUSAGE_5;
	if (_stricmp(tu, "TU6") == 0)
		return MFX_TARGETUSAGE_6;
	if (_stricmp(tu, "TU7") == 0)
		return MFX_TARGETUSAGE_7;
	return MFX_TARGETUSAGE_4;
}

struct ObsHevcContext {
	obs_encoder_t *obsEncoder = nullptr;
	os_performance_token_t *perfToken = nullptr;
	std::unique_ptr<VplEncoder> backend;
	bool textureInput = false;
};

const char *HevcGetName(void * /*type_data*/)
{
	try {
		return obs_module_text("Encoder.HEVC.Name");
	} catch (...) {
		return "QuickSync HEVC (Multi-Adapter)";
	}
}

const char *HevcTextureGetName(void * /*type_data*/)
{
	try {
		return obs_module_text("Encoder.HEVC.Texture.Name");
	} catch (...) {
		return "QuickSync HEVC Texture (Multi-Adapter)";
	}
}

void HevcGetDefaultsImpl(obs_data_t *settings, bool textureInput)
{
	try {
		obs_data_set_default_string(settings, "target_usage", "TU4");
		obs_data_set_default_int(settings, "bitrate", 5000);
		obs_data_set_default_int(settings, "max_bitrate", 6000);
		obs_data_set_default_string(settings, "profile", "main");
		obs_data_set_default_string(settings, "rate_control", "CBR");
		obs_data_set_default_int(settings, "cqp", 23);
		obs_data_set_default_int(settings, "icq_quality", 23);
		obs_data_set_default_int(settings, "keyint_sec", 0);
		obs_data_set_default_string(settings, "latency", "normal");
		obs_data_set_default_int(settings, "bframes", 3);
		obs_data_set_default_bool(settings, "repeat_headers", false);
		obs_data_set_default_string(settings, "low_power", "auto");

		const auto allAdapters = VplRuntime::Instance().GetAdapters();
		std::string reason;
		std::optional<AdapterInfo> preselected;
		if (textureInput) {
			const auto renderLuid = GetObsRenderAdapterLuid();
			if (renderLuid) {
				const auto it = std::find_if(allAdapters.begin(), allAdapters.end(),
						     [&](const AdapterInfo &adapter) {
							     return adapter.luid == *renderLuid &&
								    adapter.supportsHevc;
						     });
				if (it != allAdapters.end())
					preselected = *it;
			}
		} else {
			preselected = SelectInitialDefaultAdapter(
				allAdapters, CodecKind::HEVC, GetObsRenderAdapterLuid(), &reason);
		}
		if (preselected) {
			obs_data_set_default_string(settings, kAdapterKey,
						    preselected->persistentKey.c_str());
		}
	} catch (const std::exception &e) {
		LogCallbackException("HevcGetDefaults", &e);
	} catch (...) {
		LogCallbackException("HevcGetDefaults", nullptr);
	}
}

void HevcGetDefaults(obs_data_t *settings)
{
	HevcGetDefaultsImpl(settings, false);
}

void HevcTextureGetDefaults(obs_data_t *settings)
{
	HevcGetDefaultsImpl(settings, true);
}

bool RateControlModified(obs_properties_t *props, obs_property_t * /*prop*/, obs_data_t *settings)
{
	try {
		const char *rc = obs_data_get_string(settings, "rate_control");
		const bool isCbr = rc && _stricmp(rc, "CBR") == 0;
		const bool isVbr = rc && _stricmp(rc, "VBR") == 0;
		const bool isCqp = rc && _stricmp(rc, "CQP") == 0;
		const bool isIcq = rc && _stricmp(rc, "ICQ") == 0;

		if (auto *p = obs_properties_get(props, "bitrate"))
			obs_property_set_visible(p, isCbr || isVbr);
		if (auto *p = obs_properties_get(props, "max_bitrate"))
			obs_property_set_visible(p, isVbr);
		if (auto *p = obs_properties_get(props, "cqp"))
			obs_property_set_visible(p, isCqp);
		if (auto *p = obs_properties_get(props, "icq_quality"))
			obs_property_set_visible(p, isIcq);

		return true;
	} catch (const std::exception &e) {
		LogCallbackException("RateControlModified", &e);
		return false;
	} catch (...) {
		LogCallbackException("RateControlModified", nullptr);
		return false;
	}
}

bool AdapterModified(obs_properties_t * /*props*/, obs_property_t *prop, obs_data_t *settings)
{
	try {
		if (!prop || !settings)
			return false;

		if (!obs_data_has_user_value(settings, kAdapterKey)) {
			const char *defKey = obs_data_get_string(settings, kAdapterKey);
			std::string concreteKey =
				(defKey && *defKey) ? std::string(defKey) : std::string();
			if (concreteKey.empty()) {
				const auto allAdapters = VplRuntime::Instance().GetAdapters();
				const auto preselected = SelectInitialDefaultAdapter(
					allAdapters, CodecKind::HEVC, GetObsRenderAdapterLuid());
				if (preselected.has_value())
					concreteKey = preselected->persistentKey;
			}
			if (!concreteKey.empty()) {
				obs_data_set_string(settings, kAdapterKey, concreteKey.c_str());
			}
			return false;
		}

		const char *savedRaw = obs_data_get_string(settings, kAdapterKey);
		if (!savedRaw || !*savedRaw)
			return false;

		const size_t count = obs_property_list_item_count(prop);
		for (size_t i = 0; i < count; ++i) {
			const char *val = obs_property_list_item_string(prop, i);
			if (val && std::strcmp(val, savedRaw) == 0)
				return false;
		}

		const std::string unavailLabel =
			FormatLocalizedMessage("Property.Adapter.Unavailable", savedRaw);
		obs_property_list_insert_string(prop, 0, unavailLabel.c_str(), savedRaw);
		return true;
	} catch (const std::exception &e) {
		LogCallbackException("AdapterModified", &e);
		return false;
	} catch (...) {
		LogCallbackException("AdapterModified", nullptr);
		return false;
	}
}

obs_properties_t *HevcGetProperties(void * /*data*/)
{
	obs_properties_t *props = obs_properties_create();
	try {
		obs_property_t *adapterList = obs_properties_add_list(
			props, kAdapterKey, obs_module_text("Property.Adapter"),
			OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
		obs_property_set_long_description(adapterList,
						  obs_module_text("Property.Adapter.Desc"));

		const auto hevcAdapters =
			VplRuntime::Instance().GetAdaptersForCodec(CodecKind::HEVC);
		for (const auto &a : hevcAdapters) {
			obs_property_list_add_string(adapterList, a.displayLabel.c_str(),
						     a.persistentKey.c_str());
		}
		obs_property_set_modified_callback(adapterList, AdapterModified);

		obs_property_t *tuList = obs_properties_add_list(
			props, "target_usage", obs_module_text("Property.TargetUsage"),
			OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(tuList, obs_module_text("Property.TargetUsage.TU1"),
					     "TU1");
		obs_property_list_add_string(tuList, obs_module_text("Property.TargetUsage.TU2"),
					     "TU2");
		obs_property_list_add_string(tuList, obs_module_text("Property.TargetUsage.TU3"),
					     "TU3");
		obs_property_list_add_string(tuList, obs_module_text("Property.TargetUsage.TU4"),
					     "TU4");
		obs_property_list_add_string(tuList, obs_module_text("Property.TargetUsage.TU5"),
					     "TU5");
		obs_property_list_add_string(tuList, obs_module_text("Property.TargetUsage.TU6"),
					     "TU6");
		obs_property_list_add_string(tuList, obs_module_text("Property.TargetUsage.TU7"),
					     "TU7");

		obs_property_t *profileList = obs_properties_add_list(
			props, "profile", obs_module_text("Property.Profile"), OBS_COMBO_TYPE_LIST,
			OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(profileList, "main", "main");

		obs_property_t *rcList = obs_properties_add_list(
			props, "rate_control", obs_module_text("Property.RateControl"),
			OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(rcList, "CBR", "CBR");
		obs_property_list_add_string(rcList, "VBR", "VBR");
		obs_property_list_add_string(rcList, "CQP", "CQP");
		obs_property_list_add_string(rcList, "ICQ", "ICQ");
		obs_property_set_modified_callback(rcList, RateControlModified);

		obs_property_t *pBitrate = obs_properties_add_int(
			props, "bitrate", obs_module_text("Property.Bitrate"), 50, 200000, 50);
		obs_property_int_set_suffix(pBitrate, " Kbps");

		obs_property_t *pMaxBitrate = obs_properties_add_int(
			props, "max_bitrate", obs_module_text("Property.MaxBitrate"), 50, 200000,
			50);
		obs_property_int_set_suffix(pMaxBitrate, " Kbps");

		obs_properties_add_int(props, "cqp", obs_module_text("Property.CQP"), 1, 51, 1);
		obs_properties_add_int(props, "icq_quality",
				       obs_module_text("Property.ICQQuality"), 1, 51, 1);

		obs_property_t *pKeyint = obs_properties_add_int(
			props, "keyint_sec", obs_module_text("Property.KeyintSec"), 0, 20, 1);
		obs_property_int_set_suffix(pKeyint, " s");

		obs_property_t *latList = obs_properties_add_list(
			props, "latency", obs_module_text("Property.Latency"), OBS_COMBO_TYPE_LIST,
			OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(latList, obs_module_text("Property.Latency.UltraLow"),
					     "ultra-low");
		obs_property_list_add_string(latList, obs_module_text("Property.Latency.Low"),
					     "low");
		obs_property_list_add_string(latList, obs_module_text("Property.Latency.Normal"),
					     "normal");

		obs_properties_add_int(props, "bframes", obs_module_text("Property.BFrames"), 0, 3,
				       1);

		obs_property_t *lpList = obs_properties_add_list(
			props, "low_power", obs_module_text("Property.LowPower"),
			OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
		obs_property_set_long_description(lpList,
						  obs_module_text("Property.LowPower.Desc"));
		obs_property_list_add_string(lpList, obs_module_text("Property.LowPower.Auto"),
					     "auto");
		obs_property_list_add_string(lpList, obs_module_text("Property.LowPower.On"), "on");
		obs_property_list_add_string(lpList, obs_module_text("Property.LowPower.Off"),
					     "off");
	} catch (const std::exception &e) {
		LogCallbackException("HevcGetProperties", &e);
	} catch (...) {
		LogCallbackException("HevcGetProperties", nullptr);
	}
	return props;
}

void HevcGetVideoInfo(void *data, struct video_scale_info *info)
{
	if (!info)
		return;
	auto *ctx = static_cast<ObsHevcContext *>(data);
	info->format = VIDEO_FORMAT_NV12;
	if (ctx && ctx->obsEncoder) {
		info->width = obs_encoder_get_width(ctx->obsEncoder);
		info->height = obs_encoder_get_height(ctx->obsEncoder);
	}
}

void *HevcCreateImpl(obs_data_t *settings, obs_encoder_t *encoder, bool textureInput)
{
	try {
		video_t *video = obs_encoder_video(encoder);
		const struct video_output_info *voi = video ? video_output_get_info(video) : nullptr;
		if (!voi) {
			const char *msg = "OBS video output is not initialized";
			blog(LOG_ERROR, "%s %s", kLogPrefix, msg);
			obs_encoder_set_last_error(encoder, msg);
			return nullptr;
		}

		if (!IsSupportedSdrFormat(voi->format) ||
		    IsUnsupportedHdrColorspace(voi->colorspace)) {
			const char *msg = obs_module_text("Error.UnsupportedFormat");
			blog(LOG_ERROR,
			     "%s Unsupported P1 video format (%d) or colorspace (%d): %s",
			     kLogPrefix, static_cast<int>(voi->format),
			     static_cast<int>(voi->colorspace), msg);
			obs_encoder_set_last_error(encoder, msg);
			return nullptr;
		}

		if (textureInput && (!obs_encoder_video_tex_active(encoder, VIDEO_FORMAT_NV12) ||
				     (obs_encoder_scaling_enabled(encoder) &&
				      !obs_encoder_gpu_scaling_enabled(encoder)))) {
			obs_encoder_set_last_error(encoder, "Texture input requires an active NV12 GPU texture and GPU-based rescaling");
			return nullptr;
		}
		std::string rtErr;
		const auto allAdapters = VplRuntime::Instance().GetAdapters(&rtErr);
		if (allAdapters.empty()) {
			const std::string msg =
				rtErr.empty()
					? std::string(obs_module_text("Error.NoAdapterAvailable"))
					: rtErr;
			blog(LOG_ERROR, "%s %s", kLogPrefix, msg.c_str());
			obs_encoder_set_last_error(encoder, msg.c_str());
			return nullptr;
		}

		AdapterInfo selectedAdapter{};
		const auto renderLuid = textureInput ? GetObsRenderAdapterLuid() : std::nullopt;
		if (textureInput && !renderLuid) {
			const char *msg = "OBS render adapter LUID is unavailable for texture input";
			obs_encoder_set_last_error(encoder, msg);
			return nullptr;
		}
		if (obs_data_has_user_value(settings, kAdapterKey)) {
			const char *savedKeyRaw = obs_data_get_string(settings, kAdapterKey);
			const std::string savedKey = savedKeyRaw ? savedKeyRaw : "";
			const auto resolved = ResolveAdapter(allAdapters, savedKey, CodecKind::HEVC);
			if (!resolved.ok) {
				const std::string uiErr = FormatLocalizedMessage(
					"Error.AdapterResolveFailed", resolved.error);
				blog(LOG_ERROR, "%s %s", kLogPrefix, resolved.error.c_str());
				obs_encoder_set_last_error(encoder, uiErr.c_str());
				return nullptr;
			}
			if (!resolved.warning.empty()) {
				blog(LOG_WARNING, "%s %s", kLogPrefix, resolved.warning.c_str());
			}
			selectedAdapter = resolved.selected;
			if (textureInput && selectedAdapter.luid != *renderLuid) {
				const std::string msg =
					"Texture input requires the selected encoder adapter to match the OBS render adapter LUID";
				obs_encoder_set_last_error(encoder, msg.c_str());
				return nullptr;
			}
		} else if (textureInput) {
			const auto renderAdapter = std::find_if(
				allAdapters.begin(), allAdapters.end(), [&](const AdapterInfo &adapter) {
					return adapter.luid == *renderLuid && adapter.supportsHevc;
				});
			if (renderAdapter == allAdapters.end()) {
				const char *msg = obs_module_text("Error.NoAdapterAvailable");
				obs_encoder_set_last_error(encoder, msg);
				return nullptr;
			}
			selectedAdapter = *renderAdapter;
			obs_data_set_string(settings, kAdapterKey, selectedAdapter.persistentKey.c_str());
		} else {
			std::string reason;
			const auto preselected = SelectInitialDefaultAdapter(
				allAdapters, CodecKind::HEVC, GetObsRenderAdapterLuid(), &reason);
			if (!preselected.has_value()) {
				const char *msg = obs_module_text("Error.NoAdapterAvailable");
				blog(LOG_ERROR, "%s %s (%s)", kLogPrefix, msg, reason.c_str());
				obs_encoder_set_last_error(encoder, msg);
				return nullptr;
			}
			selectedAdapter = *preselected;
			obs_data_set_string(settings, kAdapterKey,
					    selectedAdapter.persistentKey.c_str());
			blog(LOG_INFO, "%s %s (key=%s)", kLogPrefix, reason.c_str(),
			     selectedAdapter.persistentKey.c_str());
		}


		EncoderConfig cfg{};
		cfg.width = obs_encoder_get_width(encoder);
		cfg.height = obs_encoder_get_height(encoder);
		cfg.fpsNum = voi->fps_num;
		cfg.fpsDen = voi->fps_den;

		const char *rcStr = obs_data_get_string(settings, "rate_control");
		if (obs_data_get_bool(settings, "cbr")) {
			blog(LOG_WARNING, "%s Deprecated 'cbr' override detected; using CBR",
			     kLogPrefix);
			rcStr = "CBR";
		}
		cfg.rateControl = ParseRateControl(rcStr);
		cfg.targetBitrateKbps = obs_data_get_int(settings, "bitrate");
		cfg.maxBitrateKbps =
			obs_data_get_int(settings, "max_bitrate");
		cfg.cqp = obs_data_get_int(settings, "cqp");
		cfg.icqQuality = obs_data_get_int(settings, "icq_quality");
		cfg.targetUsage = ParseTargetUsage(obs_data_get_string(settings, "target_usage"));
		cfg.profile = MFX_PROFILE_HEVC_MAIN;
		cfg.keyintSec = obs_data_get_int(settings, "keyint_sec");
		cfg.bframes = obs_data_get_int(settings, "bframes");
		cfg.latency = ParseLatency(obs_data_get_string(settings, "latency"));
		cfg.lowPower = ParseLowPower(obs_data_get_string(settings, "low_power"));
		cfg.repeatHeaders = obs_data_get_bool(settings, "repeat_headers");
		cfg.color = MapObsColorVui(voi);

		const std::string encName = obs_encoder_get_name(encoder)
						    ? obs_encoder_get_name(encoder)
						    : "obs_qsv_ma_hevc";
		auto logger = [encName](LogLevel level, const std::string &msg) {
			int obsLevel = LOG_INFO;
			switch (level) {
			case LogLevel::Debug:
				obsLevel = LOG_DEBUG;
				break;
			case LogLevel::Info:
				obsLevel = LOG_INFO;
				break;
			case LogLevel::Warning:
				obsLevel = LOG_WARNING;
				break;
			case LogLevel::Error:
				obsLevel = LOG_ERROR;
				break;
			}
			blog(obsLevel, "%s ['%s'] %s", kLogPrefix, encName.c_str(), msg.c_str());
		};

		auto ctx = std::make_unique<ObsHevcContext>();
		ctx->obsEncoder = encoder;
		ctx->textureInput = textureInput;
		ctx->backend = std::make_unique<VplEncoder>(logger);

		std::string initErr;
		if (!ctx->backend->Init(selectedAdapter, cfg, &initErr)) {
			const std::string uiErr =
				FormatLocalizedMessage("Error.InitFailed", initErr);
			blog(LOG_ERROR, "%s ['%s'] Init failed: %s", kLogPrefix, encName.c_str(),
			     initErr.c_str());
			obs_encoder_set_last_error(encoder, uiErr.c_str());
			return nullptr;
		}

		ctx->perfToken = os_request_high_performance("obs-qsv-multiadapter HEVC encoding");
		blog(LOG_INFO, "%s ['%s'] Ready on '%s' (input=%s, repeat_headers=%s, divisor=%u)",
		     kLogPrefix, encName.c_str(), selectedAdapter.displayLabel.c_str(),
		     textureInput ? "NV12 texture" : "NV12 raw", cfg.repeatHeaders ? "true" : "false",
		     obs_encoder_get_frame_rate_divisor(encoder));
		return ctx.release();
	} catch (const std::exception &e) {
		LogCallbackException("HevcCreate", &e);
		if (encoder)
			obs_encoder_set_last_error(encoder, e.what());
		return nullptr;
	} catch (...) {
		LogCallbackException("HevcCreate", nullptr);
		if (encoder)
			obs_encoder_set_last_error(
				encoder, "Unexpected internal error creating HEVC encoder");
		return nullptr;
	}
}

void *HevcCreate(obs_data_t *settings, obs_encoder_t *encoder)
{
	return HevcCreateImpl(settings, encoder, false);
}

void *HevcCreateTexture(obs_data_t *settings, obs_encoder_t *encoder)
{
	return HevcCreateImpl(settings, encoder, true);
}

void HevcDestroy(void *data)
{
	try {
		auto *ctx = static_cast<ObsHevcContext *>(data);
		if (!ctx)
			return;

		if (ctx->perfToken) {
			os_end_high_performance(ctx->perfToken);
			ctx->perfToken = nullptr;
		}
		// VplEncoder's noexcept destructor owns backend teardown through Close().
		ctx->backend.reset();
		delete ctx;
	} catch (const std::exception &e) {
		LogCallbackException("HevcDestroy", &e);
	} catch (...) {
		LogCallbackException("HevcDestroy", nullptr);
	}
}

bool DeliverPacket(EncodedPacket *outPkt, bool gotPkt, encoder_packet *packet, bool *received_packet) noexcept
{
	if (!gotPkt || !outPkt || outPkt->data.empty()) {
		*received_packet = false;
		return true;
	}

	packet->data = outPkt->data.data();
	packet->size = outPkt->data.size();
	packet->type = OBS_ENCODER_VIDEO;
	packet->pts = outPkt->pts;
	packet->dts = outPkt->dts;
	packet->keyframe = outPkt->keyframe;

	if (outPkt->frameType & MFX_FRAMETYPE_I)
		packet->priority = OBS_NAL_PRIORITY_HIGHEST;
	else if ((outPkt->frameType & MFX_FRAMETYPE_P) ||
		 (outPkt->frameType & MFX_FRAMETYPE_REF))
		packet->priority = OBS_NAL_PRIORITY_HIGH;
	else
		packet->priority = OBS_NAL_PRIORITY_DISPOSABLE;

	*received_packet = true;
	return true;
}

bool HevcEncode(void *data, struct encoder_frame *frame, struct encoder_packet *packet,
		bool *received_packet)
{
	auto *ctx = static_cast<ObsHevcContext *>(data);
	if (!ctx || !ctx->backend || !frame || !packet || !received_packet)
		return false;

	try {
		RawNv12Frame raw{};
		raw.yPlane = frame->data[0];
		raw.yLinesize = frame->linesize[0];
		raw.uvPlane = frame->data[1];
		raw.uvLinesize = frame->linesize[1];
		raw.obsPts = frame->pts;

		EncodedPacket *outPkt = nullptr;
		bool gotPkt = false;
		std::string encErr;
		if (!ctx->backend->EncodeFrame(raw, &outPkt, &gotPkt, &encErr)) {
			const std::string uiErr =
				FormatLocalizedMessage("Error.EncodeFailed", encErr);
			obs_encoder_set_last_error(ctx->obsEncoder, uiErr.c_str());
			*received_packet = false;
			return false;
		}

		return DeliverPacket(outPkt, gotPkt, packet, received_packet);
	} catch (const std::exception &e) {
		LogCallbackException("HevcEncode", &e);
		*received_packet = false;
		if (ctx && ctx->backend)
			ctx->backend->MarkFatalFromCallback(
				"Exception caught in HevcEncode callback");
		if (ctx && ctx->obsEncoder)
			obs_encoder_set_last_error(ctx->obsEncoder, e.what());
		return false;
	} catch (...) {
		LogCallbackException("HevcEncode", nullptr);
		*received_packet = false;
		if (ctx && ctx->backend)
			ctx->backend->MarkFatalFromCallback(
				"Unknown exception caught in HevcEncode callback");
		if (ctx && ctx->obsEncoder)
			obs_encoder_set_last_error(
				ctx->obsEncoder, "Unexpected internal error during HEVC encoding");
		return false;
	}
}

bool HevcEncodeTexture(void *data, struct encoder_texture *texture, int64_t pts,
		       uint64_t lock_key, uint64_t *next_key,
		       struct encoder_packet *packet, bool *received_packet)
{
	auto *ctx = static_cast<ObsHevcContext *>(data);
	if (!next_key)
		return false;
	const uint64_t releaseKey = *next_key;
	*next_key = lock_key; // OBS reuses the returned key even on callback failure.
	if (!received_packet)
		return false;
	*received_packet = false;
	if (!ctx || !ctx->textureInput || !ctx->backend || !texture || !packet ||
	    texture->handle == GS_INVALID_HANDLE) {
		if (ctx && ctx->obsEncoder)
			obs_encoder_set_last_error(ctx->obsEncoder,
					   "OBS supplied an invalid NV12 texture handle");
		return false;
	}

	try {
		SharedNv12Texture input{};
		input.sharedHandle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(texture->handle));
		input.lockKey = lock_key;
		input.nextKey = releaseKey;
		input.returnedKey = next_key;
		input.obsPts = pts;

		EncodedPacket *outPkt = nullptr;
		bool gotPkt = false;
		std::string encErr;
		if (!ctx->backend->EncodeTexture(input, &outPkt, &gotPkt, &encErr)) {
			const std::string uiErr = FormatLocalizedMessage("Error.EncodeFailed", encErr);
			obs_encoder_set_last_error(ctx->obsEncoder, uiErr.c_str());
			*received_packet = false;
			return false;
		}

		return DeliverPacket(outPkt, gotPkt, packet, received_packet);
	} catch (const std::exception &e) {
		LogCallbackException("HevcEncodeTexture", &e);
		*received_packet = false;
		ctx->backend->MarkFatalFromCallback("Exception in HevcEncodeTexture callback");
		obs_encoder_set_last_error(ctx->obsEncoder, e.what());
		return false;
	} catch (...) {
		LogCallbackException("HevcEncodeTexture", nullptr);
		*received_packet = false;
		ctx->backend->MarkFatalFromCallback("Unknown exception in HevcEncodeTexture callback");
		obs_encoder_set_last_error(ctx->obsEncoder,
					   "Unexpected internal error in texture encode callback");
		return false;
	}
}

bool HevcGetExtraData(void *data, uint8_t **extra_data, size_t *size)
{
	try {
		auto *ctx = static_cast<ObsHevcContext *>(data);
		if (!ctx || !ctx->backend || !extra_data || !size)
			return false;

		const auto &ed = ctx->backend->ExtraData();
		if (ed.empty())
			return false;

		*extra_data = const_cast<uint8_t *>(ed.data());
		*size = ed.size();
		return true;
	} catch (const std::exception &e) {
		LogCallbackException("HevcGetExtraData", &e);
		return false;
	} catch (...) {
		LogCallbackException("HevcGetExtraData", nullptr);
		return false;
	}
}

} // namespace

void RegisterHevcEncoder()
{
	struct obs_encoder_info info{};
	info.id = "obs_qsv_ma_hevc";
	info.type = OBS_ENCODER_VIDEO;
	info.codec = "hevc";
	info.get_name = HevcGetName;
	info.create = HevcCreate;
	info.destroy = HevcDestroy;
	info.encode = HevcEncode;
	info.get_defaults = HevcGetDefaults;
	info.get_properties = HevcGetProperties;
	info.get_extra_data = HevcGetExtraData;
	info.get_video_info = HevcGetVideoInfo;
	info.caps = 0;

	obs_register_encoder(&info);

	info = {};
	info.id = "obs_qsv_ma_hevc_texture";
	info.type = OBS_ENCODER_VIDEO;
	info.codec = "hevc";
	info.get_name = HevcTextureGetName;
	info.create = HevcCreateTexture;
	info.destroy = HevcDestroy;
	info.encode_texture2 = HevcEncodeTexture;
	info.get_defaults = HevcTextureGetDefaults;
	info.get_properties = HevcGetProperties;
	info.get_extra_data = HevcGetExtraData;
	info.get_video_info = HevcGetVideoInfo;
	info.caps = OBS_ENCODER_CAP_PASS_TEXTURE;
	obs_register_encoder(&info);
}

} // namespace qsv_ma
