// SPDX-License-Identifier: GPL-2.0-or-later
// Real libobs 33.0.3 host integration test (run with working directory = <obs-portable>/bin/64bit).
// Verifies:
//   1. B3 first-run adapter_id materialization + unavailable saved key UI preservation & hard fail
//   2. Q3 same-process concurrent dual-encode of official obs_qsv11_hevc + obs_qsv_ma_hevc_texture + B1 tail comparison
//   3. S3 shared-encoder concurrency (2 outputs sharing 1 obs_qsv_ma_hevc_texture; stop 1st -> 2nd continues)
//   4. Task 4.3 VBR & CQP smoke via real libobs
//   5. Q2 real frame_rate_divisor=2 (60fps -> 30fps effective, PTS step=2, monotonic DTS)
//   6. S1 No-active-NV12 rejection & 10-bit P010 / HDR PQ rejection

#include <windows.h>
#include <obs.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

#define TEST_CHECK(cond, msg)                                                              \
	do {                                                                               \
		if (!(cond)) {                                                             \
			std::cerr << "[FAIL] " << __FUNCTION__ << ":" << __LINE__ << " - " \
				  << (msg) << "\n";                                        \
			++g_failures;                                                      \
		}                                                                          \
	} while (0)

void CheckEncoderProperties(const char *locale, const char *name, const char *gpuLabel)
{
	obs_set_locale(locale);
	const char *id = "obs_qsv_ma_hevc_texture";
	const char *display = obs_encoder_get_display_name(id);
	TEST_CHECK(display && std::strcmp(display, name) == 0, "Unexpected localized HEVC entry");
	auto *settings = obs_encoder_defaults(id);
	auto *props = obs_get_encoder_properties(id);
	auto *gpu = obs_properties_get(props, "adapter_id");
	auto *profile = obs_properties_get(props, "profile");
	TEST_CHECK(gpu && std::strcmp(obs_property_description(gpu), gpuLabel) == 0,
		   "Missing localized GPU selector");
	TEST_CHECK(profile && obs_property_list_item_count(profile) == 1 &&
			   std::strcmp(obs_property_list_item_string(profile, 0), "main") == 0 &&
			   std::strcmp(obs_data_get_string(settings, "profile"), "main") == 0,
		   "HEVC Main must be the only profile");
	TEST_CHECK(std::strcmp(obs_data_get_string(settings, "rate_control"), "CBR") == 0 &&
			   obs_data_get_int(settings, "bitrate") == 5000 &&
			   obs_data_get_int(settings, "max_bitrate") == 6000 &&
			   obs_data_get_int(settings, "icq_quality") == 23 &&
			   obs_data_get_int(settings, "cqp") == 23 &&
			   obs_data_get_int(settings, "keyint_sec") == 0 &&
			   obs_data_get_int(settings, "bframes") == 3 &&
			   std::strcmp(obs_data_get_string(settings, "target_usage"), "TU4") == 0 &&
			   std::strcmp(obs_data_get_string(settings, "latency"), "normal") == 0 &&
			   std::strcmp(obs_data_get_string(settings, "low_power"), "auto") == 0 &&
			   !obs_data_get_bool(settings, "repeat_headers"), "Unexpected HEVC defaults");
	obs_data_set_int(settings, "icq_quality", 28);
	obs_data_set_string(settings, "latency", "low");
	for (const std::string mode : {"ICQ", "CQP", "VBR", "CBR", "ICQ"}) {
		obs_data_set_string(settings, "rate_control", mode.c_str());
		obs_properties_apply_settings(props, settings);
		auto visible = [&](const char *key) {
			auto *prop = obs_properties_get(props, key);
			return prop && obs_property_visible(prop);
		};
		TEST_CHECK(visible("bitrate") == (mode == "CBR" || mode == "VBR") &&
				   visible("max_bitrate") == (mode == "VBR") &&
				   visible("icq_quality") == (mode == "ICQ") &&
				   visible("cqp") == (mode == "CQP"), "Wrong rate control fields");
		TEST_CHECK(obs_data_get_int(settings, "icq_quality") == 28 &&
				   std::strcmp(obs_data_get_string(settings, "latency"), "low") == 0,
			   "Rate control change reset saved settings");
	}
	obs_properties_destroy(props);
	obs_data_release(settings);
}

