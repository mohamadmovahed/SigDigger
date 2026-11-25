#include "dvbs2rx/fec.hpp"

#include <algorithm>
#include <ldpc/bch.hpp>
#include <ldpc/decoder.hpp>
#include <ldpc/dvb.hpp>
#include <ldpc/encoder.hpp>
#include <ldpc/interleaver.hpp>
#include <ldpc/parallel_decoder.hpp>
#include <optional>
#include <stdexcept>
#include <string>

namespace dvbs2rx {

namespace {

ldpc::DvbFrameSize toLdpc(FrameSize f) {
  switch (f) {
    case FrameSize::kNormal:
      return ldpc::DvbFrameSize::Normal;
    case FrameSize::kShort:
      return ldpc::DvbFrameSize::Short;
    case FrameSize::kMedium:
      return ldpc::DvbFrameSize::Medium;
  }
  return ldpc::DvbFrameSize::Normal;
}

std::vector<int> readOrder(std::string_view pattern, int columns) {
  std::vector<int> order;
  if (pattern.empty()) {
    for (int c = 0; c < columns; ++c) {
      order.push_back(c);
    }
    return order;
  }
  for (const char c : pattern) {
    order.push_back(c - '0');
  }
  return order;
}

}  // namespace

std::size_t bbframeBits(const ModCod& modcod) noexcept {
  // Kbch of every MODCOD, looked up once (the lookup itself allocates).
  static const std::vector<std::size_t> kTable = [] {
    std::vector<std::size_t> t;
    for (const ModCod& m : modcods()) {
      std::size_t k = 0;
      if (m.supported) {
        try {
          k = ldpc::dvb_bch_info(m.s2x ? ldpc::DvbStandard::S2X : ldpc::DvbStandard::S2,
                                 toLdpc(m.frame), std::string(m.ldpc_rate))
                  .kbch;
        } catch (...) {
          k = 0;
        }
      }
      t.push_back(k);
    }
    return t;
  }();
  const auto all = modcods();
  if (&modcod < all.data() || &modcod >= all.data() + all.size()) {
    return 0;  // not an entry of the table
  }
  return kTable[static_cast<std::size_t>(&modcod - all.data())];
}

struct FecCodec::Impl {
  const ModCod* modcod = nullptr;
  std::shared_ptr<const ldpc::SparseMatrix> h;
  std::optional<ldpc::Encoder> encoder;  // built on first encode()
  // threads == 1: the plain decoder (no pool, no locks); otherwise the multi-threaded one.
  std::optional<ldpc::Decoder> single;
  std::optional<ldpc::ParallelDecoder> parallel;
  ldpc::BchCode bch;
  std::optional<ldpc::BlockInterleaver> interleaver;
  std::vector<float> llr_cw;       // codeword-order LLRs (batch)
  std::vector<std::uint8_t> hard;  // decoder output (batch)
  std::vector<ldpc::DecodeResult> ldpc_results;

