// SPDX-License-Identifier: GPL-2.0-or-later
// Strict dual-GPU hardware verification suite for obs-qsv-multiadapter P1 backend.
// Verifies EVERY VPL return code, non-zero DataLength, DTS/PTS invariants, repeat_headers across >=3 GOPs,
// 25-cycle real-frame encode/close leak check, and dumps raw .h265 bitstreams for independent FFmpeg decode.

#include "vpl-encoder.hpp"
#include "vpl-runtime.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <vector>

using namespace qsv_ma;

namespace {

int g_failures = 0;

#define HW_CHECK(cond, msg)                                                                \
	do {                                                                               \
		if (!(cond)) {                                                             \
			std::cerr << "[FAIL] " << __FUNCTION__ << ":" << __LINE__ << " - " \
				  << (msg) << "\n";                                        \
			++g_failures;                                                      \
		}                                                                          \
	} while (0)

struct ProcessMetrics {
	DWORD handles = 0;
	size_t privateBytesMB = 0;
};

ProcessMetrics SampleMetrics()
{
	ProcessMetrics m{};
	GetProcessHandleCount(GetCurrentProcess(), &m.handles);
	PROCESS_MEMORY_COUNTERS_EX pmc{};
	if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc),
				 sizeof(pmc))) {
		m.privateBytesMB = pmc.PrivateUsage / (1024ULL * 1024ULL);
	}
	return m;
}

void FillSyntheticNv12(std::vector<uint8_t> &y, std::vector<uint8_t> &uv, uint32_t w, uint32_t h,
		       uint32_t yStride, uint32_t uvStride, uint32_t frameIdx)
{
	y.resize(static_cast<size_t>(yStride) * h);
	uv.resize(static_cast<size_t>(uvStride) * ((h + 1) / 2));

	for (uint32_t row = 0; row < h; ++row) {
		uint8_t *dst = y.data() + static_cast<size_t>(row) * yStride;
		for (uint32_t col = 0; col < w; ++col) {
			dst[col] = static_cast<uint8_t>(((col / 8 + row / 8 + frameIdx * 3) * 17) &
							0xFF);
		}
	}
	const uint32_t uvH = (h + 1) / 2;
	for (uint32_t row = 0; row < uvH; ++row) {
		uint8_t *dst = uv.data() + static_cast<size_t>(row) * uvStride;
		for (uint32_t col = 0; col < w; col += 2) {
			dst[col] = static_cast<uint8_t>(96 + ((row + frameIdx * 2) & 63));
			dst[col + 1] = static_cast<uint8_t>(96 + ((col / 2 + frameIdx * 5) & 63));
		}
	}
}

struct NalSummary {
	int audCount = 0;
	int vpsCount = 0;
	int spsCount = 0;
	int ppsCount = 0;
	int idrSliceCount = 0;
	bool orderValid = true;
};

NalSummary InspectHevcPacketNals(const std::vector<uint8_t> &pkt)
{
	NalSummary s{};
	std::vector<uint8_t> types;
	for (size_t i = 0; i + 4 < pkt.size(); ++i) {
		size_t hdr = 0;
		if (pkt[i] == 0 && pkt[i + 1] == 0 && pkt[i + 2] == 1) {
			hdr = i + 3;
		} else if (pkt[i] == 0 && pkt[i + 1] == 0 && pkt[i + 2] == 0 && pkt[i + 3] == 1) {
			hdr = i + 4;
			++i;
		} else {
			continue;
		}
		if (hdr < pkt.size()) {
			const uint8_t t = static_cast<uint8_t>((pkt[hdr] >> 1) & 0x3Fu);
			types.push_back(t);
			if (t == 35)
				++s.audCount;
			else if (t == 32)
				++s.vpsCount;
			else if (t == 33)
				++s.spsCount;
			else if (t == 34)
				++s.ppsCount;
			else if (t == 19 || t == 20)
				++s.idrSliceCount;
		}
	}

	// Verify canonical ordering among AUD/VPS/SPS/PPS if present before slice
	int lastRank = -1;
	for (uint8_t t : types) {
		int rank = -1;
		if (t == 35)
			rank = 0;
		else if (t == 32)
			rank = 1;
		else if (t == 33)
			rank = 2;
		else if (t == 34)
			rank = 3;
		else
			continue;
		if (rank < lastRank)
			s.orderValid = false;
		lastRank = rank;
	}
	return s;
}

