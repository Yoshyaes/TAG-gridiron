#include "Game/MatchVision.h"

#include "Game/MatchDirector.h"
#include "Game/TagInput.h"
#include "Game/TagStore.h"
#include "Render/Athlete.h"
#include "Render/Coords.h"
#include "Sim/Game.h"
#include "Sim/PlaySim.h"
#include "UI/VisionCone.h"
#include "Engine/World.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"

namespace
{
	const TCHAR* const kVisionKey = TEXT("QbVision");
	int32 GVision = 1;
	bool bVisionRead = false;

	TMap<const AMatchDirector*, TUniquePtr<FMatchVision>> GVisions;
}

// ------------------------------------------------------------------ the setting
int32 TagVision::Setting()
{
	// -TagVision=off|assisted|manual: over the saved one (tests, captures)
	static const int32 Forced = []
	{
		FString V;
		if (!FParse::Value(FCommandLine::Get(), TEXT("TagVision="), V)) return -1;
		return V.Equals(TEXT("off"), ESearchCase::IgnoreCase) ? 0 : V.Equals(TEXT("manual"), ESearchCase::IgnoreCase) ? 2 : 1;
	}();
	if (Forced >= 0) return Forced;
	if (!bVisionRead && GConfig)
	{
		bVisionRead = true;
		int32 V = 1;
		TagStore::GetInt(TEXT("TAG.Settings"), kVisionKey, V);
		GVision = FMath::Clamp(V, 0, 2);
	}
	return GVision;
}

void TagVision::Step()
{
	GVision = (Setting() + 1) % 3;  // Off -> Assisted -> Manual -> Off
	if (GConfig && !FParse::Param(FCommandLine::Get(), TEXT("TagMenuAudio")))  // (the scripted walk through the menus keeps nothing)
	{
		TagStore::SetInt(TEXT("TAG.Settings"), kVisionKey, GVision);
		TagStore::Flush();
	}
	UE_LOG(LogTemp, Display, TEXT("TAG qb vision set: %s"), Name(GVision));
}

const TCHAR* TagVision::Name(int32 Mode)
{
	return Mode <= 0 ? TEXT("Off") : Mode == 1 ? TEXT("Assisted") : TEXT("Manual");
}

const TCHAR* TagVision::Blurb(int32 Mode)
{
	if (Mode <= 0) return TEXT("Your quarterback sees the whole field. Defenders do not read his eyes.");
	if (Mode == 1) return TEXT("His eyes go through his reads by themselves; the right stick takes them over. Throws away from his eyes are slower and less accurate, and safeties follow his eyes.");
	return TEXT("You move his eyes: the right stick, or L3 held with a receiver's button. Throws away from his eyes are slower and less accurate, and safeties follow his eyes.");
}

// ------------------------------------------------------------------ the player's look
FMatchVision& FMatchVision::Of(const AMatchDirector* D)
{
	TUniquePtr<FMatchVision>& V = GVisions.FindOrAdd(D);
	if (!V) V = MakeUnique<FMatchVision>();
	return *V;
}

