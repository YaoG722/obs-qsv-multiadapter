// SPDX-License-Identifier: GPL-2.0-or-later
// Explicit hardware test. Writes short streams for external full-decode comparison.
#include "staging-reader.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>

using namespace qsv_ma;
using Microsoft::WRL::ComPtr;

namespace {

constexpr uint32_t kFrames = 24;

void Require(bool condition, const std::string &message)
{
	if (!condition)
		throw std::runtime_error(message);
}

void CheckHr(HRESULT result, const char *operation)
{
	Require(SUCCEEDED(result), std::string(operation) + " HRESULT=" +
		std::to_string(static_cast<uint32_t>(result)));
}

struct Source {
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<ID3D11Texture2D> texture;
	ComPtr<IDXGIKeyedMutex> mutex;
	HANDLE handle = nullptr;
	uint64_t key = 0;

	Source(uint64_t luid, uint32_t width, uint32_t height)
	{
		ComPtr<IDXGIAdapter1> adapter;
		std::string error;
		Require(FindDxgiAdapterByLuid(luid, adapter, &error), error);
		CheckHr(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
			D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
			&device, nullptr, &context), "Create source device");
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width;
		desc.Height = height;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_NV12;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
		CheckHr(device->CreateTexture2D(&desc, nullptr, &texture), "Create source texture");
		CheckHr(texture.As(&mutex), "Get source mutex");
		ComPtr<IDXGIResource> resource;
		CheckHr(texture.As(&resource), "Get source resource");
		CheckHr(resource->GetSharedHandle(&handle), "Get source handle");
	}

	void Upload(const std::vector<uint8_t> &pixels, uint32_t pitch)
	{
		Require(mutex->AcquireSync(key, 1000) == S_OK, "Producer AcquireSync");
		context->UpdateSubresource(texture.Get(), 0, nullptr, pixels.data(), pitch, 0);
		CheckHr(mutex->ReleaseSync(++key), "Producer ReleaseSync");
	}
};

std::vector<uint8_t> Pattern(uint32_t width, uint32_t height, uint32_t frame)
{
	std::vector<uint8_t> pixels(size_t(width) * height * 3 / 2);
	for (uint32_t y = 0; y < height; ++y)
		for (uint32_t x = 0; x < width; ++x)
			pixels[size_t(y) * width + x] = uint8_t(16 + (x / 8 + y / 8 + frame * 7) % 200);
	auto *uv = pixels.data() + size_t(width) * height;
	for (uint32_t y = 0; y < height / 2; ++y) {
		for (uint32_t x = 0; x < width; x += 2) {
			uv[size_t(y) * width + x] = uint8_t(32 + (x / 8 + y / 4 + frame * 3) % 192);
			uv[size_t(y) * width + x + 1] = uint8_t(32 + (x / 4 + y / 8 + frame * 5) % 192);
		}
	}
	return pixels;
}

void Write(std::ofstream &file, const std::vector<uint8_t> &data)
{
	file.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
	Require(bool(file), "Writing test stream failed");
}