// Match the user-value JSON that OBS writes to the encoder settings file.
void CheckReopenedSelection(obs_data_t *settings, const std::string &expectedKey)
{
	obs_data_t *saved = obs_data_create_from_json(obs_data_get_json(settings));
	TEST_CHECK(saved != nullptr, "Reload encoder settings JSON");
	if (!saved)
		return;
	obs_properties_t *props = obs_get_encoder_properties("obs_qsv_ma_hevc_texture");
	obs_properties_apply_settings(props, saved);
	TEST_CHECK(obs_data_has_user_value(saved, "adapter_id") == !expectedKey.empty(),
		   "Reopening settings changed whether a GPU was selected");
	TEST_CHECK(expectedKey == obs_data_get_string(saved, "adapter_id"),
		   "Reopening settings changed the selected GPU");
	obs_properties_destroy(props);
	obs_data_release(saved);
}

struct PacketRecorder {
	std::mutex mtx;
	std::vector<int64_t> ptsList;
	std::vector<int64_t> dtsList;
	size_t keyframeCount = 0;
	size_t totalBytes = 0;
	bool dtsMonotonic = true;
	int64_t lastDts = INT64_MIN;
};

struct TestSinkData {
	obs_output_t *output = nullptr;
	PacketRecorder *rec = nullptr;
};

const char *SinkGetName(void *) { return "qsv_ma_test_sink"; }

void *SinkCreate(obs_data_t *settings, obs_output_t *output)
{
	auto *d = new TestSinkData();
	d->output = output;
	d->rec = reinterpret_cast<PacketRecorder *>(
		static_cast<uintptr_t>(obs_data_get_int(settings, "recorder_ptr")));
	return d;
}

void SinkDestroy(void *data) { delete static_cast<TestSinkData *>(data); }

bool SinkStart(void *data)
{
	auto *d = static_cast<TestSinkData *>(data);
	if (!obs_output_can_begin_data_capture(d->output, 0))
		return false;
	if (!obs_output_initialize_encoders(d->output, 0))
		return false;
	return obs_output_begin_data_capture(d->output, 0);
}

void SinkStop(void *data, uint64_t /*ts*/)
{
	auto *d = static_cast<TestSinkData *>(data);
	obs_output_end_data_capture(d->output);
}

void SinkEncodedPacket(void *data, struct encoder_packet *packet)
{
	auto *d = static_cast<TestSinkData *>(data);
	if (!d || !d->rec || !packet || packet->type != OBS_ENCODER_VIDEO)
		return;
	auto *rec = d->rec;
	std::lock_guard<std::mutex> lock(rec->mtx);
	if (!rec->dtsList.empty() && packet->dts <= rec->lastDts)
		rec->dtsMonotonic = false;
	rec->lastDts = packet->dts;
	rec->ptsList.push_back(packet->pts);
	rec->dtsList.push_back(packet->dts);
	if (packet->keyframe)
		++rec->keyframeCount;
	rec->totalBytes += packet->size;
}

void RegisterTestSinkOutput()
{
	struct obs_output_info info{};
	info.id = "qsv_ma_test_sink";
	info.flags = OBS_OUTPUT_VIDEO | OBS_OUTPUT_ENCODED;
	info.get_name = SinkGetName;
	info.create = SinkCreate;
	info.destroy = SinkDestroy;
	info.start = SinkStart;
	info.stop = SinkStop;
	info.encoded_packet = SinkEncodedPacket;
	obs_register_output(&info);
}

obs_output_t *CreateSinkForEncoder(const char *name, obs_encoder_t *enc, PacketRecorder *rec)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, "recorder_ptr", static_cast<long long>(reinterpret_cast<uintptr_t>(rec)));
	obs_output_t *out = obs_output_create("qsv_ma_test_sink", name, s, nullptr);
	obs_data_release(s);
	obs_output_set_video_encoder(out, enc);
	return out;
}

void ObsLogHandler(int level, const char *msg, va_list args, void * /*param*/)
{
	char buf[2048]{};
	vsnprintf(buf, sizeof(buf), msg, args);
	if (std::strstr(buf, "obs-qsv-ma") || level <= LOG_INFO) {
		std::cout << "  [OBS:" << level << "] " << buf << "\n";
	}
}

bool ResetObsVideo(uint32_t w, uint32_t h, uint32_t fpsNum, uint32_t fpsDen,
		   enum video_format fmt, enum video_colorspace cs)
{
	struct obs_video_info ovi{};
	ovi.graphics_module = "libobs-d3d11";
	ovi.fps_num = fpsNum;
	ovi.fps_den = fpsDen;
	ovi.base_width = w;
	ovi.base_height = h;
	ovi.output_width = w;
	ovi.output_height = h;
	ovi.output_format = fmt;
	ovi.adapter = 0; // Arc B580
	ovi.gpu_conversion = true;
	ovi.colorspace = cs;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.scale_type = OBS_SCALE_BICUBIC;
	const int rc = obs_reset_video(&ovi);
	if (rc != OBS_VIDEO_SUCCESS)
		std::cerr << "obs_reset_video(" << w << "x" << h << ") returned " << rc << "\n";
	return rc == OBS_VIDEO_SUCCESS;
}

