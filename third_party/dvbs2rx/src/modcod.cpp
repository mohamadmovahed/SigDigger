#include "dvbs2rx/modcod.hpp"

#include <algorithm>

namespace dvbs2rx {

namespace {

using C = Constellation;
using F = FrameSize;

constexpr std::uint8_t s2(int modcod, bool short_frame) {
  return static_cast<std::uint8_t>((modcod << 2) | (short_frame ? 2 : 0));
}

// DVB-S2 (EN 302 307-1 table 12, radius ratios tables 9 and 10). The same MODCOD exists for
// both frame sizes except 9/10 (normal only). 8PSK 3/5 reads the interleaver columns 2, 1, 0.
#define S2_ROWS(SHORT, F_)                                                                      \
  {s2(1, SHORT), "QPSK 1/4", false, F_, "1/4", C::kQpsk, 2, {}, "", true},                      \
      {s2(2, SHORT), "QPSK 1/3", false, F_, "1/3", C::kQpsk, 2, {}, "", true},                  \
      {s2(3, SHORT), "QPSK 2/5", false, F_, "2/5", C::kQpsk, 2, {}, "", true},                  \
      {s2(4, SHORT), "QPSK 1/2", false, F_, "1/2", C::kQpsk, 2, {}, "", true},                  \
      {s2(5, SHORT), "QPSK 3/5", false, F_, "3/5", C::kQpsk, 2, {}, "", true},                  \
      {s2(6, SHORT), "QPSK 2/3", false, F_, "2/3", C::kQpsk, 2, {}, "", true},                  \
      {s2(7, SHORT), "QPSK 3/4", false, F_, "3/4", C::kQpsk, 2, {}, "", true},                  \
      {s2(8, SHORT), "QPSK 4/5", false, F_, "4/5", C::kQpsk, 2, {}, "", true},                  \
      {s2(9, SHORT), "QPSK 5/6", false, F_, "5/6", C::kQpsk, 2, {}, "", true},                  \
      {s2(10, SHORT), "QPSK 8/9", false, F_, "8/9", C::kQpsk, 2, {}, "", true},                 \
      {s2(12, SHORT), "8PSK 3/5", false, F_, "3/5", C::k8Psk, 3, {}, "210", true},              \
      {s2(13, SHORT), "8PSK 2/3", false, F_, "2/3", C::k8Psk, 3, {}, "012", true},              \
      {s2(14, SHORT), "8PSK 3/4", false, F_, "3/4", C::k8Psk, 3, {}, "012", true},              \
      {s2(15, SHORT), "8PSK 5/6", false, F_, "5/6", C::k8Psk, 3, {}, "012", true},              \
      {s2(16, SHORT), "8PSK 8/9", false, F_, "8/9", C::k8Psk, 3, {}, "012", true},              \
      {s2(18, SHORT), "16APSK 2/3", false, F_, "2/3", C::k16Apsk412, 4, {3.15F}, "0123", true}, \
      {s2(19, SHORT), "16APSK 3/4", false, F_, "3/4", C::k16Apsk412, 4, {2.85F}, "0123", true}, \
      {s2(20, SHORT), "16APSK 4/5", false, F_, "4/5", C::k16Apsk412, 4, {2.75F}, "0123", true}, \
      {s2(21, SHORT), "16APSK 5/6", false, F_, "5/6", C::k16Apsk412, 4, {2.70F}, "0123", true}, \
      {s2(22, SHORT), "16APSK 8/9", false, F_, "8/9", C::k16Apsk412, 4, {2.60F}, "0123", true}, \
      {s2(24, SHORT),  "32APSK 3/4", false, F_, "3/4", C::k32Apsk41216, 5,                      \
       {2.84F, 5.27F}, "01234",      true},                                                     \
      {s2(25, SHORT),  "32APSK 4/5", false, F_, "4/5", C::k32Apsk41216, 5,                      \
       {2.72F, 4.87F}, "01234",      true},                                                     \
      {s2(26, SHORT),  "32APSK 5/6", false, F_, "5/6", C::k32Apsk41216, 5,                      \
       {2.64F, 4.64F}, "01234",      true},                                                     \
  {                                                                                             \
    s2(27, SHORT), "32APSK 8/9", false, F_, "8/9", C::k32Apsk41216, 5, {2.54F, 4.33F}, "01234", \
        true                                                                                    \
  }

// clang-format off
constexpr auto kTable = std::to_array<ModCod>({
    S2_ROWS(false, F::kNormal),
    S2_ROWS(true, F::kShort),
    // Normal-frame-only 9/10 MODCODs.
    {s2(11, false), "QPSK 9/10", false, F::kNormal, "9/10", C::kQpsk, 2, {}, "", true},
    {s2(17, false), "8PSK 9/10", false, F::kNormal, "9/10", C::k8Psk, 3, {}, "012", true},
    {s2(23, false), "16APSK 9/10", false, F::kNormal, "9/10", C::k16Apsk412, 4, {2.57F}, "0123", true},
    {s2(28, false), "32APSK 9/10", false, F::kNormal, "9/10", C::k32Apsk41216, 5, {2.53F, 4.30F}, "01234", true},

    // DVB-S2X (EN 302 307-2 table 17a), normal FECFRAMEs.
    {132, "QPSK 13/45", true, F::kNormal, "13/45", C::kQpsk, 2, {}, "", true},
    {134, "QPSK 9/20", true, F::kNormal, "9/20", C::kQpsk, 2, {}, "", true},
    {136, "QPSK 11/20", true, F::kNormal, "11/20", C::kQpsk, 2, {}, "", true},
    {138, "2+4+2APSK 100/180", true, F::kNormal, "100/180", C::k8Apsk242, 3, {5.32F, 6.8F}, "012", true},
    {140, "2+4+2APSK 104/180", true, F::kNormal, "104/180", C::k8Apsk242, 3, {6.39F, 8.0F}, "012", true},
    {142, "8PSK 23/36", true, F::kNormal, "23/36", C::k8Psk, 3, {}, "012", true},
    {144, "8PSK 25/36", true, F::kNormal, "25/36", C::k8Psk, 3, {}, "102", true},
    {146, "8PSK 13/18", true, F::kNormal, "13/18", C::k8Psk, 3, {}, "102", true},
    {148, "8+8APSK 90/180", true, F::kNormal, "90/180", C::k16Apsk88, 4, {2.19F}, "3210", true},
    {150, "8+8APSK 96/180", true, F::kNormal, "96/180", C::k16Apsk88, 4, {2.19F}, "2310", true},
    {152, "8+8APSK 100/180", true, F::kNormal, "100/180", C::k16Apsk88, 4, {2.19F}, "2301", true},
    {154, "4+12APSK 26/45", true, F::kNormal, "26/45", C::k16Apsk412, 4, {3.7F}, "3201", true},
    {156, "4+12APSK 3/5", true, F::kNormal, "3/5", C::k16Apsk412, 4, {3.7F}, "3210", true},
    {158, "8+8APSK 18/30", true, F::kNormal, "18/30", C::k16Apsk88Table18, 4, {}, "0123", true},
    {160, "4+12APSK 28/45", true, F::kNormal, "28/45", C::k16Apsk412, 4, {3.5F}, "3012", true},
    {162, "4+12APSK 23/36", true, F::kNormal, "23/36", C::k16Apsk412, 4, {3.1F}, "3021", true},
    {164, "8+8APSK 20/30", true, F::kNormal, "20/30", C::k16Apsk88Table20, 4, {}, "0123", true},
    {166, "4+12APSK 25/36", true, F::kNormal, "25/36", C::k16Apsk412, 4, {3.1F}, "2310", true},
    {168, "4+12APSK 13/18", true, F::kNormal, "13/18", C::k16Apsk412, 4, {2.85F}, "3021", true},
    {170, "4+12APSK 140/180", true, F::kNormal, "140/180", C::k16Apsk412, 4, {3.6F}, "3210", true},
    {172, "4+12APSK 154/180", true, F::kNormal, "154/180", C::k16Apsk412, 4, {3.2F}, "0321", true},
    {174, "4+12+16rbAPSK 2/3", true, F::kNormal, "2/3", C::k32Apsk41216rb, 5, {2.85F, 5.55F}, "21430", true},
    {178, "4+8+4+16APSK 128/180", true, F::kNormal, "128/180", C::k32Apsk48416, 5, {2.6F, 2.99F, 5.6F}, "40312", true},
    {180, "4+8+4+16APSK 132/180", true, F::kNormal, "132/180", C::k32Apsk48416, 5, {2.6F, 2.86F, 5.6F}, "40312", true},
    {182, "4+8+4+16APSK 140/180", true, F::kNormal, "140/180", C::k32Apsk48416, 5, {2.8F, 3.08F, 5.6F}, "40213", true},
    {184, "16+16+16+16APSK 128/180", true, F::kNormal, "128/180", C::kUnsupported, 6, {}, "305214", false},
    {186, "4+12+20+28APSK 132/180", true, F::kNormal, "132/180", C::kUnsupported, 6, {}, "520143", false},
    {190, "8+16+20+20APSK 7/9", true, F::kNormal, "7/9", C::kUnsupported, 6, {}, "201543", false},
    {194, "8+16+20+20APSK 4/5", true, F::kNormal, "4/5", C::kUnsupported, 6, {}, "124053", false},
    {198, "8+16+20+20APSK 5/6", true, F::kNormal, "5/6", C::kUnsupported, 6, {}, "421053", false},
    {200, "128APSK 135/180", true, F::kNormal, "135/180", C::kUnsupported, 7, {}, "4250316", false},
    {202, "128APSK 140/180", true, F::kNormal, "140/180", C::kUnsupported, 7, {}, "4130256", false},
    {204, "256APSK 116/180", true, F::kNormal, "116/180", C::kUnsupported, 8, {}, "40372156", false},
    {206, "256APSK 20/30", true, F::kNormal, "20/30", C::kUnsupported, 8, {}, "01234567", false},
    {208, "256APSK 124/180", true, F::kNormal, "124/180", C::kUnsupported, 8, {}, "46320571", false},
    {210, "256APSK 128/180", true, F::kNormal, "128/180", C::kUnsupported, 8, {}, "75642301", false},
    {212, "256APSK 22/30", true, F::kNormal, "22/30", C::kUnsupported, 8, {}, "01234567", false},
    {214, "256APSK 135/180", true, F::kNormal, "135/180", C::kUnsupported, 8, {}, "50743612", false},
    // DVB-S2X short FECFRAMEs. QPSK 11/45 and 4/15 use punctured VL-SNR codes: not decoded.
    {216, "QPSK 11/45", true, F::kShort, "11/45", C::kQpsk, 2, {}, "", false},
    {218, "QPSK 4/15", true, F::kShort, "4/15", C::kQpsk, 2, {}, "", false},
    {220, "QPSK 14/45", true, F::kShort, "14/45", C::kQpsk, 2, {}, "", true},
    {222, "QPSK 7/15", true, F::kShort, "7/15", C::kQpsk, 2, {}, "", true},
    {224, "QPSK 8/15", true, F::kShort, "8/15", C::kQpsk, 2, {}, "", true},
    {226, "QPSK 32/45", true, F::kShort, "32/45", C::kQpsk, 2, {}, "", true},
    {228, "8PSK 7/15", true, F::kShort, "7/15", C::k8Psk, 3, {}, "102", true},
    {230, "8PSK 8/15", true, F::kShort, "8/15", C::k8Psk, 3, {}, "102", true},
    {232, "8PSK 26/45", true, F::kShort, "26/45", C::k8Psk, 3, {}, "102", true},
    {234, "8PSK 32/45", true, F::kShort, "32/45", C::k8Psk, 3, {}, "012", true},
    {236, "4+12APSK 7/15", true, F::kShort, "7/15", C::k16Apsk412, 4, {3.32F}, "2103", true},
    {238, "4+12APSK 8/15", true, F::kShort, "8/15", C::k16Apsk412, 4, {3.5F}, "2103", true},
    {240, "4+12APSK 26/45", true, F::kShort, "26/45", C::k16Apsk412, 4, {3.7F}, "2130", true},
    {242, "4+12APSK 3/5", true, F::kShort, "3/5", C::k16Apsk412, 4, {3.7F}, "3201", true},
    {244, "4+12APSK 32/45", true, F::kShort, "32/45", C::k16Apsk412, 4, {2.85F}, "0123", true},
    {246, "4+12+16rbAPSK 2/3", true, F::kShort, "2/3", C::k32Apsk41216rb, 5, {2.84F, 5.54F}, "41230", true},
    {248, "4+12+16rbAPSK 32/45", true, F::kShort, "32/45", C::k32Apsk41216rb, 5, {2.84F, 5.26F}, "10423", true},
});
// clang-format on
#undef S2_ROWS

}  // namespace

int ModCod::fecframeBits() const noexcept {
  switch (frame) {
    case FrameSize::kNormal:
      return 64800;
    case FrameSize::kShort:
      return 16200;
    case FrameSize::kMedium:
      return 32400;
  }
  return 64800;
}

int ModCod::xfecSymbols() const noexcept {
  if (bits_per_symbol == 7) {
    return 103 * kSlotSymbols;  // 128APSK: 6 + 84 padding bits complete 103 slots
  }
  return fecframeBits() / bits_per_symbol;
}

std::span<const ModCod> modcods() {
  static const auto kSorted = [] {
    std::array<ModCod, std::size(kTable)> rows{};
    std::copy(std::begin(kTable), std::end(kTable), rows.begin());
    std::sort(rows.begin(), rows.end(),
              [](const ModCod& a, const ModCod& b) { return a.pls < b.pls; });
    return rows;
  }();
  return kSorted;
}

const ModCod* findModCod(std::uint8_t pls) noexcept {
  const auto key = static_cast<std::uint8_t>(pls & 0xFEU);
  for (const ModCod& m : modcods()) {
    if (m.pls == key) {
      return &m;
    }
  }
  return nullptr;
}

const ModCod* findModCod(std::string_view name, FrameSize frame) noexcept {
  for (const ModCod& m : modcods()) {
    if (m.name == name && m.frame == frame) {
      return &m;
    }
  }
  return nullptr;
}

int plframeSymbols(std::uint8_t pls) noexcept {
  if (isDummy(pls)) {
    return kHeaderSymbols + kDummySlots * kSlotSymbols;
  }
  switch (pls) {  // reserved values with a fixed length (table 17b)
    case 128:
      return 21690;
    case 130:
      return 16290;
    case 176:
      return 13050;
    case 177:
      return 13338;
    case 188:
    case 192:
    case 196:
      return 10890;
    case 189:
    case 193:
    case 197:
      return 11142;
    case 250:
      return 22194;
    case 251:
      return 16686;
    case 252:
      return 13338;
    case 253:
      return 11142;
    case 254:
      return 8370;
    case 255:
      return 6714;
    default:
      break;
  }
  // VL-SNR sets (pilots always on): fixed lengths including header and pilots (EN 302 307-2
  // clause 5.5.2).
  if (pls == 129) {
    return 33282;
  }
  if (pls == 131) {
    return 16686;
  }
  const ModCod* m = findModCod(pls);
  if (m == nullptr) {
    return 0;
  }
  const int s = m->slots();
  const int pilot_blocks = hasPilots(pls) ? (s - 1) / kPilotPeriodSlots : 0;
  return kHeaderSymbols + s * kSlotSymbols + pilot_blocks * kPilotSymbols;
}

}  // namespace dvbs2rx