void Run(const AdapterInfo &sourceAdapter, const AdapterInfo &target,
	 uint32_t width, uint32_t height, bool delayed, const std::filesystem::path &out)
{
	const std::string label = std::to_string(target.deviceId) + "-" +
		std::to_string(width) + "x" + std::to_string(height) + (delayed ? "-staged" : "-raw");
	EncoderConfig config{};
	config.width = width;
	config.height = height;
	config.rateControl = RateControlMode::CQP;
	config.cqp = 23;
	config.repeatHeaders = true;
	std::string error;
	VplEncoder encoder;
	Require(encoder.Init(target, config, &error), error);
	Source source(sourceAdapter.luid, width, height);
	std::unique_ptr<StagingReader> reader;
	if (delayed)
		reader = std::make_unique<StagingReader>(sourceAdapter.luid, width, height);
	std::vector<EncodedPacket> packets;
	// The input is identical across encoders and delivery paths. Keep one copy per size.
	const bool writeReference = !delayed && sourceAdapter.luid == target.luid;
	std::ofstream reference;
	if (writeReference)
		reference.open(out / (std::to_string(width) + "x" + std::to_string(height) + ".nv12"), std::ios::binary);
	// The last extra callback consumes frame 23 and leaves frame 24 in the source slot.
	const uint32_t callbacks = kFrames + (delayed ? 1 : 0);
	for (uint32_t i = 0; i < callbacks; ++i) {
		const auto pixels = Pattern(width, height, i);
		if (writeReference && i < kFrames)
			Write(reference, pixels);
		EncodedPacket *packet = nullptr;
		bool got = false;
		if (delayed) {
			source.Upload(pixels, width);
			const uint64_t releaseKey = source.key + 1;
			uint64_t returnedKey = source.key;
			const SharedNv12Texture input{source.handle, source.key, releaseKey, &returnedKey, i};
			Require(reader->Encode(encoder, input, &packet, &got, &error), error);
			Require(returnedKey == releaseKey, "Reader failed to publish actual release key");
			source.key = returnedKey;
			Require(encoder.AcceptedFrameCount() == i, "Delayed submission count changed");
			if (i == 0)
				Require(!got && packet == nullptr, "First staging callback must not submit a frame");
		} else {
			// Deliberately independent strides exercise the retained plane-fill interface.
			std::vector<uint8_t> y(size_t(width + 32) * height, 0xee);
			std::vector<uint8_t> uv(size_t(width + 64) * (height / 2), 0xdd);
			for (uint32_t row = 0; row < height; ++row)
				std::copy_n(pixels.data() + size_t(row) * width, width, y.data() + size_t(row) * (width + 32));
			for (uint32_t row = 0; row < height / 2; ++row)
				std::copy_n(pixels.data() + size_t(width) * height + size_t(row) * width,
					width, uv.data() + size_t(row) * (width + 64));
			const RawNv12Frame input{y.data(), width + 32, uv.data(), width + 64, i};
			Require(encoder.EncodeFrame(input, &packet, &got, &error), error);
		}
		if (got)
			packets.push_back(*packet);
	}
	Require(encoder.Drain(packets, &error), error);
	Require(packets.size() == kFrames, "Unexpected drained packet count");
	std::set<int64_t> pts;
	std::ofstream stream(out / (label + ".h265"), std::ios::binary);
	int64_t previousDts = INT64_MIN;
	for (const auto &packet : packets) {
		Require(packet.dts > previousDts, "Non-monotonic DTS");
		Require(pts.insert(packet.pts).second, "Duplicate PTS");
		previousDts = packet.dts;
		Write(stream, packet.data);
	}
	for (uint32_t i = 0; i < kFrames; ++i)
		Require(pts.count(i) == 1, "Frame PTS lost or changed");
	std::cout << "PASS " << label << " frames=" << packets.size() << "\n";
}

void FailureAfterConsumption(const AdapterInfo &sourceAdapter, const AdapterInfo &target)
{
	EncoderConfig config{};
	config.width = 256;
	config.height = 128;
	config.bframes = 0;
	config.latency = LatencyMode::UltraLow;
	VplEncoder encoder;
	std::string error;
	Require(encoder.Init(target, config, &error), error);
	Source source(sourceAdapter.luid, config.width, config.height);
	StagingReader reader(sourceAdapter.luid, config.width, config.height);
	EncodedPacket *packet = nullptr;
	bool got = false;
	for (uint32_t i = 0; i < 12; ++i) {
		source.Upload(Pattern(config.width, config.height, i), config.width);
		uint64_t returned = source.key;
		SharedNv12Texture input{source.handle, source.key, source.key + 1, &returned, i};
		Require(reader.Encode(encoder, input, &packet, &got, &error), error);
		source.key = returned;
	}
	const uint64_t before = encoder.AcceptedFrameCount();
	uint64_t returned = source.key;
	// A non-null invalid handle fails OpenSharedResource after the pending frame was consumed.
	SharedNv12Texture input{reinterpret_cast<HANDLE>(uintptr_t(0x1234)), source.key,
		source.key + 1, &returned, 12};
	Require(!reader.Encode(encoder, input, &packet, &got, &error), "Invalid handle accepted");
	Require(encoder.AcceptedFrameCount() == before + 1, "Pending input was not consumed exactly once");
	Require(!got && !packet && returned == source.key, "Failed callback published a packet or key");
	Require(!reader.Encode(encoder, input, &packet, &got, &error), "Failed reader resumed");
	Require(encoder.AcceptedFrameCount() == before + 1, "Failed reader resubmitted old input");
	encoder.MarkFatalFromCallback(error.c_str());
	std::cout << "PASS source failure after consumption, no packet/key publication or resubmission\n";
}

