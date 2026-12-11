// SPDX-License-Identifier: GPL-2.0-or-later
// Strict dual-GPU hardware verification suite for obs-qsv-multiadapter P1 backend.
// Covers:
//   - Physical dual-GPU discovery & IDD exclusion (Task 2.3)
//   - 25-cycle real-frame WITH-DRAIN and NO-DRAIN (OBS destroy path) handle/memory checks on BOTH GPUs (B2 / Task 3.1)
//   - Repeated partial-Init failure cleanup verification (B2)
//   - Full UHD 770 + Arc B580 matrix: 4 RCs, LowPower=Auto/On/Off (Q2), ultra-low/low/normal, bframes=0/2/3,
//     59.94 fps + scaled 1600x900, 3+ GOP repeat_headers + standalone 2nd/3rd IDR tails, fatal fast close + restart.

#include "vpl-encoder.hpp"
#include "vpl-runtime.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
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
	if (!GetProcessHandleCount(GetCurrentProcess(), &m.handles))
		throw std::runtime_error("GetProcessHandleCount failed");
	PROCESS_MEMORY_COUNTERS_EX pmc{};
	if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc),
				 sizeof(pmc)))
		throw std::runtime_error("GetProcessMemoryInfo failed");
	m.privateBytesMB = pmc.PrivateUsage / (1024ULL * 1024ULL);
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
	const auto diag = enc.LastCloseDiagnostics();
	HW_CHECK(diag.encodeCloseStatus == MFX_ERR_NONE && diag.sessionCloseStatus == MFX_ERR_NONE,
		 caseName + ": Close reported non-MFX_ERR_NONE");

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
				 caseName + ": non-monotonic DTS at pkt " + std::to_string(i));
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

void RunDirectCloseSoak(const std::string &label, const AdapterInfo &adapter,
			const EncoderConfig &cfg, int totalCycles, bool callExplicitDrain)
{
	std::vector<uint8_t> yBuf, uvBuf;
	FillSyntheticNv12(yBuf, uvBuf, cfg.width, cfg.height, cfg.width, cfg.width, 0);

	ProcessMetrics warm{};
	ProcessMetrics end{};
	for (int c = 1; c <= totalCycles; ++c) {
		VplEncoder enc;
		std::string err;
		HW_CHECK(enc.Init(adapter, cfg, &err),
			 label + " cycle " + std::to_string(c) + " Init failed: " + err);
		std::vector<EncodedPacket> pkts;
		for (uint32_t f = 0; f < 15; ++f) {
			RawNv12Frame rf{yBuf.data(), cfg.width, uvBuf.data(), cfg.width,
					static_cast<int64_t>(f)};
			EncodedPacket *outP = nullptr;
			bool got = false;
			HW_CHECK(enc.EncodeFrame(rf, &outP, &got, &err),
				 label + " EncodeFrame failed: " + err);
			if (got && outP) {
				HW_CHECK(!outP->data.empty(), label + " empty packet");
				pkts.push_back(*outP);
			}
		}
		if (callExplicitDrain) {
			HW_CHECK(enc.Drain(pkts, &err), label + " Drain failed: " + err);
			HW_CHECK(pkts.size() == 15, label + " expected 15 drained packets");
		}
		enc.Close();
		const auto diag = enc.LastCloseDiagnostics();
		HW_CHECK(diag.reachedMoreData && diag.unfinishedInFlight == 0 &&
				 diag.encodeCloseStatus == MFX_ERR_NONE &&
				 diag.sessionCloseStatus == MFX_ERR_NONE,
			 label + " Close diagnostics incomplete on cycle " + std::to_string(c));

		if (c == 5) {
			Sleep(50);
			warm = SampleMetrics();
		}
		if (c == totalCycles) {
			Sleep(50);
			end = SampleMetrics();
		}
	}

	const int hDelta = static_cast<int>(end.handles) - static_cast<int>(warm.handles);
	const int mDelta = static_cast<int>(end.privateBytesMB) - static_cast<int>(warm.privateBytesMB);
	std::cout << "  [SOAK] " << label << " (" << totalCycles << " cyc, "
		  << (callExplicitDrain ? "WITH-DRAIN" : "NO-DRAIN/OBS-destroy")
		  << "): c5=" << warm.handles << " -> c" << totalCycles << "=" << end.handles
		  << " (handle_delta=" << hDelta << ", mem_delta=" << mDelta << "MB)\n";
	HW_CHECK(hDelta <= 4, label + ": handle count grew during direct-close soak");
	HW_CHECK(mDelta <= 64, label + ": private memory grew unboundedly");
	HW_CHECK(VplRuntime::Instance().ActiveSessionCount() == 0,
		 label + ": active session count must be 0 after soak");
}

} // namespace

