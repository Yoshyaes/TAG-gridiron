// The user's hand in a pass on the pad: the catch type / swat / pick pressed with the ball in the air, the cue that grades
// it, and the throw's lead (Game/TagBallPlay.h). The sim decides all of it (Sim/PassInput.cpp); this is the buttons and
// the word over the man.

#include "Game/TagBallPlay.h"
#include "Game/MatchDirector.h"
#include "Game/TagClock.h"
#include "Game/TagBindings.h"
#include "Render/Athlete.h"
#include "UI/GridironOverlay.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "InputCoreTypes.h"

tag::V2 TagBallPlay::Lead(const tag::V2& StickNow, const tag::V2& StickAtPress)
{
	// (pushed at least a third of the way from where it was, and most of the way out: a stick only drifting leads nothing)
	if (tag::len(tag::sub(StickNow, StickAtPress)) < 0.35 || tag::len(StickNow) < 0.5) return tag::V2{0, 0};
	return StickNow;
}

void AMatchDirector::ReadBallPlay(const FTagReader& PC)
{
	if (!Sim || !PC) return;
	tag::PlaySim& P = *Sim;
	FTagBallPlayUI& B = BallPlayUI;
	if (B.Serial != P.serial)
	{
		B = FTagBallPlayUI();
		B.Serial = P.serial;
	}
	if (P.ball.mode != tag::BallMode::Air || !P.passThrown || !P.user) return;
	const bool bDef = P.user->side == tag::Side::Def;
	auto Hit = [&PC](const FKey& Pad, const FKey& Kb) { return PC->WasInputKeyJustPressed(Pad) || PC->WasInputKeyJustPressed(Kb); };
	tag::BallPlay K = tag::BallPlay::Plain;
	bool bPress = true;
	if (bDef)
	{
		// TRIANGLE goes for the pick, SQUARE swats it (keyboard Y / SPACE)
		if (Hit(EKeys::Gamepad_FaceButton_Top, EKeys::Y)) K = tag::BallPlay::Pick;
		else if (Hit(EKeys::Gamepad_FaceButton_Left, EKeys::SpaceBar)) K = tag::BallPlay::Swat;
		else bPress = false;
	}
	else
	{
		// CROSS possession, CIRCLE run after the catch, TRIANGLE aggressive (keyboard H / U / Y)
		if (Hit(EKeys::Gamepad_FaceButton_Top, EKeys::Y)) K = tag::BallPlay::Aggressive;
		else if (Hit(EKeys::Gamepad_FaceButton_Bottom, EKeys::H)) K = tag::BallPlay::Possession;
		else if (Hit(EKeys::Gamepad_FaceButton_Right, EKeys::U)) K = tag::BallPlay::Rac;
		else bPress = false;
	}
	if (!bPress) return;
	// (SQUARE / SPACE in the air is the swat, not a dive at nobody)
	if (bDef) P.input.dive = false;
	// a player still on the quarterback: the press puts him on the man thrown to
	if (!bDef && P.user == P.ball.thrower)
	{
		tag::Ent* To = P.ball.target;
		if (!To || To->side != tag::Side::Off || To->state == tag::EntState::Down || To->userControlled) return;
		P.setSlotEnt(0, To);
	}
	if (P.user == P.ball.thrower) return;
	P.input.playBall = true;
	P.input.ballPlay = K;
	B.PressNow = TagClock::Now();
	B.PressSimT = P.t;
	B.Kind = K;
	B.Who = P.user;
	UE_LOG(LogTemp, Display, TEXT("TAG ball play: %s pressed %s, %.2f s before the committed play (freeze at %.2f s before it)"), UTF8_TO_TCHAR(P.user->role.c_str()),
		UTF8_TO_TCHAR(tag::ballPlayName(K)), P.ball.fcT >= 0.0 ? P.ball.fcT - P.t : -1.0, tag::tune().freezeT);
}

bool AMatchDirector::BallPlayCue(FHighlightCue& Cue, APlayerController* PC)
{
	const FTagBallPlayUI& B = BallPlayUI;
	if (!Sim || !PC || !Game || B.Serial != Sim->serial || B.PressNow < 0.0 || !B.Who) return false;
	if (TagClock::Now() - B.PressNow > TagBallPlay::CueSecs) return false;
	const tag::PlaySim& P = *Sim;
	const tag::Ent* W = B.Who;
	// the sim's grade once it has taken the press (the step after it); stepped past it without taking it: after the freeze
	FString Word;
	if (W->ballPressT >= B.PressSimT - 1e-6)
	{
		const tag::Tune& Tu = tag::tune();
		Word = UTF8_TO_TCHAR(tag::pressGradeName(W->ballPressO, Tu.freezeT, Tu.pressWin, W->ballPressGrade));
	}
	else if (P.t > B.PressSimT + 1e-6) Word = TEXT("LATE");
	else return false;
	AAthlete* Me = AthleteFor(W->p, W->side == tag::Side::Off ? Game->poss : tag::other(Game->poss));
	FVector2D A;
	if (!Me || !TagClock::Project(PC, Me->GetActorLocation() + FVector(0, 0, 250), A, true)) return false;
	const bool bPad = PadUI();
	const TagBind::ECtx C = W->side == tag::Side::Def ? TagBind::ECtx::Defense : TagBind::ECtx::Receiving;
	EPadGlyph G = EPadGlyph::Triangle;
	const TCHAR* Kb = TEXT("Y");
	switch (B.Kind)
	{
	case tag::BallPlay::Possession: G = EPadGlyph::Cross; Kb = TEXT("H"); break;
	case tag::BallPlay::Rac: G = EPadGlyph::Circle; Kb = TEXT("U"); break;
	case tag::BallPlay::Swat: G = EPadGlyph::Square; Kb = TEXT("SPACE"); break;
	default: break;
	}
	Cue.bOn = true;
	Cue.Carrier = A;
	Cue.Threat = A;
	Cue.ThreatR = 0.f; // (no ring: the grade over his head only)
	Cue.Move = Word;
	Cue.Glyph = bPad ? TagBind::PhysGlyph(C, G) : EPadGlyph::None;
	Cue.Key = bPad ? FString() : TagBind::PhysKeyLabel(C, Kb);
	return true;
}