struct EncodeCaseResult {
	bool ok = false;
	size_t packets = 0;
	size_t keyframes = 0;
	size_t totalBytes = 0;
	NegotiatedInfo negotiated{};
	std::vector<EncodedPacket> allPackets;
	std::vector<uint8_t> extraData;
};

EncodeCaseResult RunEncodeCase(const std::string &caseName, const AdapterInfo &adapter,
			       const EncoderConfig &cfg, uint32_t numFrames,
			       const std::filesystem::path &dumpDir,
			       bool testStridePadding = false)
{
	EncodeCaseResult res{};
	auto logger = [&](LogLevel lvl, const std::string &msg) {
		if (lvl == LogLevel::Warning || lvl == LogLevel::Error) {
			std::cout << "  [" << caseName << "] "
				  << (lvl == LogLevel::Warning ? "WARN: " : "ERR: ") << msg << "\n";
		}
	};

	VplEncoder enc(logger);
	std::string err;
	if (!enc.Init(adapter, cfg, &err)) {
		std::cerr << "[FAIL] " << caseName << ": Init failed: " << err << "\n";
		++g_failures;
		return res;
	}
	res.negotiated = enc.Negotiated();
	res.extraData = enc.ExtraData();

	const uint32_t yStride = testStridePadding ? (cfg.width + 64) : cfg.width;
	const uint32_t uvStride = testStridePadding ? (cfg.width + 128) : cfg.width;
	std::vector<uint8_t> yBuf, uvBuf;
	std::set<int64_t> expectedPts;

	for (uint32_t i = 0; i < numFrames; ++i) {
		FillSyntheticNv12(yBuf, uvBuf, cfg.width, cfg.height, yStride, uvStride, i);
		RawNv12Frame f{};
		f.yPlane = yBuf.data();
		f.yLinesize = yStride;
		f.uvPlane = uvBuf.data();
		f.uvLinesize = uvStride;
		f.obsPts = static_cast<int64_t>(i) * static_cast<int64_t>(cfg.fpsDen);
		expectedPts.insert(f.obsPts);

		EncodedPacket *pkt = nullptr;
		bool got = false;
		if (!enc.EncodeFrame(f, &pkt, &got, &err)) {
			std::cerr << "[FAIL] " << caseName << ": EncodeFrame(" << i
				  << ") failed: " << err << "\n";
			++g_failures;
			return res;
		}
		if (got) {
			HW_CHECK(pkt != nullptr && !pkt->data.empty(),
				 caseName + ": received_packet=true with empty data");
			res.allPackets.push_back(*pkt);
		}
	}

	if (!enc.Drain(res.allPackets, &err)) {
		std::cerr << "[FAIL] " << caseName << ": Drain failed: " << err << "\n";
		++g_failures;
		return res;
	}

	enc.Close();

	// Strict packet invariants: exact frame count, non-zero bytes, monotonic decode-order DTS, 1:1 PTS
	HW_CHECK(res.allPackets.size() == numFrames,
		 caseName + ": expected " + std::to_string(numFrames) + " packets, got " +
			 std::to_string(res.allPackets.size()));

	std::set<int64_t> seenPts;
	bool first = true;
	int64_t prevDts = 0;
	for (size_t i = 0; i < res.allPackets.size(); ++i) {
		const auto &p = res.allPackets[i];
		HW_CHECK(!p.data.empty(), caseName + ": packet " + std::to_string(i) + " empty");
		if (!first) {
			HW_CHECK(p.dts > prevDts,
				 caseName + ": non-monotonic DTS at pkt " + std::to_string(i) +
					 " (" + std::to_string(prevDts) + " -> " +
					 std::to_string(p.dts) + ")");
		}
		first = false;
		prevDts = p.dts;
		HW_CHECK(seenPts.insert(p.pts).second,
			 caseName + ": duplicate PTS " + std::to_string(p.pts));
		if (p.keyframe)
			++res.keyframes;
		res.totalBytes += p.data.size();
	}
	HW_CHECK(seenPts == expectedPts,
		 caseName + ": output PTS set does not match input PTS set 1:1");

	// Dump Annex-B stream for independent software FFmpeg HEVC decoding
	if (!dumpDir.empty()) {
		std::filesystem::create_directories(dumpDir);
		std::ofstream ofs(dumpDir / (caseName + ".h265"), std::ios::binary);
		if (!cfg.repeatHeaders && !res.extraData.empty()) {
			ofs.write(reinterpret_cast<const char *>(res.extraData.data()),
				  static_cast<std::streamsize>(res.extraData.size()));
		}
		for (const auto &p : res.allPackets) {
			ofs.write(reinterpret_cast<const char *>(p.data.data()),
				  static_cast<std::streamsize>(p.data.size()));
		}
	}

	res.packets = res.allPackets.size();
	res.ok = true;
	std::cout << "[CASE] " << caseName << " | GPU=" << adapter.displayLabel
		  << " | pkts=" << res.packets << " | idr=" << res.keyframes
		  << " | bytes=" << res.totalBytes << " | LP=" << res.negotiated.lowPower
		  << " | LA=" << res.negotiated.lookAheadDepth
		  << " | Async=" << res.negotiated.asyncDepth
		  << " | IDRInt=" << res.negotiated.idrInterval << "\n";
	return res;
}

} // namespace