bool LoadModuleDirect(const char *binPath, const char *dataPath)
{
	obs_module_t *mod = nullptr;
	int rc = obs_open_module(&mod, binPath, dataPath);
	if (rc != MODULE_SUCCESS || !mod) {
		std::cerr << "[FAIL] obs_open_module(" << binPath << ") rc=" << rc << "\n";
		return false;
	}
	return obs_init_module(mod);
}

int RunPureLibobsAttribution(int cycles)
{
	std::cout << "=== Pure libobs Upstream Handle Attribution (obs-x264 + obs-ffmpeg ONLY, ZERO obs-websocket, ZERO our plugin) ===\n";
	if (!obs_startup("en-US", nullptr, nullptr)) {
		std::cerr << "obs_startup failed\n";
		return 1;
	}
	if (!ResetObsVideo(1920, 1080, 60, 1, VIDEO_FORMAT_NV12, VIDEO_CS_709)) {
		obs_shutdown();
		return 1;
	}
	struct obs_audio_info oai{};
	oai.samples_per_sec = 48000;
	oai.speakers = SPEAKERS_STEREO;
	TEST_CHECK(obs_reset_audio(&oai), "obs_reset_audio failed");

	TEST_CHECK(LoadModuleDirect("../../core/obs-x264/obs-x264.dll",
				    "../../core/obs-x264/data"),
		   "Failed to load obs-x264.dll");
	TEST_CHECK(LoadModuleDirect("../../core/obs-ffmpeg/obs-ffmpeg.dll",
				    "../../core/obs-ffmpeg/data"),
		   "Failed to load obs-ffmpeg.dll");
	obs_post_load_modules();

	obs_data_t *encS = obs_data_create();
	obs_data_set_string(encS, "rate_control", "CBR");
	obs_data_set_int(encS, "bitrate", 5000);
	obs_encoder_t *vEnc = obs_video_encoder_create("obs_x264", "pure_x264", encS, nullptr);
	obs_encoder_set_video(vEnc, obs_get_video());
	obs_encoder_t *aEnc = obs_audio_encoder_create("ffmpeg_aac", "pure_aac", nullptr, 0, nullptr);
	obs_encoder_set_audio(aEnc, obs_get_audio());

	obs_data_t *outS = obs_data_create();
	obs_data_set_string(outS, "directory", ".");
	obs_data_set_string(outS, "format", "Replay");
	obs_data_set_string(outS, "extension", "mp4");
	obs_data_set_int(outS, "max_time_sec", 15);
	obs_data_set_int(outS, "max_size_mb", 128);
	obs_output_t *rb = obs_output_create("replay_buffer", "pure_rb", outS, nullptr);
	obs_output_set_video_encoder(rb, vEnc);
	obs_output_set_audio_encoder(rb, aEnc, 0);

	DWORD hWarm = 0, hEnd = 0;
	for (int c = 1; c <= cycles; ++c) {
		TEST_CHECK(obs_output_start(rb), "replay_buffer start failed");
		for (int i = 0; i < 60 && !obs_output_active(rb); ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		std::this_thread::sleep_for(std::chrono::milliseconds(250));
		obs_output_stop(rb);
		for (int i = 0; i < 60 && obs_output_active(rb); ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		DWORD h = 0;
		TEST_CHECK(!obs_output_active(rb), "Replay stop timeout");
		TEST_CHECK(GetProcessHandleCount(GetCurrentProcess(), &h) && h, "Invalid handle sample");
		std::cout << "  cycle=" << c << " handles=" << h << "\n";
		if (c == 5)
			hWarm = h;
		if (c == cycles)
			hEnd = h;
	}
	std::cout << "  [PURE LIBOBS SUMMARY] c5=" << hWarm << " -> c" << cycles << "=" << hEnd
		  << " (delta=" << (static_cast<int>(hEnd) - static_cast<int>(hWarm)) << " over "
		  << (cycles - 5) << " cycles)\n";

	obs_output_release(rb);
	obs_encoder_release(vEnc);
	obs_encoder_release(aEnc);
	obs_data_release(encS);
	obs_data_release(outS);
	obs_shutdown();
	return g_failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char **argv)
{
	base_set_log_handler(ObsLogHandler, nullptr);

	if (argc >= 2 && std::strcmp(argv[1], "--pure-libobs-attribution") == 0) {
		int cycles = (argc >= 3) ? std::atoi(argv[2]) : 15;
		if (cycles < 6)
			cycles = 6;
		return RunPureLibobsAttribution(cycles);
	}

	if (!obs_startup("zh-CN", nullptr, nullptr)) {
		std::cerr << "obs_startup failed\n";
		return 1;
	}

	RegisterTestSinkOutput();

	TEST_CHECK(LoadModuleDirect("../../core/obs-qsv11/obs-qsv11.dll",
				    "../../core/obs-qsv11/data"),
		   "Failed to load official obs-qsv11.dll");
	TEST_CHECK(LoadModuleDirect("../../plugins/obs-qsv-multiadapter/obs-qsv-multiadapter.dll",
				    "../../plugins/obs-qsv-multiadapter/data"),
		   "Failed to load obs-qsv-multiadapter.dll");
	obs_post_load_modules();

	bool foundLegacy = false;
	const char *encoderId = nullptr;
	for (size_t i = 0; obs_enum_encoder_types(i, &encoderId); ++i)
		foundLegacy |= std::strcmp(encoderId, "obs_qsv_ma_hevc") == 0;
	TEST_CHECK(!foundLegacy, "Legacy Raw encoder must be absent from registration");
	obs_data_t *earlySettings = obs_encoder_defaults("obs_qsv_ma_hevc_texture");
	obs_properties_t *earlyProperties = obs_get_encoder_properties("obs_qsv_ma_hevc_texture");
	obs_properties_apply_settings(earlyProperties, earlySettings);
	TEST_CHECK(!obs_data_has_user_value(earlySettings, "adapter_id"),
		   "Properties before video initialization must leave the GPU unselected");
	CheckReopenedSelection(earlySettings, "");
	obs_properties_destroy(earlyProperties);
	obs_data_release(earlySettings);
	if (!ResetObsVideo(2560, 1440, 60, 1, VIDEO_FORMAT_NV12, VIDEO_CS_709)) {
		obs_shutdown();
		return 1;
	}

	CheckEncoderProperties("en-US", "QuickSync HEVC (GPU Selection)", "Encoding GPU");
	CheckEncoderProperties("zh-CN", "QuickSync HEVC（可指定 GPU）", "编码 GPU");

	// ---- Test 1: UI First-Run Persistence & Unavailable Saved Key Preservation (B3) ----
	std::cout << "\n=== Test 1: Adapter Persistence & Unavailable Key Preservation (B3) ===\n";
	{
		obs_data_t *freshSettings = obs_encoder_defaults("obs_qsv_ma_hevc_texture");
		TEST_CHECK(freshSettings != nullptr, "obs_encoder_defaults returned null");
		TEST_CHECK(!obs_data_has_user_value(freshSettings, "adapter_id"),
			   "Fresh defaults should not have user value before UI apply");

		obs_properties_t *props = obs_get_encoder_properties("obs_qsv_ma_hevc_texture");
		obs_properties_apply_settings(props, freshSettings);
		TEST_CHECK(obs_data_has_user_value(freshSettings, "adapter_id"),
			   "Applying properties on unset profile must materialize concrete adapter_id");
		const char *matKey = obs_data_get_string(freshSettings, "adapter_id");
		std::cout << "  Materialized first-run adapter_id: " << (matKey ? matKey : "(null)")
			  << "\n";
		TEST_CHECK(matKey && std::strstr(matKey, "pci:8086:e20b:") != nullptr,
			   "First-run materialized adapter_id should match B580 rendering");
		CheckReopenedSelection(freshSettings, matKey ? matKey : "");
		obs_property_t *available = obs_properties_get(props, "adapter_id");
		std::string crossKey;
		for (size_t i = 0; i < obs_property_list_item_count(available); ++i) {
			const char *key = obs_property_list_item_string(available, i);
			if (key && matKey && std::strcmp(key, matKey) != 0)
				crossKey = key;
		}
		TEST_CHECK(!crossKey.empty(), "Expected a second HEVC GPU on the test host");
		obs_data_set_string(freshSettings, "adapter_id", crossKey.c_str());
		obs_properties_apply_settings(props, freshSettings);
		TEST_CHECK(crossKey == obs_data_get_string(freshSettings, "adapter_id"),
			   "Explicit cross-adapter GPU must survive property refresh");
		CheckReopenedSelection(freshSettings, crossKey);
		obs_encoder_t *textureEncoder = obs_video_encoder_create("obs_qsv_ma_hevc_texture",
			"cross_adapter", freshSettings, nullptr);
		obs_encoder_set_video(textureEncoder, obs_get_video());
		PacketRecorder textureRecorder{};
		obs_output_t *textureOutput = CreateSinkForEncoder("cross_adapter_sink", textureEncoder, &textureRecorder);
		TEST_CHECK(obs_output_start(textureOutput), "Explicit cross-adapter encoder should start");
		std::this_thread::sleep_for(std::chrono::milliseconds(1800));
		obs_output_stop(textureOutput);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		TEST_CHECK(textureRecorder.ptsList.size() >= 50 && textureRecorder.dtsMonotonic,
			   "Cross-adapter encoder should deliver ordered packets");
		obs_output_release(textureOutput);
		obs_encoder_release(textureEncoder);
		obs_properties_destroy(props);
		obs_data_release(freshSettings);

		const char *fakeKey = "pci:8086:dead:12345678@0000:09:00.0";
		obs_data_t *badSettings = obs_data_create();
		obs_data_set_string(badSettings, "adapter_id", fakeKey);
		obs_properties_t *props2 = obs_get_encoder_properties("obs_qsv_ma_hevc_texture");
		obs_properties_apply_settings(props2, badSettings);

		CheckReopenedSelection(badSettings, fakeKey);
		const char *afterKey = obs_data_get_string(badSettings, "adapter_id");
		TEST_CHECK(afterKey && std::strcmp(afterKey, fakeKey) == 0,
			   "Unavailable saved adapter_id must not be overwritten");

		obs_property_t *adapterProp = obs_properties_get(props2, "adapter_id");
		bool foundUnavailableLabel = false;
		const size_t cnt = obs_property_list_item_count(adapterProp);
		for (size_t i = 0; i < cnt; ++i) {
			const char *val = obs_property_list_item_string(adapterProp, i);
			const char *lbl = obs_property_list_item_name(adapterProp, i);
			if (val && std::strcmp(val, fakeKey) == 0 && lbl &&
			    (std::strstr(lbl, "不可用") || std::strstr(lbl, "Unavailable"))) {
				foundUnavailableLabel = true;
			}
		}
		TEST_CHECK(foundUnavailableLabel, "Dropdown must preserve [Unavailable] entry");
		obs_properties_destroy(props2);

		obs_encoder_t *badEnc =
			obs_video_encoder_create("obs_qsv_ma_hevc_texture", "test_unavail", badSettings,
						 nullptr);
		obs_encoder_set_video(badEnc, obs_get_video());
		PacketRecorder badRec{};
		obs_output_t *badOut = CreateSinkForEncoder("sink_unavail", badEnc, &badRec);
		bool started = obs_output_start(badOut);
		const char *lastErr = obs_encoder_get_last_error(badEnc);
		TEST_CHECK(!started && lastErr && std::strlen(lastErr) > 0,
			   "Unavailable saved GPU must fail with clear obs_encoder_set_last_error");
		obs_output_release(badOut);
		obs_encoder_release(badEnc);
		obs_data_release(badSettings);
	}

	// ---- Test 2: Concurrent Official obs_qsv11_hevc + obs_qsv_ma_hevc_texture (Q3 & B1 Tail) ----
	std::cout << "\n=== Test 2: Concurrent Dual Encode (obs_qsv11_hevc + obs_qsv_ma_hevc_texture) ===\n";
	{
		obs_data_t *maSettings = obs_data_create();
		obs_data_set_string(maSettings, "rate_control", "ICQ");
		obs_data_set_int(maSettings, "icq_quality", 28);
		obs_data_set_int(maSettings, "keyint_sec", 2);
		obs_data_set_int(maSettings, "bframes", 2);
		obs_data_set_string(maSettings, "low_power", "auto");

		obs_data_t *qsvSettings = obs_data_create();
		obs_data_set_string(qsvSettings, "rate_control", "ICQ");
		obs_data_set_int(qsvSettings, "icq_quality", 28);
		obs_data_set_int(qsvSettings, "keyint_sec", 2);
		obs_data_set_int(qsvSettings, "bframes", 2);

		obs_encoder_t *encMa =
			obs_video_encoder_create("obs_qsv_ma_hevc_texture", "dual_ma_hevc", maSettings,
						 nullptr);
		obs_encoder_t *encOfficial =
			obs_video_encoder_create("obs_qsv11_hevc", "dual_official_qsv", qsvSettings,
						 nullptr);
		obs_encoder_set_video(encMa, obs_get_video());
		obs_encoder_set_video(encOfficial, obs_get_video());

		PacketRecorder recMa{}, recOfficial{};
		obs_output_t *outMa = CreateSinkForEncoder("sink_ma", encMa, &recMa);
		obs_output_t *outOfficial =
			CreateSinkForEncoder("sink_official", encOfficial, &recOfficial);

		TEST_CHECK(obs_output_start(outOfficial), "Failed to start official obs_qsv11_hevc");
		TEST_CHECK(obs_output_start(outMa), "Failed to start obs_qsv_ma_hevc_texture concurrently");
		std::this_thread::sleep_for(std::chrono::milliseconds(2500));
		obs_output_stop(outMa);
		size_t officialBefore = 0;
		{
			std::lock_guard<std::mutex> lock(recOfficial.mtx);
			officialBefore = recOfficial.ptsList.size();
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		obs_output_stop(outOfficial);
		TEST_CHECK(recOfficial.ptsList.size() >= officialBefore + 20,
			   "Official texture consumer stopped after plugin consumer stopped");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));

		std::cout << "  obs_qsv_ma_hevc_texture: pkts=" << recMa.ptsList.size()
			  << ", idr=" << recMa.keyframeCount << ", dtsMono=" << recMa.dtsMonotonic
			  << ", lastPTS=" << (recMa.ptsList.empty() ? -1 : recMa.ptsList.back())
			  << "\n";
		std::cout << "  obs_qsv11_hevc:  pkts=" << recOfficial.ptsList.size()
			  << ", idr=" << recOfficial.keyframeCount
			  << ", dtsMono=" << recOfficial.dtsMonotonic
			  << ", lastPTS="
			  << (recOfficial.ptsList.empty() ? -1 : recOfficial.ptsList.back()) << "\n";

		TEST_CHECK(recMa.ptsList.size() >= 100 && recMa.dtsMonotonic,
			   "obs_qsv_ma_hevc_texture dual-encode invalid");
		TEST_CHECK(recOfficial.ptsList.size() >= 100 && recOfficial.dtsMonotonic,
			   "obs_qsv11_hevc dual-encode invalid");

		std::set<int64_t> maPtsSet(recMa.ptsList.begin(), recMa.ptsList.end());
		TEST_CHECK(maPtsSet.size() == recMa.ptsList.size(), "Duplicate PTS in obs_qsv_ma_hevc_texture");

		TEST_CHECK(obs_output_start(outMa), "Restart plugin for reverse stop order");
		TEST_CHECK(obs_output_start(outOfficial), "Restart official for reverse stop order");
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		obs_output_stop(outOfficial);
		size_t pluginBefore = 0;
		{
			std::lock_guard<std::mutex> lock(recMa.mtx);
			pluginBefore = recMa.ptsList.size();
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		obs_output_stop(outMa);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		TEST_CHECK(recMa.ptsList.size() >= pluginBefore + 20,
			   "Plugin texture consumer stopped after official consumer stopped");

		obs_output_release(outMa);
		obs_output_release(outOfficial);
		obs_encoder_release(encMa);
		obs_encoder_release(encOfficial);
		obs_data_release(maSettings);
		obs_data_release(qsvSettings);
	}

	// ---- Test 3: Shared-Encoder Concurrency (S3) ----
	std::cout << "\n=== Test 3: Shared-Encoder Concurrency ===\n";
	{
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "rate_control", "ICQ");
		obs_data_set_int(s, "icq_quality", 28);
		obs_data_set_int(s, "bframes", 2);
		obs_encoder_t *sharedEnc =
			obs_video_encoder_create("obs_qsv_ma_hevc_texture", "shared_hevc", s, nullptr);
		obs_encoder_set_video(sharedEnc, obs_get_video());

		PacketRecorder recA{}, recB{};
		obs_output_t *outA = CreateSinkForEncoder("sink_rec", sharedEnc, &recA);
		obs_output_t *outB = CreateSinkForEncoder("sink_rb", sharedEnc, &recB);

		TEST_CHECK(obs_output_start(outA), "Shared output A start failed");
		TEST_CHECK(obs_output_start(outB), "Shared output B start failed");
		std::this_thread::sleep_for(std::chrono::milliseconds(1000));
		obs_output_stop(outA);
		size_t bBefore = 0;
		{
			std::lock_guard<std::mutex> lk(recB.mtx);
			bBefore = recB.ptsList.size();
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(1000));
		obs_output_stop(outB);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));

		std::cout << "  Output A pkts=" << recA.ptsList.size()
			  << " | Output B before A stop=" << bBefore
			  << ", final=" << recB.ptsList.size() << "\n";
		TEST_CHECK(recA.ptsList.size() >= 30 && recB.ptsList.size() >= bBefore + 30 &&
				   recB.dtsMonotonic,
			   "Stopping first shared output disrupted second output");

		obs_output_release(outA);
		obs_output_release(outB);
		obs_encoder_release(sharedEnc);
		obs_data_release(s);
	}

	// ---- Test 4: Real frame_rate_divisor = 2 (Q2: 60fps -> 30fps effective, PTS step = 2) ----
	std::cout << "\n=== Test 4: Real frame_rate_divisor=2 (Q2) ===\n";
	{
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "rate_control", "CBR");
		obs_data_set_int(s, "bitrate", 5000);
		obs_data_set_int(s, "bframes", 2);
		obs_data_set_string(s, "adapter_id", "pci:8086:a780:d0001458@0000:00:02.0");
		obs_encoder_t *enc =
			obs_video_encoder_create("obs_qsv_ma_hevc_texture", "div2_hevc", s, nullptr);
		TEST_CHECK(obs_encoder_set_frame_rate_divisor(enc, 2),
			   "obs_encoder_set_frame_rate_divisor(2) failed");
		obs_encoder_set_video(enc, obs_get_video());
		PacketRecorder rec{};
		obs_output_t *out = CreateSinkForEncoder("sink_div2", enc, &rec);
		TEST_CHECK(obs_output_start(out), "divisor=2 start failed");
		std::this_thread::sleep_for(std::chrono::milliseconds(1500));
		obs_output_stop(out);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));

		bool allEvenPts = true;
		for (int64_t pts : rec.ptsList) {
			if ((pts % 2) != 0)
				allEvenPts = false;
		}
		std::cout << "  divisor=2 (1.5s @ 30fps eff): pkts=" << rec.ptsList.size()
			  << ", allEvenPts=" << allEvenPts << ", dtsMono=" << rec.dtsMonotonic
			  << "\n";
		TEST_CHECK(rec.ptsList.size() >= 25 && rec.ptsList.size() <= 55 && allEvenPts &&
				   rec.dtsMonotonic,
			   "frame_rate_divisor=2 packet rate or PTS stride invalid");

		obs_output_release(out);
		obs_encoder_release(enc);
		obs_data_release(s);
	}

	// ---- Test 5: VBR & CQP Smoke via Real libobs ----
	std::cout << "\n=== Test 5: Real libobs VBR & CQP Smoke ===\n";
	for (const char *rc : {"VBR", "CQP"}) {
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "rate_control", rc);
		obs_data_set_int(s, "bitrate", 8000);
		obs_data_set_int(s, "max_bitrate", 12000);
		obs_data_set_int(s, "cqp", 24);
		obs_data_set_int(s, "bframes", 2);
		obs_data_set_string(s, "latency", "low");

		obs_encoder_t *enc = obs_video_encoder_create("obs_qsv_ma_hevc_texture", rc, s, nullptr);
		obs_encoder_set_video(enc, obs_get_video());
		PacketRecorder rec{};
		obs_output_t *out = CreateSinkForEncoder(rc, enc, &rec);
		TEST_CHECK(obs_output_start(out), std::string("libobs ") + rc + " start failed");
		std::this_thread::sleep_for(std::chrono::milliseconds(1000));
		obs_output_stop(out);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));

		std::cout << "  " << rc << ": pkts=" << rec.ptsList.size()
			  << ", bytes=" << rec.totalBytes << ", dtsMono=" << rec.dtsMonotonic
			  << "\n";
		TEST_CHECK(rec.ptsList.size() >= 30 && rec.totalBytes > 0 && rec.dtsMonotonic,
			   std::string("libobs ") + rc + " smoke failed");
		obs_output_release(out);
		obs_encoder_release(enc);
		obs_data_release(s);
	}

	struct NumericCase {
		const char *rc, *field;
		long long value;
		bool valid;
	};
	const NumericCase numericCases[] = {
		{"CBR", "bitrate", -1, false}, {"VBR", "max_bitrate", LLONG_MAX, false},
		{"CBR", "bitrate", 65535, true}, {"CBR", "bitrate", 65536, true},
		{"VBR", "max_bitrate", 200000, true}, {"CQP", "bitrate", -1, true},
		{"CBR", "max_bitrate", -1, true}, {"CQP", "cqp", 65537, false},
		{"ICQ", "icq_quality", -1, false}, {"CBR", "keyint_sec", -1, false},
		{"CBR", "bframes", 65536, false},
	};
	for (const auto &test : numericCases) {
		obs_data_t *settings = obs_data_create();
		obs_data_set_string(settings, "rate_control", test.rc);
		// A stale hidden key must not override the mode shown in properties.
		obs_data_set_bool(settings, "cbr", true);
		obs_data_set_int(settings, test.field, test.value);
		auto *encoder = obs_video_encoder_create("obs_qsv_ma_hevc_texture", "numeric", settings, nullptr);
		obs_encoder_set_video(encoder, obs_get_video());
		PacketRecorder recorder{};
		auto *out = CreateSinkForEncoder("numeric_sink", encoder, &recorder);
		bool started = obs_output_start(out);
		const char *error = obs_encoder_get_last_error(encoder);
		TEST_CHECK(started == test.valid && (started || (error && std::strstr(error, test.field))),
			   std::string("Numeric configuration: ") + test.rc + " " + test.field);
		if (started) {
			obs_output_stop(out);
			for (int wait = 0; wait < 300 && obs_output_active(out); ++wait)
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			TEST_CHECK(!obs_output_active(out), "Numeric fixture stop timeout");
		}
		obs_output_release(out);
		obs_encoder_release(encoder);
		obs_data_release(settings);
	}

	// CPU-only encoder scaling cannot provide a GPU texture mix.
	{
		auto *settings = obs_data_create();
		auto *encoder = obs_video_encoder_create("obs_qsv_ma_hevc_texture", "cpu_scale", settings, nullptr);
		obs_encoder_set_video(encoder, obs_get_video());
		obs_encoder_set_scaled_size(encoder, 1280, 720);
		obs_encoder_set_gpu_scale_type(encoder, OBS_SCALE_DISABLE);
		PacketRecorder recorder{};
		auto *output = CreateSinkForEncoder("cpu_scale_sink", encoder, &recorder);
		TEST_CHECK(!obs_output_start(output), "CPU-only scaling must fail");
		const char *error = obs_encoder_get_last_error(encoder);
		TEST_CHECK(error && std::strlen(error), "CPU scaling must explain its failure");
		obs_output_release(output);
		obs_encoder_release(encoder);
		obs_data_release(settings);
	}

	// ---- Test 6: 8-bit No-active-NV12 Rejection & 10-bit/HDR Rejection (S1) ----
	std::cout << "\n=== Test 6: No-active-NV12 Rejection & P010/HDR Rejection (S1) ===\n";
	{
		TEST_CHECK(ResetObsVideo(1280, 720, 60, 1, VIDEO_FORMAT_BGRA, VIDEO_CS_709),
			   "ResetObsVideo BGRA failed");
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "rate_control", "CBR");
		obs_encoder_t *enc =
			obs_video_encoder_create("obs_qsv_ma_hevc_texture", "bgra_sdr", s, nullptr);
		obs_encoder_set_video(enc, obs_get_video());
		PacketRecorder rec{};
		obs_output_t *out = CreateSinkForEncoder("sink_bgra", enc, &rec);
		TEST_CHECK(!obs_output_start(out), "Output without an NV12 GPU texture must fail");
		std::this_thread::sleep_for(std::chrono::milliseconds(800));
		obs_output_stop(out);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		std::cout << "  BGRA SDR -> NV12: pkts=" << rec.ptsList.size()
			  << ", bytes=" << rec.totalBytes << "\n";
		TEST_CHECK(rec.ptsList.empty() && obs_encoder_get_last_error(enc),
			   "Output without NV12 texture must supply an error and no packets");
		obs_output_release(out);
		obs_encoder_release(enc);
		obs_data_release(s);

	}
	for (auto [format, color] : {std::make_pair(VIDEO_FORMAT_P010, VIDEO_CS_709),
				     std::make_pair(VIDEO_FORMAT_NV12, VIDEO_CS_2100_PQ),
				     std::make_pair(VIDEO_FORMAT_V210, VIDEO_CS_709),
				     std::make_pair(VIDEO_FORMAT_R10L, VIDEO_CS_709)}) {
		TEST_CHECK(ResetObsVideo(1280, 720, 60, 1, format, color),
			   "ResetObsVideo rejection fixture failed");
		obs_data_t *sHdr = obs_data_create();
		obs_encoder_t *encHdr =
			obs_video_encoder_create("obs_qsv_ma_hevc_texture", "hdr_reject", sHdr, nullptr);
		obs_encoder_set_video(encHdr, obs_get_video());
		PacketRecorder hdrRec{};
		obs_output_t *outHdr = CreateSinkForEncoder("sink_hdr", encHdr, &hdrRec);
		bool hdrStarted = obs_output_start(outHdr);
		const char *hdrErr = obs_encoder_get_last_error(encHdr);
		TEST_CHECK(!hdrStarted && hdrErr && std::strlen(hdrErr) > 0,
			   "Unsupported input must be rejected with clear obs_encoder_set_last_error");
		obs_output_release(outHdr);
		obs_encoder_release(encHdr);
		obs_data_release(sHdr);
	}

	obs_shutdown();
	std::cout << "\nobs_shutdown() complete.\n";

	if (g_failures == 0) {
		std::cout << "[PASS] All real libobs host integration tests passed!\n";
		return 0;
	}
	std::cerr << "[FAIL] " << g_failures << " libobs host integration assertion(s) failed.\n";
	return 1;
}
