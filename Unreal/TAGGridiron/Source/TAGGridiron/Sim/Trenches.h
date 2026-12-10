// The trenches as play data and one contest (Sim/Trenches.cpp; Research/EAGameplay/04 A3, A4, A9, A10).
//
// Protection: a pass play's protection is an object - the slide it is called with (OffPlay::slide, the user's slide
// on top), the man the line counts as the Mike, and its result: every rusher's blocker, or nobody. The play's own call
// (no slide, no Mike named) is the line's old rule, big on big in order with the backs and tight ends on what is left,
// to the man; a slide or a Mike the user calls is played by the protection's own rules (PlaySim::assignProtection).
#pragma once

#include <vector>

namespace tag {

class Ent;

struct Protection {
  /** A full slide (all five linemen slide); else a half slide (the center and the slide side, the other side man). */
  bool full = false;
  /** The man the user identified as the Mike (nullptr: none called - the line's old count). */
  const Ent* mike = nullptr;
  /** The result at the last assignment (assignBlocks: the play art before the snap, the snap): each rusher and the man
   *  given him (nullptr: nobody - he is unblocked by the call), in the order of the defense. */
  struct Row {
    const Ent* rusher = nullptr;
    const Ent* blocker = nullptr;
  };
  std::vector<Row> rows;
  std::vector<const Ent*> unblocked;
  /** What the call is, for the screen: "Base", "Slide", "Full slide", "Max", "Empty" (the slide's way: PlaySim::slide). */
  const char* kind = "Base";
};

}  // namespace tag
