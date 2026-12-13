// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "vpl-encoder.hpp"

#include <memory>
#include <string>

namespace qsv_ma {

class StagingReader {
public:
	StagingReader(uint64_t sourceLuid, uint32_t width, uint32_t height,
		      LogCallback logger = nullptr);
	~StagingReader() noexcept;

	StagingReader(const StagingReader &) = delete;
	StagingReader &operator=(const StagingReader &) = delete;

	bool Encode(VplEncoder &encoder, const SharedNv12Texture &input,
		    EncodedPacket **packet, bool *receivedPacket, std::string *errOut);

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

} // namespace qsv_ma