bool FMatchVision::ReadInput(AMatchDirector& D, const FTagReader& PC)
{
	if (!D.Sim || !PC) return false;
	tag::PlaySim& P = *D.Sim;
	P.qbEyes.userMode = TagVision::Setting();
	tag::Ent* const Q = P.qb;
	P.input.look = tag::V2{0, 0};
	P.input.lookTurn = 0;
	if (!Q || P.user != Q || !P.qbEyes.on) return false;
	// (in the pocket: scrambling, the right stick is the highlight stick)
	const bool bPocket = Q->state == tag::EntState::QB && !P.scramble;
	if (bPocket && PC.IsPad())
	{
		// the right stick points his eyes the way it points on screen (as the left stick moves him)
		const float RX = PC->GetInputAnalogKeyState(EKeys::Gamepad_RightX), RY = PC->GetInputAnalogKeyState(EKeys::Gamepad_RightY);
		if (RX * RX + RY * RY > 0.16f)
		{
			FVector F = D.CamLook - D.CamPos;
			F.Z = 0;
			F.Normalize();
			const FVector R(-F.Y, F.X, 0);
			const FVector W = R * RX + F * RY;
			P.input.look = D.Dir > 0 ? tag::V2{W.X, -W.Y} : tag::V2{-W.X, W.Y};
		}
	}
	// the keyboard turns them: , to his left, . to his right
	if (bPocket) P.input.lookTurn = (PC->IsInputKeyDown(EKeys::Comma) ? 1.0 : 0.0) - (PC->IsInputKeyDown(EKeys::Period) ? 1.0 : 0.0);
	// L3 (keyboard Z) held with a receiver's button: the eyes on him, no throw (not over a wind-up already on)
	const bool bMod = PC->IsInputKeyDown(EKeys::Gamepad_LeftThumbstick) || PC->IsInputKeyDown(EKeys::Z);
	if (!bMod || D.FeelCtl.WindIdx >= 0 || P.pendingThrow) return false;
	const FKey Nums[5] = {EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five};
	const FKey Pads[5] = {EKeys::Gamepad_FaceButton_Bottom, EKeys::Gamepad_FaceButton_Right, EKeys::Gamepad_FaceButton_Left, EKeys::Gamepad_FaceButton_Top, EKeys::Gamepad_RightShoulder};
	for (int32 i = 0; i < 5; ++i)
		if (PC->WasInputKeyJustPressed(Pads[i]) || PC->WasInputKeyJustPressed(Nums[i]))
			for (const auto& KV : D.Labels)
				if (KV.second == FString::FromInt(i + 1)) P.input.lookTo = KV.first->role;
	return true;
}

// ------------------------------------------------------------------ the cone
void FMatchVision::Tick(AMatchDirector& D, float Dt)
{
	const tag::PlaySim* P = D.Sim.get();
	const tag::Ent* Q = P ? P->qb : nullptr;
	const bool bShow = Q && Q->userControlled && P->qbEyes.on && P->isLive() && TagVision::Setting() > 0 && D.Game;
	ATagVisionCone* C = Cone.Get();
	if (!C)
	{
		if (!bShow || !D.GetWorld()) return;
		FActorSpawnParameters Sp;
		Sp.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		C = D.GetWorld()->SpawnActor<ATagVisionCone>(ATagVisionCone::StaticClass(), FTransform::Identity, Sp);
		if (!C) return;
		Cone = C;
	}
	C->SetShown(bShow);
	if (!bShow)
	{
		bHasGaze = false;
		return;
	}
	// (eased toward the sim's: its eyes move in 60 Hz steps, the picture every frame)
	const float Gaze = static_cast<float>(P->qbEyes.gaze), Half = static_cast<float>(P->qbEyes.halfDeg);
	if (!bHasGaze) ShownGaze = Gaze, ShownHalf = Half, bHasGaze = true;
	const float K = 1.f - FMath::Exp(-Dt / 0.05f);
	ShownGaze += (Gaze - ShownGaze) * K;
	ShownHalf += (Half - ShownHalf) * K;
	// on the quarterback as drawn: the sim's spot moved by where his body is on screen
	FVector2D Off(0, 0);
	if (const AAthlete* A = D.AthleteFor(Q->p, Q->side == tag::Side::Off ? D.Game->poss : tag::other(D.Game->poss)))
	{
		const FVector S = TagCoords::ToWorld(Q->pos.x, Q->pos.y, D.Dir);
		Off = FVector2D(A->GetActorLocation().X - S.X, A->GetActorLocation().Y - S.Y);
		if (Off.Size() > 150.f) Off = FVector2D(0, 0);  // (a body far off its spot: the sim's)
	}
	const double Soft = tag::tune().visSoft;
	const double Core = tag::tune().visCore;
	C->Draw(Q->pos, ShownGaze, ShownHalf, Core, Soft, D.Dir, Off);
}
