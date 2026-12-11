// The game's skill level (Settings > Difficulty; Game/TagDifficulty.h keeps the setting). It never touches a rating:
// every level plays the same men with the same numbers. It changes only how the CPU calls and adapts, how fast the
// CPU's quarterback reads, and how long the player has to act before a tackle is settled. Pro is the game as it was
// (every factor 1: byte-identical), and a game with no human in it (every league and calibration game) is always Pro.
#pragma once

#include <cmath>

namespace tag {

enum class Skill { Rookie = 0, Pro = 1, AllPro = 2, Legend = 3 };
constexpr int kSkillN = 4;

struct SkillFx {
  /** The CPU's call: its pool weights to this power (< 1 flatter - calls less suited to the down; > 1 sharper). */
  double callSharp = 1;
  /** The CPU's in-game adaptation (CallAdapt.h): its multipliers to this power and its pass shift times this. */
  double adapt = 1;
  /** The CPU quarterback's time to each read, times this (> 1 slower). */
  double cpuRead = 1;
  /** The player's window before a tackle is settled ends Tune::tkFreezeHuman x this before contact (< 1: longer). */
  double humanFreeze = 1;
  bool neutral() const { return callSharp == 1 && adapt == 1 && cpuRead == 1 && humanFreeze == 1; }
};

const SkillFx& skillFx(Skill s);
const char* skillName(Skill s);
/** What the level changes, in a line for the settings screen. */
const char* skillBlurb(Skill s);
Skill skillFromInt(int v);
/** x to the power k, x itself at k = 1 (Pro: not a bit changed). */
inline double skillPow(double x, double k) { return k == 1 ? x : std::pow(x, k); }

}  // namespace tag
