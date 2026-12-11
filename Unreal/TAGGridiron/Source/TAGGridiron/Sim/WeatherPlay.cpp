// Weather in play (WeatherPlay.h): footing, grip, and the calls.
#include "WeatherPlay.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace tag {

namespace {

// (all ASSUMED - WeatherPlay.h)
constexpr double kWxRainWet = 0.6;
constexpr double kWxCutLoss = 0.08;      // x lateral grip lost at wet 1
constexpr double kWxTopLoss = 0.01;      // x top speed lost at wet 1 (shorter strides on a soft field)
constexpr double kWxSlipCut = 50;        // deg between his run and where he wants to go: a hard cut
constexpr double kWxSlipSpeed = 5.5;     // yd/s: at a jog a man does not slip
constexpr double kWxSlipP = 0.06;        // a hard cut's slip chance at wet 1, for a 25-agility man (x (1.25 - agility / 100))
constexpr double kWxSlipLoss = 0.5;      // share of his speed a slip takes
constexpr double kWxSlipT = 0.25;        // ... over this long
constexpr double kWxSlipGap = 0.6;       // s between a man's hard cuts that each get a roll

uint64_t wxMix(uint64_t x) {
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}

}  // namespace

double wxWet(const Weather& w) {
  if (tune().wxPlay <= 0 || w.precip == Precip::None) return 0;
  return w.precip == Precip::Snow ? 1.0 : kWxRainWet;
}

WeatherCall weatherCall(const Weather& w) {
  WeatherCall c;
  const double wet = wxWet(w);
  if (wet <= 0) return c;
  c.passShift = -0.05 * wet;                 // (rain -3 points of pass rate, snow -5)
  c.deepMul = 1 - 0.35 * wet;                // (a deep shot's weight x0.79 in rain, x0.65 in snow)
  c.fgRangeYd = -(3 + (w.tempF < 32 ? 2 : 0));  // (Game::fgProb's own weather terms: +3 yd for precipitation, +2 for cold)
  return c;
}

double wxCatchGrip(const Weather& w) {
  if (tune().wxPlay <= 0 || w.precip == Precip::None) return 0;
  return (w.precip == Precip::Snow ? 0.1 : 0) + (w.tempF < 25 ? 0.08 : 0);
}

double wxFumbleGrip(const Weather& w) {
  if (tune().wxPlay <= 0 || w.precip == Precip::None) return 1;
  return (w.precip == Precip::Snow ? 1.1 : 1) * (w.tempF < 25 ? 1.05 : 1);
}

// ------------------------------------------------------------------ the play's footing (PlaySim members)
void PlaySim::applyFooting() {
  const double wet = wxWet(cfg.weather);
  if (wet <= 0 || cfg.place) return;
  // (one draw from the play's stream keys every man's slips: the same play slips the same men whoever is drawn)
  footKey_ = (static_cast<uint64_t>(rng.next() * 4294967295.0) << 20) | 1u;
  for (Ent* e : ents) {
    e->latA *= 1 - kWxCutLoss * wet;
    e->vmax *= 1 - kWxTopLoss * wet;
  }
}

void PlaySim::footing(Ent* e) {
  if (!footKey_ || !e->p) return;
  const double s = len(e->vel);
  if (s < kWxSlipSpeed || len(e->want) < 3 || t - e->footT < kWxSlipGap) return;
  const double c = dot(e->vel, e->want) / (s * len(e->want));
  if (c > std::cos(kWxSlipCut * kPi / 180)) return;
  e->footT = t;
  const double wet = wxWet(cfg.weather);
  const double p = kWxSlipP * wet * clamp(1.25 - e->r().agility / 100, 0.2, 1.0);
  const uint64_t step = static_cast<uint64_t>(std::llround(t / SIM_DT));
  const uint64_t who = static_cast<uint64_t>((e->p->number * 2 + (e->side == Side::Def ? 1 : 0)) + 1);
  const double u = (static_cast<double>(wxMix(footKey_ ^ (who << 40) ^ step) >> 11) + 0.5) / 9007199254740992.0;
  if (u >= p) return;
  impulse(e, scale(e->vel, -kWxSlipLoss), kWxSlipT);
  ev("slip", e);
}

}  // namespace tag
