// Role locomotion sets (P5, -TagRoleSets): a man's role's own motion matching databases searched before his general set -
// a defensive back on the backpedals and bails, a lineman on the pass sets and kick slides, a big man on the big men's
// loops (PSD_TAG_Role_DB / _PassBlock / _Big in the motion matching folder, Tools/Art/mm_role_sets_hero.py). A pick from
// them under the cost bar (-TagRoleSetCost=, 1.0 by default) is taken; past it the general set is searched and the lower
// of the two is taken (FTagMotionMatchNode::PriorityDatabases). Off, or with the sets not built, nothing changes: no set
// is loaded and the node searches as it did.
#pragma once

#include "CoreMinimal.h"

class UPoseSearchDatabase;
class UTagMotionMatchInstance;
namespace tag { struct Player; }

namespace TagRoleSets
{
	bool On();
	/** The role sets' names (PSD_TAG_<name>), for the motion matching load. */
	void AddNames(TArray<FString>& Names);
	/** His role's sets for this update (none off the move, with the ball, or with no role), onto his instance. */
	void Apply(UTagMotionMatchInstance& M, const tag::Player* P, bool bOn, const FString& MMDir);
}
