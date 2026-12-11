// SPDX-License-Identifier: GPL-2.0-or-later
#include "staging-reader.hpp"

#include "vpl-runtime.hpp"

#include <d3d10.h>
#include <stdexcept>
#include <string>
#include <utility>

namespace qsv_ma {
namespace {

using Microsoft::WRL::ComPtr;

std::string HresultText(const char *operation, HRESULT result)
{
	return std::string(operation) + " failed (HRESULT=" +
	       std::to_string(static_cast<uint32_t>(result)) + ")";
}

class KeyedMutexLease {
public:
	KeyedMutexLease(ComPtr<IDXGIKeyedMutex> mutex, uint64_t nextKey)
		: m_mutex(std::move(mutex)), m_nextKey(nextKey)
	{
	}

	~KeyedMutexLease()
	{
		if (m_acquired)
			(void)m_mutex->ReleaseSync(m_nextKey);
	}

	void Acquired() noexcept { m_acquired = true; }

	HRESULT Release()
	{
		if (!m_acquired)
			return E_UNEXPECTED;
		const HRESULT result = m_mutex->ReleaseSync(m_nextKey);
		m_acquired = false;
		return result;
	}

private:
	ComPtr<IDXGIKeyedMutex> m_mutex;
	uint64_t m_nextKey = 0;
	bool m_acquired = false;
};

} // namespace

struct StagingReader::Impl {
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<ID3D11Texture2D> slot;
	uint32_t width = 0;
	uint32_t height = 0;
	int64_t pendingPts = 0;
	bool pending = false;
	bool failed = false;
	uint64_t callbacks = 0;
	uint64_t consumed = 0;
	uint64_t packets = 0;
	LogCallback logger;

	void CopySource(const SharedNv12Texture &input)
	{
		ComPtr<ID3D11Texture2D> source;
		HRESULT result = device->OpenSharedResource(input.sharedHandle,
							   IID_PPV_ARGS(&source));
		if (FAILED(result))
			throw std::runtime_error(HresultText("OpenSharedResource", result));

		D3D11_TEXTURE2D_DESC desc{};
		source->GetDesc(&desc);
		if (desc.Format != DXGI_FORMAT_NV12 || desc.Width != width ||
		    desc.Height != height || desc.ArraySize != 1 || desc.MipLevels != 1 ||
		    desc.SampleDesc.Count != 1) {
			throw std::runtime_error("OBS source is not a single-plane-pair NV12 texture with the configured dimensions");
		}

		ComPtr<IDXGIKeyedMutex> mutex;
		result = source.As(&mutex);
		if (FAILED(result) || !mutex)
			throw std::runtime_error("OBS source texture does not expose IDXGIKeyedMutex");

		KeyedMutexLease lease(mutex, input.nextKey);
		result = mutex->AcquireSync(input.lockKey, 1000);
		if (result == WAIT_TIMEOUT)
			throw std::runtime_error("OBS source keyed mutex timed out");
		if (result == WAIT_ABANDONED)
			throw std::runtime_error("OBS source keyed mutex was abandoned");
		if (result != S_OK)
			throw std::runtime_error(HresultText("IDXGIKeyedMutex::AcquireSync", result));
		lease.Acquired();

		context->CopyResource(slot.Get(), source.Get());
		result = lease.Release();
		if (result != S_OK)
			throw std::runtime_error(HresultText("IDXGIKeyedMutex::ReleaseSync", result));

		*input.returnedKey = input.nextKey;
		pendingPts = input.obsPts;
		pending = true;
	}

	bool Consume(VplEncoder &encoder, EncodedPacket **packet, bool *receivedPacket,
		     std::string *errOut)
	{
		const StagedNv12Texture frame{slot.Get(), context.Get(), pendingPts};
		if (!encoder.EncodeStagedFrame(frame, packet, receivedPacket, errOut))
			return false;

		pending = false;
		++consumed;
		if (*receivedPacket)
			++packets;
		return true;
	}
};

StagingReader::StagingReader(uint64_t sourceLuid, uint32_t width, uint32_t height, LogCallback logger)
	: m_impl(std::make_unique<Impl>())
{
	std::string dimensionError;
	if (!ValidateNv12Dimensions(width, height, &dimensionError))
		throw std::runtime_error(dimensionError);

	ComPtr<IDXGIAdapter1> adapter;
	std::string error;
	if (!FindDxgiAdapterByLuid(sourceLuid, adapter, &error))
		throw std::runtime_error("Cannot find OBS render adapter: " + error);

	const HRESULT result = D3D11CreateDevice(
		adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
		D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
		&m_impl->device, nullptr, &m_impl->context);
	if (FAILED(result))
		throw std::runtime_error(HresultText("D3D11CreateDevice for OBS render adapter", result));

	ComPtr<ID3D10Multithread> multithread;
	if (SUCCEEDED(m_impl->device.As(&multithread)))
		multithread->SetMultithreadProtected(TRUE);

	D3D11_TEXTURE2D_DESC desc{};
	desc.Width = width;
	desc.Height = height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_NV12;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_STAGING;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	const HRESULT textureResult = m_impl->device->CreateTexture2D(&desc, nullptr, &m_impl->slot);
	if (FAILED(textureResult))
		throw std::runtime_error(HresultText("Create staging texture", textureResult));

	m_impl->logger = std::move(logger);
	m_impl->width = width;
	m_impl->height = height;
}

StagingReader::~StagingReader() noexcept
{
	if (!m_impl)
		return;
	try {
		if (m_impl->logger)
			m_impl->logger(LogLevel::Info, "Cross-adapter reader stopped (callbacks=" +
				std::to_string(m_impl->callbacks) + " consumed=" + std::to_string(m_impl->consumed) +
				" packets=" + std::to_string(m_impl->packets) + " source_tail=" +
				std::to_string(m_impl->pending ? 1 : 0) + ")");
	} catch (...) {
	}

}

bool StagingReader::Encode(VplEncoder &encoder, const SharedNv12Texture &input,
			   EncodedPacket **packet, bool *receivedPacket, std::string *errOut)
{
	if (packet)
		*packet = nullptr;
	if (receivedPacket)
		*receivedPacket = false;
	if (!packet || !receivedPacket || !input.sharedHandle || !input.returnedKey ||
	    m_impl->failed || !encoder.IsReady()) {
		m_impl->failed = true;
		if (errOut)
			*errOut = "Invalid cross-adapter input or encoder/reader is not ready";
		return false;
	}
	++m_impl->callbacks;
	try {
		if (m_impl->pending &&
		    !m_impl->Consume(encoder, packet, receivedPacket, errOut)) {
			m_impl->failed = true;
			return false;
		}
		m_impl->CopySource(input);
	} catch (const std::exception &exception) {
		m_impl->failed = true;
		*packet = nullptr;
		*receivedPacket = false;
		if (errOut)
			*errOut = exception.what();
		return false;
	}
	return true;
}

} // namespace qsv_ma
