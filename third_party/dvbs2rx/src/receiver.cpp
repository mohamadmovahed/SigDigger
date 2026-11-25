#include "dvbs2rx/receiver.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <thread>
#include <vector>

namespace dvbs2rx {

struct Receiver::Impl {
  ReceiverConfig cfg;
  FrameCallback on_frame;
  Demodulator demod;

  // --- FEC ---
  std::map<std::uint8_t, std::unique_ptr<FecCodec>> codecs;
  struct PendingMeta {
    std::uint64_t frame_number;
    std::uint8_t pls;
    float esn0_db;
    float cfo;
  };
  struct Job {
    FecCodec* codec = nullptr;
    std::vector<float> llr;
    std::vector<PendingMeta> meta;
  };
  static constexpr std::uint32_t kJobs = 4;
  std::array<Job, kJobs> jobs;
  Job* filling = nullptr;  // batch being filled (owned by the producer until submitted)
  std::uint64_t pending_since = 0;
  std::atomic<std::uint32_t> job_head{0};  // jobs submitted
  std::atomic<std::uint32_t> job_tail{0};  // jobs decoded
  std::atomic<std::uint32_t> wake{0};      // bumped on submit / stop
  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> frames_ok{0};
  std::atomic<std::uint64_t> frames_failed{0};
  std::atomic<std::uint64_t> header_crc_errors{0};
  std::atomic<std::uint64_t> frames_dropped{0};
  std::atomic<float> ldpc_iterations{0.0F};
  std::thread worker;
  std::vector<std::uint8_t> bb_bits;
  std::vector<std::uint8_t> bb_bytes;
  std::vector<FecResult> fec_results;

  Impl(const ReceiverConfig& c, FrameCallback cb)
      : cfg(c), on_frame(std::move(cb)), demod(c, [this](const SoftFrame& f) { enqueue(f); }) {
    if (cfg.fec_thread) {
      worker = std::thread([this] { workerLoop(); });
    }
  }

  ~Impl() {
    if (worker.joinable()) {
      drain();
      stop.store(true, std::memory_order_release);
      wake.fetch_add(1, std::memory_order_release);
      wake.notify_one();
      worker.join();
    }
  }

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  Impl(Impl&&) = delete;
  Impl& operator=(Impl&&) = delete;

  FecCodec& codecFor(const ModCod& m) {
    auto& c = codecs[m.pls];
    if (!c) {
      c = std::make_unique<FecCodec>(m, cfg.ldpc);
    }
    return *c;
  }

  // FEC jobs: a batch of frames of one MODCOD. With cfg.fec_thread the jobs go through a
  // single-producer/single-consumer ring of kJobs slots to the FEC worker thread.
  Job* acquireSlot() {
    if (!cfg.fec_thread) {
      return &jobs[0];
    }
    const std::uint32_t h = job_head.load(std::memory_order_relaxed);
    std::uint32_t t = job_tail.load(std::memory_order_acquire);
    while (h - t >= kJobs) {
      if (!cfg.block_when_busy) {
        return nullptr;
      }
      job_tail.wait(t, std::memory_order_acquire);
      t = job_tail.load(std::memory_order_acquire);
    }
    return &jobs[h % kJobs];
  }

  void enqueue(const SoftFrame& sf) {
    FecCodec& codec = codecFor(*sf.modcod);
    if (filling != nullptr && filling->codec != &codec) {
      submit();
    }
    if (filling == nullptr) {
      filling = acquireSlot();
      if (filling == nullptr) {
        frames_dropped.fetch_add(1, std::memory_order_relaxed);  // FEC overloaded
        return;
      }
      filling->codec = &codec;
      pending_since = sf.end_symbol;
    }
    filling->llr.insert(filling->llr.end(), sf.llr.begin(), sf.llr.end());
    filling->meta.push_back({sf.frame_number, sf.pls, sf.esn0_db, sf.cfo});
    const std::size_t batch = cfg.fec_batch != 0 ? cfg.fec_batch : codec.batchSize();
    if (filling->meta.size() >= batch) {
      submit();
    }
  }

  void submit() {
    if (filling == nullptr) {
      return;
    }
    if (!cfg.fec_thread) {
      decodeJob(*filling);
    } else {
      job_head.fetch_add(1, std::memory_order_release);
      wake.fetch_add(1, std::memory_order_release);
      wake.notify_one();
    }
    filling = nullptr;
  }

