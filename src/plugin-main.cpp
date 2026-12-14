// SPDX-License-Identifier: GPL-2.0-or-later
#include <obs-module.h>

#include "vpl-runtime.hpp"

#include <exception>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-qsv-multiadapter", "en-US")

namespace qsv_ma {
void RegisterHevcEncoder();
} // namespace qsv_ma

MODULE_EXPORT const char *obs_module_name(void)
{
	return obs_module_text("Plugin.Name");
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Standalone multi-adapter Intel oneVPL QSV hardware video encoder for OBS Studio 33+";
}

bool obs_module_load(void)
{
	try {
		blog(LOG_INFO,
		     "[obs-qsv-ma] Loading obs-qsv-multiadapter %s (%s, HEVC SDR NV12)",
		     QSV_MA_VERSION, QSV_MA_REVISION);

		std::string err;
		const auto adapters = qsv_ma::VplRuntime::Instance().GetAdapters(&err);
		if (!err.empty()) {
			blog(LOG_WARNING, "[obs-qsv-ma] VPL runtime initialization note: %s",
			     err.c_str());
		}

		if (adapters.empty()) {
			blog(LOG_WARNING,
			     "[obs-qsv-ma] No physical Intel VPL 2.x hardware GPUs discovered at startup");
		} else {
			blog(LOG_INFO, "[obs-qsv-ma] Discovered %zu physical Intel VPL 2.x GPU(s):",
			     adapters.size());
			for (const auto &a : adapters) {
				blog(LOG_INFO,
				     "[obs-qsv-ma]   - %s | key=%s | implIdx=%u | API=%u.%u | LUID=0x%llx | HEVC=%s AVC=%s AV1=%s",
				     a.displayLabel.c_str(), a.persistentKey.c_str(), a.implIdx,
				     a.apiMajor, a.apiMinor,
				     static_cast<unsigned long long>(a.luid),
				     a.supportsHevc ? "Y" : "N", a.supportsAvc ? "Y" : "N",
				     a.supportsAv1 ? "Y" : "N");
			}
		}

		qsv_ma::RegisterHevcEncoder();
		blog(LOG_INFO,
		     "[obs-qsv-ma] Registered HEVC encoder 'obs_qsv_ma_hevc_texture' (explicit GPU selection, same/cross-adapter texture delivery)");
		return true;
	} catch (const std::exception &e) {
		blog(LOG_ERROR, "[obs-qsv-ma] Exception in obs_module_load: %s", e.what());
		return false;
	} catch (...) {
		blog(LOG_ERROR, "[obs-qsv-ma] Unknown exception in obs_module_load");
		return false;
	}
}

void obs_module_unload(void)
{
	try {
		blog(LOG_INFO,
		     "[obs-qsv-ma] Unloading obs-qsv-multiadapter and releasing VPL loader");
		qsv_ma::VplRuntime::Instance().Shutdown();
	} catch (...) {
		blog(LOG_ERROR, "[obs-qsv-ma] Exception in obs_module_unload");
	}
}
