// SPDX-License-Identifier: GPL-2.0-or-later
#include "vpl-runtime.hpp"

#include <d3d10_1.h>
#include <d3d11.h>
#include <cstdio>

using Microsoft::WRL::ComPtr;

static ULONG SampleReferences(ID3D11Device *device)
{
	device->AddRef();
	return device->Release();
}

static bool Probe(const qsv_ma::AdapterInfo &adapter)
{
	ComPtr<IDXGIAdapter1> dxgi;
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<ID3D10Multithread> multithread;
	D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
	std::string error;
	if (!qsv_ma::FindDxgiAdapterByLuid(adapter.luid, dxgi, &error) ||
	    FAILED(D3D11CreateDevice(dxgi.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
				     D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels, 2,
				     D3D11_SDK_VERSION, &device, nullptr, &context)) ||
	    FAILED(context.As(&multithread)))
		return false;
	multithread->SetMultithreadProtected(TRUE);

	auto &runtime = qsv_ma::VplRuntime::Instance();
	mfxSession session{};
	if (!runtime.CreateSession(adapter.implIdx, &session, &error))
		return false;
	bool ok = MFXVideoCORE_SetHandle(session, MFX_HANDLE_D3D11_DEVICE, device.Get()) == MFX_ERR_NONE;
	for (int i = 0; ok && i < 3; ++i) {
		auto before = SampleReferences(device.Get());
		mfxHDL returned{};
		ok = MFXVideoCORE_GetHandle(session, MFX_HANDLE_D3D11_DEVICE, &returned) == MFX_ERR_NONE &&
		     returned == device.Get();
		std::printf("%s read %d match=%d refs %lu -> %lu\n", adapter.persistentKey.c_str(),
			    i + 1, ok, before, SampleReferences(device.Get()));
		// Diagnostic process only. Never infer Release ownership from the sample.
	}
	auto closed = MFXClose(session);
	runtime.NotifySessionClosed();
	return ok && closed == MFX_ERR_NONE;
}

int main()
{
	auto &runtime = qsv_ma::VplRuntime::Instance();
	auto adapters = runtime.GetAdapters();
	bool ok = !adapters.empty();
	for (const auto &adapter : adapters)
		ok = Probe(adapter) && ok;
	runtime.Shutdown();
	return ok ? 0 : 1;
}