void InvalidInputs(const AdapterInfo &sourceAdapter, const AdapterInfo &target)
{
	EncoderConfig config{};
	config.width = 1280;
	config.height = 720;
	Source source(sourceAdapter.luid, config.width, config.height);
	Source other(sourceAdapter.luid, config.width, config.height);
	std::string error;
	for (const std::string kind : {"owner", "array", "geometry", "usage"}) {
		VplEncoder encoder;
		Require(encoder.Init(target, config, &error), error);
		D3D11_TEXTURE2D_DESC desc{};
		source.texture->GetDesc(&desc);
		desc.BindFlags = desc.MiscFlags = 0;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		if (kind == "array")
			desc.ArraySize = 2;
		if (kind == "geometry")
			desc.Width -= 16;
		ComPtr<ID3D11Texture2D> texture;
		CheckHr(source.device->CreateTexture2D(&desc, nullptr, &texture), "Create invalid-layout fixture");
		if (kind == "usage")
			texture = source.texture;
		StagedNv12Texture input{texture.Get(), kind == "owner" ? other.context.Get() : source.context.Get(), 0};
		EncodedPacket *packet = nullptr;
		bool got = false;
		Require(!encoder.EncodeStagedFrame(input, &packet, &got, &error), "Invalid " + kind + " accepted");
		Require(!got && !packet && encoder.AcceptedFrameCount() == 0, "Invalid layout submitted input");
	}
	for (const bool initialized : {false, true}) {
		VplEncoder encoder;
		if (initialized)
			Require(encoder.Init(target, config, &error), error);
		StagingReader reader(sourceAdapter.luid, config.width, config.height);
		uint64_t returned = 77;
		SharedNv12Texture input{source.handle, 123, 124, &returned, 0};
		EncodedPacket *packet = nullptr;
		bool got = false;
		Require(!reader.Encode(encoder, input, &packet, &got, &error), "Unready encoder or wrong key accepted");
		Require(!got && !packet && returned == 77 && encoder.AcceptedFrameCount() == 0,
			"Rejected input published a key or packet");
		Require(source.mutex->AcquireSync(0, 1000) == S_OK, "Reader released an unowned key");
		CheckHr(source.mutex->ReleaseSync(0), "Restore source key");
	}
	std::cout << "PASS invalid source owner/array/geometry/usage, readiness and mutex timeout\n";
}

} // namespace

int main(int argc, char **argv)
{
	try {
		Require(argc == 2, "Pass an output directory for short hardware-test streams");
		const std::filesystem::path out(argv[1]);
		std::filesystem::create_directories(out);
		const auto adapters = VplRuntime::Instance().GetAdaptersForCodec(CodecKind::HEVC);
		Require(adapters.size() >= 2, "Two Intel HEVC adapters required");
		const auto source = std::find_if(adapters.begin(), adapters.end(), [](const auto &a) { return a.isDiscrete; });
		Require(source != adapters.end(), "Discrete source adapter required");
		for (const auto &target : adapters) {
			for (const auto dimensions : {std::pair{2560u, 1440u}, std::pair{1920u, 1080u}, std::pair{1918u, 1078u}}) {
				Run(*source, target, dimensions.first, dimensions.second, false, out);
				if (target.luid != source->luid)
					Run(*source, target, dimensions.first, dimensions.second, true, out);
			}
			if (target.luid != source->luid) {
				FailureAfterConsumption(*source, target);
				InvalidInputs(*source, target);
			}
		}
		Require(VplRuntime::Instance().ActiveSessionCount() == 0, "Session leak");
		VplRuntime::Instance().Shutdown();
		return 0;
	} catch (const std::exception &e) {
		std::cerr << "FAIL " << e.what() << "\n";
		return 1;
	}
}
