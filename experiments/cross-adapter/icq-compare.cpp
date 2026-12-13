#include "vpl-encoder.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
using namespace qsv_ma;
int main(int argc, char **argv) {
  if (argc != 4)
    return 2;
  for (const auto &gpu :
       VplRuntime::Instance().GetAdaptersForCodec(CodecKind::HEVC)) {
    if (gpu.name.find(argv[1]) == std::string::npos)
      continue;
    EncoderConfig cfg;
    cfg.width = 2560;
    cfg.height = 1440;
    cfg.rateControl = RateControlMode::ICQ;
    cfg.icqQuality = 28;
    cfg.keyintSec = 2;
    cfg.bframes = 2;
    VplEncoder enc(
        [](LogLevel, const std::string &s) { std::cerr << s << '\n'; });
    std::string error;
    if (!enc.Init(gpu, cfg, &error))
      throw std::runtime_error(error);
    std::ifstream input(argv[2], std::ios::binary);
    std::ofstream out(argv[3], std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    size_t area = size_t(cfg.width) * cfg.height;
    std::vector<uint8_t> pixels(area * 3 / 2);
    int frames = 0, packets = 0;
    auto write = [&](const EncodedPacket &p) {
      out.write((const char *)p.data.data(), p.data.size());
      ++packets;
    };
    while (input.read((char *)pixels.data(), pixels.size())) {
      RawNv12Frame frame{pixels.data(), cfg.width, pixels.data() + area,
                         cfg.width, frames++};
      EncodedPacket *pkt = nullptr;
      bool got = false;
      if (!enc.EncodeFrame(frame, &pkt, &got, &error))
        throw std::runtime_error(error);
      if (got)
        write(*pkt);
    }
    std::vector<EncodedPacket> tail;
    if (!enc.Drain(tail, &error))
      throw std::runtime_error(error);
    for (const auto &pkt : tail)
      write(pkt);
    std::cout << frames << " frames " << packets << " packets\n";
    return frames == 180 && packets == frames && input.eof() && !input.gcount()
               ? 0
               : 1;
  }
  return 3;
}
