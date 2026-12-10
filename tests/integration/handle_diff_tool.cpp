// SPDX-License-Identifier: GPL-2.0-or-later
// Read-only per-PID Windows kernel handle type counter using ntdll!NtQueryInformationProcess(51)
// + ntdll!NtQueryObject(ObjectTypeInformation). Never closes or modifies handles in target PID.
#include <windows.h>
#include <winternl.h>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

constexpr ULONG kProcessHandleInformation = 51;
constexpr ULONG kObjectTypeInformation = 2;
constexpr NTSTATUS kStatusInfoLengthMismatch = static_cast<NTSTATUS>(0xC0000004L);

struct PROCESS_HANDLE_TABLE_ENTRY_INFO {
	HANDLE HandleValue;
	ULONG_PTR HandleCount;
	ULONG_PTR PointerCount;
	ULONG GrantedAccess;
	ULONG ObjectTypeIndex;
	ULONG HandleAttributes;
	ULONG Reserved;
};

struct PROCESS_HANDLE_SNAPSHOT_INFORMATION {
	ULONG_PTR NumberOfHandles;
	ULONG_PTR Reserved;
	PROCESS_HANDLE_TABLE_ENTRY_INFO Handles[1];
};

using FnNtQueryInformationProcess = NTSTATUS(NTAPI *)(HANDLE, ULONG, PVOID, ULONG, PULONG);
using FnNtQueryObject = NTSTATUS(NTAPI *)(HANDLE, ULONG, PVOID, ULONG, PULONG);

std::string WideToUtf8(const wchar_t *w, size_t wlen)
{
	if (!w || wlen == 0)
		return {};
	int len = WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(wlen), nullptr, 0, nullptr,
				      nullptr);
	if (len <= 0)
		return {};
	std::string out(static_cast<size_t>(len), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(wlen), out.data(), len, nullptr,
			    nullptr);
	return out;
}

} // namespace

int main(int argc, char **argv)
{
	DWORD targetPid = (argc > 1) ? static_cast<DWORD>(std::strtoul(argv[1], nullptr, 10))
				     : GetCurrentProcessId();

	HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
	auto fnQueryProc = reinterpret_cast<FnNtQueryInformationProcess>(
		GetProcAddress(ntdll, "NtQueryInformationProcess"));
	auto fnQueryObj = reinterpret_cast<FnNtQueryObject>(GetProcAddress(ntdll, "NtQueryObject"));
	if (!fnQueryProc || !fnQueryObj) {
		std::cerr << "Missing ntdll exports\n";
		return 1;
	}

	HANDLE hProc = OpenProcess(PROCESS_DUP_HANDLE | PROCESS_QUERY_INFORMATION, FALSE, targetPid);
	if (!hProc) {
		std::cerr << "OpenProcess(" << targetPid << ") failed: " << GetLastError() << "\n";
		return 1;
	}

	ULONG bufSize = 256 * 1024;
	std::vector<uint8_t> buf;
	NTSTATUS st = 0;
	for (int attempt = 0; attempt < 8; ++attempt) {
		buf.resize(bufSize);
		ULONG retLen = 0;
		st = fnQueryProc(hProc, kProcessHandleInformation, buf.data(), bufSize, &retLen);
		if (st == kStatusInfoLengthMismatch) {
			bufSize = (retLen > bufSize ? retLen : bufSize * 2) + 65536;
			continue;
		}
		break;
	}
	if (st != 0) {
		CloseHandle(hProc);
		std::cerr << "NtQueryInformationProcess(51) failed: 0x" << std::hex << st << "\n";
		return 1;
	}

	const auto *info = reinterpret_cast<const PROCESS_HANDLE_SNAPSHOT_INFORMATION *>(buf.data());
	std::map<ULONG, std::string> typeNames;
	std::map<std::string, uint64_t> counts;
	std::vector<uint8_t> typeBuf(1024);

	for (ULONG_PTR i = 0; i < info->NumberOfHandles; ++i) {
		const auto &entry = info->Handles[i];
		auto it = typeNames.find(entry.ObjectTypeIndex);
		if (it == typeNames.end() || it->second.rfind("TypeIdx_", 0) == 0) {
			HANDLE dup = nullptr;
			std::string name = "TypeIdx_" + std::to_string(entry.ObjectTypeIndex);
			if (DuplicateHandle(hProc, entry.HandleValue, GetCurrentProcess(), &dup, 0,
					    FALSE, 0)) {
				ULONG retLen = 0;
				if (fnQueryObj(dup, kObjectTypeInformation, typeBuf.data(),
					       static_cast<ULONG>(typeBuf.size()), &retLen) == 0) {
					const auto *ti =
						reinterpret_cast<const PUBLIC_OBJECT_TYPE_INFORMATION *>(
							typeBuf.data());
					if (ti->TypeName.Buffer && ti->TypeName.Length > 0) {
						name = WideToUtf8(ti->TypeName.Buffer,
								  ti->TypeName.Length /
									  sizeof(wchar_t));
					}
				}
				CloseHandle(dup);
			}
			typeNames[entry.ObjectTypeIndex] = std::move(name);
			it = typeNames.find(entry.ObjectTypeIndex);
		}
		counts[it->second]++;
	}
	CloseHandle(hProc);

	std::cout << "{ \"pid\": " << targetPid << ", \"total\": " << info->NumberOfHandles
		  << ", \"types\": {";
	bool first = true;
	for (const auto &kv : counts) {
		if (!first)
			std::cout << ", ";
		first = false;
		std::cout << "\"" << kv.first << "\": " << kv.second;
	}
	std::cout << "} }\n";
	return 0;
}
