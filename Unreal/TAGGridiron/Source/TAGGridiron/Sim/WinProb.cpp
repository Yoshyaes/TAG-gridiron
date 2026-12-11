// Win probability in TAG's own sim and the CPU's fourth-down / two-point calls (WinProb.h).
#include "WinProb.h"
#include "TeamProfile.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "Game.h"

namespace tag {

namespace wp_detail {

using namespace wpgrid;

// ---- the sim's own numbers (Tools/WinProbGen.exe writes this file; regenerate after a change to play calling, the
// clock or the play sim that moves how drives end)
#include "WinProbData.inl"

constexpr double kDt = 10;      // the table's time step (s)
constexpr int kNT = 361;        // 0 .. 3600 s
constexpr int kLateI = 30;      // the last five minutes (t <= 300) carry both teams' timeouts
constexpr int kM = 40;          // margins -40 .. 40
constexpr int kMN = 2 * kM + 1;

struct Table {
  std::vector<float> early;  // [i][m][x], i > kLateI (timeouts 3 / 3)
  std::vector<float> late;   // [i][m][x][a][b], i <= kLateI
  bool built = false;
};

Table& table() {
  static Table t;
  return t;
}

double terminal(int m) { return m > 0 ? 1.0 : m < 0 ? 0.0 : 0.5; }

size_t eIdx(int i, int m, int j) { return (static_cast<size_t>(i - kLateI - 1) * kMN + (m + kM)) * kX + j; }
size_t lIdx(int i, int m, int j, int a, int b) { return (((static_cast<size_t>(i) * kMN + (m + kM)) * kX + j) * 4 + a) * 4 + b; }

double cell(const Table& T, int i, int m, int j, int a, int b) {
  if (i <= 0) return terminal(m);
  m = (std::max)(-kM, (std::min)(kM, m));
  if (i <= kLateI) return T.late[lIdx(i, m, j, a, b)];
  return T.early[eIdx(i, m, j)];
}

/** The table read between its cells: seconds and field position interpolated, margin and timeouts exact. */
double get(int m, double t, double x, int a, int b) {
  const Table& T = table();
  if (t <= 0) return terminal(m);
  if (m > kM) return 1.0;
  if (m < -kM) return 0.0;
  a = (std::max)(0, (std::min)(3, a));
  b = (std::max)(0, (std::min)(3, b));
  const double ft = (std::min)(t, 3600.0) / kDt;
  const int i0 = static_cast<int>(std::floor(ft));
  const double wt = ft - i0;
  const double fx = (std::max)(0.0, (std::min)(9.0, (x - 5) / 10));
  const int j0 = (std::min)(8, static_cast<int>(std::floor(fx)));
  const double wx = fx - j0;
  auto at = [&](int i) {
    const int aa = i <= kLateI ? a : 3, bb = i <= kLateI ? b : 3;
    return (1 - wx) * cell(T, i, m, j0, aa, bb) + wx * cell(T, i, m, j0 + 1, aa, bb);
  };
  const double v0 = at(i0);
  return wt > 1e-9 ? (1 - wt) * v0 + wt * at(i0 + 1) : v0;
}

// ---- the measured inputs, read between their cells
double lerp(double a, double b, double w) { return a + (b - a) * w; }

/** Index and weight of v among sorted knots (clamped at the ends). */
void knot(const double* k, int n, double v, int& i, double& w) {
  if (v <= k[0]) {
    i = 0, w = 0;
    return;
  }
  if (v >= k[n - 1]) {
    i = n - 2, w = 1;
    return;
  }
  i = 0;
  while (i < n - 2 && v > k[i + 1]) i++;
  w = (v - k[i]) / (k[i + 1] - k[i]);
}

struct LateOut {
  double td = 0, fg = 0, secs = 0, toUsed = 0, yFail = 0;
};

LateOut lateRow(int need, int to, int ti, int xi) {
  const double* r = kLate[need][to][ti][xi];
  LateOut o;
  o.td = r[1], o.fg = r[2], o.secs = r[3], o.toUsed = r[4], o.yFail = r[5];
  return o;
}

/** A late drive with the offense behind (by its timeouts a: 0 .. 3, between the measured 0 and 3). */
LateOut late(int need, double t, double x, int a) {
  int ti, xi;
  double wt, wx;
  knot(kLateT, kLateTN, t, ti, wt);
  knot(kLateX, kLateXN, x, xi, wx);
  const double wa = a / 3.0;
  LateOut o;
  for (int to = 0; to < 2; to++)
    for (int dt = 0; dt < 2; dt++)
      for (int dx = 0; dx < 2; dx++) {
        const double w = (to ? wa : 1 - wa) * (dt ? wt : 1 - wt) * (dx ? wx : 1 - wx);
        if (w <= 0) continue;
        const LateOut r = lateRow(need, to, ti + dt, xi + dx);
        o.td += w * r.td, o.fg += w * r.fg, o.secs += w * r.secs, o.toUsed += w * r.toUsed, o.yFail += w * r.yFail;
      }
  return o;
}

struct Conv {
  double conv = 0, td = 0, past = 0, failAt = 0, secs = 0;
};

Conv conv(double x, double toGo) {
  int gi;
  double wg;
  knot(kConvGo, kConvGoN, toGo, gi, wg);
  auto row = [&](int z, int g) {
    const double* r = kConv[z][g];
    Conv c;
    c.conv = r[1], c.td = r[2], c.past = r[3], c.failAt = r[4], c.secs = r[5];
    return c;
  };
  auto mix = [](const Conv& a, const Conv& b, double w) {
    Conv c;
    c.conv = lerp(a.conv, b.conv, w), c.td = lerp(a.td, b.td, w), c.past = lerp(a.past, b.past, w);
    c.failAt = lerp(a.failAt, b.failAt, w), c.secs = lerp(a.secs, b.secs, w);
    return c;
  };
  if (x + toGo >= 99.5) {
    Conv c = mix(row(3, gi), row(3, gi + 1), wg);
    c.failAt = x + (c.failAt - (100 - toGo));  // (measured from the play's own spot)
    return c;
  }
  int zi;
  double wz;
  knot(kConvZoneX, 3, x, zi, wz);
  Conv c = mix(mix(row(zi, gi), row(zi, gi + 1), wg), mix(row(zi + 1, gi), row(zi + 1, gi + 1), wg), wz);
  // (where a failed one ends, measured from its zone's spot: the same distance from this one)
  const double zx = lerp(kConvZoneX[zi], kConvZoneX[zi + 1], wz);
  c.failAt = x + (c.failAt - zx);
  return c;
}

void punt(double x, double& y, double& secs) {
  int i;
  double w;
  knot(kPuntX, kPuntN, x, i, w);
  y = lerp(kPunt[i][1], kPunt[i + 1][1], w);
  secs = lerp(kPunt[i][2], kPunt[i + 1][2], w);
}

int tempoOf(int m, double t) {
  // (Game::tempo in game seconds: 0 normal, 1 hurry, 2 milk)
  if ((t < 420 && m < 0) || (t < 150 && m <= 0)) return 1;
  if (t < 600 && m > 0) return 2;
  return 0;
}

/** Seconds of the other team's kneels from 1st down against b stops (its timeouts and a warning to come). */
double kneelBurn(int stops) { return (std::max)(0, 3 - stops) * 40 + 4.5; }

/** The value of the offense scoring a touchdown with t' left: the better of the kick and the try for two, then the
 *  other team's ball after the kickoff. */
double tdValue(int m, double t, int a, int b) {
  auto S = [&](int p) { return 1 - get(-(m + p), t, kKickoffY, b, a); };
  const double kick = kXp * S(7) + (1 - kXp) * S(6);
  const double two = kTwo * S(8) + (1 - kTwo) * S(6);
  return (std::max)(kick, two);
}

void build() {
  Table& T = table();
  if (T.built) return;
  T.early.assign(static_cast<size_t>(kNT - kLateI - 1) * kMN * kX, 0.5f);
  T.late.assign(static_cast<size_t>(kLateI + 1) * kMN * kX * 16, 0.5f);
  T.built = true;  // (get() reads only cells already solved: every drive takes time)
  for (int i = 1; i < kNT; i++) {
    const double t = i * kDt;
    const bool isLate = i <= kLateI;
    for (int m = -kM; m <= kM; m++)
      for (int j = 0; j < kX; j++) {
        const double x = 5 + 10 * j;
        const int na = isLate ? 4 : 1;
        for (int a0 = 0; a0 < na; a0++)
          for (int b0 = 0; b0 < na; b0++) {
            const int a = isLate ? a0 : 3, b = isLate ? b0 : 3;
            double v;
            const int tp = tempoOf(m, t);
            if (isLate && m > 0 && t <= kneelBurn(b + (t > 120 ? 1 : 0))) {
              v = 1;  // (kneels it out)
            } else if (isLate && tp == 1) {
              const LateOut o = late(m >= -3 ? 0 : 1, t, x, a);
              const double t2 = t - (std::max)(kDt, o.secs);
              const int a2 = (std::max)(0, a - static_cast<int>(std::lround(o.toUsed)));
              const double none = 1 - o.td - o.fg;
              v = o.td * tdValue(m, t2, a2, b) + o.fg * (1 - get(-(m + 3), t2, kKickoffY, b, a2)) +
                  none * (1 - get(-m, t2, o.yFail, b, a2));
            } else {
              const double* r = kDrive[tp][j];
              if (r[0] < 30) r = kDrive[0][j];  // (a thin cell: the normal tempo's)
              double secs = r[4];
              int b2 = b;
              // the trailing defense stops the clock on a team running it out (Game::preSnap: inside 2:30, within 16)
              if (isLate && tp == 2 && m <= 16 && t < 150 + secs) secs = (std::max)(15.0, secs - 38.0 * b), b2 = 0;
              const double t2 = t - (std::max)(kDt, secs);
              const double td = r[1], fg = r[2], opp = r[3], none = (std::max)(0.0, 1 - td - fg - opp);
              double vn = 0, ys = 0;
              for (int k = 0; k < kX; k++) ys += r[5 + k];
              for (int k = 0; k < kX; k++)
                if (r[5 + k] > 0) vn += r[5 + k] / ys * (1 - get(-m, t2, 5 + 10 * k, b2, a));
              if (ys <= 0) vn = 1 - get(-m, t2, 100 - x, b2, a);
              v = td * tdValue(m, t2, a, b2) + fg * (1 - get(-(m + 3), t2, kKickoffY, b2, a)) + opp * get(m - 7, t2, kKickoffY, a, b2) +
                  none * vn;
            }
            v = (std::max)(0.0, (std::min)(1.0, v));
            if (isLate) T.late[lIdx(i, m, j, a, b)] = static_cast<float>(v);
            else T.early[eIdx(i, m, j)] = static_cast<float>(v);
          }
      }
  }
}

/** Overtime, the second possession: the game ends when this drive does unless it is tied. */
double otW(int k) { return k > 0 ? 1.0 : k < 0 ? 0.0 : 0.5; }

double otTd(int m) {
  if (m + 6 > 0) return 1.0;  // (the touchdown wins it; short of that the try decides)
  return (std::max)(kXp * otW(m + 7) + (1 - kXp) * otW(m + 6), kTwo * otW(m + 8) + (1 - kTwo) * otW(m + 6));
}

double otDrive(int m, double t, double x, int a) {
  double td, fg;
  if (t <= 300) {
    const LateOut o = late(m >= -3 ? 0 : 1, t, x, a);
    td = o.td, fg = o.fg;
  } else {
    const int j = (std::max)(0, (std::min)(kX - 1, static_cast<int>(x / 10)));
    td = kDrive[1][j][1], fg = kDrive[1][j][2];
  }
  return td * otTd(m) + fg * otW(m + 3) + (1 - td - fg) * otW(m);
}

}  // namespace wp_detail

double winProb(int m, double t, double ballOn, int toOff, int toDef) {
  wp_detail::build();
  return wp_detail::get(m, t, ballOn, toOff, toDef);
}

double gameSecondsLeft(const Game& g) {
  if (g.q >= 5) return g.clock;
  return (4 - g.q) * g.quarterLen + g.clock;
}

FourthEval evalFourth(const Game& g) {
  using namespace wp_detail;
  build();
  FourthEval e;
  const TeamKey o = g.poss, d = other(g.poss);
  const int m = g.margin();
  const double t = gameSecondsLeft(g);
  const double x = g.ballOn, tg = g.toGo;
  const int a = g.timeouts[o], b = g.timeouts[d];
  const Conv c = conv(x, tg);
  e.pConv = c.conv;
  const Player* k = g.kicker(o);
  const double dist = 100 - x + 17;
  e.pMake = k ? g.fgProb(dist, *k, o) * (1 - Game::placeBlockRate(dist, false)) : 0;
  e.fgInRange = e.pMake >= 0.05;
  const double missAt = 100 - (std::max)(x - 7, 20.0);
  double py, psecs;
  punt(x, py, psecs);
  if (g.q >= 5 && g.otPossDone == 1) {
    // (the second possession of overtime: a punt, a miss or a stop ends it, a tie plays on)
    const double tt = g.clock;
    e.go = c.td * otTd(m) + (c.conv - c.td) * otDrive(m, tt, x + tg + c.past, a) + (1 - c.conv) * otW(m);
    e.fail = otW(m);
    e.fg = e.pMake * otW(m + 3) + (1 - e.pMake) * otW(m);
    e.punt = otW(m);
    return e;
  }
  const double t2 = t - c.secs;
  const bool goal = x + tg >= 99.5;
  e.fail = 1 - get(-m, t2, 100 - c.failAt, b, a);
  e.go = c.td * tdValue(m, t2, a, b) + (goal ? 0.0 : (c.conv - c.td) * get(m, t2, (std::min)(99.0, x + tg + c.past), a, b)) +
         (1 - c.conv) * e.fail;
  if (goal) e.go += (c.conv - c.td) * tdValue(m, t2, a, b);  // (goal to go: made it is in)
  e.fg = e.pMake * (1 - get(-(m + 3), t - 5, kKickoffY, b, a)) + (1 - e.pMake) * (1 - get(-m, t - 5, missAt, b, a));
  e.punt = 1 - get(-m, t - psecs, py, b, a);
  return e;
}

FourthDownCall wpFourthDownCall(const Game& g) {
  const FourthEval e = evalFourth(g);
  // the end of the first half: the table runs on through half time, so the last seconds are the rule's (a kick in range)
  if (g.q == 2 && g.clock < 20) return e.fgInRange ? FourthDownCall::Fg : FourthDownCall::Punt;
  const bool fg = e.fgInRange && e.fg >= e.punt;
  const double kick = fg ? e.fg : e.punt;
  // the league's caution (and a coach's own): the chance of making it must clear the break-even by this much. (A margin
  // in win probability itself kept the long tries of a lopsided game and dropped nearly every 4th & 1 - the 1st try,
  // 2026-12-10: 4th & 1 0.06 a team-game, 33 % converted, against 0.42 and 54 % under the chart.)
  const Team& t = g.offense();
  const double attitude = teamProfile(t).fourth;  // (the profile's fourth-down attitude, -1 .. 1)
  if (e.pConv - e.breakEven(kick) > tune().wpGoMargin - tune().wpCoachK * attitude) return FourthDownCall::Go;
  // (the game is gone unless it goes: down 21 with 5:00 left every option is worth ~0, and a punt is giving up)
  if (kick < 0.01 && e.go >= kick) return FourthDownCall::Go;
  return fg ? FourthDownCall::Fg : FourthDownCall::Punt;
}

bool wpGoForTwo(const Game& g) {
  using namespace wp_detail;
  if (g.q >= 5) return false;
  build();
  const int m = g.margin();  // (after the six)
  const double t = gameSecondsLeft(g);
  const int a = g.timeouts[g.poss], b = g.timeouts[other(g.poss)];
  auto S = [&](int p) { return 1 - get(-(m + p), t, kKickoffY, b, a); };
  const double one = kXp * S(1) + (1 - kXp) * S(0);
  const double two = kTwo * S(2) + (1 - kTwo) * S(0);
  return two - one > tune().wpTwoMargin;
}

std::string winProbSummary() {
  using namespace wp_detail;
  char buf[512];
  std::snprintf(buf, sizeof buf, "kickoff start %.1f, extra point %.3f, two-point %.3f; 4th & 1 from the 55 made %.3f, 4th & 5 %.3f; "
                "punt from the 35 leaves them at %.1f",
                kKickoffY, kXp, kTwo, conv(55, 1).conv, conv(55, 5).conv, kPunt[3][1]);
  return buf;
}

}  // namespace tag