  Impl(const ModCod& m, std::shared_ptr<const ldpc::SparseMatrix> matrix,
       const ldpc::DecoderConfig& cfg, int threads)
      : modcod(&m),
        h(std::move(matrix)),
        bch(ldpc::dvb_bch_code(m.s2x ? ldpc::DvbStandard::S2X : ldpc::DvbStandard::S2,
                               toLdpc(m.frame), std::string(m.ldpc_rate))) {
    if (threads == 1) {
      single.emplace(h, cfg);
    } else {
      parallel.emplace(h, cfg, static_cast<unsigned>(std::max(threads, 0)));
    }
  }
};

FecCodec::FecCodec(const ModCod& modcod, const LdpcSettings& settings) {
  if (!modcod.supported) {
    throw std::invalid_argument("MODCOD " + std::string(modcod.name) + " is not supported");
  }
  const auto standard = modcod.s2x ? ldpc::DvbStandard::S2X : ldpc::DvbStandard::S2;
  auto h = std::make_shared<const ldpc::SparseMatrix>(
      ldpc::dvb_parity_check_matrix(standard, toLdpc(modcod.frame), std::string(modcod.ldpc_rate)));
  ldpc::DecoderConfig cfg;
  cfg.max_iterations = settings.max_iterations;
  cfg.precision = settings.int8 ? ldpc::Precision::Int8 : ldpc::Precision::Float32;
  impl_ = std::make_unique<Impl>(modcod, std::move(h), cfg, settings.threads);
  if (!modcod.interleaver.empty()) {
    impl_->interleaver.emplace(static_cast<std::size_t>(modcod.fecframeBits()),
                               readOrder(modcod.interleaver, modcod.bits_per_symbol));
  }
  if (impl_->bch.n() != impl_->h->cols() - impl_->h->rows()) {
    throw std::logic_error("BCH length does not match the LDPC message length");
  }
}

FecCodec::~FecCodec() = default;
FecCodec::FecCodec(FecCodec&&) noexcept = default;
FecCodec& FecCodec::operator=(FecCodec&&) noexcept = default;

const ModCod& FecCodec::modcod() const noexcept { return *impl_->modcod; }
std::size_t FecCodec::kbch() const noexcept { return impl_->bch.k(); }
std::size_t FecCodec::nldpc() const noexcept { return impl_->h->cols(); }
std::size_t FecCodec::batchSize() const noexcept {
  if (const auto& single = impl_->single; single.has_value()) {
    return single->batch_size();
  }
  if (const auto& parallel = impl_->parallel; parallel.has_value()) {
    return parallel->batch_size() * parallel->num_threads();
  }
  return 1;
}

void FecCodec::encode(std::span<const std::uint8_t> bbframe,
                      std::span<std::uint8_t> fecframe) const {
  const std::size_t n = nldpc();
  if (bbframe.size() != kbch() || fecframe.size() != n) {
    throw std::invalid_argument("FecCodec::encode: wrong buffer sizes");
  }
  Impl& self = *impl_;
  // Built on first use: the receiver never encodes.
  ldpc::Encoder& encoder = self.encoder.has_value() ? *self.encoder : self.encoder.emplace(*self.h);
  std::vector<std::uint8_t> nbch(self.bch.n());
  std::copy(bbframe.begin(), bbframe.end(), nbch.begin());
  self.bch.encode(bbframe.data(), nbch.data() + kbch());
  std::vector<std::uint8_t> cw(n);
  encoder.encode(nbch.data(), cw.data());
  if (self.interleaver) {
    self.interleaver->interleave(cw.data(), fecframe.data());
  } else {
    std::copy(cw.begin(), cw.end(), fecframe.begin());
  }
}

void FecCodec::decode(std::span<const float> llr, std::size_t count,
                      std::span<std::uint8_t> bbframes, std::span<FecResult> results) {
  const std::size_t n = nldpc();
  const std::size_t k = kbch();
  if (llr.size() < count * n || bbframes.size() < count * k || results.size() < count) {
    throw std::invalid_argument("FecCodec::decode: buffers too small");
  }
  auto& self = *impl_;
  self.llr_cw.resize(count * n);
  self.hard.resize(count * n);
  self.ldpc_results.resize(count);
  for (std::size_t f = 0; f < count; ++f) {
    const float* in = llr.data() + f * n;
    float* out = self.llr_cw.data() + f * n;
    if (self.interleaver) {
      self.interleaver->deinterleave(in, out);
    } else {
      std::copy(in, in + n, out);
    }
  }
  if (auto& single = self.single; single.has_value()) {
    single->decode_batch(self.llr_cw.data(), count, self.hard.data(), self.ldpc_results.data());
  } else if (auto& parallel = self.parallel; parallel.has_value()) {
    parallel->decode_batch(self.llr_cw.data(), count, self.hard.data(), self.ldpc_results.data());
  }
  for (std::size_t f = 0; f < count; ++f) {
    std::uint8_t* word = self.hard.data() + f * n;  // first nbch bits = BCH codeword
    const ldpc::BchDecodeResult b = self.bch.decode(word);
    results[f] = FecResult{self.ldpc_results[f].converged, self.ldpc_results[f].iterations, b.ok,
                           b.corrected};
    std::copy(word, word + k, bbframes.data() + f * k);
  }
}

}  // namespace dvbs2rx
