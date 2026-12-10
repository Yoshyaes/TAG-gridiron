// The skill levels' factors (Difficulty.h). Design values, not fitted: Pro is the game as it was.
#include "Difficulty.h"

#include "Game.h"

namespace tag {

namespace {
// callSharp, adapt, cpuRead, humanFreeze
const SkillFx kFx[kSkillN] = {
    {0.7, 0.4, 1.15, 0.5},   // Rookie
    {1.0, 1.0, 1.0, 1.0},    // Pro
    {1.2, 1.3, 0.92, 1.25},  // All-Pro
    {1.4, 1.6, 0.85, 1.5},   // Legend
};
const char* const kName[kSkillN] = {"Rookie", "Pro", "All-Pro", "Legend"};
const char* const kBlurb[kSkillN] = {
    "Ratings never change. The CPU calls looser plays and adapts slowly, its QB reads 15% slower, and you have longer to act before a tackle is settled.",
    "Ratings never change. The CPU calls, adapts and reads as the sim does; the usual time to act before a tackle is settled.",
    "Ratings never change. The CPU calls sharper plays and adapts faster, its QB reads 8% quicker, and you have less time to act before a tackle is settled.",
    "Ratings never change. The CPU calls its best plays, adapts fastest, its QB reads 15% quicker, and you have the least time to act before a tackle is settled.",
};
}  // namespace

Skill skillFromInt(int v) { return v <= 0 ? Skill::Rookie : v >= kSkillN - 1 ? Skill::Legend : static_cast<Skill>(v); }
const SkillFx& skillFx(Skill s) { return kFx[static_cast<int>(skillFromInt(static_cast<int>(s)))]; }
const char* skillName(Skill s) { return kName[static_cast<int>(skillFromInt(static_cast<int>(s)))]; }
const char* skillBlurb(Skill s) { return kBlurb[static_cast<int>(skillFromInt(static_cast<int>(s)))]; }

const SkillFx& Game::cpuFx(TeamKey k) const {
  static const SkillFx kNeutral;
  if (!userTeam || *userTeam == k || skill == Skill::Pro) return kNeutral;
  return skillFx(skill);
}

void Game::skillPlay(PlayConfig& cfg) const {
  if (!cfg.userSide || skill == Skill::Pro) return;
  const SkillFx& fx = skillFx(skill);
  if (*cfg.userSide == Side::Def) cfg.cpuReadK = fx.cpuRead;  // (a CPU offense: its quarterback's reads)
  cfg.humanFreezeK = fx.humanFreeze;
}

}  // namespace tag