  /// Submits the pending batch and waits until the FEC worker has delivered everything.
  void drain() {
    submit();
    if (!cfg.fec_thread) {
      return;
    }
    const std::uint32_t h = job_head.load(std::memory_order_relaxed);
    std::uint32_t t = job_tail.load(std::memory_order_acquire);
    while (t != h) {
      job_tail.wait(t, std::memory_order_acquire);
      t = job_tail.load(std::memory_order_acquire);
    }
  }

  void workerLoop() {
    std::uint32_t t = job_tail.load(std::memory_order_relaxed);
    for (;;) {
      const std::uint32_t w = wake.load(std::memory_order_acquire);
      if (job_head.load(std::memory_order_acquire) == t) {
        if (stop.load(std::memory_order_acquire)) {
          return;
        }
        wake.wait(w, std::memory_order_acquire);
        continue;
      }
      decodeJob(jobs[t % kJobs]);
      ++t;
      job_tail.store(t, std::memory_order_release);
      job_tail.notify_all();
    }
  }

  /// Decodes one job and delivers its frames (FEC thread, or the caller without fec_thread).
  void decodeJob(Job& job) {
    FecCodec& codec = *job.codec;
    const std::size_t count = job.meta.size();
    const std::size_t k = codec.kbch();
    bb_bits.resize(count * k);
    fec_results.resize(count);
    codec.decode(job.llr, count, bb_bits, fec_results);
    float iters = 0.0F;
    for (std::size_t f = 0; f < count; ++f) {
      const FecResult& fr = fec_results[f];
      iters += static_cast<float>(fr.ldpc_iterations);
      std::span<std::uint8_t> bits(bb_bits.data() + f * k, k);
      bb_bytes.resize((k + 7) / 8);
      FrameResult out;
      out.frame_number = job.meta[f].frame_number;
      out.pls = job.meta[f].pls;
      out.modcod = &codec.modcod();
      out.pilots = hasPilots(out.pls);
      out.esn0_db = job.meta[f].esn0_db;
      out.cfo = job.meta[f].cfo;
      out.fec = fr;
      out.header = unpackBbFrame(bits, bb_bytes);
      out.bbframe = bb_bytes;
      if (fr.bch_ok) {
        frames_ok.fetch_add(1, std::memory_order_relaxed);
        if (!out.header) {
          header_crc_errors.fetch_add(1, std::memory_order_relaxed);
        }
      } else {
        frames_failed.fetch_add(1, std::memory_order_relaxed);
      }
      if ((fr.bch_ok || cfg.deliver_failed_frames) && on_frame) {
        on_frame(out);
      }
    }
    ldpc_iterations.store(iters / static_cast<float>(std::max<std::size_t>(count, 1)),
                          std::memory_order_relaxed);
    job.llr.clear();
    job.meta.clear();
    job.codec = nullptr;
  }

  ReceiverStats snapshot() const {
    ReceiverStats s;
    static_cast<DemodStats&>(s) = demod.stats();
    s.frames_ok = frames_ok.load(std::memory_order_relaxed);
    s.frames_failed = frames_failed.load(std::memory_order_relaxed);
    s.header_crc_errors = header_crc_errors.load(std::memory_order_relaxed);
    s.frames_dropped = frames_dropped.load(std::memory_order_relaxed);
    s.ldpc_iterations = ldpc_iterations.load(std::memory_order_relaxed);
    return s;
  }

  void process(std::span<const Complex> samples) {
    demod.process(samples);
    if (filling != nullptr && demod.stats().symbols - pending_since > cfg.max_latency_symbols) {
      submit();
    }
  }
};

Receiver::Receiver(const ReceiverConfig& config, FrameCallback on_frame)
    : impl_(std::make_unique<Impl>(config, std::move(on_frame))) {}
Receiver::~Receiver() = default;

void Receiver::process(std::span<const Complex> samples) { impl_->process(samples); }
void Receiver::flush() { impl_->drain(); }
void Receiver::reset() {
  impl_->drain();
  impl_->demod.reset();
}
ReceiverStats Receiver::stats() const { return impl_->snapshot(); }
std::span<const Complex> Receiver::constellation() const noexcept {
  return impl_->demod.constellation();
}
const ReceiverConfig& Receiver::config() const noexcept { return impl_->cfg; }

}  // namespace dvbs2rx