int main(int argc, char **argv)
{
	std::filesystem::path dumpDir = "_sandbox/test-out/hw-matrix";
	if (argc > 1)
		dumpDir = argv[1];
	std::filesystem::create_directories(dumpDir);

	// ---- Task 2.3: Adapter Discovery Smoke Test ----
	std::string err;
	const auto adapters = VplRuntime::Instance().GetAdapters(&err);
	std::cout << "=== Task 2.3: Physical Intel Adapter Discovery ===\n";
	for (const auto &a : adapters) {
		std::cout << "  - " << a.displayLabel << " | key=" << a.persistentKey
			  << " | implIdx=" << a.implIdx << " | API=" << a.apiMajor << "."
			  << a.apiMinor << " | LUID=0x" << std::hex << a.luid << std::dec
			  << " | HEVC=" << a.supportsHevc << " AVC=" << a.supportsAvc
			  << " AV1=" << a.supportsAv1 << "\n";
	}
	HW_CHECK(adapters.size() == 2,
		 "Expected exactly 2 deduplicated physical Intel GPUs (UHD 770 + Arc B580)");

	const AdapterInfo *uhd = nullptr;
	const AdapterInfo *b580 = nullptr;
	for (const auto &a : adapters) {
		if (!a.isDiscrete)
			uhd = &a;
		else
			b580 = &a;
	}
	HW_CHECK(uhd != nullptr && b580 != nullptr, "Expected both iGPU (UHD 770) and dGPU (B580)");
	if (!uhd || !b580) {
		VplRuntime::Instance().Shutdown();
		return 1;
	}

	// Verify initial preselection when OBS renders on B580 picks UHD 770
	{
		std::string reason;
		auto def = SelectInitialDefaultAdapter(adapters, CodecKind::HEVC, b580->luid, &reason);
		HW_CHECK(def.has_value() && def->luid == uhd->luid,
			 "Expected UHD 770 preselected when OBS renders on B580");
		std::cout << "  Preselection (OBS on B580): " << reason << "\n";
	}

	// ---- Task 3.1: >= 25 Real-Frame Encode/Close Leak Soak ----
	std::cout << "\n=== Task 3.1: 25-Cycle Real-Frame Encode/Close Lifecycle Soak (UHD 770) ===\n";
	{
		EncoderConfig soakCfg{};
		soakCfg.width = 1280;
		soakCfg.height = 720;
		soakCfg.fpsNum = 60;
		soakCfg.fpsDen = 1;
		soakCfg.rateControl = RateControlMode::ICQ;
		soakCfg.icqQuality = 28;
		soakCfg.bframes = 2;
		soakCfg.lowPower = LowPowerMode::Auto;

		std::vector<uint8_t> yBuf, uvBuf;
		FillSyntheticNv12(yBuf, uvBuf, soakCfg.width, soakCfg.height, soakCfg.width,
				  soakCfg.width, 0);

		ProcessMetrics warmupMetrics{};
		ProcessMetrics finalMetrics{};
		for (int cycle = 1; cycle <= 25; ++cycle) {
			VplEncoder enc;
			std::string cErr;
			HW_CHECK(enc.Init(*uhd, soakCfg, &cErr),
				 "Soak cycle " + std::to_string(cycle) + " Init failed: " + cErr);
			std::vector<EncodedPacket> pkts;
			for (uint32_t f = 0; f < 15; ++f) {
				RawNv12Frame rf{yBuf.data(), soakCfg.width, uvBuf.data(),
						soakCfg.width, static_cast<int64_t>(f)};
				EncodedPacket *outP = nullptr;
				bool got = false;
				HW_CHECK(enc.EncodeFrame(rf, &outP, &got, &cErr),
					 "Soak EncodeFrame failed: " + cErr);
				if (got && outP) {
					HW_CHECK(!outP->data.empty(), "Soak packet empty");
					pkts.push_back(*outP);
				}
			}
			HW_CHECK(enc.Drain(pkts, &cErr), "Soak Drain failed: " + cErr);
			HW_CHECK(pkts.size() == 15, "Soak expected 15 packets");
			enc.Close();

			if (cycle == 5 || cycle == 15 || cycle == 25) {
				Sleep(50);
				auto m = SampleMetrics();
				std::cout << "  Cycle " << cycle << ": handles=" << m.handles
					  << ", privateMB=" << m.privateBytesMB << "\n";
				if (cycle == 5)
					warmupMetrics = m;
				if (cycle == 25)
					finalMetrics = m;
			}
		}
		// Allow small OS runtime noise (<= 20 handles across 20 post-warmup cycles; leak was +12/cycle = +240)
		const int handleDelta =
			static_cast<int>(finalMetrics.handles) - static_cast<int>(warmupMetrics.handles);
		const int memDeltaMB = static_cast<int>(finalMetrics.privateBytesMB) -
				       static_cast<int>(warmupMetrics.privateBytesMB);
		std::cout << "  Post-warmup delta (cycle 5 -> 25): handles=" << handleDelta
			  << ", privateMB=" << memDeltaMB << "\n";
		HW_CHECK(handleDelta <= 20, "Handle count grew unboundedly during 25-cycle soak");
		HW_CHECK(memDeltaMB <= 64, "Private memory grew unboundedly during 25-cycle soak");
	}

	// ---- Task 3.4: Strict Dual-GPU Verification Matrix ----
	std::cout << "\n=== Task 3.4: Strict Dual-GPU Backend Verification Matrix ===\n";

	// 1. UHD 770 Default CBR + LowPower=Auto + Latency=Normal + B=3
	{
		EncoderConfig cfg{};
		cfg.width = 1920;
		cfg.height = 1080;
		cfg.fpsNum = 60;
		cfg.fpsDen = 1;
		cfg.rateControl = RateControlMode::CBR;
		cfg.targetBitrateKbps = 5000;
		cfg.bframes = 3;
		cfg.latency = LatencyMode::Normal;
		cfg.lowPower = LowPowerMode::Auto;
		auto r = RunEncodeCase("uhd_cbr_default_1080p60", *uhd, cfg, 45, dumpDir, true);
		HW_CHECK(r.ok && r.negotiated.idrInterval == 1, "UHD default CBR failed");
	}

	// 2. UHD 770 VBR + Latency=Low + B=2
	{
		EncoderConfig cfg{};
		cfg.width = 1920;
		cfg.height = 1080;
		cfg.fpsNum = 60;
		cfg.fpsDen = 1;
		cfg.rateControl = RateControlMode::VBR;
		cfg.targetBitrateKbps = 8000;
		cfg.maxBitrateKbps = 12000;
		cfg.bframes = 2;
		cfg.latency = LatencyMode::Low;
		cfg.lowPower = LowPowerMode::On;
		RunEncodeCase("uhd_vbr_low_b2", *uhd, cfg, 40, dumpDir);
	}

	// 3. UHD 770 CQP + Ultra-Low (AsyncDepth=1) + B=0
	{
		EncoderConfig cfg{};
		cfg.width = 1920;
		cfg.height = 1080;
		cfg.fpsNum = 60;
		cfg.fpsDen = 1;
		cfg.rateControl = RateControlMode::CQP;
		cfg.cqp = 24;
		cfg.bframes = 0;
		cfg.latency = LatencyMode::UltraLow;
		cfg.lowPower = LowPowerMode::Auto;
		auto r = RunEncodeCase("uhd_cqp_ultralow_b0", *uhd, cfg, 30, dumpDir);
		HW_CHECK(r.ok && r.negotiated.asyncDepth == 1,
			 "Ultra-low latency must negotiate AsyncDepth==1");
	}

	// 4. UHD 770 ICQ 1440p60 (user's target recording workload)
	{
		EncoderConfig cfg{};
		cfg.width = 2560;
		cfg.height = 1440;
		cfg.fpsNum = 60;
		cfg.fpsDen = 1;
		cfg.rateControl = RateControlMode::ICQ;
		cfg.icqQuality = 28;
		cfg.keyintSec = 2;
		cfg.bframes = 2;
		cfg.latency = LatencyMode::Normal;
		cfg.lowPower = LowPowerMode::Auto;
		RunEncodeCase("uhd_icq28_1440p60", *uhd, cfg, 60, dumpDir);
	}

	// 5. Arc B580 Default CBR + LowPower=Auto + Latency=Normal (verifies CBR+LA bounded fallback!)
	{
		EncoderConfig cfg{};
		cfg.width = 1920;
		cfg.height = 1080;
		cfg.fpsNum = 60;
		cfg.fpsDen = 1;
		cfg.rateControl = RateControlMode::CBR;
		cfg.targetBitrateKbps = 5000;
		cfg.bframes = 3;
		cfg.latency = LatencyMode::Normal;
		cfg.lowPower = LowPowerMode::Auto;
		RunEncodeCase("b580_cbr_default_la_fallback", *b580, cfg, 45, dumpDir);
	}

	// 6. Arc B580 VBR, CQP, ICQ
	{
		EncoderConfig cfg{};
		cfg.width = 1920;
		cfg.height = 1080;
		cfg.fpsNum = 60;
		cfg.fpsDen = 1;
		cfg.rateControl = RateControlMode::VBR;
		cfg.targetBitrateKbps = 8000;
		cfg.maxBitrateKbps = 12000;
		cfg.bframes = 2;
		cfg.latency = LatencyMode::Low;
		RunEncodeCase("b580_vbr", *b580, cfg, 30, dumpDir);

		cfg.rateControl = RateControlMode::CQP;
		cfg.cqp = 24;
		cfg.bframes = 0;
		cfg.latency = LatencyMode::UltraLow;
		auto rCqp = RunEncodeCase("b580_cqp_ultralow", *b580, cfg, 30, dumpDir);
		HW_CHECK(rCqp.ok && rCqp.negotiated.asyncDepth == 1,
			 "B580 ultra-low must negotiate AsyncDepth==1");

		cfg.rateControl = RateControlMode::ICQ;
		cfg.icqQuality = 28;
		cfg.bframes = 2;
		cfg.latency = LatencyMode::Normal;
		RunEncodeCase("b580_icq28", *b580, cfg, 30, dumpDir);
	}

	// 7. Non-integer FPS (59.94 = 60000/1001) + Scaled non-16-multiple resolution (1600x900) + B=3
	{
		EncoderConfig cfg{};
		cfg.width = 1600;
		cfg.height = 900;
		cfg.fpsNum = 60000;
		cfg.fpsDen = 1001;
		cfg.rateControl = RateControlMode::ICQ;
		cfg.icqQuality = 26;
		cfg.keyintSec = 1;
		cfg.bframes = 3;
		cfg.latency = LatencyMode::Normal;
		auto r = RunEncodeCase("uhd_5994fps_scaled_1600x900_b3", *uhd, cfg, 75, dumpDir, true);
		HW_CHECK(r.ok && !r.allPackets.empty() && r.allPackets[0].dts < 0,
			 "B=3 at 59.94 fps should produce negative initial DTS");
	}

	// 8. repeat_headers=true across >= 3 GOPs + standalone decode from 2nd & 3rd IDR!
	{
		EncoderConfig cfg{};
		cfg.width = 1280;
		cfg.height = 720;
		cfg.fpsNum = 30;
		cfg.fpsDen = 1;
		cfg.rateControl = RateControlMode::CBR;
		cfg.targetBitrateKbps = 4000;
		cfg.keyintSec = 1; // 30 frames/GOP => 100 frames yields 4 IDRs (0, 30, 60, 90)
		cfg.bframes = 2;
		cfg.latency = LatencyMode::Low;
		cfg.repeatHeaders = true;
		auto r = RunEncodeCase("uhd_repeat_headers_3gops", *uhd, cfg, 100, dumpDir);
		HW_CHECK(r.ok && r.keyframes >= 3,
			 "repeat_headers test must span >= 3 IDR keyframes");

		std::vector<size_t> idrIndices;
		for (size_t i = 0; i < r.allPackets.size(); ++i) {
			if (r.allPackets[i].keyframe) {
				idrIndices.push_back(i);
				const auto nal = InspectHevcPacketNals(r.allPackets[i].data);
				HW_CHECK(nal.vpsCount == 1 && nal.spsCount == 1 && nal.ppsCount == 1,
					 "IDR pkt " + std::to_string(i) +
						 " must have exactly 1 VPS/SPS/PPS (got " +
						 std::to_string(nal.vpsCount) + "/" +
						 std::to_string(nal.spsCount) + "/" +
						 std::to_string(nal.ppsCount) + ")");
				HW_CHECK(nal.orderValid,
					 "IDR pkt " + std::to_string(i) +
						 " violated AUD->VPS->SPS->PPS NAL order");
			}
		}

		// Write standalone tail bitstreams starting at 2nd and 3rd IDR (NO extra_data prepended!)
		if (idrIndices.size() >= 3) {
			for (size_t k : {size_t(1), size_t(2)}) {
				std::ofstream ofs(dumpDir / ("uhd_repeat_headers_from_idr" +
							     std::to_string(k + 1) + ".h265"),
						  std::ios::binary);
				for (size_t i = idrIndices[k]; i < r.allPackets.size(); ++i) {
					ofs.write(reinterpret_cast<const char *>(
							  r.allPackets[i].data.data()),
						  static_cast<std::streamsize>(
							  r.allPackets[i].data.size()));
				}
			}
		}
	}

	// 9. Fatal-error fast teardown + clean restart
	std::cout << "\n=== Fatal Fast-Teardown & Clean Restart Verification ===\n";
	{
		EncoderConfig cfg{};
		cfg.width = 1280;
		cfg.height = 720;
		cfg.fpsNum = 60;
		cfg.fpsDen = 1;
		cfg.rateControl = RateControlMode::ICQ;
		cfg.icqQuality = 28;
		cfg.bframes = 2;

		VplEncoder enc;
		HW_CHECK(enc.Init(*uhd, cfg, &err), "Fatal-test Init failed: " + err);
		std::vector<uint8_t> yBuf, uvBuf;
		FillSyntheticNv12(yBuf, uvBuf, cfg.width, cfg.height, cfg.width, cfg.width, 0);
		for (uint32_t i = 0; i < 5; ++i) {
			RawNv12Frame f{yBuf.data(), cfg.width, uvBuf.data(), cfg.width,
				       static_cast<int64_t>(i)};
			EncodedPacket *p = nullptr;
			bool got = false;
			HW_CHECK(enc.EncodeFrame(f, &p, &got, &err), "Pre-fatal encode failed");
		}
		enc.SimulateFatalStateForTest("simulated device lost");
		// Subsequent EncodeFrame must fail immediately without touching GPU
		{
			RawNv12Frame f{yBuf.data(), cfg.width, uvBuf.data(), cfg.width, 5};
			EncodedPacket *p = nullptr;
			bool got = false;
			std::string fErr;
			HW_CHECK(!enc.EncodeFrame(f, &p, &got, &fErr),
				 "EncodeFrame in fatal state must return false");
		}
		const auto t0 = std::chrono::steady_clock::now();
		enc.Close();
		const auto closeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
					     std::chrono::steady_clock::now() - t0)
					     .count();
		std::cout << "  Fatal Close() elapsed: " << closeMs << " ms\n";
		HW_CHECK(closeMs < 2000, "Fatal Close() must skip secondary 60s wait");

		// Fresh encoder restarts cleanly on the same GPU
		RunEncodeCase("uhd_post_fatal_restart", *uhd, cfg, 20, dumpDir);
	}

	VplRuntime::Instance().Shutdown();

	if (g_failures == 0) {
		std::cout << "\n[PASS] All dual-GPU hardware matrix tests passed!\n";
		return 0;
	}
	std::cerr << "\n[FAIL] " << g_failures << " hardware matrix assertion(s) failed.\n";
	return 1;
}