int main(int argc, char **argv)
{
	std::filesystem::path dumpDir = "_sandbox/test-out/hw-matrix";
	bool b580MemSoakOnly = false;
	bool b580CbrSoakOnly = false;
	int b580MemSoakCycles = 80;
	if (argc == 2 && std::string(argv[1]) == "--texture-rejection") {
		using Microsoft::WRL::ComPtr;
		ComPtr<ID3D11Device> device;
		HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
					       nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
		if (FAILED(hr))
			return 1;
		ComPtr<IDXGIDevice> dxgi;
		ComPtr<IDXGIAdapter> adapter;
		DXGI_ADAPTER_DESC adapterDesc{};
		if (FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
		    FAILED(adapter->GetDesc(&adapterDesc)))
			return 1;
		uint64_t luid;
		std::memcpy(&luid, &adapterDesc.AdapterLuid, sizeof(luid));
		const auto adapters = VplRuntime::Instance().GetAdapters();
		const auto target = std::find_if(adapters.begin(), adapters.end(),
						 [&](const AdapterInfo &a) { return a.luid == luid; });
		if (target == adapters.end())
			return 1;
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = 1280;
		desc.Height = 720;
		desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
		ComPtr<ID3D11Texture2D> resource;
		ComPtr<IDXGIResource> shared;
		ComPtr<IDXGIKeyedMutex> mutex;
		HANDLE handle{};
		if (FAILED(device->CreateTexture2D(&desc, nullptr, &resource)) ||
		    FAILED(resource.As(&shared)) || FAILED(resource.As(&mutex)) ||
		    FAILED(shared->GetSharedHandle(&handle)))
			return 1;
		for (HANDLE input : {static_cast<HANDLE>(nullptr), handle}) {
			VplEncoder encoder;
			EncoderConfig config;
			config.width = desc.Width;
			config.height = desc.Height;
			std::string err;
			if (!encoder.Init(*target, config, &err))
				return 1;
			uint64_t key = 0;
			SharedNv12Texture frame{input, 0, 1, &key, 0};
			EncodedPacket *packet = nullptr;
			bool received = false;
			HW_CHECK(!encoder.EncodeTexture(frame, &packet, &received, &err) && encoder.HasFatalError() &&
					 err.find(input ? "NV12" : "handle") != std::string::npos,
				 "Expected a specific invalid texture error: " + err);
			HW_CHECK(key == 0 && !received && !packet, "Rejected input changed handoff or packet");
		}
		if (mutex->AcquireSync(0, 0) != S_OK || mutex->ReleaseSync(0) != S_OK)
			return 1;
		// A real NV12 mutex starts at key 0. Asking for key 7 must time out
		// without releasing key 1 or disturbing the available key.
		desc.Format = DXGI_FORMAT_NV12;
		if (FAILED(device->CreateTexture2D(&desc, nullptr, &resource)) ||
		    FAILED(resource.As(&shared)) || FAILED(resource.As(&mutex)) ||
		    FAILED(shared->GetSharedHandle(&handle)))
			return 1;
		{
			VplEncoder encoder;
			EncoderConfig config;
			config.width = desc.Width;
			config.height = desc.Height;
			std::string err;
			if (!encoder.Init(*target, config, &err))
				return 1;
			uint64_t key = 7;
			SharedNv12Texture frame{handle, key, 1, &key, 0};
			EncodedPacket *packet = nullptr;
			bool received = false;
			HW_CHECK(!encoder.EncodeTexture(frame, &packet, &received, &err) &&
					 encoder.HasFatalError() && err.find("mutex timed out") != std::string::npos,
				 "Expected keyed mutex timeout: " + err);
			HW_CHECK(key == 7 && !received && !packet, "Timeout changed handoff or packet");
			HW_CHECK(mutex->AcquireSync(0, 0) == S_OK && mutex->ReleaseSync(0) == S_OK,
				 "Timeout disturbed original available key");
		}
		VplRuntime::Instance().Shutdown();
		std::cout << "Texture rejection failures: " << g_failures << "\n";
		return g_failures ? 1 : 0;
	}
	if (argc > 1 && std::string(argv[1]) == "--b580-mem-soak") {
		b580MemSoakOnly = true;
		if (argc > 2)
			b580MemSoakCycles = std::max(20, std::atoi(argv[2]));
	} else if (argc > 1 && std::string(argv[1]) == "--b580-cbr-soak") {
		b580CbrSoakOnly = true;
		b580MemSoakCycles = argc > 2 ? std::max(20, std::atoi(argv[2])) : 50;
	} else if (argc > 1) {
		dumpDir = argv[1];
	}
	if (!b580MemSoakOnly && !b580CbrSoakOnly)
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

	if (b580MemSoakOnly || b580CbrSoakOnly) {
		std::cout << "\n=== Focused Arc B580 "
			  << (b580CbrSoakOnly ? "CBR+LookAhead fallback" : "ICQ")
			  << " NO-DRAIN resource observation (" << b580MemSoakCycles
			  << " cycles, equal +5s/+15s rest at c5, midpoint, and end) ===\n";
		EncoderConfig cfg{};
		cfg.width = b580CbrSoakOnly ? 1280 : 1920;
		cfg.height = b580CbrSoakOnly ? 720 : 1080;
		cfg.fpsNum = 60;
		cfg.fpsDen = 1;
		cfg.rateControl = b580CbrSoakOnly ? RateControlMode::CBR : RateControlMode::ICQ;
		cfg.targetBitrateKbps = 5000;
		cfg.icqQuality = 28;
		cfg.keyintSec = b580CbrSoakOnly ? 0 : 2;
		cfg.bframes = b580CbrSoakOnly ? 3 : 2;
		cfg.latency = b580CbrSoakOnly ? LatencyMode::Normal : LatencyMode::Low;
		cfg.lowPower = LowPowerMode::Auto;

		std::vector<uint8_t> yBuf, uvBuf;
		FillSyntheticNv12(yBuf, uvBuf, cfg.width, cfg.height, cfg.width, cfg.width, 0);

		ProcessMetrics mWarm0{}, mWarm5{}, mWarm15{};
		ProcessMetrics mMid0{}, mMid5{}, mMid15{};
		ProcessMetrics mEnd0{}, mEnd5{}, mEnd15{};
		for (int c = 1; c <= b580MemSoakCycles; ++c) {
			VplEncoder enc;
			HW_CHECK(enc.Init(*b580, cfg, &err),
				 "B580 mem soak Init failed c" + std::to_string(c) + ": " + err);
			if (b580CbrSoakOnly && c == 1) {
				const auto lookAheadDepth = enc.Negotiated().lookAheadDepth;
				std::cout << "  effective LookAheadDepth=" << lookAheadDepth << '\n';
				HW_CHECK(lookAheadDepth == 0,
					 "Expected CBR+LookAhead fallback to driver default on this adapter");
			}
			for (uint32_t f = 0; f < 15; ++f) {
				RawNv12Frame rf{yBuf.data(), cfg.width, uvBuf.data(), cfg.width,
						static_cast<int64_t>(f)};
				EncodedPacket *outP = nullptr;
				bool got = false;
				HW_CHECK(enc.EncodeFrame(rf, &outP, &got, &err),
					 "B580 mem soak EncodeFrame failed: " + err);
			}
			// NO-DRAIN (OBS destroy path)
			enc.Close();
			const auto diag = enc.LastCloseDiagnostics();
			HW_CHECK(diag.reachedMoreData && diag.unfinishedInFlight == 0 &&
					 diag.encodeCloseStatus == MFX_ERR_NONE &&
					 diag.sessionCloseStatus == MFX_ERR_NONE,
				 "B580 mem soak Close diagnostics incomplete");

			if (c == 5) {
				Sleep(50);
				mWarm0 = SampleMetrics();
				Sleep(5000);
				mWarm5 = SampleMetrics();
				Sleep(10000);
				mWarm15 = SampleMetrics();
				std::cout << "  [SAMPLE] c5   | immediate: h=" << mWarm0.handles
					  << " mem=" << mWarm0.privateBytesMB
					  << "MB | +5s: h=" << mWarm5.handles
					  << " mem=" << mWarm5.privateBytesMB
					  << "MB | +15s: h=" << mWarm15.handles
					  << " mem=" << mWarm15.privateBytesMB << "MB\n";
			} else if (b580CbrSoakOnly && c == b580MemSoakCycles / 2) {
				Sleep(50);
				mMid0 = SampleMetrics();
				Sleep(5000);
				mMid5 = SampleMetrics();
				Sleep(10000);
				mMid15 = SampleMetrics();
				std::cout << "  [SAMPLE] c" << c << "  | immediate: h=" << mMid0.handles
					  << " mem=" << mMid0.privateBytesMB
					  << "MB | +5s: h=" << mMid5.handles
					  << " mem=" << mMid5.privateBytesMB
					  << "MB | +15s: h=" << mMid15.handles
					  << " mem=" << mMid15.privateBytesMB << "MB\n";
			} else if (c == b580MemSoakCycles) {
				Sleep(50);
				mEnd0 = SampleMetrics();
				Sleep(5000);
				mEnd5 = SampleMetrics();
				Sleep(10000);
				mEnd15 = SampleMetrics();
				std::cout << "  [SAMPLE] c" << c << "  | immediate: h=" << mEnd0.handles
					  << " mem=" << mEnd0.privateBytesMB
					  << "MB | +5s: h=" << mEnd5.handles
					  << " mem=" << mEnd5.privateBytesMB
					  << "MB | +15s: h=" << mEnd15.handles
					  << " mem=" << mEnd15.privateBytesMB << "MB\n";
			} else if (c % 10 == 0) {
				Sleep(50);
				const auto m = SampleMetrics();
				std::cout << "  [SAMPLE] c" << c << "  | immediate: h=" << m.handles
					  << " mem=" << m.privateBytesMB << "MB\n";
			}
		}
		const int hDelta15 =
			static_cast<int>(mEnd15.handles) - static_cast<int>(mWarm15.handles);
		const int mDelta15 = static_cast<int>(mEnd15.privateBytesMB) -
				     static_cast<int>(mWarm15.privateBytesMB);
		if (b580CbrSoakOnly) {
			const int midHandleDelta = static_cast<int>(mMid15.handles) -
					   static_cast<int>(mWarm15.handles);
			const int midMemoryDelta = static_cast<int>(mMid15.privateBytesMB) -
					   static_cast<int>(mWarm15.privateBytesMB);
			const int endHandleDelta = static_cast<int>(mEnd15.handles) -
					   static_cast<int>(mMid15.handles);
			const int endMemoryDelta = static_cast<int>(mEnd15.privateBytesMB) -
					   static_cast<int>(mMid15.privateBytesMB);
			std::cout << "  [B580 OBSERVATION; deltas require interpretation, equal +15s rest] "
				  << "c5->c" << b580MemSoakCycles / 2 << " handles=" << midHandleDelta
				  << " privateMB=" << midMemoryDelta << ", c" << b580MemSoakCycles / 2
				  << "->c" << b580MemSoakCycles << " handles=" << endHandleDelta
				  << " privateMB=" << endMemoryDelta << '\n';
		} else {
			std::cout << "  [B580 OBSERVATION; resource deltas require interpretation (+15s equal rest, c5 -> c"
				  << b580MemSoakCycles << ")] handles: " << mWarm15.handles << " -> "
				  << mEnd15.handles << " (delta=" << hDelta15
				  << "), privateMB: " << mWarm15.privateBytesMB << " -> "
				  << mEnd15.privateBytesMB << " (delta=" << mDelta15 << "MB)\n";
		}
		VplRuntime::Instance().Shutdown();
		return g_failures == 0 ? 0 : 1;
	}

	{
		std::string reason;
		auto def = SelectInitialDefaultAdapter(adapters, CodecKind::HEVC, b580->luid, &reason);
		HW_CHECK(def.has_value() && def->luid == uhd->luid,
			 "Expected UHD 770 preselected when OBS renders on B580");
		std::cout << "  Preselection (OBS on B580): " << reason << "\n";
	}

	// ---- B2 / Task 3.1: Real NO-DRAIN (OBS destroy) & WITH-DRAIN 25-Cycle Soaks on BOTH GPUs ----
	std::cout << "\n=== B2 / Task 3.1: Dual-GPU NO-DRAIN (OBS destroy) & WITH-DRAIN 25-Cycle Soaks ===\n";
	{
		EncoderConfig icqCfg{};
		icqCfg.width = 1280;
		icqCfg.height = 720;
		icqCfg.fpsNum = 60;
		icqCfg.fpsDen = 1;
		icqCfg.rateControl = RateControlMode::ICQ;
		icqCfg.icqQuality = 28;
		icqCfg.bframes = 2;
		icqCfg.lowPower = LowPowerMode::Auto;

		RunDirectCloseSoak("UHD770_ICQ_B2_WithDrain", *uhd, icqCfg, 25, true);
		RunDirectCloseSoak("UHD770_ICQ_B2_NoDrain", *uhd, icqCfg, 25, false);
		RunDirectCloseSoak("ArcB580_ICQ_B2_NoDrain", *b580, icqCfg, 25, false);

		EncoderConfig b580CbrLa{};
		b580CbrLa.width = 1280;
		b580CbrLa.height = 720;
		b580CbrLa.fpsNum = 60;
		b580CbrLa.fpsDen = 1;
		b580CbrLa.rateControl = RateControlMode::CBR;
		b580CbrLa.targetBitrateKbps = 5000;
		b580CbrLa.bframes = 3;
		b580CbrLa.latency = LatencyMode::Normal;
		b580CbrLa.lowPower = LowPowerMode::Auto;
		RunDirectCloseSoak("ArcB580_CBR_LAFallback_NoDrain", *b580, b580CbrLa, 25, false);
	}

	// ---- B2: Repeated Partial-Init Failure Cleanup Verification ----
	std::cout << "\n=== B2: Repeated Partial-Init Failure Cleanup (20 cycles) ===\n";
	{
		ProcessMetrics hBefore{}, hAfter{};
		for (int c = 1; c <= 20; ++c) {
			EncoderConfig badCfg{};
			badCfg.width = 1281; // Odd NV12 width -> fails after D3D11 + VPL session creation!
			badCfg.height = 720;
			badCfg.fpsNum = 60;
			badCfg.fpsDen = 1;
			VplEncoder enc;
			std::string fErr;
			HW_CHECK(!enc.Init(*uhd, badCfg, &fErr),
				 "Odd NV12 dimension Init must fail cleanly");
			if (c == 5) {
				Sleep(30);
				hBefore = SampleMetrics();
			}
			if (c == 20) {
				Sleep(30);
				hAfter = SampleMetrics();
			}
		}
		const int delta = static_cast<int>(hAfter.handles) - static_cast<int>(hBefore.handles);
		std::cout << "  Partial-Init cleanup (c5 -> c20): handles=" << hBefore.handles << " -> "
			  << hAfter.handles << " (delta=" << delta
			  << "), activeSessions=" << VplRuntime::Instance().ActiveSessionCount() << "\n";
		HW_CHECK(delta <= 2 && VplRuntime::Instance().ActiveSessionCount() == 0,
			 "Partial-Init failure leaked handles or activeSessionCount");
	}

	// ---- Task 3.4: Strict Dual-GPU Verification Matrix (including Q2 LowPower=Off) ----
	std::cout << "\n=== Task 3.4: Strict Dual-GPU Backend Verification Matrix ===\n";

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

	// Q2: Real hardware LowPower=Off (VME on UHD 770; driver override warning on Arc B580)
	{
		EncoderConfig cfg{};
		cfg.width = 1280;
		cfg.height = 720;
		cfg.fpsNum = 60;
		cfg.fpsDen = 1;
		cfg.rateControl = RateControlMode::ICQ;
		cfg.icqQuality = 28;
		cfg.bframes = 2;
		cfg.lowPower = LowPowerMode::Off;
		auto rUhd = RunEncodeCase("uhd_lowpower_off_vme", *uhd, cfg, 30, dumpDir);
		HW_CHECK(rUhd.ok && rUhd.negotiated.lowPower == MFX_CODINGOPTION_OFF,
			 "UHD 770 LowPower=Off should negotiate OFF (VME)");
		auto rB580 = RunEncodeCase("b580_lowpower_off_override", *b580, cfg, 30, dumpDir);
		HW_CHECK(rB580.ok, "B580 LowPower=Off should continue cleanly if driver overrides");
	}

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

	{
		EncoderConfig cfg{};
		cfg.width = 1280;
		cfg.height = 720;
		cfg.fpsNum = 30;
		cfg.fpsDen = 1;
		cfg.rateControl = RateControlMode::CBR;
		cfg.targetBitrateKbps = 4000;
		cfg.keyintSec = 1;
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
					 "IDR pkt must have exact 1 VPS/SPS/PPS");
				HW_CHECK(nal.orderValid, "IDR pkt violated AUD->VPS->SPS->PPS order");
			}
		}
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
		enc.SimulateFatalStateForTest("simulated fatal error");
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
		std::cout << "  Fatal Close() elapsed: " << closeMs
			  << " ms (normalFlushAttempted="
			  << enc.LastCloseDiagnostics().normalFlushAttempted << ")\n";
		HW_CHECK(closeMs < 2000 && !enc.LastCloseDiagnostics().normalFlushAttempted,
			 "Fatal Close() must skip flush and secondary wait");

		RunEncodeCase("uhd_post_fatal_restart", *uhd, cfg, 20, dumpDir);
	}

	VplRuntime::Instance().Shutdown();

	if (g_failures == 0) {
		std::cout << "\n[PASS] All dual-GPU hardware matrix & NO-DRAIN soak tests passed!\n";
		return 0;
	}
	std::cerr << "\n[FAIL] " << g_failures << " hardware matrix assertion(s) failed.\n";
	return 1;
}
