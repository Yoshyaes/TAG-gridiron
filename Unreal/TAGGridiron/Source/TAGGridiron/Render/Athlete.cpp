#include "Render/Athlete.h"
#include "Algo/Sort.h"

#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/BlendSpace.h"
#include "Animation/AnimSequence.h"
#include "Engine/SkeletalMesh.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PhysicsEngine/PhysicsConstraintTemplate.h"
#include "Engine/Texture.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "HAL/PlatformMemory.h"
#include "HAL/IConsoleManager.h"
#include "Math/RandomStream.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Retargeter/IKRetargeter.h"
#include "Render/TagRetargetAnimInstance.h"
#include "Render/TagMotionMatchInstance.h"
#include "Render/TagFaceAnimInstance.h"
#include "PoseSearch/PoseSearchDatabase.h"
#if WITH_EDITOR
#include "PoseSearch/PoseSearchDerivedData.h"
#endif
#include "Render/TagEditorLib.h"
#include "Render/Coords.h"
#include "Sim/Types.h"
#include "Sim/PlaySim.h"
#include "Sim/Abilities.h"
#include "Game/TagContact.h"

FAthleteAssets& FAthleteAssets::Get()
{
	static FAthleteAssets A;
	return A;
}

template <class T>
static T* LoadAsset(const TCHAR* Path, bool bWarn = true)
{
	T* Obj = LoadObject<T>(nullptr, Path, nullptr, bWarn ? LOAD_None : (LOAD_NoWarn | LOAD_Quiet));
	if (!Obj && bWarn) UE_LOG(LogTemp, Warning, TEXT("TAG: missing asset %s"), Path);
	// FAthleteAssets is a plain static struct, so its TObjectPtrs do not keep assets alive. Without rooting, a clip
	// that nothing is playing (Throw, Jump, FallFront) is garbage collected at the first GC pass (~60 s) and the next
	// PlayClip uses a dangling pointer (the recurring null access in PlayClip -> PlayAnimation).
	if (Obj) Obj->AddToRoot();
	return Obj;
}

/** Statistics nobody plays by (which clips motion matching picks, where set linemen look, a sprinter's hip and head
 *  height): gathered with -TagAnimStats, and in the test modes whose reports read them (-TagMoveTest, -TagGapTest,
 *  -TagLineTest, -TagLineup). They cost names, string maps and bone lookups per man per frame. */
static bool TagAnimStats()
{
	static const bool bOn = FParse::Param(FCommandLine::Get(), TEXT("TagAnimStats")) || FParse::Param(FCommandLine::Get(), TEXT("TagMoveTest")) ||
		FParse::Param(FCommandLine::Get(), TEXT("TagGapTest")) || FParse::Param(FCommandLine::Get(), TEXT("TagLineTest")) || FParse::Param(FCommandLine::Get(), TEXT("TagLineup"));
	return bOn;
}

void FAthleteAssets::Load()
{
	if (bLoaded) return;
	bLoaded = true;
	Sphere = LoadAsset<UStaticMesh>(TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	Cube = LoadAsset<UStaticMesh>(TEXT("/Engine/BasicShapes/Cube.Cube"));
	Cylinder = LoadAsset<UStaticMesh>(TEXT("/Engine/BasicShapes/Cylinder.Cylinder"));
	Plane = LoadAsset<UStaticMesh>(TEXT("/Engine/BasicShapes/Plane.Plane"));
	if (!FParse::Param(FCommandLine::Get(), TEXT("TagNoGear"))) // -TagNoGear: primitive fallback, for A/B checks
	{
		HelmetMesh = LoadAsset<UStaticMesh>(TEXT("/Game/TAG/Gear/SM_TAG_Helmet.SM_TAG_Helmet"), false);
		FacemaskMesh[0] = LoadAsset<UStaticMesh>(TEXT("/Game/TAG/Gear/SM_TAG_Facemask_Open.SM_TAG_Facemask_Open"), false);
		FacemaskMesh[1] = LoadAsset<UStaticMesh>(TEXT("/Game/TAG/Gear/SM_TAG_Facemask_Std.SM_TAG_Facemask_Std"), false);
		FacemaskMesh[2] = LoadAsset<UStaticMesh>(TEXT("/Game/TAG/Gear/SM_TAG_Facemask_Cage.SM_TAG_Facemask_Cage"), false);
		if (!FacemaskMesh[0]) HelmetMesh = nullptr; // need at least one mask style to use the TAG helmet
		PadsMesh = LoadAsset<UStaticMesh>(TEXT("/Game/TAG/Gear/SM_TAG_ShoulderPads.SM_TAG_ShoulderPads"), false);
		FootballMesh = LoadAsset<UStaticMesh>(TEXT("/Game/TAG/Gear/SM_TAG_Football.SM_TAG_Football"), false);
	}
	ShapeMat = LoadAsset<UMaterialInterface>(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	TurfMat = LoadAsset<UMaterialInterface>(TEXT("/Game/TAG/Materials/M_TagTurf.M_TagTurf"), false);
	CrowdMat = LoadAsset<UMaterialInterface>(TEXT("/Game/TAG/Materials/M_TagCrowd.M_TagCrowd"), false);
	LEDMat = LoadAsset<UMaterialInterface>(TEXT("/Game/TAG/Materials/M_TagLED.M_TagLED"), false);

	// the bodies first: the model pack characters decide which animation tree plays (bNativeAnim)
	const FString G = TEXT("/Game/Characters/UEFN_Mannequin/");
	{
		const bool bTryHero = !FParse::Param(FCommandLine::Get(), TEXT("TagNoHero"));
		bNativeAnim = bTryHero && !FParse::Param(FCommandLine::Get(), TEXT("TagUEFNAnim")) &&
			FPackageName::DoesPackageExist(TEXT("/Game/TAG/AnimH/BS_TAG_Locomotion")) && FPackageName::DoesPackageExist(TEXT("/Game/TAG/Hero/Rig/SKM_TAG_HeroRig"));
		if (bTryHero) bHero = LoadHero();
		if (!bHero) bNativeAnim = false;
		AnimRoot = bNativeAnim ? TEXT("/Game/TAG/AnimH") : TEXT("/Game/TAG/Anim");
		UE_LOG(LogTemp, Display, TEXT("TAG: animation tree %s (%s)"), *AnimRoot,
			bNativeAnim ? TEXT("the mocap on its own skeleton, copied onto the pack bodies") : TEXT("retargeted to the UEFN mannequin"));
	}
	// the hidden source mesh that plays the animation: the hero rig itself, or the UEFN mannequin
	USkeletalMesh* MocapMesh = bNativeAnim ? LoadAsset<USkeletalMesh>(TEXT("/Game/TAG/Hero/Rig/SKM_TAG_HeroRig.SKM_TAG_HeroRig"), false)
		: LoadAsset<USkeletalMesh>(*(G + TEXT("Meshes/SKM_UEFN_Mannequin.SKM_UEFN_Mannequin")), false);
	UBlendSpace* MocapLoco = LoadAsset<UBlendSpace>(*FString::Printf(TEXT("%s/BS_TAG_Locomotion.BS_TAG_Locomotion"), *AnimRoot), false);
	if (MocapMesh && MocapLoco)
	{
		bMocap = true;
		Mesh = MocapMesh;
		Locomotion = MocapLoco;
		Crouch = LoadAsset<UBlendSpace>(*FString::Printf(TEXT("%s/BS_TAG_Crouch.BS_TAG_Crouch"), *AnimRoot), false);
		// TAG football clips: Tools/Anim (mocap pack builds) -> Tools/Art/import_tag_anims.py
		const FString K = AnimRoot + TEXT("/Authored/");
		auto Keyed = [&](const TCHAR* N) { return LoadAsset<UAnimationAsset>(*FString::Printf(TEXT("%s%s.%s"), *K, N, N), false); };
		Shove = Keyed(TEXT("A_TAG_Block_Punch"));
		Throw = Keyed(TEXT("A_TAG_QB_Throw"));
		Stance3pt = Keyed(TEXT("A_TAG_Stance3pt_Loop"));
		Stance2pt = Keyed(TEXT("A_TAG_Stance2pt_Loop"));
		StanceShotgun = Keyed(TEXT("A_TAG_QB_Shotgun_Loop"));
		ThrowKeyed = Keyed(TEXT("A_TAG_QB_Throw"));
		GetOff = Keyed(TEXT("A_TAG_Lineman_GetOff"));
		TackleKeyed = Keyed(TEXT("A_TAG_Tackle_Wrap"));
		TackleHigh = Keyed(TEXT("A_TAG_Tackle_High"));
		TackleLow = Keyed(TEXT("A_TAG_Tackle_Low"));
		TackleDive = Keyed(TEXT("A_TAG_Tackle_Dive"));
		JukeL = Keyed(TEXT("A_TAG_Juke_L"));
		JukeR = Keyed(TEXT("A_TAG_Juke_R"));
		Kneel = Keyed(TEXT("A_TAG_QB_Kneel"));
		BlockEngaged = Keyed(TEXT("A_TAG_Block_Engaged_Loop"));
		if (bNativeAnim)
			RefTdSignal = LoadAsset<UAnimSequence>(*FString::Printf(TEXT("%s/Pack/Celebrations/A_TAG_Pack_Ref_Touchdown_Signal__REF01.A_TAG_Pack_Ref_Touchdown_Signal__REF01"), *AnimRoot), false);
		if (bNativeAnim)
		{
			auto Rep = [&](TArray<FLineRep>& Sink, const TCHAR* N)
			{
				FLineRep R;
				R.D.Reset(LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/Blocking/A_TAG_Pack_%s__P01.A_TAG_Pack_%s__P01"), *AnimRoot, N, N), nullptr, LOAD_NoWarn | LOAD_Quiet));
				R.O.Reset(LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/Blocking/A_TAG_Pack_%s__P02.A_TAG_Pack_%s__P02"), *AnimRoot, N, N), nullptr, LOAD_NoWarn | LOAD_Quiet));
				if (R.D.IsValid() && R.O.IsValid()) Sink.Add(MoveTemp(R));
				else UE_LOG(LogTemp, Warning, TEXT("TAG: line rep %s not found"), N);
			};
			static const bool bNoReps = FParse::Param(FCommandLine::Get(), TEXT("TagNoLineReps"));
			if (!bNoReps)
			{
				Rep(RepLoops, TEXT("Dline_PassBlock_HeadsUp_Base_Loop_v01"));
				Rep(RepWins, TEXT("Dline_PassBlock_Stationary_to_Left_Win_v01"));
				Rep(RepWins, TEXT("Dline_PassBlock_Stationary_to_Left_Win_v03"));
				Rep(RepWins, TEXT("Dline_PassBlock_Stationary_to_Left_Win_v04"));
				Rep(RepWins, TEXT("Dline_PassBlock_Disengage_Left_from_Stationary_v01"));
				Rep(RepBigWins, TEXT("Dline_PassBlock_Stationary_to_Left_Win_Aggressive_v01"));
				Rep(RepBigWins, TEXT("Dline_PassBlock_Stationary_to_Left_Win_Aggressive_v02"));
				Rep(RepHolds, TEXT("Dline_PassBlock_Stationary_to_Right_Loss_v01"));
				Rep(RepHolds, TEXT("Dline_PassBlock_Stationary_to_Right_Loss_v02"));
				Rep(RepPowerHolds, TEXT("DL_Move_BullRush_Loss_v1"));
				// (the pack walks forward, back, right and back-right; the two left-hand walks are their mirrors, built with
				// the placed clips: mocap_map Block_Walk_L / Block_Walk_BackL)
				for (const TCHAR* N : {TEXT("Pack/Blocking/A_TAG_Pack_MG_PASSBLOCK_WALK_0__P01"), TEXT("Pack/Blocking/A_TAG_Pack_MG_PASSBLOCK_WALK_90__P01"),
					TEXT("Pack/Blocking/A_TAG_Pack_MG_PASSBLOCK_WALK_135__P01"), TEXT("Pack/Blocking/A_TAG_Pack_MG_PASSBLOCK_WALK_180__P01"),
					TEXT("Authored/A_TAG_Block_Walk_L"), TEXT("Authored/A_TAG_Block_Walk_BackL")})
				{
					const FString Leaf = FPaths::GetCleanFilename(N);
					UAnimSequence* Sq = LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/%s.%s"), *AnimRoot, N, *Leaf), nullptr, LOAD_NoWarn | LOAD_Quiet);
					if (!Sq || !Sq->HasRootMotion()) continue;
					FVector T = Sq->ExtractRootMotionFromRange(0.0, Sq->GetPlayLength(), FAnimExtractContext(0.0, true)).GetTranslation();
					T.Z = 0.f;
					if (T.Size() < 20.f) continue; // stays put
					BlockWalks.Emplace(Sq);
					BlockWalkDir.Add(T.GetSafeNormal());
					BlockWalkSpeed.Add(static_cast<float>(T.Size() / Sq->GetPlayLength()));
					UE_LOG(LogTemp, Display, TEXT("TAG block walk %s: %.0f cm/s toward %s"), N, T.Size() / Sq->GetPlayLength(), *T.GetSafeNormal().ToCompactString());
				}
				UE_LOG(LogTemp, Display, TEXT("TAG line reps: %d loops, %d wins, %d big wins, %d holds, %d walks"), RepLoops.Num(), RepWins.Num(), RepBigWins.Num(), RepHolds.Num(), BlockWalks.Num());
				auto Walks = [&](FWalkSet& Set, const TCHAR* Gait)
				{
					for (const TCHAR* D : {TEXT("D1"), TEXT("D2"), TEXT("D3"), TEXT("D4"), TEXT("D5"), TEXT("D6"), TEXT("D7"), TEXT("D8")})
					{
						const FString N = FString::Printf(TEXT("A_TAG_Pack_MG_QB_InPocket_%s_%s__P01"), Gait, D);
						UAnimSequence* Sq = LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/Quarterback/%s.%s"), *AnimRoot, *N, *N), nullptr, LOAD_NoWarn | LOAD_Quiet);
						if (!Sq || !Sq->HasRootMotion()) continue;
						FVector T = Sq->ExtractRootMotionFromRange(0.0, Sq->GetPlayLength(), FAnimExtractContext(0.0, true)).GetTranslation();
						T.Z = 0.f;
						if (T.Size() < 20.f) continue;
						Set.Clips.Emplace(Sq);
						Set.Dir.Add(T.GetSafeNormal());
						Set.Speed.Add(static_cast<float>(T.Size() / Sq->GetPlayLength()));
					}
				};
				Walks(QBWalks, TEXT("Walk"));
				Walks(QBJogs, TEXT("Jog"));
				// the referee's runs (D1..D5: which way each goes is read off its root motion, not its name)
				auto RefSet = [&](FWalkSet& Set, const TCHAR* Gait)
				{
				for (const TCHAR* D : {TEXT("D1"), TEXT("D2"), TEXT("D3"), TEXT("D4"), TEXT("D5")})
				{
					const FString N = FString::Printf(TEXT("A_TAG_Pack_MG_Ref_%s_%s__P01"), D, Gait);
					UAnimSequence* Sq = LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/PostPlay/%s.%s"), *AnimRoot, *N, *N), nullptr, LOAD_NoWarn | LOAD_Quiet);
					if (!Sq || !Sq->HasRootMotion()) continue;
					FVector T = Sq->ExtractRootMotionFromRange(0.0, Sq->GetPlayLength(), FAnimExtractContext(0.0, true)).GetTranslation();
					T.Z = 0.f;
					if (T.Size() < 20.f) continue;
					Set.Clips.Emplace(Sq);
					Set.Dir.Add(T.GetSafeNormal());
					Set.Speed.Add(static_cast<float>(T.Size() / Sq->GetPlayLength()));
					UE_LOG(LogTemp, Display, TEXT("TAG referee %s %s: %.0f cm/s toward %s"), Gait, D, T.Size() / Sq->GetPlayLength(), *T.GetSafeNormal().ToCompactString());
				}
				};
				if (!AAthlete::ArmSweepOff())
				{
				RefSet(RefJogs, TEXT("Jog"));
				RefSet(RefRuns, TEXT("Run"));
				RefSet(RefSprints, TEXT("Sprint"));
				// (and the clock spike, arm sweep 5)
				QBSpike.Reset(LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/Celebrations/A_TAG_Pack_QB_Set_Spike_Quick_v01__P01.A_TAG_Pack_QB_Set_Spike_Quick_v01__P01"), *AnimRoot), nullptr, LOAD_NoWarn | LOAD_Quiet));
				}
				auto QbRun = [&](const TCHAR* N, TStrongObjectPtr<UAnimSequence>& Out, float& Speed)
				{
					UAnimSequence* Sq = LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/Quarterback/A_TAG_Pack_%s.A_TAG_Pack_%s"), *AnimRoot, N, N), nullptr, LOAD_NoWarn | LOAD_Quiet);
					if (!Sq) return;
					Out.Reset(Sq);
					FVector T = Sq->ExtractRootMotionFromRange(0.0, Sq->GetPlayLength(), FAnimExtractContext(0.0, true)).GetTranslation();
					T.Z = 0.f;
					if (T.Size() > 50.f) Speed = static_cast<float>(T.Size() / Sq->GetPlayLength());
				};
				QbRun(TEXT("MG_Loco_QB_Scramble_Jog__P01"), QBScramble, QBScrambleSpeed);
				QbRun(TEXT("MG_Loco_QB_Run_ShortStride__P01"), QBRun, QBRunSpeed);
				UE_LOG(LogTemp, Display, TEXT("TAG qb scramble: jog %d (%.0f cm/s), run %d (%.0f cm/s)"), QBScramble.IsValid(), QBScrambleSpeed, QBRun.IsValid(), QBRunSpeed);
				{
					// the ball covered up (R1): the pack's carries with both arms on it
					auto Cover = [&](const TCHAR* N, TStrongObjectPtr<UAnimSequence>& Out, float* Speed)
					{
						UAnimSequence* Sq = LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/BallCarrier/A_TAG_Pack_%s.A_TAG_Pack_%s"), *AnimRoot, N, N), nullptr, LOAD_NoWarn | LOAD_Quiet);
						if (!Sq) return;
						Out.Reset(Sq);
						FVector T = Sq->ExtractRootMotionFromRange(0.0, Sq->GetPlayLength(), FAnimExtractContext(0.0, true)).GetTranslation();
						T.Z = 0.f;
						if (Speed && T.Size() > 50.f) *Speed = static_cast<float>(T.Size() / Sq->GetPlayLength());
					};
					Cover(TEXT("MG_BC_Coverball_Idle__P01"), CoverIdle, nullptr);
					Cover(TEXT("MG_BC_Coverball_Jog_D1__P01"), CoverJog, &CoverJogSpeed);
					Cover(TEXT("MG_BC_Coverball_Run_D1_s50__P01"), CoverRun, &CoverRunSpeed);
					Cover(TEXT("MG_BC_Coverball_Sprint_D1_s99__P01"), CoverSprint, &CoverSprintSpeed);
					UE_LOG(LogTemp, Display, TEXT("TAG cover-ball carries: idle %d, jog %d (%.0f cm/s), run %d (%.0f), sprint %d (%.0f)"), CoverIdle.IsValid(), CoverJog.IsValid(), CoverJogSpeed,
						CoverRun.IsValid(), CoverRunSpeed, CoverSprint.IsValid(), CoverSprintSpeed);
				}
				UE_LOG(LogTemp, Display, TEXT("TAG qb pocket set: %d walks, %d jogs"), QBWalks.Clips.Num(), QBJogs.Clips.Num());
				auto KickClip = [&](const TCHAR* N) -> UAnimSequence*
				{
					return LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/Kicking/A_TAG_Pack_%s.A_TAG_Pack_%s"), *AnimRoot, N, N), nullptr, LOAD_NoWarn | LOAD_Quiet);
				};
				FgScene.Snap.Reset(KickClip(TEXT("FG_Normal_Kick_v1__P03")));
				FgScene.Hold.Reset(KickClip(TEXT("FG_Normal_Kick_v1__P01")));
				FgScene.Kick.Reset(KickClip(TEXT("FG_Normal_Kick_v1__P02")));
				FgScene.SnapWait.Reset(KickClip(TEXT("MADNOCT04_1059_1_5_Long_Snapper_Presnap_Cycle__P01")));
				FgScene.HoldWait.Reset(KickClip(TEXT("P_Holder_PreSnap_Loop__P01")));
				FgScene.KickWait.Reset(KickClip(TEXT("Kicker_FG_loop_Default__P01")));
				UE_LOG(LogTemp, Display, TEXT("TAG field goal capture: %s (waits %d %d %d)"), FgScene.Ok() ? TEXT("snap, hold and kick") : TEXT("missing"),
					FgScene.SnapWait.IsValid(), FgScene.HoldWait.IsValid(), FgScene.KickWait.IsValid());
				PuntScene.Snap.Reset(KickClip(TEXT("Punt_Normal_Kick_v1__P02")));
				PuntScene.Kick.Reset(KickClip(TEXT("Punt_Normal_Kick_v1__P01")));
				PuntScene.SnapWait = FgScene.SnapWait;
				PuntScene.KickWait.Reset(KickClip(TEXT("Punt_Normal_Idle_v1__P01")));
				FairCatch.Reset(KickClip(TEXT("cfairabx_FairKickCatch__P01")));
				FgBlockRush.Reset(LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/Blocking/A_TAG_Pack_FGBlock_Left_Edge_Block_v2__P03.A_TAG_Pack_FGBlock_Left_Edge_Block_v2__P03"), *AnimRoot), nullptr, LOAD_NoWarn | LOAD_Quiet));
				UE_LOG(LogTemp, Display, TEXT("TAG kick block capture: %d"), FgBlockRush.IsValid());
				auto UpClip = [&](const TCHAR* N) -> UAnimSequence*
				{
					return LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/GetUps/A_TAG_Pack_%s.A_TAG_Pack_%s"), *AnimRoot, N, N), nullptr, LOAD_NoWarn | LOAD_Quiet);
				};
				HelpUpDown.Reset(UpClip(TEXT("Getup_NonBC_15_HelpUp_Knees_D7_Dejected_Var4__P02")));
				HelpUpBy.Reset(UpClip(TEXT("Getup_NonBC_15_HelpUp_Knees_D7_Dejected_Var4__P01")));
				UE_LOG(LogTemp, Display, TEXT("TAG help-up capture: %s"), HelpUpDown.IsValid() && HelpUpBy.IsValid() ? TEXT("loaded") : TEXT("missing"));
				auto PreClip = [&](const TCHAR* N) -> UAnimSequence*
				{
					return LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("%s/Pack/PrePlay/A_TAG_Pack_%s.A_TAG_Pack_%s"), *AnimRoot, N, N), nullptr, LOAD_NoWarn | LOAD_Quiet);
				};
				QBAudibleGun.Reset(PreClip(TEXT("MADNMAY04_0973_1_QB_Stance_Shotgun_Hands_Up_Quick_Audible_Point_to_Side__P01")));
				QBAudibleUnder.Reset(PreClip(TEXT("MADNMAY04_0971_1_QB_Stance_Under_Center_Quick_Audible_Point_to_Side__P01")));
				QBSignal.Reset(PreClip(TEXT("MADNMAY04_0986_1_QB_Stance_Shotgun_Hands_Up_Hand_Signal_Variation_1__P01")));
				HBAudible.Reset(PreClip(TEXT("MADNMAY04_1586_1_HB_Stance_2_Point_Audible_look_around_and_re_settle__P01")));
				LBHearsAudible.Reset(PreClip(TEXT("MADNAUG04_0341_1_Pre_Play_Stance_LB_Stance_2_point_Offensive_audible_look_up_and_re_settle__P01")));
				LBDefAudible.Reset(PreClip(TEXT("MADNAUG04_0329_1_4_LB_HandSignals_Def_Audible__P01")));
				UE_LOG(LogTemp, Display, TEXT("TAG audible captures: qb %d %d %d, back %d, linebackers %d %d"), QBAudibleGun.IsValid(), QBAudibleUnder.IsValid(), QBSignal.IsValid(),
					HBAudible.IsValid(), LBHearsAudible.IsValid(), LBDefAudible.IsValid());
				UE_LOG(LogTemp, Display, TEXT("TAG punt capture: %s, fair catch %d"), PuntScene.Snap.IsValid() && PuntScene.Kick.IsValid() ? TEXT("snap and punt") : TEXT("missing"), FairCatch.IsValid());
			}
		}
		BlockPassSet = Keyed(TEXT("A_TAG_Block_PassSet_Loop"));
		BlockReadyOL = LoadAsset<UAnimationAsset>(*FString::Printf(TEXT("%s/Pack/Blocking/A_TAG_Pack_MG_PASSBLOCK_STAND__P01.A_TAG_Pack_MG_PASSBLOCK_STAND__P01"), *AnimRoot), false);
		BlockReadyBack = LoadAsset<UAnimationAsset>(*FString::Printf(TEXT("%s/Pack/Blocking/A_TAG_Pack_HB_Blocking_Idle_Loop__P01.A_TAG_Pack_HB_Blocking_Idle_Loop__P01"), *AnimRoot), false);
		SnapCatch = Keyed(TEXT("A_TAG_QB_SnapCatch"));
		Handoff = Keyed(TEXT("A_TAG_QB_Handoff"));
		GetUpDown = Keyed(TEXT("A_TAG_GetUp_FaceDown"));
		GetUpUp = Keyed(TEXT("A_TAG_GetUp_FaceUp"));
		ShedSwim = Keyed(TEXT("A_TAG_Shed_Swim"));
		ShedRip = Keyed(TEXT("A_TAG_Shed_Rip"));
		CatchHigh = Keyed(TEXT("A_TAG_Catch_High"));
		CatchChest = Keyed(TEXT("A_TAG_Catch_Chest"));
		CatchLow = Keyed(TEXT("A_TAG_Catch_Low"));
		CatchOverShoulder = Keyed(TEXT("A_TAG_Catch_OverShoulder"));
		CatchSidelineL = Keyed(TEXT("A_TAG_Catch_Sideline_L"));
		CatchSidelineR = Keyed(TEXT("A_TAG_Catch_Sideline_R"));
		SpinL = Keyed(TEXT("A_TAG_Spin_L"));
		SpinR = Keyed(TEXT("A_TAG_Spin_R"));
		StiffArmL = Keyed(TEXT("A_TAG_StiffArm_L"));
		StiffArmR = Keyed(TEXT("A_TAG_StiffArm_R"));
		Truck = Keyed(TEXT("A_TAG_Truck"));
		Hurdle = Keyed(TEXT("A_TAG_Hurdle"));
		RushBull = Keyed(TEXT("A_TAG_Rush_Bull"));
		RushSpinL = Keyed(TEXT("A_TAG_Rush_Spin_L"));
		RushSpinR = Keyed(TEXT("A_TAG_Rush_Spin_R"));
		RushClub = Keyed(TEXT("A_TAG_Rush_Club"));
		BullDriveLoop = Keyed(TEXT("A_TAG_Rush_BullDrive_Loop"));
		AnchorLoop = Keyed(TEXT("A_TAG_Block_Anchor_Loop"));
		DriveLoop = Keyed(TEXT("A_TAG_Block_Drive_Loop"));
		DrivenBackLoop = Keyed(TEXT("A_TAG_Block_DrivenBack_Loop"));
		BlockPunch = Keyed(TEXT("A_TAG_Block_Punch"));
		LongArm = Keyed(TEXT("A_TAG_Rush_LongArm"));
		DipRip = Keyed(TEXT("A_TAG_Rush_DipRip"));
		Beaten = Keyed(TEXT("A_TAG_Block_Beaten"));
		BlockFinish = Keyed(TEXT("A_TAG_Block_Finish"));
		TackleShoulder = Keyed(TEXT("A_TAG_Tackle_Shoulder"));
		TackleArm = Keyed(TEXT("A_TAG_Tackle_Arm"));
		TackleAssist = Keyed(TEXT("A_TAG_Tackle_Assist"));
		Stance4pt = Keyed(TEXT("A_TAG_Stance4pt_Loop"));
		StanceRB = Keyed(TEXT("A_TAG_StanceRB_Loop"));
		StanceDB = Keyed(TEXT("A_TAG_StanceDB_Loop"));
		StanceLB = Keyed(TEXT("A_TAG_StanceLB_Loop"));
		StanceK = Keyed(TEXT("A_TAG_StanceK_Loop"));
		KickKickoff = Keyed(TEXT("A_TAG_Kick_Kickoff"));
		KickFieldGoal = Keyed(TEXT("A_TAG_Kick_FieldGoal"));
		KickPunt = Keyed(TEXT("A_TAG_Kick_Punt"));
		GetUpRoll = Keyed(TEXT("A_TAG_GetUp_Roll"));
		StanceUnderCenter = Keyed(TEXT("A_TAG_StanceUnderCenter_Loop"));
		UnderCenterSnap = Keyed(TEXT("A_TAG_QB_UnderCenterSnap"));
		Pitch = Keyed(TEXT("A_TAG_QB_Pitch"));
		CatchDive = Keyed(TEXT("A_TAG_Catch_Dive"));
		GetUpSlow = Keyed(TEXT("A_TAG_GetUp_Slow"));
		TackledHit = Keyed(TEXT("A_TAG_Tackled_Hit"));
		InjuredDown = Keyed(TEXT("A_TAG_Injured_Down"));
		QBDropShotgun = Keyed(TEXT("A_TAG_QB_Drop_Shotgun"));
		QBDropUnder = Keyed(TEXT("A_TAG_QB_Drop_UnderCenter"));
		QBPocket = Keyed(TEXT("A_TAG_QB_Pocket_Loop"));
		Breakdown = Keyed(TEXT("A_TAG_Def_Breakdown_Loop"));
		// the breakdown's variants: the pack's bounces and the hopping breakdown idle, captures whose feet travel with the
		// hips (they skate as locomotion, Tools/Art/mm_clip_plant.py) and so play in place here, each defender his own
		Breakdowns.Reset();
		if (Breakdown) Breakdowns.Add(Breakdown);
		for (const TCHAR* N : {TEXT("A_TAG_Loco_Line_Bounce_Back"), TEXT("A_TAG_Loco_Line_Bounce_Back_M"), TEXT("A_TAG_Loco_Line_Bounce_Fwd"),
			TEXT("A_TAG_Loco_Line_Bounce_Side"), TEXT("A_TAG_Loco_Line_Bounce_Side_M"), TEXT("A_TAG_Loco_Line_Back_Walk"), TEXT("A_TAG_Loco_Idle_Breakdown")})
			if (UAnimationAsset* C = Keyed(N)) Breakdowns.Add(C);
		// the whole pack behind the one-shot and idle families (see PackFamily): the cut, placed clips above stay first in
		// each list (their timing is measured), the library's captures stream in behind the game (SelectPack), a fresh
		// draw every quarter (ReseedPack from the director)
		if (FPackageName::DoesPackageExist(AnimRoot + TEXT("/Pack/Celebrations/A_TAG_Pack_PostPlay_BC_15_Celeb_FistPump_v1")) || FPackageName::DoesPackageExist(AnimRoot + TEXT("/Pack/Locomotion/A_TAG_Pack_MG_Loco_Sprint_Normal__P01")))
		{
			PackSeed = FDateTime::Now().GetDayOfYear();
			FParse::Value(FCommandLine::Get(), TEXT("TagPackSeed="), PackSeed);
			if (!FParse::Value(FCommandLine::Get(), TEXT("TagPackScale="), PackScale))
			{
				// the draw fits the memory the machine has free, not the machine: the uncooked game grows to ~15 GB and a
				// full draw (scale 8, ~3.5 GB of library) on a PC with other programs open ran it out of RAM (2026-11-22:
				// 15 GB free at launch, 0 at kickoff, the game paged at a few frames a second). ~20 GB free keeps 8.
				// (what the game can have = free now + what it already holds: by here the engine has taken ~4 GB)
				const FPlatformMemoryStats LaunchMem = FPlatformMemory::GetStats();
				const double FreeGB = (LaunchMem.AvailablePhysical + LaunchMem.UsedPhysical) / (1024.0 * 1024.0 * 1024.0);
				// (the cooked game runs in ~3 GB, not the uncooked ~13: its draw is not cut for the editor's size)
				const double GameGB = FPlatformProperties::RequiresCookedData() && !AAthlete::ArmSweepOff() ? 4.0 : 13.0;
				const int32 FitScale = FMath::Clamp(FMath::RoundToInt(FreeGB - GameGB), 2, PackScale);
				if (FitScale < PackScale)
				{
					UE_LOG(LogTemp, Display, TEXT("TAG: pack scale %d -> %d (%.1f GB of memory for the game at launch; -TagPackScale= overrides)"), PackScale, FitScale, FreeGB);
					PackScale = FitScale;
				}
			}
			PackScale = FMath::Clamp(PackScale, 1, 20);
			LoadPackIndex();
			ReseedPack(PackSeed);
		}
		{
			// the throwing family; each starts 7 frames before its release (the set throw starts at its stride frame)
			const TCHAR* TN[ThrowCount] = {TEXT("A_TAG_QB_Throw"), TEXT("A_TAG_QB_Throw_Quick"), TEXT("A_TAG_QB_Throw_Deep"),
				TEXT("A_TAG_QB_Throw_Fade"), TEXT("A_TAG_QB_Throw_Sidearm"), TEXT("A_TAG_QB_Throw_Touch"), TEXT("A_TAG_QB_Throw_RunR"),
				TEXT("A_TAG_QB_Throw_RunL")};
			const int32 Release[ThrowCount] = {17, 14, 17, 15, 16, 15, 15, 15}; // each clip's right-hand peak speed (Tools/Anim/mocap_constants.py)
			for (int32 i = 0; i < ThrowCount; ++i)
			{
				Throws[i] = Keyed(TN[i]);
				ThrowStart[i] = FMath::Max(0, Release[i] - 7) / 30.f;
			}
		}
		CatchInStride = Keyed(TEXT("A_TAG_Catch_InStride"));
		CatchHighPoint = Keyed(TEXT("A_TAG_Catch_HighPoint"));
		CatchOneHand = Keyed(TEXT("A_TAG_Catch_OneHand"));
		CatchBackShoulder = Keyed(TEXT("A_TAG_Catch_BackShoulder"));
		CatchComeback = Keyed(TEXT("A_TAG_Catch_Comeback"));
		CatchScoop = Keyed(TEXT("A_TAG_Catch_Scoop"));
		TackledFromBehind = Keyed(TEXT("A_TAG_Tackled_FromBehind"));
		TackledFromSide = Keyed(TEXT("A_TAG_Tackled_FromSide"));
		TackleMiss = Keyed(TEXT("A_TAG_Tackle_Miss"));
		{
			static const TCHAR* PairNames[PairCount] = {TEXT("Drive"), TEXT("Over"), TEXT("Behind"), TEXT("Side"), TEXT("Dive")};
			for (int32 i = 0; i < PairCount; ++i)
			{
				PairT[i] = Keyed(*FString::Printf(TEXT("A_TAG_PT_%s_T"), PairNames[i]));
				PairC[i] = Keyed(*FString::Printf(TEXT("A_TAG_PT_%s_C"), PairNames[i]));
			}
			PileOn = Keyed(TEXT("A_TAG_PT_PileOn"));
		}
		BrokenStumble = Keyed(TEXT("A_TAG_Broken_Stumble"));
		IdleHandsHips = Keyed(TEXT("A_TAG_Idle_HandsHips_Loop"));
		IdleHandsKnees = Keyed(TEXT("A_TAG_Idle_HandsKnees_Loop"));
		for (const TCHAR* N : {TEXT("A_TAG_Celebrate_Flex_Loop"), TEXT("A_TAG_Celebrate_PointUp_Loop"), TEXT("A_TAG_Celebrate_Leap_Loop"),
			TEXT("A_TAG_Celebrate_Shimmy_Loop"), TEXT("A_TAG_Celebrate_FirstDown_Loop")})
			if (UAnimationAsset* C = Keyed(N)) Celebrations.Add(C);
		if (UAnimationAsset* C = Keyed(TEXT("A_TAG_Celebrate_Loop"))) { Celebrate = C; bCelebrateKeyed = true; Celebrations.Insert(C, 0); }
		// the other side's version of every asymmetric keyed clip (A_TAG_<name>_M)
		for (const TCHAR* N : {TEXT("Tackle_Wrap"), TEXT("Tackle_High"), TEXT("Tackle_Low"), TEXT("Tackle_Dive"), TEXT("Tackle_Shoulder"),
			TEXT("Tackle_Arm"), TEXT("Tackle_Assist"), TEXT("Tackled_Hit"), TEXT("Catch_High"), TEXT("Catch_Chest"), TEXT("Catch_Low"),
			TEXT("Catch_OverShoulder"), TEXT("Catch_Dive"), TEXT("GetUp_FaceDown"), TEXT("GetUp_FaceUp"), TEXT("GetUp_Roll"), TEXT("GetUp_Slow"),
			TEXT("Injured_Down"), TEXT("Truck"), TEXT("Hurdle"), TEXT("QB_Pitch"), TEXT("QB_Handoff"), TEXT("Celebrate_Loop"),
			TEXT("Celebrate_Flex_Loop"), TEXT("Celebrate_PointUp_Loop"), TEXT("Celebrate_Leap_Loop"), TEXT("Celebrate_FirstDown_Loop"),
			TEXT("Celebrate_Shimmy_Loop"), TEXT("Catch_OneHand"), TEXT("Catch_BackShoulder"), TEXT("Catch_Comeback"),
			TEXT("Tackled_FromSide"), TEXT("Tackle_Miss"), TEXT("Broken_Stumble"), TEXT("Rush_LongArm"), TEXT("Rush_DipRip"),
			TEXT("Block_Beaten"), TEXT("Shed_Swim"), TEXT("Shed_Rip"), TEXT("Rush_Club"), TEXT("PT_Side_T"), TEXT("PT_Side_C")})
		{
			UAnimationAsset* Orig = Keyed(*FString::Printf(TEXT("A_TAG_%s"), N));
			UAnimationAsset* Mir = Keyed(*FString::Printf(TEXT("A_TAG_%s_M"), N));
			if (Orig && Mir) MirrorOf.Add(Orig, Mir);
		}
		// the plain standing idle and the fall's lunge: the pack's neutral post-play stand and its tackle whiff (a dive
		// to the ground), the sample's clips only when those are missing
		Idle = Keyed(TEXT("A_TAG_Idle_Stand_Loop"));
		Jump = Keyed(TEXT("A_TAG_Tackle_Miss"));
		UniformMat = LoadAsset<UMaterialInterface>(*(G + TEXT("Materials/MI_UEFN_Mannequin_CMC.MI_UEFN_Mannequin_CMC")), false);
		// safety net for blend spaces authored headlessly (see UTagEditorLib::ResampleBlendSpace)
		UTagEditorLib::ResampleBlendSpace(Locomotion);
		UTagEditorLib::ResampleBlendSpace(Crouch);
		LocoMaxSpeed = FMath::Max(100.f, Locomotion->GetBlendParameter(1).Max);
		if (Crouch) CrouchMaxSpeed = FMath::Max(50.f, Crouch->GetBlendParameter(1).Max);
		UE_LOG(LogTemp, Display, TEXT("TAG: mocap athletes enabled (loco max %.0f cm/s, crouch %.0f)"), LocoMaxSpeed, CrouchMaxSpeed);
		// motion matched locomotion (on by default since it matched or beat the blend spaces on every -TagMoveTest route;
		// -TagNoMM for the blend spaces, e.g. to A/B)
		if (!FParse::Param(FCommandLine::Get(), TEXT("TagNoMM"))) LoadMotionMatching();

		// model pack characters (Tools/Art/hero_*.py): loaded above (LoadHero), they pick the animation tree
		UE_LOG(LogTemp, Display, TEXT("TAG: model pack characters %s (%d in the catalog)"), bHero ? TEXT("enabled") : TEXT("unavailable (Tools/Art/hero_import.py)"), HeroItems.Num());
		// MetaHuman bodies (built by Tools/Art/mh_create.py), driven by runtime IK retargeting.
		if (!bHero && !FParse::Param(FCommandLine::Get(), TEXT("TagNoMH")))
		{
			// 0 OL, 1 skill (RB/WR/DB), 2 big (LB/TE/FB), 3 defensive line, 4 lean (QB/K/P). 0-2 are required;
			// 3 and 4 are optional and ArchetypeFor falls back until mh_create.py has built them.
			static const TCHAR* Names[MHCount] = {TEXT("TAG_Lineman"), TEXT("TAG_Skill"), TEXT("TAG_Big"), TEXT("TAG_DLine"), TEXT("TAG_Lean")};
			static const float Heights[MHCount] = {196.f, 185.f, 191.f, 193.f, 189.f};
			static const float Depths[MHCount] = {1.25f, 1.f, 1.12f, 1.2f, 0.98f};
			const FString Rig = TEXT("/Game/MetaHumans/Common/Common/Rigs/");
			MHUniformMat = LoadAsset<UMaterialInterface>(TEXT("/Game/TAG/Materials/M_TagMHUniform.M_TagMHUniform"), false);
			bool bAll = MHUniformMat != nullptr;
			for (int32 i = 0; i < MHCount && bAll; ++i)
			{
				if (i >= 3 && !FPackageName::DoesPackageExist(FString::Printf(TEXT("/Game/TAG/MetaHumans/Unpacked/%s/Body/SKM_%s_BodyMesh"), Names[i], Names[i])))
					continue; // optional body type not built yet
				const FString B = FString::Printf(TEXT("/Game/TAG/MetaHumans/Unpacked/%s/"), Names[i]);
				FMHArchetype& M = MH[i];
				M.Body = LoadAsset<USkeletalMesh>(*FString::Printf(TEXT("%sBody/SKM_%s_BodyMesh.SKM_%s_BodyMesh"), *B, Names[i], Names[i]), false);
				M.Face = LoadAsset<USkeletalMesh>(*FString::Printf(TEXT("%sFace/SKM_%s_FaceMesh.SKM_%s_FaceMesh"), *B, Names[i], Names[i]), false);
				M.SkinBC = LoadAsset<UTexture>(*(B + TEXT("Body/Baked/T_Body_BC.T_Body_BC")), false);
				M.SkinN = LoadAsset<UTexture>(*(B + TEXT("Body/Baked/T_Body_N.T_Body_N")), false);
				// retargeter auto-aligned to these exact bodies (Tools/Art/mh_retarget.py); Epic's GASP one as fallback
				M.Retargeter = LoadAsset<UIKRetargeter>(TEXT("/Game/TAG/Anim/RTG_TAG_UEFN_to_MH.RTG_TAG_UEFN_to_MH"), false);
				if (!M.Retargeter)
					M.Retargeter = LoadAsset<UIKRetargeter>(*(Rig + (i == 1 ? TEXT("RTG_UEFN_to_Metahuman_nrw.RTG_UEFN_to_Metahuman_nrw") : TEXT("RTG_UEFN_to_Metahuman_ovw.RTG_UEFN_to_Metahuman_ovw"))), false);
				M.HeightCm = Heights[i];
				M.Depth = Depths[i];
				if (i < 3) bAll = M.Body && M.Face && M.Retargeter;
				else if (!(M.Body && M.Face && M.Retargeter)) M = FMHArchetype(); // incomplete optional body: unused
				for (UObject* O : {(UObject*)M.Body.Get(), (UObject*)M.Face.Get(), (UObject*)M.Retargeter.Get(), (UObject*)M.SkinBC.Get(), (UObject*)M.SkinN.Get()})
					if (O) O->AddToRoot();
			}
			if (MHUniformMat) MHUniformMat->AddToRoot();
			bMetaHumans = bAll;
			UE_LOG(LogTemp, Display, TEXT("TAG: MetaHuman athletes %s"), bMetaHumans ? TEXT("enabled") : TEXT("unavailable (run Tools/Art/mh_create.py)"));
		}
		return;
	}
	// Fallback: template mannequin
	// no UEFN mannequin (and so no pack clips): the simple mannequin stands in, unanimated; every animation the game
	// plays comes from the mocap pack retargets
	const FString A = TEXT("/Game/Characters/Mannequins/");
	Mesh = LoadAsset<USkeletalMesh>(*(A + TEXT("Meshes/SKM_Manny_Simple.SKM_Manny_Simple")));
	UE_LOG(LogTemp, Warning, TEXT("TAG: UEFN mannequin or TAG blend spaces missing; players will not animate"));
}

bool FAthleteAssets::LoopsCleanly(const UAnimSequence* Seq)
{
	// first and last pose close enough to loop: pelvis within 6 cm and 12 deg, the big limbs within 25 deg
	if (!Seq || !Seq->GetSkeleton()) return false;
	const FReferenceSkeleton& Ref = Seq->GetSkeleton()->GetReferenceSkeleton();
	const double L = Seq->GetPlayLength();
	for (const TCHAR* B : {TEXT("pelvis"), TEXT("spine_01"), TEXT("thigh_l"), TEXT("thigh_r"), TEXT("upperarm_l"), TEXT("upperarm_r")})
	{
		const int32 Idx = Ref.FindBoneIndex(B);
		if (Idx == INDEX_NONE) return false;
		FTransform T0, T1;
		Seq->GetBoneTransform(T0, FSkeletonPoseBoneIndex(Idx), 0.0, false);
		Seq->GetBoneTransform(T1, FSkeletonPoseBoneIndex(Idx), L, false);
		const float Deg = FMath::RadiansToDegrees(T0.GetRotation().AngularDistance(T1.GetRotation()));
		if (Deg > (Idx == Ref.FindBoneIndex(TEXT("pelvis")) ? 12.f : 25.f)) return false;
		if (FString(B) == TEXT("pelvis") && FVector::Dist(T0.GetTranslation(), T1.GetTranslation()) > 6.f) return false;
	}
	return true;
}

float FAthleteAssets::CarryScore(const UAnimSequence* Seq, float T0, float T1)
{
	if (!Seq || !Seq->GetSkeleton()) return -1.f;
	static TMap<FString, float> GCarrySeen;
	const FString Key = FString::Printf(TEXT("%s@%d@%d"), *Seq->GetPathName(), FMath::RoundToInt(T0 * 1000.f), FMath::RoundToInt(T1 * 1000.f));
	if (const float* Hit = GCarrySeen.Find(Key)) return *Hit;
	const FReferenceSkeleton& Sk = Seq->GetSkeleton()->GetReferenceSkeleton();
	const int32 ChestB = Sk.FindBoneIndex(TEXT("spine_05"));
	const int32 SockB[2] = {Sk.FindBoneIndex(TEXT("RightFootball")), Sk.FindBoneIndex(TEXT("LeftFootball"))};
	float Score = -1.f;
	if (ChestB != INDEX_NONE && SockB[0] != INDEX_NONE && SockB[1] != INDEX_NONE)
	{
		const double ClipLen = Seq->GetPlayLength();
		const double Ta = FMath::Clamp<double>(T0, 0.0, ClipLen), Tb = FMath::Clamp<double>(T1, Ta, ClipLen);
		const int32 NS = FMath::Clamp(static_cast<int32>((Tb - Ta) * 15.0 + 0.999) + 1, 4, 16);
		// a bone's transform up the chain to (not including) Stop: the socket in the chest's frame when the arm hangs off
		// spine_05 (the distance needs nothing above it), else each up to the root
		auto UpTo = [Seq, &Sk](int32 Bone, int32 Stop, double At)
		{
			FTransform Acc = FTransform::Identity;
			for (int32 Bi = Bone; Bi != INDEX_NONE && Bi != Stop; Bi = Sk.GetParentIndex(Bi))
			{
				FTransform Loc;
				Seq->GetBoneTransform(Loc, FSkeletonPoseBoneIndex(Bi), At, false);
				Acc = Acc * Loc;
			}
			return Acc;
		};
		auto UnderChest = [&Sk, ChestB](int32 Bone)
		{
			for (int32 Bi = Bone; Bi != INDEX_NONE; Bi = Sk.GetParentIndex(Bi))
				if (Bi == ChestB) return true;
			return false;
		};
		const bool bArmOnChest = UnderChest(SockB[0]) && UnderChest(SockB[1]);
		Score = 1e9f;
		for (int32 h = 0; h < 2; ++h)
		{
			double Sum = 0.0, Sum2 = 0.0;
			for (int32 i = 0; i < NS; ++i)
			{
				const double At = Ta + (Tb - Ta) * i / (NS - 1);
				const double Dcm = bArmOnChest ? UpTo(SockB[h], ChestB, At).GetLocation().Size()
					: FVector::Dist(UpTo(SockB[h], INDEX_NONE, At).GetLocation(), UpTo(ChestB, INDEX_NONE, At).GetLocation());
				Sum += Dcm;
				Sum2 += Dcm * Dcm;
			}
			const double Mu = Sum / NS, Sd = FMath::Sqrt(FMath::Max(0.0, Sum2 / NS - Mu * Mu));
			Score = FMath::Min(Score, static_cast<float>(Mu + 1.5 * Sd));
		}
	}
	GCarrySeen.Add(Key, Score);
	return Score;
}

bool FAthleteAssets::CarrierHoldsBall(const UAnimSequence* CSeq, const UAnimSequence* TSeq, const UAnimSequence* ASeq, float Start, bool bBallLeaves, FString& OutWhy)
{
	static const bool bNoGuard = FParse::Param(FCommandLine::Get(), TEXT("TagNoRoleGuard"));
	if (bNoGuard || !CSeq) return true;
	// (the same test as Tools/Anim/pack_role_check.py: before the contact - at least its first 0.4 s - and through a
	// second after it; the ball's end with another man over the last 0.67 s)
	const float W0 = FMath::Max(Start, 0.4f), W1 = Start + 1.f;
	const float Sc = CarryScore(CSeq, 0.f, W0);
	if (Sc < 0.f) return true; // (no ball sockets on this skeleton: nothing to tell)
	for (const UAnimSequence* Other : {TSeq, ASeq})
	{
		if (!Other) continue;
		const float So = CarryScore(Other, 0.f, W0);
		if (So >= 0.f && So < Sc - 12.f && So < 50.f && CarryScore(Other, 0.f, W1) <= CarryScore(CSeq, 0.f, W1))
		{
			OutWhy = FString::Printf(TEXT("the ball is %s's (carry %.0f cm, the carrier's capture %.0f cm)"), *Other->GetName(), So, Sc);
			return false;
		}
		if (!bBallLeaves && Sc < 42.f)
		{
			const float Lc = static_cast<float>(CSeq->GetPlayLength()), Lo = static_cast<float>(Other->GetPlayLength());
			const float Ec = CarryScore(CSeq, Lc - 0.67f, Lc), Eo = CarryScore(Other, Lo - 0.67f, Lo);
			if (Eo >= 0.f && Eo < 38.f && Ec > 55.f)
			{
				OutWhy = FString::Printf(TEXT("the ball ends with %s (carry %.0f cm at the end, the carrier's %.0f cm)"), *Other->GetName(), Eo, Ec);
				return false;
			}
		}
	}
	return true;
}

bool FAthleteAssets::DefenderHoldsBall(const UAnimSequence* DSeq, const UAnimSequence* RSeq, float CatchT, FString& OutWhy)
{
	static const bool bNoGuard = FParse::Param(FCommandLine::Get(), TEXT("TagNoRoleGuard"));
	if (bNoGuard || !DSeq || !RSeq) return true;
	const float W0 = CatchT + 0.2f;
	const float W1 = FMath::Min(CatchT + 1.2f, static_cast<float>(FMath::Min(DSeq->GetPlayLength(), RSeq->GetPlayLength())));
	if (W1 - W0 < 0.27f) return true; // (the capture ends at the catch: nothing after it to tell by)
	const float Sd = CarryScore(DSeq, W0, W1), Sr = CarryScore(RSeq, W0, W1);
	if (Sd >= 0.f && Sr >= 0.f && Sr < Sd - 12.f && Sr < 50.f)
	{
		OutWhy = FString::Printf(TEXT("the receiver %s holds the ball after the catch (carry %.0f cm, the defender's %.0f cm)"), *RSeq->GetName(), Sr, Sd);
		return false;
	}
	return true;
}

/**
 * The pack's assets under a category folder (recursive for the root), read from the registry once a run: a forced
 * rescan of the folders and a fresh registry query for every family at each quarter's re-draw held the game thread for
 * over 2 s. An uncooked run fills the registry lazily, hence the one synchronous scan.
 */
struct FPackAssets { TArray<FAssetData> Data; TArray<FString> Names; };
static const FPackAssets& PackAssets(const TCHAR* Category)
{
	static TMap<FString, FPackAssets> Cache;
	if (const FPackAssets* Hit = Cache.Find(Category)) return *Hit;
	IAssetRegistry& AR = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry").Get();
	const FString Path = FString::Printf(TEXT("%s/Pack/%s"), *FAthleteAssets::Get().AnimRoot, Category);
	AR.ScanPathsSynchronous({Path}, true);
	FPackAssets& Out = Cache.Add(Category);
	AR.GetAssetsByPath(FName(*Path), Out.Data, FCString::Strcmp(Category, TEXT("")) == 0);
	// A cooked game's registry keeps only the sequences that carry tags - 128 of the 2292 catches, none of the celebrations
	// or tackles - so every family drawn from it was empty in the packaged game (throws 0/0/0/0/0, catches 0/0/...). The pack
	// index names every capture and its folder (cat): the list comes from it there. (arm sweep 2)
	const FAthleteAssets& AA = FAthleteAssets::Get();
	if (FPlatformProperties::RequiresCookedData() && AA.PackIndex.Num() && !AAthlete::ArmSweepOff())
	{
		const int32 FromRegistry = Out.Data.Num();
		Out.Data.Reset();
		const bool bAll = FCString::Strcmp(Category, TEXT("")) == 0;
		const FTopLevelAssetPath SeqClass = UAnimSequence::StaticClass()->GetClassPathName();
		for (const auto& KV : AA.PackIndex)
		{
			FString Cat;
			if (!KV.Value.IsValid() || !KV.Value->TryGetStringField(TEXT("cat"), Cat)) continue;
			if (!bAll && Cat != Category) continue;
			const FString Dir = FString::Printf(TEXT("%s/Pack/%s"), *AA.AnimRoot, *Cat);
			Out.Data.Add(FAssetData(FName(*(Dir / KV.Key)), FName(*Dir), FName(*KV.Key), SeqClass));
		}
		UE_LOG(LogTemp, Display, TEXT("TAG: pack assets %s: %d from the pack index (the cooked registry has %d)"), *Path, Out.Data.Num(), FromRegistry);
	}
	else UE_LOG(LogTemp, Display, TEXT("TAG: pack assets %s: %d in the registry"), *Path, Out.Data.Num());
	Out.Names.Reserve(Out.Data.Num());
	for (const FAssetData& D : Out.Data) Out.Names.Add(D.AssetName.ToString());
	return Out;
}

void FAthleteAssets::PackFamily(const TCHAR* Category, std::initializer_list<const TCHAR*> Any, std::initializer_list<const TCHAR*> Any2,
	std::initializer_list<const TCHAR*> None, int32 Max, int32 Seed, bool bLoop, FFamilySink Sink)
{
	const FPackAssets& Assets = PackAssets(Category);
	TArray<FAssetData> Hits;
	for (int32 Ai = 0; Ai < Assets.Data.Num(); ++Ai)
	{
		const FAssetData& D = Assets.Data[Ai];
		const FString& N = Assets.Names[Ai];
		auto AnyOf = [&N](std::initializer_list<const TCHAR*> L) { if (L.size() == 0) return true; for (const TCHAR* T : L) if (N.Contains(T)) return true; return false; };
		bool bOk = AnyOf(Any) && AnyOf(Any2);
		for (const TCHAR* T : None) if (N.Contains(T)) { bOk = false; break; }
		if (bOk) Hits.Add(D);
	}
	Hits.Sort([](const FAssetData& L, const FAssetData& R) { return L.AssetName.LexicalLess(R.AssetName); });
	FRandomStream Rand(Seed);
	for (int32 i = Hits.Num() - 1; i > 0; --i) Hits.Swap(i, Rand.RandRange(0, i));
	FPendingFamily F;
	F.Sink = Sink;
	F.Max = Max * PackScale;
	F.bLoop = bLoop;
	const int32 Want = bLoop ? F.Max * 3 : F.Max + 2; // a looping family rejects many once loaded
	for (const FAssetData& D : Hits)
	{
		if (F.Paths.Num() >= Want) break;
		F.Paths.Add(D.GetSoftObjectPath());
	}
	{
		TArray<TObjectPtr<UAnimationAsset>>& S = Sink();
		// (a sink's own entries are only what it held before the first draw: one first seen later holds library clips)
		if (!SinkBase.Contains(&S)) SinkBase.Add(&S, PackBatch == 0 && !bPackLoading ? S.Num() : 0);
	}
	PendingFamilies.Add(MoveTemp(F));
}

/** A pack table (pack_index.json / pack_pairs.json) of the tree in play, the UEFN tree's when that tree has none yet
 *  (the tables are keyed by asset name and hold capture times, the same on both skeletons). */
static FString PackJson(const TCHAR* Name)
{
	// -TagPackJsonDir=<dir>: the tables from there where it has them (A/B films of two table versions side by side)
	static FString OverDir;
	static const bool bOver = FParse::Value(FCommandLine::Get(), TEXT("TagPackJsonDir="), OverDir) && !OverDir.IsEmpty();
	if (bOver && FPaths::FileExists(OverDir / Name)) return OverDir / Name;
	const FString Mine = FPaths::ProjectContentDir() / FAthleteAssets::Get().AnimRoot.RightChop(6) / TEXT("Pack") / Name; // "/Game/" -> Content
	return FPaths::FileExists(Mine) ? Mine : FPaths::ProjectContentDir() / TEXT("TAG/Anim/Pack") / Name;
}

void FAthleteAssets::LoadPackIndex()
{
	FString Text;
	const FString File = PackJson(TEXT("pack_index.json"));
	if (!FFileHelper::LoadFileToString(Text, *File)) return;
	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid()) return;
	for (const auto& KV : Root->Values)
		if (KV.Value.IsValid() && KV.Value->Type == EJson::Object)
		{
			const TSharedPtr<FJsonObject> Obj = KV.Value->AsObject();
			PackIndex.Add(FString(KV.Key), Obj);
		}
}

void FAthleteAssets::PackTimed(const TCHAR* Category, std::initializer_list<const TCHAR*> Any, std::initializer_list<const TCHAR*> Any2,
	std::initializer_list<const TCHAR*> None, int32 Max, int32 Seed, const TCHAR* Field, int32 LeadFrames, float MinAfter, float MinEventSpeed, TArray<FPackClip>& Sink)
{
	const FPackAssets& Assets = PackAssets(Category);
	TArray<FAssetData> Hits;
	for (int32 Ai = 0; Ai < Assets.Data.Num(); ++Ai)
	{
		const FAssetData& D = Assets.Data[Ai];
		const FString& N = Assets.Names[Ai];
		auto AnyOf = [&N](std::initializer_list<const TCHAR*> L) { if (L.size() == 0) return true; for (const TCHAR* T : L) if (N.Contains(T)) return true; return false; };
		bool bOk = AnyOf(Any) && AnyOf(Any2);
		for (const TCHAR* T : None) if (N.Contains(T)) { bOk = false; break; }
		if (bOk) Hits.Add(D);
	}
	Hits.Sort([](const FAssetData& L, const FAssetData& R) { return L.AssetName.LexicalLess(R.AssetName); });
	FRandomStream Rand(Seed);
	for (int32 i = Hits.Num() - 1; i > 0; --i) Hits.Swap(i, Rand.RandRange(0, i));
	// (arm sweep 6: the swats dealt round by the height their names give - waist, chest, helmet, above the head, jump - so
	// the first loaded have every height: the pack loads a family's captures in turn and stops when the machine runs low
	// on memory, and a game that stopped at 2304 of 2608 had no running swat lower than the chest)
	if (!AAthlete::ArmSweepOff() && (&Sink == &PackSwatRun || &Sink == &PackSwatStrafe || &Sink == &PackSwatBack))
	{
		auto HClass = [](const FAssetData& D)
		{
			const FString N = D.AssetName.ToString();
			return N.Contains(TEXT("Waist")) ? 0 : N.Contains(TEXT("Chest")) ? 1 : N.Contains(TEXT("Helmet")) ? 2 : N.Contains(TEXT("Jump")) ? 4 : 3;
		};
		TArray<FAssetData> ByClass[5];
		for (const FAssetData& D : Hits) ByClass[HClass(D)].Add(D);
		Hits.Reset();
		for (int32 r = 0, Added = 1; Added; ++r)
		{
			Added = 0;
			for (TArray<FAssetData>& Cl : ByClass) if (Cl.IsValidIndex(r)) { Hits.Add(Cl[r]); ++Added; }
		}
	}
	FPendingTimed T;
	T.Sink = &Sink;
	for (const FAssetData& D : Hits)
	{
		// (every capture of the family: what a play needs is chosen from all of them - a draw of Max x scale left the
		// catches a sixth of the pack's and the choice by gait, direction and height had little to choose from; arm sweep 2)
		if (T.Clips.Num() >= Max * PackScale && AAthlete::ArmSweepOff()) break;
		const FString N = D.AssetName.ToString();
		const TSharedPtr<FJsonObject>* E = PackIndex.Find(N);
		if (!E || !E->IsValid()) continue;
		FPackClip C;
		C.Name = N;
		C.Len = static_cast<float>((*E)->GetNumberField(TEXT("len")));
		if (Field && *Field)
		{
			double Frame = 0.0;
			if (!(*E)->TryGetNumberField(Field, Frame)) continue;
			double Ms = 0.0;
			if (MinEventSpeed > 0.f && (!(*E)->TryGetNumberField(*(FString(Field) + TEXT("_ms")), Ms) || Ms < MinEventSpeed)) continue;
			C.Start = FMath::Max(0.f, (static_cast<float>(Frame) - LeadFrames) / 30.f);
		}
		// (the throws: on their release as measured from the hand once loaded - FillPackLoaded - not the index's, which puts
		// it on the last frame's snap for many on-the-move throws: QB_Pass_1429_6 ... Short_D1 at 1.60 s against 0.50 measured)
		const bool bThrowSink = &Sink == &PackThrowsSet || &Sink == &PackThrowsQuick || &Sink == &PackThrowsDeep || &Sink == &PackThrowsRollR || &Sink == &PackThrowsRollL;
		if (!bThrowSink && C.Len - C.Start < MinAfter) continue;
		// the families the sim plays on men who stay on their feet (an engagement, a get-off, a rush move won or lost)
		// take no capture that puts its man on the turf: "Block_Impact" also matched RunBlock_Impact_Force, a drive
		// block both men finish on the ground (pelvis 14-20 cm), and an ordinary run block laid both linemen out with
		// the sim's men still up (p87 clip 34). The knockdowns are the pancake family's, played when the sim calls one.
		const bool bUpright = &Sink == &PackEngageOff || &Sink == &PackEngageDef || &Sink == &PackGetOffs || &Sink == &PackGetOffsPass ||
			&Sink == &PackGetOffsRun || &Sink == &PackGetOffsDL || &Sink == &PackRushWinsL || &Sink == &PackRushWinsR || &Sink == &PackBeatenL || &Sink == &PackBeatenR;
		double PzMin = 1.0;
		if (bUpright && (*E)->TryGetNumberField(TEXT("pzmin"), PzMin) && PzMin < 0.45) continue;
		double Speed = 0.0;
		if ((*E)->TryGetNumberField(TEXT("speed"), Speed)) C.Speed = static_cast<float>(Speed);
		C.Path = D.GetSoftObjectPath();
		T.Clips.Add(C);
	}
	PendingTimed.Add(MoveTemp(T));
}

void FAthleteAssets::LoadPackDoubles()
{
	if (bDoublesLoaded) return;
	bDoublesLoaded = true;
	FString Text;
	if (!FFileHelper::LoadFileToString(Text, *PackJson(TEXT("pack_dbl.json")))) return;
	TArray<TSharedPtr<FJsonValue>> Rows;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Rows)) return;
	auto Load = [](const FString& N)
	{
		return LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("/Game/TAG/AnimH/Pack/Blocking/%s.%s"), *N, *N), nullptr, LOAD_NoWarn | LOAD_Quiet);
	};
	for (const TSharedPtr<FJsonValue>& V : Rows)
	{
		const TSharedPtr<FJsonObject>* O = nullptr;
		if (!V.IsValid() || !V->TryGetObject(O) || !O) continue;
		// (the holds only, a second or more of them: the sheds are the sim's call and play the two-man wins)
		const float T0 = static_cast<float>((*O)->GetNumberField(TEXT("T0"))), T1 = static_cast<float>((*O)->GetNumberField(TEXT("T1")));
		// (a run block's double team, the combo: its steady stretch of 0.6 s or more, a drive, a stand-off or the start of a
		// climb - not one the defender wins, which is the sim's call)
		const FString Kind = (*O)->GetStringField(TEXT("Kind"));
		const bool bRunRow = Kind == TEXT("run");
		FString Out;
		(*O)->TryGetStringField(TEXT("Out"), Out);
		if (bRunRow ? (Out == TEXT("defwin") || T1 - T0 < 0.6f) : (Kind != TEXT("hold") || T1 - T0 < 1.0f)) continue;
		FDoubleRep R;
		R.D.Reset(Load((*O)->GetStringField(TEXT("D"))));
		R.A.Reset(Load((*O)->GetStringField(TEXT("A"))));
		R.B.Reset(Load((*O)->GetStringField(TEXT("B"))));
		R.T0 = T0;
		R.T1 = T1;
		R.Out = Out == TEXT("hold") ? 1 : Out == TEXT("climb") ? 2 : 0;
		if (R.D.IsValid() && R.A.IsValid() && R.B.IsValid()) (bRunRow ? RepRunDoubles : RepDoubles).Add(MoveTemp(R));
	}
	UE_LOG(LogTemp, Display, TEXT("TAG double teams: %d captures, run blocks' %d"), RepDoubles.Num(), RepRunDoubles.Num());
	// and the handoffs
	FString HText;
	TArray<TSharedPtr<FJsonValue>> HRows;
	if (FFileHelper::LoadFileToString(HText, *PackJson(TEXT("pack_handoffs.json"))) && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(HText), HRows))
		for (const TSharedPtr<FJsonValue>& V : HRows)
		{
			const TSharedPtr<FJsonObject>* O = nullptr;
			if (!V.IsValid() || !V->TryGetObject(O) || !O) continue;
			const FString Cat = (*O)->GetStringField(TEXT("Cat"));
			auto LoadH = [&Cat](const FString& N)
			{
				return LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("/Game/TAG/AnimH/Pack/%s/%s.%s"), *Cat, *N, *N), nullptr, LOAD_NoWarn | LOAD_Quiet);
			};
			FHandoffRep R;
			R.Q.Reset(LoadH((*O)->GetStringField(TEXT("Q"))));
			R.B.Reset(LoadH((*O)->GetStringField(TEXT("B"))));
			R.T = static_cast<float>((*O)->GetNumberField(TEXT("T")));
			R.bGun = (*O)->GetBoolField(TEXT("Gun"));
			R.Bx = static_cast<float>((*O)->GetNumberField(TEXT("Bx")));
			// the quarterback's place beside the back's path as the ball changes hands, from the back's place around him
			// (the json's frame: x left, y back, yaw to the left): what a play is matched to (PlayRepHandoffFit)
			double HBy = 0.0, HYaw = 0.0;
			(*O)->TryGetNumberField(TEXT("By"), HBy);
			(*O)->TryGetNumberField(TEXT("BYaw"), HYaw);
			R.By = static_cast<float>(HBy);
			R.BYaw = static_cast<float>(HYaw);
			FString HKind;
			if ((*O)->TryGetStringField(TEXT("Kind"), HKind)) R.Kind = HKind == TEXT("draw") ? 2 : HKind == TEXT("stretch") ? 1 : 0;
			(*O)->TryGetBoolField(TEXT("Snap"), R.bSnap);
			double HVq = -1.0, HVb = -1.0;
			(*O)->TryGetNumberField(TEXT("Vq"), HVq);
			(*O)->TryGetNumberField(TEXT("Vb"), HVb);
			R.Vq = static_cast<float>(HVq);
			R.Vb = static_cast<float>(HVb);
			double HDc = -1.0, HSep = -1.0;
			(*O)->TryGetNumberField(TEXT("Dc"), HDc);
			(*O)->TryGetNumberField(TEXT("MinSep"), HSep);
			R.Dc = static_cast<float>(HDc);
			R.MinSep = static_cast<float>(HSep);
			{
				const FString HName = (*O)->GetStringField(TEXT("Name"));
				const bool bBootL = HName.Contains(TEXT("BootLT"), ESearchCase::IgnoreCase) || HName.Contains(TEXT("Boot_Lt"), ESearchCase::IgnoreCase);
				const bool bBootR = HName.Contains(TEXT("BootRT"), ESearchCase::IgnoreCase) || HName.Contains(TEXT("Boot_Rt"), ESearchCase::IgnoreCase);
				R.Fake = bBootL ? 1 : bBootR ? -1 : 0;
			}
			{
				const float Fw = -R.By, Lf = R.Bx, Hf = FMath::Cos(FMath::DegreesToRadians(R.BYaw)), Hl = FMath::Sin(FMath::DegreesToRadians(R.BYaw));
				R.Lat = Fw * Hl - Lf * Hf;
				R.Along = -Fw * Hf - Lf * Hl;
			}
			if (R.Q.IsValid() && R.B.IsValid()) RepHandoffs.Add(MoveTemp(R));
		}
	UE_LOG(LogTemp, Display, TEXT("TAG handoffs: %d captures"), RepHandoffs.Num());
	// and the tosses (Tools/Art/pack_tosses.py; arm sweep 3)
	FString TsText;
	TArray<TSharedPtr<FJsonValue>> TsRows;
	if (FFileHelper::LoadFileToString(TsText, *PackJson(TEXT("pack_tosses.json"))) && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(TsText), TsRows))
		for (const TSharedPtr<FJsonValue>& V : TsRows)
		{
			const TSharedPtr<FJsonObject>* O = nullptr;
			if (!V.IsValid() || !V->TryGetObject(O) || !O) continue;
			const FString TsCat = (*O)->GetStringField(TEXT("Cat"));
			auto LoadT = [&TsCat](const FString& N)
			{
				return LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("/Game/TAG/AnimH/Pack/%s/%s.%s"), *TsCat, *N, *N), nullptr, LOAD_NoWarn | LOAD_Quiet);
			};
			FTossRep R;
			R.Q.Reset(LoadT((*O)->GetStringField(TEXT("Q"))));
			R.B.Reset(LoadT((*O)->GetStringField(TEXT("B"))));
			R.Tr = static_cast<float>((*O)->GetNumberField(TEXT("Tr")));
			R.Tc = static_cast<float>((*O)->GetNumberField(TEXT("Tc")));
			R.Bx = static_cast<float>((*O)->GetNumberField(TEXT("Bx")));
			R.By = static_cast<float>((*O)->GetNumberField(TEXT("By")));
			R.bGun = (*O)->GetBoolField(TEXT("Gun"));
			R.bLeft = (*O)->GetBoolField(TEXT("Left"));
			if (R.Q.IsValid() && R.B.IsValid() && R.Tc > R.Tr) RepTosses.Add(MoveTemp(R));
		}
	UE_LOG(LogTemp, Display, TEXT("TAG tosses: %d two-man captures"), RepTosses.Num());
	// and the play-action fakes (Tools/Art/pack_pafakes.py)
	FString PText;
	TArray<TSharedPtr<FJsonValue>> PRows;
	if (FFileHelper::LoadFileToString(PText, *PackJson(TEXT("pack_pafakes.json"))) && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(PText), PRows))
		for (const TSharedPtr<FJsonValue>& V : PRows)
		{
			const TSharedPtr<FJsonObject>* O = nullptr;
			if (!V.IsValid() || !V->TryGetObject(O) || !O) continue;
			const FString Cat = (*O)->GetStringField(TEXT("Cat"));
			auto LoadP = [&Cat](const FString& N)
			{
				return LoadObject<UAnimSequence>(nullptr, *FString::Printf(TEXT("/Game/TAG/AnimH/Pack/%s/%s.%s"), *Cat, *N, *N), nullptr, LOAD_NoWarn | LOAD_Quiet);
			};
			FPaFakeRep R;
			R.Q.Reset(LoadP((*O)->GetStringField(TEXT("Q"))));
			R.B.Reset(LoadP((*O)->GetStringField(TEXT("B"))));
			R.T = static_cast<float>((*O)->GetNumberField(TEXT("T")));
			R.bGun = (*O)->GetBoolField(TEXT("Gun"));
			R.bBoot = (*O)->GetBoolField(TEXT("Boot"));
			R.Bx = static_cast<float>((*O)->GetNumberField(TEXT("Bx")));
			R.Len = static_cast<float>((*O)->GetNumberField(TEXT("Len")));
			if (R.Q.IsValid() && R.B.IsValid()) RepPaFakes.Add(MoveTemp(R));
		}
	UE_LOG(LogTemp, Display, TEXT("TAG play-action fakes: %d captures"), RepPaFakes.Num());
}

void FAthleteAssets::LoadPackPairs(int32 Seed)
{
	FString Text;
	if (!FFileHelper::LoadFileToString(Text, *PackJson(TEXT("pack_pairs.json")))) return;
	TArray<TSharedPtr<FJsonValue>> Rows;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Rows)) return;
	static const TCHAR* Kinds[6] = {TEXT("Drive"), TEXT("Over"), TEXT("Behind"), TEXT("Side"), TEXT("SideL"), TEXT("Dive")};
	TArray<TSharedPtr<FJsonObject>> ByKind[6];
	for (const TSharedPtr<FJsonValue>& V : Rows)
	{
		const TSharedPtr<FJsonObject>* O = nullptr;
		if (!V.IsValid() || !V->TryGetObject(O) || !O) continue;
		const FString K = (*O)->GetStringField(TEXT("Kind"));
		for (int32 i = 0; i < 6; ++i) if (K == Kinds[i]) ByKind[i].Add(*O);
	}
	FRandomStream Rand(Seed + 200);
	for (int32 k = 0; k < 6; ++k)
	{
		TArray<TSharedPtr<FJsonObject>>& L = ByKind[k];
		for (int32 i = L.Num() - 1; i > 0; --i) L.Swap(i, Rand.RandRange(0, i));
		int32 Taken = 0;
		for (const TSharedPtr<FJsonObject>& O : L)
		{
			if (Taken >= 10 * PackScale && AAthlete::ArmSweepOff()) break; // (all of them: see PackTimed)
			const FString TN = O->GetStringField(TEXT("T")), CN = O->GetStringField(TEXT("C"));
			// fouls (facemask, horse collar) are not clean tackles
			if (TN.Contains(TEXT("Facemask"), ESearchCase::IgnoreCase) || TN.Contains(TEXT("HorseCollar"), ESearchCase::IgnoreCase)) continue;
			// a jam (LB chuck) parts the two at once: no tackle
			if (TN.Contains(TEXT("Chuck"), ESearchCase::IgnoreCase)) continue;
			// a stand-up capture (the carrier held up, forward progress stopped, never on the ground: his pelvis stays
			// over 45 cm): the sim's tackle puts him down, so a carrier who stayed on his feet read as a tackle that missed
			{
				double CMinZ = 0.0;
				if (O->TryGetNumberField(TEXT("CMinZ"), CMinZ) && CMinZ > 0.45) continue;
			}
			// a capture that is no carrier and his tackler (two linemen, no clear man with the ball, the ball ending with
			// the tackler: Tools/Anim/pack_role_check.py --fix marks them; the ones whose __P01 was the tackler it swaps)
			if (O->HasField(TEXT("RoleBad"))) continue;
			FPendingPair Q;
			Q.Kind = k;
			Q.TP = FSoftObjectPath(FString::Printf(TEXT("%s/Pack/Tackles/%s.%s"), *AnimRoot, *TN, *TN));
			Q.CP = FSoftObjectPath(FString::Printf(TEXT("%s/Pack/Tackles/%s.%s"), *AnimRoot, *CN, *CN));
			FPackPair& P = Q.P;
			P.Name = TN;
			P.Ox = O->GetNumberField(TEXT("Ox")); P.Oy = O->GetNumberField(TEXT("Oy")); P.Yaw = O->GetNumberField(TEXT("Yaw"));
			P.EndX = O->GetNumberField(TEXT("EndX")); P.EndY = O->GetNumberField(TEXT("EndY"));
			P.TLie = O->GetNumberField(TEXT("TLie")); P.CLie = O->GetNumberField(TEXT("CLie")); P.Start = O->GetNumberField(TEXT("Start"));
			double Sep = 0.0;
			if (O->TryGetNumberField(TEXT("Sep"), Sep)) P.Sep = static_cast<float>(Sep);
			PendingPairs.Add(MoveTemp(Q));
			++Taken;
		}
	}
}

void FAthleteAssets::LoadPackTurnovers()
{
	if (bTurnoversRequested) return;
	bTurnoversRequested = true;
	FString Text;
	if (!FFileHelper::LoadFileToString(Text, *PackJson(TEXT("pack_turnovers.json")))) return;
	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid()) return;
	auto Path = [this](const FString& Cat, const FString& N) { return FSoftObjectPath(FString::Printf(TEXT("%s/Pack/%s/%s.%s"), *AnimRoot, *Cat, *N, *N)); };
	auto F = [](const TSharedPtr<FJsonObject>& O, const TCHAR* K) { double V = 0.0; O->TryGetNumberField(K, V); return static_cast<float>(V); };
	// (paths kept beside the rows until the clips are in: the rows only go live with both men loaded)
	struct FStripRow { FPackStrip S; FSoftObjectPath TP, CP; };
	struct FIntRow { FPackInt I; FSoftObjectPath DP, RP; };
	struct FDiveRow { FPackDive D; FSoftObjectPath P; };
	TSharedRef<TArray<FStripRow>> Strips = MakeShared<TArray<FStripRow>>();
	TSharedRef<TArray<FIntRow>> Ints = MakeShared<TArray<FIntRow>>();
	TSharedRef<TArray<FDiveRow>> Dives = MakeShared<TArray<FDiveRow>>();
	TArray<FSoftObjectPath> All;
	const TArray<TSharedPtr<FJsonValue>>* L = nullptr;
	if (Root->TryGetArrayField(TEXT("strips"), L))
		for (const TSharedPtr<FJsonValue>& V : *L)
		{
			const TSharedPtr<FJsonObject>* O = nullptr;
			if (!V.IsValid() || !V->TryGetObject(O) || !O) continue;
			// the ball comes out in these: the carrier losing it, or punched out of a tackle that takes him down (the
			// "keeps" / "breaks" / "misses" ones hold on to it, or the carrier stays on his feet: not a fumble's capture)
			const FString Outcome = (*O)->GetStringField(TEXT("Outcome"));
			if (Outcome != TEXT("loses") && Outcome != TEXT("tackled")) continue;
			if (F(*O, TEXT("Out")) - F(*O, TEXT("Start")) > 1.1f) continue; // (a punch that comes a second after the contact: the sim's ball is long gone)
			if ((*O)->HasField(TEXT("RoleBad"))) continue; // (the stripper taken for the carrier: Tools/Anim/pack_role_check.py)
			FStripRow R;
			const FString Cat = (*O)->GetStringField(TEXT("Cat"));
			R.TP = Path(Cat, (*O)->GetStringField(TEXT("T")));
			R.CP = Path(Cat, (*O)->GetStringField(TEXT("C")));
			R.S.Name = (*O)->GetStringField(TEXT("Name"));
			R.S.Outcome = Outcome;
			R.S.Start = F(*O, TEXT("Start")); R.S.Out = F(*O, TEXT("Out"));
			R.S.PopX = F(*O, TEXT("PopX")); R.S.PopY = F(*O, TEXT("PopY")); R.S.PopZ = F(*O, TEXT("PopZ"));
			R.S.Ox = F(*O, TEXT("Ox")); R.S.Oy = F(*O, TEXT("Oy")); R.S.Yaw = F(*O, TEXT("Yaw")); R.S.CMinZ = F(*O, TEXT("CMinZ"));
			R.S.bRightHand = (*O)->GetStringField(TEXT("Hand")) != TEXT("L");
			R.S.bSack = (*O)->GetBoolField(TEXT("Sack"));
			All.Add(R.TP);
			All.Add(R.CP);
			Strips->Add(MoveTemp(R));
		}
	if (Root->TryGetArrayField(TEXT("ints"), L))
		for (const TSharedPtr<FJsonValue>& V : *L)
		{
			const TSharedPtr<FJsonObject>* O = nullptr;
			if (!V.IsValid() || !V->TryGetObject(O) || !O) continue;
			const FString N = (*O)->GetStringField(TEXT("Name"));
			// (a defender's dropped interception is a breakup, not this; a catch more than 3 s in starts too far back)
			if (N.Contains(TEXT("Drop")) || F(*O, TEXT("T")) > 3.f || F(*O, TEXT("Gap")) > 0.4f) continue;
			if ((*O)->HasField(TEXT("RoleBad"))) continue; // (the receiver holds it after the catch: Tools/Anim/pack_role_check.py)
			// (the interceptor runs the return from the catch: not one whose capture puts him on the turf at all - 35 of 50.
			// A CB lay on an interception's capture while the sim ran his return, the review's B2, p6A_71 c12; one that only
			// ended standing, 2man_RAC_INT_In_Under_Denied, lay 1.5 s of its 14.6 and got up 35 m behind the ball)
			{
				const TSharedPtr<FJsonObject>* Ix = PackIndex.Find((*O)->GetStringField(TEXT("D")));
				double LowZ = 1.0;
				if (Ix && Ix->IsValid() && (*Ix)->TryGetNumberField(TEXT("pzmin"), LowZ) && LowZ < 0.45) continue;
			}
			FIntRow R;
			R.DP = Path(TEXT("Catching"), (*O)->GetStringField(TEXT("D")));
			R.RP = Path(TEXT("Catching"), (*O)->GetStringField(TEXT("R")));
			R.I.Name = N;
			R.I.T = F(*O, TEXT("T")); R.I.Rx = F(*O, TEXT("Rx")); R.I.Ry = F(*O, TEXT("Ry")); R.I.RYaw = F(*O, TEXT("RYaw"));
			R.I.Bz = F(*O, TEXT("Bz")); R.I.DSpeed = F(*O, TEXT("DSpeed")); R.I.RSpeed = F(*O, TEXT("RSpeed"));
			All.Add(R.DP);
			All.Add(R.RP);
			Ints->Add(MoveTemp(R));
		}
	if (Root->TryGetArrayField(TEXT("dives"), L))
		for (const TSharedPtr<FJsonValue>& V : *L)
		{
			const TSharedPtr<FJsonObject>* O = nullptr;
			if (!V.IsValid() || !V->TryGetObject(O) || !O) continue;
			FDiveRow R;
			R.P = Path((*O)->GetStringField(TEXT("Cat")), (*O)->GetStringField(TEXT("Name")));
			R.D.Name = (*O)->GetStringField(TEXT("Name"));
			R.D.Touch = F(*O, TEXT("Touch")); R.D.Reach = F(*O, TEXT("Reach")); R.D.V0 = F(*O, TEXT("V0"));
			All.Add(R.P);
			Dives->Add(MoveTemp(R));
		}
	if (!All.Num()) return;
	const double T0 = FPlatformTime::Seconds();
	TurnoverHandle = TurnoverStreamer.RequestAsyncLoad(All, FStreamableDelegate::CreateLambda([this, Strips, Ints, Dives, T0]
	{
		auto Get = [](const FSoftObjectPath& P) { return Cast<UAnimSequence>(P.ResolveObject()); };
		for (FStripRow& R : *Strips)
		{
			R.S.T = Get(R.TP);
			R.S.C = Get(R.CP);
			FString Why;
			if (R.S.T && R.S.C && !CarrierHoldsBall(R.S.C, R.S.T, nullptr, R.S.Start, true, Why))
			{
				UE_LOG(LogTemp, Display, TEXT("TAG: strip %s left out: %s"), *R.S.Name, *Why);
			}
			else if (R.S.T && R.S.C) PackStrips.Add(R.S);
		}
		for (FIntRow& R : *Ints)
		{
			R.I.D = Get(R.DP);
			R.I.R = Get(R.RP);
			FString Why;
			if (R.I.D && R.I.R && !DefenderHoldsBall(R.I.D, R.I.R, R.I.T, Why))
			{
				UE_LOG(LogTemp, Display, TEXT("TAG: interception %s left out: %s"), *R.I.Name, *Why);
			}
			else if (R.I.D && R.I.R) PackInts.Add(R.I);
		}
		for (FDiveRow& R : *Dives)
		{
			R.D.Anim = Get(R.P);
			if (R.D.Anim && R.D.Anim->HasRootMotion()) PackDives.Add(R.D);
		}
		UE_LOG(LogTemp, Display, TEXT("TAG turnovers: %d strips, %d two-man interceptions, %d dives loaded in %.1f s"), PackStrips.Num(), PackInts.Num(), PackDives.Num(),
			FPlatformTime::Seconds() - T0);
	}), FStreamableManager::AsyncLoadHighPriority - 1);
}

void FAthleteAssets::LoadPackGangs()
{
	FString Text;
	if (!FFileHelper::LoadFileToString(Text, *PackJson(TEXT("pack_gangs.json")))) return;
	TArray<TSharedPtr<FJsonValue>> Rows;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Rows)) return;
	for (const TSharedPtr<FJsonValue>& V : Rows)
	{
		const TSharedPtr<FJsonObject>* O = nullptr;
		if (!V.IsValid() || !V->TryGetObject(O) || !O) continue;
		auto Path = [this](const FString& N) { return FSoftObjectPath(FString::Printf(TEXT("%s/Pack/Tackles/%s.%s"), *AnimRoot, *N, *N)); };
		// (a carrier who is held up and never goes down: not a tackle to the ground, see LoadPackPairs)
		{
			double CMinZ = 0.0;
			if ((*O)->TryGetNumberField(TEXT("CMinZ"), CMinZ) && CMinZ > 0.45) continue;
		}
		// (no clear carrier, or the ball is the second man's: Tools/Anim/pack_role_check.py --fix)
		if ((*O)->HasField(TEXT("RoleBad"))) continue;
		FPendingGang Q;
		Q.CP = Path((*O)->GetStringField(TEXT("C")));
		Q.TP = Path((*O)->GetStringField(TEXT("T")));
		Q.AP = Path((*O)->GetStringField(TEXT("A")));
		FPackGang& G = Q.G;
		G.Name = (*O)->GetStringField(TEXT("C"));
		auto F = [&](const TCHAR* K) { return static_cast<float>((*O)->GetNumberField(K)); };
		G.Start = F(TEXT("Start")); G.AHit = F(TEXT("AHit"));
		G.Tx = F(TEXT("Tx")); G.Ty = F(TEXT("Ty")); G.TYaw = F(TEXT("TYaw"));
		G.Ax = F(TEXT("Ax")); G.Ay = F(TEXT("Ay")); G.AYaw = F(TEXT("AYaw"));
		G.EndX = F(TEXT("EndX")); G.EndY = F(TEXT("EndY"));
		PendingGangs.Add(MoveTemp(Q));
	}
}

void FAthleteAssets::SelectPack(int32 Seed)
{
	// the stance sinks live in a map: room up front, so adding a position never moves the others (SinkBase keys a sink by
	// its address; a moved sink was registered again at the next draw with the last draw's clips as its own, which then
	// outlived their batch's root - the access violation in StartBodyAsset on a stance after a quarter's re-draw)
	PackStances.Reserve(64);
	const std::initializer_list<const TCHAR*> Many = {TEXT("2Man"), TEXT("2man"), TEXT("3Man"), TEXT("4Man"), TEXT("Nman"), TEXT("NMan"), TEXT("Group"), TEXT("Mascot"), TEXT("Interaction"), TEXT("Avoid"), TEXT("Bump"), TEXT("Man0"), TEXT("Man1"), TEXT("Man2"), TEXT("Man3")};
	PackFamily(TEXT("Celebrations"), {TEXT("Celeb")}, {}, {TEXT("2Man"), TEXT("2man"), TEXT("3Man"), TEXT("4Man"), TEXT("Nman"), TEXT("NMan"), TEXT("Group"), TEXT("Mascot"), TEXT("Interaction"), TEXT("Avoid"), TEXT("Bump"), TEXT("Man0"), TEXT("Man1"), TEXT("Man2"), TEXT("Man3"), TEXT("Loco"), TEXT("Walk"), TEXT("Jog"), TEXT("Run"), TEXT("on_Ground"), TEXT("Toss_Ball"), TEXT("Fan")}, 24, Seed + 1, false, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackCelebrations; });
	PackFamily(TEXT("PostPlay"), {TEXT("Idle"), TEXT("Fidget"), TEXT("Stand")}, {}, {TEXT("2Man"), TEXT("Man_"), TEXT("Interaction"), TEXT("Jog"), TEXT("Walk"), TEXT("Run"), TEXT("Avoid"), TEXT("Turn"), TEXT("Tackle"), TEXT("Getup"), TEXT("Injured"), TEXT("To_"), TEXT("Trans"),
		// (a man standing in the huddle loops this for ten seconds: only the quiet stands. The family also held the rally wave
		// - an arm thrown up to call teammates over - big-play and safety reactions, a sideline catch, coaches, a home-run
		// swing and a clap; looped by half a huddle they were the arms going every which way a user saw between plays)
		TEXT("WaveOver"), TEXT("Rally"), TEXT("Big_Play"), TEXT("Reactions"), TEXT("Saftey"), TEXT("Safety"), TEXT("Small_Moment"), TEXT("Upset"), TEXT("HandClap"), TEXT("HomeRun"),
		TEXT("Low_Crouch"), TEXT("Coach"), TEXT("Catch"), TEXT("Frustrated")}, 12, Seed + 2, true, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackPostPlayIdles; });
	PackFamily(TEXT("GetUps"), {TEXT("Splat"), TEXT("Knees")}, {TEXT("InPlace"), TEXT("LowIntensity"), TEXT("Low_Intensity")}, {TEXT("BackSplat"), TEXT("Backsplat"), TEXT("Back_Splat"), TEXT("TwoMan"), TEXT("2Man"), TEXT("Man_"), TEXT("PTM_"), TEXT("Idle"), TEXT("BC_")}, 8, Seed + 3, false, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackGetUpsFaceDown; });
	PackFamily(TEXT("GetUps"), {TEXT("BackSplat"), TEXT("Backsplat"), TEXT("Back_Splat"), TEXT("Sitting"), TEXT("Sit_")}, {TEXT("InPlace"), TEXT("LowIntensity"), TEXT("Low_Intensity")}, {TEXT("TwoMan"), TEXT("2Man"), TEXT("Man_"), TEXT("PTM_"), TEXT("Idle"), TEXT("BC_")}, 8, Seed + 4, false, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackGetUpsFaceUp; });
	PackFamily(TEXT("Injuries"), {TEXT("FLD_PLYR_Injury")}, {}, {TEXT("2man"), TEXT("Reaction"), TEXT("Bench"), TEXT("Trainer"), TEXT("Cart")}, 6, Seed + 5, false, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackInjuries; });
	PackFamily(TEXT(""), {TEXT("Breakdown")}, {}, {TEXT("Whiff"), TEXT("Tackle"), TEXT("2man"), TEXT("Trans")}, 8, Seed + 6, true, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return Breakdowns; });
	struct FStanceRule { int32 Pos; std::initializer_list<const TCHAR*> Any; };
	const std::initializer_list<const TCHAR*> StanceNone = {TEXT("Point"), TEXT("Audible"), TEXT("Signal"), TEXT("Trans"), TEXT("Dead_Ball"), TEXT("Walk"), TEXT("Jog"), TEXT("BreakHuddle"), TEXT("Huddle"), TEXT("Adjust_Gear"), TEXT("Check_Sideline"), TEXT("Pump_Up"), TEXT("Shift"), TEXT("Motion"), TEXT("Snap"), TEXT("Cadence"), TEXT("Ready_Stance"), TEXT("Get_Set")};
	const FStanceRule Rules[] = {
		{static_cast<int32>(tag::Pos::WR), {TEXT("Stance_WR"), TEXT("WR_Stance"), TEXT("Fidgets_WR"), TEXT("WR_Idle")}},
		{static_cast<int32>(tag::Pos::TE), {TEXT("Stance_TE"), TEXT("TE_Stance"), TEXT("Fidgets_TE")}},
		{static_cast<int32>(tag::Pos::RB), {TEXT("STANCE_P_HB"), TEXT("Stance_HB"), TEXT("HB_Stance"), TEXT("Fidgets_HB"), TEXT("Fidgets_RB")}},
		{static_cast<int32>(tag::Pos::LB), {TEXT("Idle_PrePlay_LB"), TEXT("LB_Idle"), TEXT("Fidgets_DEF_LB"), TEXT("Fidgets_LB")}},
		{static_cast<int32>(tag::Pos::CB), {TEXT("Pre_Play_DB"), TEXT("DB_Idle"), TEXT("Fidgets_DB"), TEXT("Fidgets_DEF_LB_DB")}},
		{static_cast<int32>(tag::Pos::S), {TEXT("Pre_Play_DB"), TEXT("DB_Idle"), TEXT("Fidgets_DB"), TEXT("Fidgets_DEF_LB_DB")}},
		{static_cast<int32>(tag::Pos::QB), {TEXT("Idle_QBUC"), TEXT("QB_Idle"), TEXT("Idle_QB"), TEXT("QBIdle")}},
		{static_cast<int32>(tag::Pos::K), {TEXT("Kicker_FG"), TEXT("Kicker_Idle")}},
		{static_cast<int32>(tag::Pos::P), {TEXT("Punter"), TEXT("Kicker_Idle")}},
	};
	for (const FStanceRule& R : Rules)
		PackFamily(TEXT("PrePlay"), R.Any, {}, StanceNone, 6, Seed + 10 + R.Pos, true, [this, Pos = R.Pos]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackStances.FindOrAdd(Pos); });
	// the line's three and four point stances: the pack's OL / DL fidget cycles that return to the set
	PackFamily(TEXT("PrePlay"), {TEXT("OL_3pt"), TEXT("OL_3_pt")}, {}, StanceNone, 6, Seed + 40, true, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackStances.FindOrAdd(1000); });
	PackFamily(TEXT("PrePlay"), {TEXT("DL_4pt"), TEXT("DL_3pt"), TEXT("Def_4pt")}, {}, StanceNone, 6, Seed + 41, true, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackStances.FindOrAdd(1001); });
	// the timed families (PackTimed): started at the capture's own moment less a lead
	LoadPackPairs(Seed);
	LoadPackDoubles();
	LoadPackGangs();
	LoadPackTurnovers();
	// the turnovers' celebrations: the man with the recovered fumble holding it up, his teammates pointing the way it goes,
	// the interception's (the general celebrations keep their own; these are only played for a takeaway)
	PackFamily(TEXT("Celebrations"), {TEXT("FumbleRecovery")}, {TEXT("PostPlay_BC_")}, {}, 6, Seed + 7, false, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackCelebFumbleBC; });
	PackFamily(TEXT("Celebrations"), {TEXT("FumbleRecovery")}, {TEXT("NonBC")}, {}, 6, Seed + 8, false, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackCelebFumblePoint; });
	PackFamily(TEXT("Celebrations"), {TEXT("INT_Celeb")}, {TEXT("PostPlay_BC_")}, {}, 8, Seed + 9, false, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackCelebInt; });
	PackFamily(TEXT("Celebrations"), {TEXT("INT_Celeb")}, {TEXT("NonBC")}, {}, 8, Seed + 11, false, [this]() -> TArray<TObjectPtr<UAnimationAsset>>& { return PackCelebIntMates; });
	if (PackIndex.Num())
	{
		const std::initializer_list<const TCHAR*> ThrowNone = {TEXT("Fake"), TEXT("Pump"), TEXT("Drop_"), TEXT("Handoff"), TEXT("Pitch"), TEXT("Scramble"), TEXT("Sack"), TEXT("Fumble"), TEXT("Kneel"), TEXT("Spike"), TEXT("Celeb"), TEXT("Idle"), TEXT("Walk"), TEXT("Jog"), TEXT("2man"), TEXT("Snap"), TEXT("Option"), TEXT("Toss"), TEXT("Lateral"), TEXT("UBRig")};
		PackTimed(TEXT("Quarterback"), {TEXT("Pass_Set"), TEXT("Throw"), TEXT("Pass_")}, {}, ThrowNone, 24, Seed + 50, TEXT("release"), 7, 0.6f, 8.f, PackThrowsSet);
		PackTimed(TEXT("Quarterback"), {TEXT("Quick"), TEXT("Short"), TEXT("Bullet_D2"), TEXT("Slant")}, {TEXT("Pass"), TEXT("Throw")}, ThrowNone, 12, Seed + 51, TEXT("release"), 7, 0.6f, 8.f, PackThrowsQuick);
		PackTimed(TEXT("Quarterback"), {TEXT("Deep"), TEXT("D8"), TEXT("Bomb"), TEXT("Long")}, {TEXT("Pass"), TEXT("Throw")}, ThrowNone, 12, Seed + 52, TEXT("release"), 7, 0.6f, 8.f, PackThrowsDeep);
		// (and the set deep throws the pack files under Catching: MADNMAY04_0022 deepPass D1, 0027 Set_Deep_Pass D7 - the deep
		// set-feet pool was one capture, setDeepPass_D8)
		PackTimed(TEXT("Catching"), {TEXT("QB_deepPass"), TEXT("Set_Deep_Pass")}, {}, ThrowNone, 4, Seed + 55, TEXT("release"), 7, 0.6f, 8.f, PackThrowsDeep);
		PackTimed(TEXT("Quarterback"), {TEXT("Rollout"), TEXT("Roll_"), TEXT("Run_")}, {TEXT("Right"), TEXT("_Rt"), TEXT("HeadRight"), TEXT("_R_")}, ThrowNone, 8, Seed + 53, TEXT("release"), 7, 0.6f, 8.f, PackThrowsRollR);
		PackTimed(TEXT("Quarterback"), {TEXT("Rollout"), TEXT("Roll_"), TEXT("Run_")}, {TEXT("Left"), TEXT("_Lt"), TEXT("HeadLeft"), TEXT("_L_")}, ThrowNone, 8, Seed + 54, TEXT("release"), 7, 0.6f, 8.f, PackThrowsRollL);
		const std::initializer_list<const TCHAR*> KickNone = {TEXT("Fake"), TEXT("Block"), TEXT("Holder"), TEXT("Hold"), TEXT("Snap"), TEXT("Return"), TEXT("Catch"), TEXT("Onside"), TEXT("Celeb"), TEXT("Miss"), TEXT("Hurr"), TEXT("Lineup"), TEXT("LINEUP"), TEXT("Idle"), TEXT("Walk"), TEXT("Jog"), TEXT("Long_Snap")};
		PackTimed(TEXT("Kicking"), {TEXT("kick_off"), TEXT("Kickoff"), TEXT("KICKOFF"), TEXT("KO_")}, {}, KickNone, 8, Seed + 60, TEXT("contact"), 0, 0.8f, 10.f, PackKickoffs);
		PackTimed(TEXT("Kicking"), {TEXT("FG"), TEXT("Field_Goal"), TEXT("FieldGoal"), TEXT("PAT")}, {}, KickNone, 8, Seed + 61, TEXT("contact"), 0, 0.8f, 10.f, PackFieldGoals);
		PackTimed(TEXT("Kicking"), {TEXT("Punt")}, {}, KickNone, 8, Seed + 62, TEXT("contact"), 0, 0.8f, 10.f, PackPunts);
		const std::initializer_list<const TCHAR*> DropNone = {TEXT("Pump"), TEXT("Fake"), TEXT("PA_"), TEXT("Boot"), TEXT("Roll"), TEXT("Bubble"), TEXT("Spike"), TEXT("Pocket"), TEXT("Throw"), TEXT("Pass")};
		PackTimed(TEXT(""), {TEXT("QB_Drop_SG")}, {}, DropNone, 8, Seed + 63, nullptr, 0, 1.0f, 0.f, PackDropsSG);
		PackTimed(TEXT(""), {TEXT("QB_Drop_UC")}, {}, DropNone, 8, Seed + 64, nullptr, 0, 1.0f, 0.f, PackDropsUC);
		const std::initializer_list<const TCHAR*> CatchNone = {TEXT("2man"), TEXT("Drop"), TEXT("Def_"), TEXT("INT"), TEXT("Int_"), TEXT("Swat"), TEXT("Knock"), TEXT("Tip"), TEXT("Bobble"), TEXT("Miss"), TEXT("Fumble"), TEXT("Kick"), TEXT("Punt"), TEXT("Pump"), TEXT("Handoff"), TEXT("Pitch"), TEXT("Almost"), TEXT("Out_of_Bounds"), TEXT("Celeb"), TEXT("Jump_Ball"), TEXT("Juggl")};
		// a diving / layout capture carries the body forward on its own; it plays only when the catch is a dive (the sim ends the
		// play there): on any other catch the body dived ahead while the runner turned upfield, then snapped back
		const std::initializer_list<const TCHAR*> CatchNoDive = {TEXT("2man"), TEXT("Drop"), TEXT("Def_"), TEXT("INT"), TEXT("Int_"), TEXT("Swat"), TEXT("Knock"), TEXT("Tip"), TEXT("Bobble"), TEXT("Miss"), TEXT("Fumble"), TEXT("Kick"), TEXT("Punt"), TEXT("Pump"), TEXT("Handoff"), TEXT("Pitch"), TEXT("Almost"), TEXT("Out_of_Bounds"), TEXT("Celeb"), TEXT("Jump_Ball"), TEXT("Juggl"), TEXT("Dive"), TEXT("Layout"), TEXT("Slide"), TEXT("Fall"),
			// (captures that end with the catcher on the turf: played on a catch the sim runs on from, he went to the ground,
			// got up and ran on - "SecureBall_InFront_GoToGround", p73 c035)
			// ("Knees" in a name is the ball's height, a low catch on the run: kept)
			// (and the pack's misses - Catch_NonCatch_*, an overthrow he does not get - named like its catches: picked for a
			// completed pass by gait and direction; arm sweep 2)
			TEXT("Ground"), TEXT("NonCatch")};
		PackTimed(TEXT("Catching"), {TEXT("Catch_Run"), TEXT("InStride"), TEXT("In_Stride")}, {}, CatchNoDive, 16, Seed + 70, TEXT("release"), 4, 0.7f, 0.f, PackCatchStride);
		PackTimed(TEXT("Catching"), {TEXT("Jump"), TEXT("AboveHead"), TEXT("HighPoint"), TEXT("High_Point")}, {TEXT("Catch")}, CatchNoDive, 12, Seed + 71, TEXT("release"), 4, 0.7f, 0.f, PackCatchHigh);
		// (the pack names its one-man catches Catch_<Run|Strafe|Stand|Backpedal>_<where the ball comes from, 0 in front to 180
		// behind>_<the ball's height: Ankles Knees Waist Chest Helmet AboveHead>: matched on "Low" and "OverShoulder" these two
		// families drew nothing - 0 and 1 captures in every draw - and every ball from behind or at the knees played a
		// placed clip with the reach dragging its arms; arm audit, 27 Nov. PlayCatch picks across all of them by the three.)
		PackTimed(TEXT("Catching"), {TEXT("Low"), TEXT("Shoestring"), TEXT("Scoop"), TEXT("Shoe"), TEXT("_Knees"), TEXT("_Ankles"), TEXT("_Waist")}, {TEXT("Catch")}, CatchNoDive, 12, Seed + 72, TEXT("release"), 4, 0.7f, 0.f, PackCatchLow);
		PackTimed(TEXT("Catching"), {TEXT("OverShoulder"), TEXT("Over_Shoulder"), TEXT("OvrShldr"), TEXT("OverShldr"), TEXT("BackShoulder"), TEXT("Back_Shoulder"), TEXT("Catch_Run_135"), TEXT("Catch_Run_180")}, {}, CatchNoDive, 16, Seed + 73, TEXT("release"), 4, 0.7f, 0.f, PackCatchOverShoulder);
		// (the pack's boundary catches are its toe drags - Catch_ToeDrag_*, Catch_Stand_Toe_Drag_*: matched on "Sideline" the
		// family was empty in every draw and a catch at the sideline played the placed clip, untimed)
		PackTimed(TEXT("Catching"), {TEXT("Sideline"), TEXT("ToeDrag"), TEXT("Toe_Drag"), TEXT("TipToe")}, {TEXT("Catch")}, CatchNoDive, 8, Seed + 74, TEXT("release"), 4, 0.7f, 0.f, PackCatchSideline);
		PackTimed(TEXT("Catching"), {TEXT("Catch_Stand"), TEXT("Stand_"), TEXT("Strafe"), TEXT("Chest")}, {TEXT("Catch")}, CatchNoDive, 12, Seed + 75, TEXT("release"), 4, 0.7f, 0.f, PackCatchStand);
		PackTimed(TEXT("Catching"), {TEXT("Bkpd"), TEXT("Comeback"), TEXT("Curl"), TEXT("Catch_Backpedal"), TEXT("Catch_Run_0_"), TEXT("Catch_Run_45")}, {TEXT("Catch")}, CatchNoDive, 12, Seed + 76, TEXT("release"), 4, 0.7f, 0.f, PackCatchComeback);
		PackTimed(TEXT("Catching"), {TEXT("Dive"), TEXT("Layout")}, {TEXT("Catch")}, CatchNone, 8, Seed + 77, TEXT("release"), 6, 0.9f, 0.f, PackCatchDive);
		// (the back's side of a toss: Catch_Pitch_<from>_<height>, not the BRANCHING variants that cut away mid-capture)
		PackTimed(TEXT("Catching"), {TEXT("Catch_Pitch_")}, {}, {TEXT("BRANCHING"), TEXT("2man"), TEXT("Fumble"), TEXT("Drop")}, 12, Seed + 78, TEXT("release"), 4, 0.5f, 0.f, PackCatchPitch);
		// (the misses: a pass that ends with nobody on it plays one on the man it was thrown to; arm sweep 3)
		PackTimed(TEXT("Catching"), {TEXT("Catch_NonCatch_")}, {}, {TEXT("2man"), TEXT("Fumble"), TEXT("Ground"), TEXT("Dive")}, 12, Seed + 80, TEXT("release"), 4, 0.5f, 0.f, PackCatchMiss);
		// the quarterback slide: from 0.45 s before its low point (still running in), through the slide and the get-up
		PackTimed(TEXT("Quarterback"), {TEXT("QB_Slide")}, {}, {}, 2, Seed + 79, TEXT("pelvis_min"), 14, 1.0f, 0.f, PackQBSlide);
		// (its own exclusions: CatchNoDive's "Tip" took every FingerTip; and these captures end a beat after the ball is
		// in, 0.15-0.3 s, where the everyday catches run on 0.7 s: shorter ones only blend back into the run sooner)
		{
			const std::initializer_list<const TCHAR*> SwatNone = {TEXT("2man"), TEXT("MPCI"), TEXT("Dive"), TEXT("Diving"), TEXT("Fall"), TEXT("Ground"), TEXT("Def_")};
			// (arm sweep 6: the swats are timed on their own contact (SwatContactT), not the index's release: the 0.3 s after
			// that release asked of them dropped every waist and most chest swats - their hand is fastest at the end of the
			// reach - and a ball at the knees got a swat at the shoulder. -TagFc5Off / -TagFc6Off: the pass-5 families)
			const float SwatAfter = AAthlete::ArmSweepOff() || FParse::Param(FCommandLine::Get(), TEXT("TagFc5Off")) || FParse::Param(FCommandLine::Get(), TEXT("TagFc6Off")) ? 0.3f : 0.f;
			PackTimed(TEXT("Catching"), {TEXT("Swat_Run")}, {}, SwatNone, 10, Seed + 120, TEXT("release"), 4, SwatAfter, 0.f, PackSwatRun);
			PackTimed(TEXT("Quarterback"), {TEXT("Pass_Shovel_Set")}, {TEXT("RightHand")}, {}, 4, Seed + 132, TEXT("release"), 7, 0.3f, 0.f, PackShovelSet);
			PackTimed(TEXT("Quarterback"), {TEXT("Pass_Shovel_Rollout"), TEXT("Pass_Shovel_Scramble")}, {TEXT("RightHand")}, {}, 8, Seed + 133, TEXT("release"), 7, 0.3f, 0.f, PackShovelMove);
			PackTimed(TEXT(""), {TEXT("PumpFake")}, {}, {TEXT("Celeb")}, 8, Seed + 134, nullptr, 0, 0.3f, 0.f, PackPumpFakes);
			const std::initializer_list<const TCHAR*> KcNone = {TEXT("Idle"), TEXT("Fake"), TEXT("Fair"), TEXT("Celeb"), TEXT("Muff"), TEXT("Drop")};
			PackTimed(TEXT("Kicking"), {TEXT("KickCatch"), TEXT("KickReturn_Catch"), TEXT("from_punt")}, {TEXT("Stand"), TEXT("Catch_Var"), TEXT("D3_catch")}, KcNone, 8, Seed + 130,
				TEXT("release"), 6, 0.4f, 0.f, PackKickCatchStand);
			PackTimed(TEXT("Kicking"), {TEXT("KickCatch_Run"), TEXT("KickCatch_Chest_Run"), TEXT("KickCatch_Helmet_Run"), TEXT("Returner_run")}, {}, KcNone, 8, Seed + 131,
				TEXT("release"), 6, 0.4f, 0.f, PackKickCatchRun);
			PackTimed(TEXT("Catching"), {TEXT("Swat_Strafe")}, {}, SwatNone, 10, Seed + 121, TEXT("release"), 4, SwatAfter, 0.f, PackSwatStrafe);
			PackTimed(TEXT("Catching"), {TEXT("Swat_Backpedal"), TEXT("Swat_Stand")}, {}, SwatNone, 8, Seed + 122, TEXT("release"), 4, SwatAfter, 0.f, PackSwatBack);
			PackTimed(TEXT(""), {TEXT("DL_facing_D5_standing_leap"), TEXT("jump_tip_ball")}, {}, {}, 6, Seed + 139, TEXT("release"), 4, 0.3f, 0.f, PackDLBat);
			// (arm sweep 6: the lineman's hands up in the lane, feet down - the arms-up shuffle in place and the arms-up jog / sprint,
			// timed on the hands' full stretch (SwatContactT) and kept whatever is left after the index's release: with the
			// 0.3 s asked of the timed families none was loaded and every one fell back to a leap)
			PackTimed(TEXT(""), {TEXT("stand_shuffle_in_place_2HandsUp"), TEXT("Both_ArmsUp_Jog_D1"), TEXT("Both_ArmsUp_Sprint")}, {}, {TEXT("Tackle")}, 4, Seed + 141, TEXT("release"), 4, 0.f, 0.f, PackDLHandsUp);
			PackTimed(TEXT("Catching"), {TEXT("_INT"), TEXT("Interception"), TEXT("INT_")}, {},
				{TEXT("2man"), TEXT("MPCI"), TEXT("Dive"), TEXT("Diving"), TEXT("Fall"), TEXT("Ground"), TEXT("Def_"), TEXT("Swat"), TEXT("Drop"), TEXT("2014_")}, 10, Seed + 123,
				TEXT("release"), 4, 0.3f, 0.f, PackIntCatch);
			// a pass the receiver gets his hands on and drops (the sim rolls it before the ball gets there)
			PackTimed(TEXT("Catching"), {TEXT("Drop_Run"), TEXT("CatchDrop_"), TEXT("Drop_Stand")}, {},
				{TEXT("2man"), TEXT("2an_"), TEXT("MPCI"), TEXT("Dropback"), TEXT("Def_"), TEXT("Ground"), TEXT("Dive")}, 8, Seed + 124, TEXT("release"), 4, 0.5f, 0.f, PackCatchDrops);
		}
		PackTimed(TEXT("Catching"), {TEXT("OneHand"), TEXT("One_Hand"), TEXT("one_hand"), TEXT("FingerTip"), TEXT("Fingertip"), TEXT("Leap")}, {TEXT("Catch")},
			{TEXT("2man"), TEXT("Drop"), TEXT("Def_"), TEXT("INT"), TEXT("Int_"), TEXT("Swat"), TEXT("Knock"), TEXT("Bobble"), TEXT("Miss"), TEXT("Fumble"), TEXT("Juggl"),
			 TEXT("Dive"), TEXT("Layout"), TEXT("Slide"), TEXT("Fall"), TEXT("Ground"), TEXT("Celeb"), TEXT("Kick"), TEXT("Punt"), TEXT("NonCatch")}, 16, Seed + 78,
			TEXT("release"), 4, 0.15f, 0.f, PackCatchSpectacular);
		const std::initializer_list<const TCHAR*> TackleNone = {TEXT("Dive"), TEXT("Strip"), TEXT("Whiff"), TEXT("Miss"), TEXT("Sack"), TEXT("Pile"), TEXT("Gang"), TEXT("Sideline"), TEXT("Spin"), TEXT("Brkn"), TEXT("Broken"), TEXT("Hurdle"), TEXT("Truck"), TEXT("StiffArm"), TEXT("Celeb"), TEXT("Fumble"),
			// a facemask tackle is a 15-yard foul, not a clean tackle: kept out until the penalty that calls for it exists
			TEXT("FaceMask"), TEXT("Facemask"), TEXT("Horsecollar"), TEXT("HorseCollar")};
		PackTimed(TEXT("Tackles"), {TEXT("_D1"), TEXT("_D2"), TEXT("_D8")}, {TEXT("__P01")}, TackleNone, 12, Seed + 80, TEXT("hit"), 2, 0.8f, 0.f, PackTackledFront);
		PackTimed(TEXT("Tackles"), {TEXT("_D5"), TEXT("_D4"), TEXT("_D6")}, {TEXT("__P01")}, TackleNone, 12, Seed + 81, TEXT("hit"), 2, 0.8f, 0.f, PackTackledBehind);
		PackTimed(TEXT("Tackles"), {TEXT("_D3"), TEXT("_D7")}, {TEXT("__P01")}, TackleNone, 12, Seed + 82, TEXT("hit"), 2, 0.8f, 0.f, PackTackledSide);
		PackTimed(TEXT("Tackles"), {TEXT("Tackle")}, {TEXT("__P02")}, TackleNone, 16, Seed + 83, TEXT("release"), 6, 0.8f, 3.f, PackTacklers);
		PackTimed(TEXT(""), {TEXT("Whiff"), TEXT("Miss_Tackle"), TEXT("MissTackle"), TEXT("Missed")}, {}, {TEXT("Strip"), TEXT("2man"), TEXT("Catch"), TEXT("Kick"), TEXT("Celeb")}, 8, Seed + 84, TEXT("hit"), 10, 0.8f, 0.f, PackWhiffs);
		PackTimed(TEXT("BrokenTackles"), {TEXT("Stumble"), TEXT("Brkn"), TEXT("Broken")}, {TEXT("__P01")}, {TEXT("Strip"), TEXT("Fumble"), TEXT("Spin"), TEXT("Hurdle")}, 12, Seed + 85, TEXT("onset"), 3, 0.8f, 0.f, PackStumbles);
		// contact reactions without the ball (AAthlete::ReadContacts): both men of the two-man bumps and jams (each man's part
		// is a man jolted off his line who stays up); no event field marks the jolt, so the reaction finds it in the root's
		// motion (StumbleInfo). (The bumps are filed with the celebrations and the post-play captures in the pack.)
		PackTimed(TEXT("Celebrations"), {TEXT("Avoidance_Bump")}, {}, {TEXT("Celeb")}, 12, Seed + 140, nullptr, 0, 0.8f, 0.f, PackBumps);
		PackTimed(TEXT("PostPlay"), {TEXT("TwoMan_Neg_Bump"), TEXT("Avoidance_Bump")}, {}, {TEXT("Celeb")}, 4, Seed + 141, nullptr, 0, 0.8f, 0.f, PackBumps);
		PackTimed(TEXT("Misc"), {TEXT("NonBC_Stumble_Hit"), TEXT("DB_Jam_Loss"), TEXT("DB_WR_Jam")}, {}, {}, 4, Seed + 142, nullptr, 0, 0.8f, 0.f, PackBumps);
		const std::initializer_list<const TCHAR*> JukeNone = {TEXT("Spin"), TEXT("Hurdle"), TEXT("Truck"), TEXT("StiffArm"), TEXT("Stiff_Arm"), TEXT("Hesi"), TEXT("2man"), TEXT("Strip"), TEXT("Fumble"), TEXT("Celeb"), TEXT("Catch"), TEXT("Tackle")};
		PackTimed(TEXT("BallCarrier"), {TEXT("Juke"), TEXT("Cut"), TEXT("SkillMoves")}, {TEXT("Left"), TEXT("_L_"), TEXT("Lt_"), TEXT("_L0"), TEXT("D7"), TEXT("D8")}, JukeNone, 12, Seed + 90, TEXT("onset"), 5, 0.6f, 0.f, PackJukesL);
		PackTimed(TEXT("BallCarrier"), {TEXT("Juke"), TEXT("Cut"), TEXT("SkillMoves")}, {TEXT("Right"), TEXT("_R_"), TEXT("Rt_"), TEXT("_R0"), TEXT("D3"), TEXT("D2")}, JukeNone, 12, Seed + 91, TEXT("onset"), 5, 0.6f, 0.f, PackJukesR);
		PackTimed(TEXT("BallCarrier"), {TEXT("Spin")}, {TEXT("Left"), TEXT("_L_"), TEXT("Lt_")}, {TEXT("2man"), TEXT("Strip")}, 8, Seed + 92, TEXT("onset"), 5, 0.6f, 0.f, PackSpinsL);
		PackTimed(TEXT("BallCarrier"), {TEXT("Spin")}, {TEXT("Right"), TEXT("_R_"), TEXT("Rt_")}, {TEXT("2man"), TEXT("Strip")}, 8, Seed + 93, TEXT("onset"), 5, 0.6f, 0.f, PackSpinsR);
		PackTimed(TEXT(""), {TEXT("Truck"), TEXT("LowerShoulder"), TEXT("Lower_Shoulder"), TEXT("Bruiser_Shoulder")}, {}, {TEXT("2man"), TEXT("Strip"), TEXT("Catch")}, 8, Seed + 94, TEXT("onset"), 5, 0.6f, 0.f, PackTrucks);
		PackTimed(TEXT(""), {TEXT("Hurdle")}, {}, {TEXT("2man"), TEXT("Strip")}, 8, Seed + 95, TEXT("onset"), 5, 0.6f, 0.f, PackHurdles);
		PackTimed(TEXT(""), {TEXT("StiffArm"), TEXT("Stiff_Arm"), TEXT("Stiffarm")}, {}, {TEXT("2man"), TEXT("Strip")}, 8, Seed + 96, TEXT("release"), 6, 0.6f, 0.f, PackStiffArmsL);
		PackTimed(TEXT(""), {TEXT("StiffArm"), TEXT("Stiff_Arm"), TEXT("Stiffarm")}, {}, {TEXT("2man"), TEXT("Strip")}, 8, Seed + 97, TEXT("release"), 6, 0.6f, 0.f, PackStiffArmsR);
		// (the Dline "Stationary_to_<side>" captures spin the man through a turn the in-place import cannot follow: a
		// one-frame jump of the body and a metre of foot slide a step in the full-game captures)
		const std::initializer_list<const TCHAR*> BlockNone = {TEXT("2man"), TEXT("Celeb"), TEXT("Idle"), TEXT("Stance"), TEXT("Double"), TEXT("3Man"), TEXT("Jammed"), TEXT("FakeFG"), TEXT("Option"), TEXT("Stationary_to")};
		PackTimed(TEXT("Blocking"), {TEXT("Win")}, {TEXT("Left"), TEXT("_L_")}, BlockNone, 10, Seed + 100, nullptr, 0, 0.8f, 0.f, PackRushWinsL);
		PackTimed(TEXT("Blocking"), {TEXT("Win")}, {TEXT("Right"), TEXT("_R_")}, BlockNone, 10, Seed + 101, nullptr, 0, 0.8f, 0.f, PackRushWinsR);
		PackTimed(TEXT("Blocking"), {TEXT("Loss")}, {TEXT("Left"), TEXT("_L_")}, BlockNone, 10, Seed + 102, nullptr, 0, 0.8f, 0.f, PackBeatenL);
		PackTimed(TEXT("Blocking"), {TEXT("Loss")}, {TEXT("Right"), TEXT("_R_")}, BlockNone, 10, Seed + 103, nullptr, 0, 0.8f, 0.f, PackBeatenR);
		PackTimed(TEXT("Blocking"), {TEXT("Pancake"), TEXT("Impact"), TEXT("Stand_Loss_Big")}, {}, BlockNone, 8, Seed + 104, TEXT("hit"), 4, 0.8f, 0.f, PackPancakes);
		PackTimed(TEXT(""), {TEXT("InitialMove"), TEXT("InitMove"), TEXT("Get_Off"), TEXT("GetOff"), TEXT("RunBlock_D1")}, {TEXT("OL"), TEXT("DL"), TEXT("Dline"), TEXT("Block")}, {TEXT("KickSlide"), TEXT("lateral"), TEXT("2man"), TEXT("Idle"), TEXT("Celeb"), TEXT("Stance")}, 10, Seed + 105, nullptr, 0, 0.8f, 0.f, PackGetOffs);
		PackTimed(TEXT(""), {TEXT("PassBlock_OL_InitialMove")}, {}, {TEXT("lateral"), TEXT("2man"), TEXT("DbleTm")}, 10, Seed + 106, nullptr, 0, 0.8f, 0.f, PackGetOffsPass);
		PackTimed(TEXT(""), {TEXT("InitMove_RunBlock"), TEXT("OL_InitMove_Zone"), TEXT("RunBlock_D1")}, {}, {TEXT("lateral"), TEXT("2man"), TEXT("Pull")}, 10, Seed + 107, nullptr, 0, 0.8f, 0.f, PackGetOffsRun);
		PackTimed(TEXT(""), {TEXT("InitMove_DL"), TEXT("DL_InitialMove")}, {}, {TEXT("lateral"), TEXT("2man"), TEXT("OptionRead")}, 10, Seed + 108, nullptr, 0, 0.8f, 0.f, PackGetOffsDL);
		PackTimed(TEXT("Blocking"), {TEXT("Block_Impact"), TEXT("GetEng")}, {TEXT("__P01")}, {TEXT("Loss_Big"), TEXT("Pancake"), TEXT("3man")}, 12, Seed + 109, TEXT("contact"), 4, 0.8f, 0.f, PackEngageOff);
		PackTimed(TEXT("Blocking"), {TEXT("Block_Impact"), TEXT("GetEng")}, {TEXT("__P02")}, {TEXT("Loss_Big"), TEXT("Pancake"), TEXT("3man")}, 12, Seed + 110, TEXT("contact"), 4, 0.8f, 0.f, PackEngageDef);
	}
}

double FAthleteAssets::PackFloorMB()
{
	static const double V = [] { double F = AAthlete::ArmSweepOff() ? 3000.0 : 1500.0; FParse::Value(FCommandLine::Get(), TEXT("TagMemFloorMB="), F); return F; }();
	return V;
}

void FAthleteAssets::ReseedPack(int32 Seed)
{
	if (bPackLoading) return; // the last draw is still on its way; the next quarter tries again
	// a re-draw streams in beside the draw in play (released once the new one has landed): with no room for both, the
	// draw in play stays. (A re-draw stopped by the memory floor used to empty every family first and land nothing: from
	// the second quarter on every throw, catch and tackle fell back to the placed clips - the 26 Nov overnight matrix and
	// every measured run had throws 0/0/0/0/0.)
	if (bPackDrawn && !AAthlete::ArmSweepOff())
	{
		const double FreeNow = FPlatformMemory::GetStats().AvailablePhysical / (1024.0 * 1024.0);
		if (FreeNow < PackFloorMB() + 900.0)
		{
			UE_LOG(LogTemp, Display, TEXT("TAG: pack re-draw skipped: %.0f MB free, no room for a second draw beside the one in play (it stays)"), FreeNow);
			return;
		}
	}
	PendingFamilies.Reset();
	PendingTimed.Reset();
	PendingPairs.Reset();
	PendingGangs.Reset();
	const double SelectT0 = FPlatformTime::Seconds();
	SelectPack(Seed);
	UE_LOG(LogTemp, Display, TEXT("TAG: pack draw selected in %.0f ms"), (FPlatformTime::Seconds() - SelectT0) * 1000.0);
	// the last draw's celebrations leave the shared list first: PackCelebrations is one of the family sinks truncated
	// below, and a clip left in Celebrations is unrooted when this draw lands, collected at the next GC and played by
	// the next bench cheer (the access violation in SidelineCheer after a quarter's re-draw)
	for (const TObjectPtr<UAnimationAsset>& O : PackCelebrations) Celebrations.Remove(O.Get());
	PackCelebrations.Reset();
	// the families refill from the placed clips up; the previous draw stays resident until this one has landed
	for (FPendingFamily& F : PendingFamilies)
	{
		TArray<TObjectPtr<UAnimationAsset>>& S = F.Sink();
		const int32* Base = SinkBase.Find(&S);
		S.SetNum(Base ? *Base : 0);
	}
	for (FPendingTimed& T : PendingTimed) T.Sink->Reset();
	for (TArray<FPackPair>& L : PackPairs) L.Reset();
	PackGangs.Reset();
	PackPlaced.Reset();
	// the queue: families interleaved, so a budget cut still leaves every family part of its draw
	PackQueue.Reset();
	PackQueuePos = 0;
	PackChunk = 0;
	TSet<FSoftObjectPath> Seen;
	auto Push = [&](const FSoftObjectPath& P) { if (!Seen.Contains(P)) { Seen.Add(P); PackQueue.Add(P); } };
	bool bMore = true;
	if (!AAthlete::ArmSweepOff())
	{
		// what the plays are made of first and whole - every throw, catch, kick, tackle pair and gang, interleaved - as the
		// share that loads whatever memory is free (the whole of it is ~0.3 MB a capture uncooked, 0.03 cooked); then the
		// looks that change every quarter (celebrations, idles, stances) as far as the memory floor allows
		for (int32 i = 0; bMore; ++i)
		{
			bMore = false;
			for (const FPendingTimed& T : PendingTimed) if (T.Clips.IsValidIndex(i)) { Push(T.Clips[i].Path); bMore = true; }
			for (int32 k = 0; k < 6; ++k)
			{
				int32 n = 0;
				for (const FPendingPair& Q : PendingPairs)
					if (Q.Kind == k && n++ == i) { Push(Q.TP); Push(Q.CP); bMore = true; break; }
			}
			if (PendingGangs.IsValidIndex(i)) { Push(PendingGangs[i].CP); Push(PendingGangs[i].TP); Push(PendingGangs[i].AP); bMore = true; }
		}
		PackEssentialN = PackQueue.Num();
		bMore = true;
		for (int32 i = 0; bMore; ++i)
		{
			bMore = false;
			for (const FPendingFamily& F : PendingFamilies) if (F.Paths.IsValidIndex(i)) { Push(F.Paths[i]); bMore = true; }
		}
	}
	else
	for (int32 i = 0; bMore; ++i)
	{
		bMore = false;
		for (const FPendingFamily& F : PendingFamilies) if (F.Paths.IsValidIndex(i)) { Push(F.Paths[i]); bMore = true; }
		for (const FPendingTimed& T : PendingTimed) if (T.Clips.IsValidIndex(i)) { Push(T.Clips[i].Path); bMore = true; }
		if (i < 10 * PackScale)
			for (int32 k = 0; k < 6; ++k)
			{
				int32 n = 0;
				for (const FPendingPair& Q : PendingPairs)
					if (Q.Kind == k && n++ == i) { Push(Q.TP); Push(Q.CP); bMore = true; break; }
			}
		if (PendingGangs.IsValidIndex(i)) { Push(PendingGangs[i].CP); Push(PendingGangs[i].TP); Push(PendingGangs[i].AP); bMore = true; }
		if (i == 5) PackEssentialN = PackQueue.Num(); // (six of every family: what a game cannot do without)
	}
	PackEssentialN = FMath::Min(PackEssentialN > 0 ? PackEssentialN : PackQueue.Num(), PackQueue.Num());
	if (PackBudgetMB <= 0.0)
	{
		PackBudgetMB = 2500.0;
		FParse::Value(FCommandLine::Get(), TEXT("TagPackMB="), PackBudgetMB);
	}
	PackLoadedMB = 0.0;
	UE_LOG(LogTemp, Display, TEXT("TAG: pack batch %d: %d captures queued (seed %d, scale %d), loading behind the game, up to %.0f MB of clips (%.0f MB in use now)"), PackBatch, PackQueue.Num(), Seed, PackScale, PackBudgetMB, FPlatformMemory::GetStats().UsedPhysical / (1024.0 * 1024.0));
	if (PackQueue.Num() == 0) return;
	bPackLoading = true;
	PackT0 = FPlatformTime::Seconds();
	LoadNextPackChunk();
}

/**
 * While a pack draw streams in behind the game the loader gets 1 ms of the game thread a frame and gives back what it
 * does not use (the engine default is 5 ms, always used in full). The clips land a little later and the frame rate holds
 * (Tools/Perf/ab.ps1 over a streaming window: 75 -> 92 fps). The engine's own values come back once the draw is in.
 */
static void PackLoadBudget(bool bStreaming)
{
	static bool bOn = false;
	static float SavedLimit = 5.f;
	static int32 SavedFull = 1;
	IConsoleVariable* Limit = IConsoleManager::Get().FindConsoleVariable(TEXT("s.AsyncLoadingTimeLimit"));
	IConsoleVariable* Full = IConsoleManager::Get().FindConsoleVariable(TEXT("s.AsyncLoadingUseFullTimeLimit"));
	if (bStreaming == bOn || !Limit || !Full) return;
	if (bStreaming)
	{
		SavedLimit = Limit->GetFloat();
		SavedFull = Full->GetInt();
		Limit->Set(1.f, ECVF_SetByCode);
		Full->Set(0, ECVF_SetByCode);
	}
	else
	{
		Limit->Set(SavedLimit, ECVF_SetByCode);
		Full->Set(SavedFull, ECVF_SetByCode);
	}
	bOn = bStreaming;
}

void FAthleteAssets::LoadNextPackChunk()
{
	PackLoadBudget(!bMMLoading); // (the motion matching databases come in at the engine's own budget, not the pack's 1 ms a frame)
	// the budget counts the clips themselves (their resource size), not the process, which grows with the world
	// loading alongside; the process still gets a ceiling at 80 % of physical memory so a wrong estimate cannot swap
	const FPlatformMemoryStats Mem = FPlatformMemory::GetStats();
	const double UsedMB = Mem.UsedPhysical / (1024.0 * 1024.0), CeilingMB = Mem.TotalPhysical / (1024.0 * 1024.0) * 0.80;
	// ... and the machine keeps a floor of free memory: other programs count too (the process ceiling alone let a PC with
	// 16 GB taken by other programs page; 2026-11-22)
	const double FreeMB = Mem.AvailablePhysical / (1024.0 * 1024.0);
	// (the whole library is ~0.3 MB a capture, 350-550 MB a draw. The floor was 3 GB free, and the game's own footprint
	// - ~11.5 GB - left less than that on this 32 GB PC before the first chunk was in: every run since 22 Nov played 48 of
	// ~1240 captures, the rest of each throw, catch and tackle on placed clips or locomotion with code-driven arms. Now the
	// first share of the queue, six of every family, loads unless memory is critical; the rest stops at the floor.)
	const bool bEssential = PackQueuePos < PackEssentialN && !AAthlete::ArmSweepOff();
	const bool bLowMem = FreeMB < (bEssential ? 250.0 : PackFloorMB());
	const int32 Rooted = BatchRoots[PackBatch % 2].Num();
	if (PackChunk > 0 && PackChunk % 4 == 0)
		UE_LOG(LogTemp, Display, TEXT("TAG: pack batch %d: %d of %d captures, %d rooted, %.0f MB of clips (%.1f MB a clip), %.0f MB used, %.0f s"), PackBatch, PackQueuePos, PackQueue.Num(), Rooted,
			PackLoadedMB, Rooted ? PackLoadedMB / Rooted : 0.0, UsedMB, FPlatformTime::Seconds() - PackT0);
	const bool bDone = PackQueuePos >= PackQueue.Num();
	if (bDone || (PackLoadedMB > PackBudgetMB && !bEssential) || UsedMB > CeilingMB || bLowMem)
	{
		UE_LOG(LogTemp, Display, TEXT("TAG: pack batch %d %s: %d of %d captures in %.0f s, %d rooted, %.0f MB of clips (%.0f MB used, %.0f MB free)"), PackBatch,
			bDone ? TEXT("complete") : UsedMB > CeilingMB ? TEXT("stopped at the memory ceiling") : bLowMem ? TEXT("stopped: the machine is low on free memory") : TEXT("stopped at the clip budget"),
			PackQueuePos, PackQueue.Num(), FPlatformTime::Seconds() - PackT0, Rooted, PackLoadedMB, UsedMB, FreeMB);
		OnPackBatchLoaded();
		return;
	}
	TArray<FSoftObjectPath> Chunk;
	for (int32 i = 0; i < 48 && PackQueuePos < PackQueue.Num(); ++i) Chunk.Add(PackQueue[PackQueuePos++]);
	PackHandle = PackStreamer.RequestAsyncLoad(Chunk, FStreamableDelegate::CreateLambda([this]
	{
		FillPackLoaded();
		LoadNextPackChunk();
	}));
	if (!PackHandle.IsValid()) { FillPackLoaded(); LoadNextPackChunk(); }
}

/**
 * A catch capture's hands-on-the-ball moment, from the capture itself: in the window from just before the index's mark
 * (its hands' fastest frame) to 0.45 s after, the frame where the hands are closest together and slowest off the pelvis
 * (the ball stops them). One-handed captures (hands never within 35 cm) take the reaching hand's slowest frame after its
 * peak. The index's mark alone is the reach, not the catch: one-handers, reach-behind and toe-drag captures came out
 * 0.12-0.24 s off the ball (arm sweep 2). Kept per clip for the process.
 */
static float CatchContactT(const UAnimSequence* Seq, float Mark, FVector* OutHand = nullptr, float NameZ = -1.f)
{
	// (and where the ball is in the capture then, off its root in the root's frame (cm): the two hands' middle, or the
	// reaching hand's: the catch fit's height and side)
	struct FHit { float T = -1.f; FVector Hand = FVector::ZeroVector; };
	static TMap<const UAnimSequence*, FHit> Seen;
	if (const FHit* Hit = Seen.Find(Seq)) { if (OutHand) *OutHand = Hit->Hand; return Hit->T; }
	FHit Out;
	const USkeleton* Sk = Seq ? Seq->GetSkeleton() : nullptr;
	if (Sk)
	{
		const FReferenceSkeleton& R = Sk->GetReferenceSkeleton();
		const int32 HL = R.FindBoneIndex(TEXT("hand_l")), HR = R.FindBoneIndex(TEXT("hand_r")), Pv = R.FindBoneIndex(TEXT("pelvis"));
		if (HL != INDEX_NONE && HR != INDEX_NONE && Pv != INDEX_NONE)
		{
			auto CSX = [&](int32 B, double T)
			{
				FTransform X = FTransform::Identity;
				const FAnimExtractContext Ctx(T, false);
				for (int32 i = B; i != INDEX_NONE; i = R.GetParentIndex(i))
				{
					FTransform L;
					Seq->GetBoneTransform(L, FSkeletonPoseBoneIndex(i), Ctx, false);
					X = X * L;
				}
				return X;
			};
			auto CS = [&](int32 B, double T) { return CSX(B, T).GetLocation(); };
			const double Len = Seq->GetPlayLength(), Dt = 1.0 / 30.0;
			// (not in the clip's last 0.2 s: its hands come to rest there, and a one-shot ends 0.07 s short of the end - a
			// behind-the-back one-hander keyed at 1.40 of 1.43 s ended before its catch, the arm audit's "none")
			// (a capture named for the height its hands meet the ball - Knees .. AboveHead - is searched over its whole length,
			// at that height: from the index's mark alone a leap's "catch" came out on its landing, hands 89 cm up, and a
			// fingertip dive's on the turf, 11 cm - p3A3)
			static const bool bMarkOnly = FParse::Param(FCommandLine::Get(), TEXT("TagContactMark")); // (A/B: the window from the index's mark only)
			const bool bNamed = NameZ > 0.f && !bMarkOnly;
			const double T0 = bNamed ? FMath::Min(0.1, Len) : FMath::Max(0.0, Mark - 0.1);
			const double T1 = FMath::Max(T0 + Dt, bNamed ? Len - 0.2 : FMath::Min(Len - 0.2, Mark + 0.45));
			TArray<FVector> L, Rr;
			TArray<double> Ts, Zs;
			const int32 Rt = 0;
			for (double T = T0 - Dt; T <= T1 + 1e-4; T += Dt)
			{
				const double Tc = FMath::Max(0.0, T);
				const FVector P = CS(Pv, Tc);
				const FVector Hl0 = CS(HL, Tc), Hr0 = CS(HR, Tc);
				L.Add(Hl0 - P);
				Rr.Add(Hr0 - P);
				Ts.Add(Tc);
				Zs.Add(0.5 * (Hl0.Z + Hr0.Z) - CS(Rt, Tc).Z);
			}
			float MinGap = 1e9f;
			for (int32 k = 1; k < Ts.Num(); ++k) MinGap = FMath::Min(MinGap, static_cast<float>(FVector::Dist(L[k], Rr[k])));
			float Best = 1e9f;
			const bool bTwoHands = MinGap < 35.f;
			int32 BestK = -1;
			for (int32 k = 1; k < Ts.Num(); ++k)
			{
				const float Sl = static_cast<float>(FVector::Dist(L[k], L[k - 1])), Sr = static_cast<float>(FVector::Dist(Rr[k], Rr[k - 1]));
				float Score = bTwoHands ? static_cast<float>(FVector::Dist(L[k], Rr[k])) + 1.5f * (Sl + Sr) : FMath::Max(Sl, Sr) + 0.02f * static_cast<float>(FMath::Abs(Ts[k] - Mark) * 30.0);
				// (at the named height, and not far from the mark without a reason: 0.3 per cm off, 30 a second from the mark)
				if (bNamed) Score += 0.3f * FMath::Abs(static_cast<float>(Zs[k]) - NameZ) + 30.f * static_cast<float>(FMath::Abs(Ts[k] - Mark));
				if (Score < Best) { Best = Score; Out.T = static_cast<float>(Ts[k]); BestK = k; }
			}
			if (BestK >= 0)
			{
				const FTransform RootX = CSX(0, Ts[BestK]);
				const FVector Hl = CS(HL, Ts[BestK]), Hr = CS(HR, Ts[BestK]);
				// (one-handed: the hand farther out from the pelvis is the one on the ball)
				const FVector Hb = bTwoHands ? (Hl + Hr) * 0.5f : (L[BestK].SizeSquared() > Rr[BestK].SizeSquared() ? Hl : Hr);
				Out.Hand = RootX.InverseTransformPosition(Hb);
			}
		}
	}
	Seen.Add(Seq, Out);
	if (OutHand) *OutHand = Out.Hand;
	return Out.T;
}

/**
 * A swat's (or a one-man interception's) moment on the ball, from the capture: its reaching hand at full stretch off the
 * pelvis, after 0.15 s and before the last 0.2 s. The index's "release" (the hand's fastest frame) was 0.1 s into some
 * swats whose hand meets the ball 0.7 s in: their defenders were timed 0.3 s early (pbu key error p95 322 ms, p3A).
 */
static float SwatContactT(const UAnimSequence* Seq, FVector* OutHand = nullptr, float HintZ = -1.f)
{
	// (and, arm sweep 6, the reaching hand there off the root - its height picks a swat for the ball's: ContactHand)
	struct FSw { float T = -1.f; FVector Hand = FVector::ZeroVector; };
	static TMap<const UAnimSequence*, FSw> Seen;
	if (const FSw* Hit = Seen.Find(Seq)) { if (OutHand) *OutHand = Hit->Hand; return Hit->T; }
	float Out = -1.f;
	FVector OutH = FVector::ZeroVector;
	const USkeleton* Sk = Seq ? Seq->GetSkeleton() : nullptr;
	if (Sk)
	{
		const FReferenceSkeleton& R = Sk->GetReferenceSkeleton();
		const int32 HL = R.FindBoneIndex(TEXT("hand_l")), HR = R.FindBoneIndex(TEXT("hand_r")), Pv = R.FindBoneIndex(TEXT("pelvis"));
		if (HL != INDEX_NONE && HR != INDEX_NONE && Pv != INDEX_NONE)
		{
			auto CS = [&](int32 B, double T)
			{
				FTransform X = FTransform::Identity;
				const FAnimExtractContext Ctx(T, false);
				for (int32 i = B; i != INDEX_NONE; i = R.GetParentIndex(i))
				{
					FTransform Lx;
					Seq->GetBoneTransform(Lx, FSkeletonPoseBoneIndex(i), Ctx, false);
					X = X * Lx;
				}
				return X.GetLocation();
			};
			const double Len = Seq->GetPlayLength();
			float Best = -1.f;
			for (double T = 0.15; T <= Len - 0.2 + 1e-4; T += 1.0 / 30.0)
			{
				const FVector P = CS(Pv, T);
				const FVector Hl = CS(HL, T) - P, Hr = CS(HR, T) - P;
				// (stretch out and up: a swat's hand goes for the ball above and beyond the body)
				// (arm sweep 6: a swat named for its height - Waist, Chest, Helmet, Above_Head - at the frame its reaching hand
				// is at full stretch near that height: scored on stretch and up alone, a waist swat's moment was the arm coming
				// up after it, 160 cm up)
				const double Gz = CS(0, T).Z;
				auto Score = [&](const FVector& H) { return H.Size() + (HintZ > 0.f ? -1.5 * FMath::Max(0.0, FMath::Abs(H.Z + P.Z - Gz - HintZ) - 20.0) : 0.5 * H.Z); };
				const float S = static_cast<float>(FMath::Max(Score(Hl), Score(Hr)));
				if (S > Best) { Best = S; Out = static_cast<float>(T); OutH = (Score(Hl) > Score(Hr) ? Hl : Hr) + P - CS(0, T); }
			}
		}
	}
	FSw W;
	W.T = Out;
	W.Hand = OutH;
	Seen.Add(Seq, W);
	if (OutHand) *OutHand = OutH;
	return Out;
}

/**
 * A throw capture's own release (arm sweep 5): the throwing hand's fastest frame (off the pelvis), the frame the hand is
 * furthest forward of the pelvis, and the frame the capture's own ball joint (RightFootball, where Madden's ball rides) is
 * first 15 cm off the hand (-1 when the joint stays on it). Kept per clip.
 */
// (arm sweep 6: Rel - the release on the arm's arc: the hand's highest frame in the 0.1 s up to its fastest. The set
// bullets' fastest frame comes after the top of the arc, the hand already on its way down and 35-70 cm ahead of where the
// sim's flight starts (and 35-50 cm under it); a frame earlier the hand is at its top. Within 15 cm of the top over the
// 0.35 s before - the first try - moved none of them.)
struct FThrowMeasure { float Peak = -1.f, Fwd = -1.f, BallOff = -1.f, Rel = -1.f; };
static FThrowMeasure ThrowReleaseMeasure(const UAnimSequence* Seq)
{
	static TMap<const UAnimSequence*, FThrowMeasure> Seen;
	if (const FThrowMeasure* Hit = Seen.Find(Seq)) return *Hit;
	FThrowMeasure Out;
	const USkeleton* Sk = Seq ? Seq->GetSkeleton() : nullptr;
	if (Sk)
	{
		const FReferenceSkeleton& R = Sk->GetReferenceSkeleton();
		const int32 HR = R.FindBoneIndex(TEXT("hand_r")), Pv = R.FindBoneIndex(TEXT("pelvis")), Fb = R.FindBoneIndex(TEXT("RightFootball"));
		if (HR != INDEX_NONE && Pv != INDEX_NONE)
		{
			auto CS = [&](int32 B, double T)
			{
				FTransform X = FTransform::Identity;
				const FAnimExtractContext Ctx(T, false);
				for (int32 i = B; i != INDEX_NONE; i = R.GetParentIndex(i))
				{
					FTransform Lx;
					Seq->GetBoneTransform(Lx, FSkeletonPoseBoneIndex(i), Ctx, false);
					X = X * Lx;
				}
				return X;
			};
			const double Len = Seq->GetPlayLength(), Dt = 1.0 / 30.0;
			float BestV = -1.f, BestF = -1e9f;
			FVector Prev = FVector::ZeroVector;
			bool bPrev = false;
			TArray<float> Zs;
			for (double T = 0.0; T <= Len - Dt + 1e-4; T += Dt)
			{
				const FTransform PvX = CS(Pv, T);
				const FVector H = CS(HR, T).GetLocation() - PvX.GetLocation();
				Zs.Add(static_cast<float>(CS(HR, T).GetLocation().Z - CS(0, T).GetLocation().Z));
				if (bPrev)
				{
					const float V = static_cast<float>(FVector::Dist(H, Prev)) / static_cast<float>(Dt);
					if (V > BestV) { BestV = V; Out.Peak = static_cast<float>(T); }
				}
				// (forward is -Y in the pack rig's component frame: a two-hand catch in front measured (x, -27))
				const float F = static_cast<float>(-H.Y);
				if (F > BestF) { BestF = F; Out.Fwd = static_cast<float>(T); }
				if (Fb != INDEX_NONE && Out.BallOff < 0.f && T > 0.1 &&
					FVector::Dist(CS(Fb, T).GetLocation(), CS(HR, T).GetLocation()) > 15.f) Out.BallOff = static_cast<float>(T);
				Prev = H;
				bPrev = true;
			}
			if (Out.Peak >= 0.f && Zs.Num())
			{
				const int32 KP = FMath::Clamp(FMath::RoundToInt(Out.Peak * 30.f), 0, Zs.Num() - 1);
				const int32 K0 = FMath::Max(0, KP - 3);
				int32 KR = KP;
				for (int32 k = K0; k <= KP; ++k) if (Zs[k] > Zs[KR] + 2.f) KR = k;
				Out.Rel = static_cast<float>(KR) / 30.f;
			}
		}
	}
	Seen.Add(Seq, Out);
	return Out;
}

void FAthleteAssets::FillPackLoaded()
{
	// whatever has landed goes into its family now (the game draws on it from this frame); the rest waits
	auto Keep = [this](UAnimSequence* S)
	{
		S->AddToRoot();
		BatchRoots[PackBatch % 2].Add(S);
		// the sequence's own data: an uncooked capture is held raw (its data model) and compressed
		double Bytes = S->GetApproxCompressedSize();
#if WITH_EDITOR
		Bytes += S->GetApproxRawSize();
#endif
		PackLoadedMB += Bytes / (1024.0 * 1024.0);
	};
	for (FPendingFamily& F : PendingFamilies)
	{
		TArray<TObjectPtr<UAnimationAsset>>& S = F.Sink();
		const int32* Base = SinkBase.Find(&S);
		const int32 B = Base ? *Base : 0;
		for (const FSoftObjectPath& P : F.Paths)
		{
			if (S.Num() - B >= F.Max) break;
			if (PackPlaced.Contains(P)) continue;
			UAnimSequence* Seq = Cast<UAnimSequence>(P.ResolveObject());
			if (!Seq || !Seq->HasAnyFlags(RF_LoadCompleted)) continue;
			PackPlaced.Add(P);
			if (Seq->GetPlayLength() < 0.5f) continue;
			if (F.bLoop && !LoopsCleanly(Seq)) continue;
			Keep(Seq);
			S.Add(Seq);
			if (&S == &PackCelebrations) Celebrations.Add(Seq);
		}
	}
	PackTimedCount = 0;
	for (FPendingTimed& T : PendingTimed)
	{
		for (FPackClip& C : T.Clips)
		{
			if (C.Anim) continue;
			UAnimSequence* Seq = Cast<UAnimSequence>(C.Path.ResolveObject());
			if (!Seq || !Seq->HasAnyFlags(RF_LoadCompleted)) continue;
			// (a throw: its release measured from its throwing hand - ThrowReleaseMeasure, the top of the arm's arc - wherever the
			// index's mark is, and room enough after it for the follow-through, as the index's 0.6 s from 7 frames before it)
			if (T.Sink == &PackThrowsSet || T.Sink == &PackThrowsQuick || T.Sink == &PackThrowsDeep || T.Sink == &PackThrowsRollR || T.Sink == &PackThrowsRollL)
			{
				const FThrowMeasure M = ThrowReleaseMeasure(Seq);
				const float MRel = M.Rel >= 0.f ? M.Rel : M.Peak;
				if (MRel >= 0.15f) C.Start = FMath::Max(0.f, MRel - 7.f / 30.f);
				if (C.Len - C.Start < 0.6f) { C.Path.Reset(); continue; } // (no room for the follow-through: never this draw)
			}
			Keep(Seq);
			C.Anim = Seq;
			// (the catches': their own hands-on-the-ball moment, not the index's reach mark; arm sweep 3)
			if (!AAthlete::ArmSweepOff() && (T.Sink == &PackCatchStride || T.Sink == &PackCatchHigh || T.Sink == &PackCatchLow || T.Sink == &PackCatchOverShoulder ||
				T.Sink == &PackCatchSideline || T.Sink == &PackCatchStand || T.Sink == &PackCatchComeback || T.Sink == &PackCatchSpectacular || T.Sink == &PackCatchPitch ||
				T.Sink == &PackCatchDrops || T.Sink == &PackKickCatchStand || T.Sink == &PackKickCatchRun || T.Sink == &PackCatchDive || T.Sink == &PackCatchMiss || T.Sink == &PackIntCatch))
				C.Contact = CatchContactT(Seq, C.Start + (T.Sink == &PackCatchDive || T.Sink == &PackKickCatchStand || T.Sink == &PackKickCatchRun ? 6.f : 4.f) / 30.f, &C.ContactHand,
					// (not the kick catches: their marks were right, 8-21 cm off the ball, and searched by name their keys moved)
					T.Sink == &PackKickCatchStand || T.Sink == &PackKickCatchRun ? -1.f : C.Name.Contains(TEXT("Ankles")) ? 30.f : C.Name.Contains(TEXT("Knees")) ? 60.f : C.Name.Contains(TEXT("Waist")) ? 100.f : C.Name.Contains(TEXT("Chest")) ? 130.f
					: C.Name.Contains(TEXT("Helmet")) ? 170.f : C.Name.Contains(TEXT("AboveHead")) || C.Name.Contains(TEXT("Above_Head")) ? 205.f : -1.f);
			// (a swat's: the reaching hand at full stretch)
			else if (!AAthlete::ArmSweepOff() && (T.Sink == &PackSwatRun || T.Sink == &PackSwatStrafe || T.Sink == &PackSwatBack || T.Sink == &PackDLBat || T.Sink == &PackDLHandsUp))
			{
				// (the height its name gives, arm sweep 6; -TagFc6Off: the pass-5 measure)
				static const bool bSwHintOff = FParse::Param(FCommandLine::Get(), TEXT("TagFc6Off")) || FParse::Param(FCommandLine::Get(), TEXT("TagFc5Off"));
				const float SwHint = bSwHintOff || C.Name.Contains(TEXT("Jump")) ? -1.f : C.Name.Contains(TEXT("Waist")) ? 100.f : C.Name.Contains(TEXT("Chest")) ? 130.f
					: C.Name.Contains(TEXT("Helmet")) ? 175.f : C.Name.Contains(TEXT("AboveHead")) || C.Name.Contains(TEXT("Above_Head")) ? 210.f : -1.f;
				C.Contact = SwatContactT(Seq, &C.ContactHand, SwHint);
				static const bool bSwDump = FParse::Param(FCommandLine::Get(), TEXT("TagHlFull"));
				if (bSwDump) UE_LOG(LogTemp, Display, TEXT("TAG swat clip %s: contact %.2f, hand %.0f cm"), *C.Name, C.Contact, C.ContactHand.Z);
			}
			T.Sink->Add(C);
		}
		PackTimedCount += T.Sink->Num();
	}
	// a capture whose root jumps (a tracking glitch: the root of eight of the pack's 381 tackle pairs steps 1-2 m in a
	// frame, hands at 30-60 m/s in the capture's own data) or runs on for tens of metres carries the falling body
	// with it: a tackled back on the turf gliding 10 yd upfield at 7 m/s (p16, clip 5). The fall follows the root
	// (AAthlete::TickFall), so such a capture cannot play a fall.
	auto RootSane = [](const UAnimSequence* Seq, float Start)
	{
		const double Len = Seq->GetPlayLength();
		const FAnimExtractContext Ctx(0.0, true);
		double Total = 0.0;
		for (double S = FMath::Max(0.0, static_cast<double>(Start)); S + 1e-3 < Len; S += 1.0 / 30.0)
		{
			const double Step = Seq->ExtractRootMotionFromRange(S, FMath::Min(Len, S + 1.0 / 30.0), Ctx).GetTranslation().Size2D();
			if (Step > 50.0) return false; // 15 m/s
			Total += Step;
		}
		return Total < 1200.0;
	};
	// (a capture's verdict holds for the process: every quarter's draw sampled the clips it shares with earlier draws again,
	// 30 root extractions a second of capture, in the chunk callback's frame. Kept by path and start.)
	static TMap<FSoftObjectPath, TPair<float, bool>> SaneSeen;
	auto RootSaneOnce = [&RootSane](const UAnimSequence* Seq, const FSoftObjectPath& SeqPath, float Start) -> bool
	{
		if (const TPair<float, bool>* Hit = SaneSeen.Find(SeqPath))
			if (Hit->Key == Start) return Hit->Value;
		const bool bSane = RootSane(Seq, Start);
		SaneSeen.Add(SeqPath, TPair<float, bool>(Start, bSane));
		return bSane;
	};
	for (FPendingPair& Q : PendingPairs)
	{
		if (Q.P.T || Q.bBad) continue;
		UAnimSequence* T = Cast<UAnimSequence>(Q.TP.ResolveObject());
		UAnimSequence* C = Cast<UAnimSequence>(Q.CP.ResolveObject());
		if (!T || !C || !T->HasAnyFlags(RF_LoadCompleted) || !C->HasAnyFlags(RF_LoadCompleted)) continue;
		if (!RootSaneOnce(T, Q.TP, Q.P.Start) || !RootSaneOnce(C, Q.CP, Q.P.Start))
		{
			Q.bBad = true;
			UE_LOG(LogTemp, Display, TEXT("TAG: tackle pair %s left out: its root jumps or runs on"), *C->GetName());
			continue;
		}
		// the carrier's capture must be the man with the ball (else the sim's carrier plays the tackler's motion with the
		// ball in his hand, and the tackler the carrier's, tucked arm and all)
		if (FString Why; !CarrierHoldsBall(C, T, nullptr, Q.P.Start, false, Why))
		{
			Q.bBad = true;
			UE_LOG(LogTemp, Display, TEXT("TAG: tackle pair %s left out: %s"), *C->GetName(), *Why);
			continue;
		}
		Keep(T);
		Keep(C);
		Q.P.T = T;
		Q.P.C = C;
		PackPairs[Q.Kind].Add(Q.P);
	}
	for (FPendingGang& Q : PendingGangs)
	{
		if (Q.G.C || Q.bBad) continue;
		UAnimSequence* C = Cast<UAnimSequence>(Q.CP.ResolveObject());
		UAnimSequence* T = Cast<UAnimSequence>(Q.TP.ResolveObject());
		UAnimSequence* G = Cast<UAnimSequence>(Q.AP.ResolveObject());
		if (!C || !T || !G || !C->HasAnyFlags(RF_LoadCompleted) || !T->HasAnyFlags(RF_LoadCompleted) || !G->HasAnyFlags(RF_LoadCompleted)) continue;
		if (!RootSaneOnce(C, Q.CP, Q.G.Start) || !RootSaneOnce(T, Q.TP, Q.G.Start) || !RootSaneOnce(G, Q.AP, Q.G.Start))
		{
			Q.bBad = true;
			UE_LOG(LogTemp, Display, TEXT("TAG: gang tackle %s left out: its root jumps or runs on"), *C->GetName());
			continue;
		}
		if (FString Why; !CarrierHoldsBall(C, T, G, Q.G.Start, false, Why))
		{
			Q.bBad = true;
			UE_LOG(LogTemp, Display, TEXT("TAG: gang tackle %s left out: %s"), *C->GetName(), *Why);
			continue;
		}
		Keep(C);
		Keep(T);
		Keep(G);
		Q.G.C = C;
		Q.G.T = T;
		Q.G.A = G;
		PackGangs.Add(Q.G);
	}
	++PackChunk;
}

void FAthleteAssets::OnPackBatchLoaded()
{
	// this draw is in; the one before the previous goes (a clip still playing is held by its mesh), and anything the
	// two live draws share stays rooted
	{
		TArray<TObjectPtr<UAnimSequence>>& Old = BatchRoots[(PackBatch + 1) % 2];
		// nothing the game draws from may keep a clip that is about to lose its root (the stances, read by every idle man)
		{
			TSet<const UObject*> Going;
			for (const TObjectPtr<UAnimSequence>& S : Old) if (S) Going.Add(S.Get());
			for (const TObjectPtr<UAnimSequence>& S : BatchRoots[PackBatch % 2]) if (S) Going.Remove(S.Get());
			int32 Scrubbed = 0;
			if (Going.Num())
				for (auto& KV : PackStances)
					Scrubbed += KV.Value.RemoveAll([&Going](const TObjectPtr<UAnimationAsset>& O) { return Going.Contains(O.Get()); });
			if (Scrubbed) UE_LOG(LogTemp, Display, TEXT("TAG: pack re-draw: %d stance clips of the last draw dropped before it is released"), Scrubbed);
		}
		for (const TObjectPtr<UAnimSequence>& S : Old) if (S) S->RemoveFromRoot();
		Old.Reset();
		for (const TObjectPtr<UAnimSequence>& S : BatchRoots[PackBatch % 2]) if (S) S->AddToRoot();
	}
	{
		// the catches' measured hands-on-the-ball moments against the index's marks (CatchContactT)
		int32 N = 0, Moved = 0, FarOut = 0;
		double Shift = 0.0, HandZ = 0.0, HandOut = 0.0;
		for (const TArray<FPackClip>* L : {&PackCatchStride, &PackCatchHigh, &PackCatchLow, &PackCatchOverShoulder, &PackCatchSideline, &PackCatchStand, &PackCatchComeback, &PackCatchSpectacular, &PackCatchPitch, &PackCatchDrops, &PackCatchMiss})
			for (const FPackClip& C : *L)
				if (C.Contact >= 0.f)
				{
					const float D = C.Contact - (C.Start + 4.f / 30.f);
					++N;
					Shift += FMath::Abs(D);
					if (FMath::Abs(D) > 0.1f) ++Moved;
					HandZ += C.ContactHand.Z;
					static const bool bListContacts = FParse::Param(FCommandLine::Get(), TEXT("TagHlFull"));
					static TSet<const UAnimationAsset*> Listed;
					if (bListContacts && !Listed.Contains(C.Anim.Get()))
					{
						Listed.Add(C.Anim.Get());
						UE_LOG(LogTemp, Display, TEXT("TAG contact %s: %.2f s (mark %.2f, len %.2f), hand %.0f up %.0f out (%.0f, %.0f)"), *C.Name, C.Contact, C.Start + 4.f / 30.f,
							C.Anim ? C.Anim->GetPlayLength() : 0.f, C.ContactHand.Z, C.ContactHand.Size2D(), C.ContactHand.X, C.ContactHand.Y);
					}
					HandOut += C.ContactHand.Size2D();
					if (C.ContactHand.Size2D() > 60.0) ++FarOut;
				}
		if (N) UE_LOG(LogTemp, Display, TEXT("TAG: catch contact frames measured on %d captures: %d more than 0.1 s off the index mark, mean shift %.3f s; hands then %.0f cm up, %.0f cm out (%d over 60 cm)"),
			N, Moved, Shift / N, HandZ / N, HandOut / N, FarOut);
	}
	// (once: what every animation in memory costs, by tree and folder - the library's share of the game's memory)
	static bool bCensus = false;
	if (!bCensus)
	{
		bCensus = true;
		TMap<FString, TPair<int32, double>> By;
		for (TObjectIterator<UAnimSequence> It; It; ++It)
		{
			const FString P = It->GetPathName();
			int32 Cut = 0;
			for (int32 k = 0, Slashes = 0; k < P.Len(); ++k)
				if (P[k] == TCHAR('/') && ++Slashes == 5) { Cut = k; break; }
			const FString Key = Cut > 0 ? P.Left(Cut) : P.Left(24);
			double Bytes = It->GetApproxCompressedSize();
#if WITH_EDITOR
			Bytes += It->GetApproxRawSize();
#endif
			TPair<int32, double>& V = By.FindOrAdd(Key);
			++V.Key;
			V.Value += Bytes / (1024.0 * 1024.0);
		}
		By.ValueSort([](const TPair<int32, double>& L, const TPair<int32, double>& R) { return L.Value > R.Value; });
		int32 Shown = 0;
		for (const auto& KV : By)
			if (Shown++ < 14) UE_LOG(LogTemp, Display, TEXT("TAG: anim census %s: %d sequences, %.0f MB"), *KV.Key, KV.Value.Key, KV.Value.Value);
	}
	++PackBatch;
	bPackDrawn = true;
	PendingFamilies.Reset();
	PendingTimed.Reset();
	PendingPairs.Reset();
	PendingGangs.Reset();
	PackHandle.Reset();
	PackQueue.Reset();
	bPackLoading = false;
	PackLoadBudget(false);
	PackLibraryCount = PackCelebrations.Num() + PackPostPlayIdles.Num() + PackGetUpsFaceDown.Num() + PackGetUpsFaceUp.Num() + PackInjuries.Num();
	for (const auto& KV : PackStances) PackLibraryCount += KV.Value.Num();
	UE_LOG(LogTemp, Display, TEXT("TAG: pack library tackle pairs: drive %d over %d behind %d side %d / %d dive %d, gang tackles %d"),
		PackPairs[0].Num(), PackPairs[1].Num(), PackPairs[2].Num(), PackPairs[3].Num(), PackPairs[4].Num(), PackPairs[5].Num(), PackGangs.Num());
	UE_LOG(LogTemp, Display, TEXT("TAG: pack library timed families: %d captures (throws %d/%d/%d/%d/%d, kicks %d/%d/%d, drops %d/%d, catches %d/%d/%d/%d/%d/%d/%d/%d, tackled %d/%d/%d, tacklers %d, whiffs %d, stumbles %d, jukes %d/%d, spins %d/%d, trucks %d, hurdles %d, stiff arms %d/%d, rush wins %d/%d, beaten %d/%d, pancakes %d, get-offs %d; index %d)"),
		PackTimedCount, PackThrowsSet.Num(), PackThrowsQuick.Num(), PackThrowsDeep.Num(), PackThrowsRollR.Num(), PackThrowsRollL.Num(), PackKickoffs.Num(), PackFieldGoals.Num(), PackPunts.Num(),
		PackDropsSG.Num(), PackDropsUC.Num(), PackCatchStride.Num(), PackCatchHigh.Num(), PackCatchLow.Num(), PackCatchOverShoulder.Num(), PackCatchSideline.Num(), PackCatchStand.Num(), PackCatchComeback.Num(), PackCatchDive.Num() * 100 + PackCatchSpectacular.Num(),
		PackTackledFront.Num(), PackTackledBehind.Num(), PackTackledSide.Num(), PackTacklers.Num(), PackWhiffs.Num(), PackStumbles.Num(), PackJukesL.Num(), PackJukesR.Num(), PackSpinsL.Num(), PackSpinsR.Num(),
		PackTrucks.Num(), PackHurdles.Num(), PackStiffArmsL.Num(), PackStiffArmsR.Num(), PackRushWinsL.Num(), PackRushWinsR.Num(), PackBeatenL.Num(), PackBeatenR.Num(), PackPancakes.Num(), PackGetOffs.Num(), PackIndex.Num());
	UE_LOG(LogTemp, Display, TEXT("TAG: pack library contact reactions: %d bumps and jams, %d carrier stumbles (AAthlete::ReadContacts)"), PackBumps.Num(), PackStumbles.Num());
	const FPlatformMemoryStats Mem = FPlatformMemory::GetStats();
	UE_LOG(LogTemp, Display, TEXT("TAG: pack library in play: %d celebrations, %d post-play idles, %d / %d get-ups, %d injuries, %d breakdowns, %d stances (batch %d, %d clips rooted, %.0f MB used)"),
		PackCelebrations.Num(), PackPostPlayIdles.Num(), PackGetUpsFaceDown.Num(), PackGetUpsFaceUp.Num(), PackInjuries.Num(), Breakdowns.Num(), PackLibraryCount - PackCelebrations.Num() - PackPostPlayIdles.Num() - PackGetUpsFaceDown.Num() - PackGetUpsFaceUp.Num() - PackInjuries.Num(),
		PackBatch - 1, BatchRoots[(PackBatch + 1) % 2].Num(), Mem.UsedPhysical / (1024.0 * 1024.0));
}

void FAthleteAssets::LoadMotionMatching()
{
	// every database FinishMotionMatching may ask for, the ones on disk: requested together and loaded behind the game
	// (in place they held the launch for 8.8 s; MotionMatchReady keeps the blend spaces on until they are in)
	static const bool bSyncMM = FParse::Param(FCommandLine::Get(), TEXT("TagMMSync")); // A/B: load in place, as before
	if (bSyncMM) { bMMLoading = true; FinishMotionMatching(true); return; }
	const FString MMDir = AnimRoot + TEXT("/MM/");
	TArray<FString> Names = {TEXT("Stand_Idles"), TEXT("Crouch_Loops"), TEXT("Crouch_Idles"), TEXT("Crouch_Starts"), TEXT("Crouch_Walk_Pivots"), TEXT("Crouch_Walk_Stops")};
	for (int32 v = 1; v <= 3; ++v) Names.Add(FString::Printf(TEXT("Stand_Idles_S%d"), v));
	for (const TCHAR* GaitName : {TEXT("Walk"), TEXT("Run"), TEXT("Sprint")})
	{
		Names.Add(FString::Printf(TEXT("%s_Loops"), GaitName));
		Names.Add(FString::Printf(TEXT("BC_%s_Loops"), GaitName));
		for (const TCHAR* Part : {TEXT("Starts"), TEXT("Pivots"), TEXT("SpinTransition"), TEXT("Stops")})
			Names.Add(FString::Printf(TEXT("Stand_%s_%s"), GaitName, Part));
		for (int32 v = 1; v <= 6; ++v) Names.Add(FString::Printf(TEXT("%s_Loops_S%d"), GaitName, v));
		for (int32 v = 1; v <= 3; ++v) Names.Add(FString::Printf(TEXT("Stand_%s_Starts_S%d"), GaitName, v));
		// locomotion by body class and the tired gaits (Tools/Art/mm_style_sets_hero.py; FAthleteAssets::MMMoveC): only when
		// asked for (-TagStyleSets: off by default, see DriveMotionMatching) or for the stars alone (the signature, on unless
		// -TagNoSigClassSets / -TagNoSignature) - ~120 more indexes (25 Nov: loaded and indexed no slower, DDC warm)
		if (!FAthleteAssets::ClassSetsLoad()) continue;
		for (int32 v = 1; v <= 6; ++v)
			for (const TCHAR* Cls : {TEXT("Big"), TEXT("Med"), TEXT("Agile")})
			{
				Names.Add(FString::Printf(TEXT("%s_Loops_S%d_%s"), GaitName, v, Cls));
				Names.Add(FString::Printf(TEXT("%s_Loops_S%d_%s_Off"), GaitName, v, Cls));
			}
		Names.Add(FString::Printf(TEXT("%s_Loops_Fatigued"), GaitName));
		for (const TCHAR* Part : {TEXT("Starts"), TEXT("Starts_S1"), TEXT("Starts_S2"), TEXT("Starts_S3"), TEXT("Pivots"), TEXT("SpinTransition")})
			for (const TCHAR* Cls : {TEXT("Big"), TEXT("Med"), TEXT("Agile")})
			{
				Names.Add(FString::Printf(TEXT("Stand_%s_%s_%s"), GaitName, Part, Cls));
				Names.Add(FString::Printf(TEXT("Stand_%s_%s_%s_Off"), GaitName, Part, Cls));
			}
	}
	TArray<FSoftObjectPath> Wanted;
	for (const FString& N : Names)
		if (FPackageName::DoesPackageExist(MMDir + TEXT("PSD_TAG_") + N))
			Wanted.Add(FSoftObjectPath(FString::Printf(TEXT("%sPSD_TAG_%s.PSD_TAG_%s"), *MMDir, *N, *N)));
	bMMLoading = true;
	MMLoadT0 = FPlatformTime::Seconds();
	// (without the standing idles there is no motion matching: FinishMotionMatching says so now, as the load in place did)
	if (!FPackageName::DoesPackageExist(MMDir + TEXT("PSD_TAG_Stand_Idles")) || Wanted.Num() == 0) { FinishMotionMatching(true); return; }
	// the bodies set up from here on take the matching instance (AAthlete::Setup); the search waits for the databases
	bMotionMatch = true;
	UE_LOG(LogTemp, Display, TEXT("TAG: motion matching loading behind the game (%d databases)"), Wanted.Num());
	MMHandle = MMStreamer.RequestAsyncLoad(Wanted, FStreamableDelegate::CreateLambda([this] { FinishMotionMatching(false); }));
	if (!MMHandle.IsValid()) FinishMotionMatching(true);
}

void FAthleteAssets::WaitMotionMatching()
{
	if (!bMMLoading) return;
	if (MMHandle.IsValid()) MMHandle->WaitUntilComplete();
	FinishMotionMatching(false); // (no-op when the request's own callback has run)
}

void FAthleteAssets::FinishMotionMatching(bool bLoadSync)
{
	if (!bMMLoading) return; // (once: the request's callback, or the load in place)
	bMMLoading = false;
	// Epic's Game Animation Sample motion matching data (free, UEFN mannequin), Dense variant: every database is
	// searched against the same normalization set, so costs compare across databases
	// every set prefers its TAG copy (Tools/Art/mm_build_dbs.py: the sample's clips plus the pack's starts, stops,
	// pivots and idles with root motion, mocap_map.LOCO_DB), else the sample's
	// the TAG databases only (the pack's clips, Tools/Art/mm_build_dbs.py); without them motion matching is off and the
	// blend spaces (also the pack's) drive the body
	const FString MM = AnimRoot + TEXT("/MM/");
	// (loaded by LoadMotionMatching's request: found here and rooted, as LoadAsset roots; bLoadSync loads in place)
	auto Db = [&MM, bLoadSync](const FString& N) -> UPoseSearchDatabase*
	{
		const FString DbPath = FString::Printf(TEXT("%sPSD_TAG_%s.PSD_TAG_%s"), *MM, *N, *N);
		if (bLoadSync) return LoadAsset<UPoseSearchDatabase>(*DbPath, false);
		UPoseSearchDatabase* Found = Cast<UPoseSearchDatabase>(FSoftObjectPath(DbPath).ResolveObject());
		if (Found) Found->AddToRoot();
		return Found;
	};
	UPoseSearchDatabase* Idles = Db(TEXT("Stand_Idles"));
	// (the turn-in-place database is not searched, see below: it is not loaded any more either)
	UPoseSearchDatabase* Turn = nullptr;
	static const TCHAR* Gait[3] = {TEXT("Walk"), TEXT("Run"), TEXT("Sprint")};
	bool bOk = Idles != nullptr;
	bMMStyle = false;
	TArray<UPoseSearchDatabase*> All;
	for (int32 g = 0; g < 3 && bOk; ++g)
	{
		MMMove[g].Reset();
		MMStart[g].Reset();
		MMPivot[g].Reset();
		MMStop[g].Reset();
		// loops: TAG's football copies when built (Tools/Art/mm_build_dbs.py: sprint without the acceleration
		// transitions + curve loops, run + arcs), else the sample's
		// the TAG copies carry the football locomotion from the mocap pack (Tools/Art/mm_build_dbs.py)
		UPoseSearchDatabase* Loops = Db(FString::Printf(TEXT("%s_Loops"), Gait[g]));
		if (UPoseSearchDatabase* X = Loops) { MMMove[g].Add(X); MMStart[g].Add(X); MMPivot[g].Add(X); }
		if (UPoseSearchDatabase* X = Db(FString::Printf(TEXT("Stand_%s_Starts"), Gait[g]))) MMStart[g].Add(X);
		for (const TCHAR* K : {TEXT("Pivots"), TEXT("SpinTransition")})
			if (UPoseSearchDatabase* X = Db(FString::Printf(TEXT("Stand_%s_%s"), Gait[g], K))) MMPivot[g].Add(X);
		if (UPoseSearchDatabase* X = Db(FString::Printf(TEXT("Stand_%s_Stops"), Gait[g]))) MMStop[g].Add(X);
		MMStop[g].Add(Idles);
		// (no turn-in-place: standing players re-face through the actor's rotation; with the root offset, turn clips
		// fed back on themselves and the search flipped between left and right turns)
		(void)Turn;
		// the ball carrier's own loops (Madden's MG_BC_* captures): a man with the ball ran on the empty-handed loops with a
		// procedural tuck over them, and the ball read as fused to his hand (Fred, 16 Nov)
		MMBallMove[g].Reset();
		MMBallPivot[g].Reset();
		MMBallStart[g].Reset();
		if (UPoseSearchDatabase* BL = Db(FString::Printf(TEXT("BC_%s_Loops"), Gait[g])))
		{
			MMBallMove[g] = {BL};
			MMBallPivot[g] = MMPivot[g];
			for (UPoseSearchDatabase*& X : MMBallPivot[g]) if (X == Loops) X = BL;
			MMBallStart[g] = MMStart[g];
			for (UPoseSearchDatabase*& X : MMBallStart[g]) if (X == Loops) X = BL;
			All.AddUnique(BL);
		}
		bOk = MMMove[g].Num() >= 1 && MMStart[g].Num() >= 2 && MMPivot[g].Num() >= 2 && MMStop[g].Num() >= 2;
		for (UPoseSearchDatabase* X : MMStart[g]) All.AddUnique(X);
		for (UPoseSearchDatabase* X : MMPivot[g]) All.AddUnique(X);
		for (UPoseSearchDatabase* X : MMStop[g]) All.AddUnique(X);
		for (int32 v = 0; v < 6 && bOk; ++v)
		{
			// (three sets that share no capture where a direction has three or more: S1, S2, S3; the whole list only
			// where a set is missing)
			// (the walk has six: a man walking back to the huddle searched one of three sets and a third of the walkers
			// fell on the same best capture - 4+ men in step on one loop, wk1; S4-S6 missing: S1-S3 again)
			int32 SetNo = v + 1; // (the style set LV is: the body-class split below is of the same one)
			UPoseSearchDatabase* LV = Db(FString::Printf(TEXT("%s_Loops_S%d"), Gait[g], SetNo));
			if (!LV && v >= 3) { SetNo = v - 2; LV = Db(FString::Printf(TEXT("%s_Loops_S%d"), Gait[g], SetNo)); }
			if (!LV) { LV = Loops; SetNo = 0; }
			auto Swap = [Loops, LV](const TArray<UPoseSearchDatabase*>& In) { TArray<UPoseSearchDatabase*> O = In; for (UPoseSearchDatabase*& X : O) if (X == Loops) X = LV; return O; };
			MMMoveV[g][v] = Swap(MMMove[g]);
			MMStartV[g][v] = Swap(MMStart[g]);
			// (and the starts a third each: at the snap every man starting to run searched the same few, Start_Back /
			// Start_Fwd on four or more men at once - Tools/Art/mm_start_sets_hero.py)
			if (UPoseSearchDatabase* SharedStarts = Db(FString::Printf(TEXT("Stand_%s_Starts"), Gait[g])))
				if (UPoseSearchDatabase* SV = Db(FString::Printf(TEXT("Stand_%s_Starts_S%d"), Gait[g], v % 3 + 1)))
				{
					for (UPoseSearchDatabase*& X : MMStartV[g][v]) if (X == SharedStarts) X = SV;
					All.AddUnique(SV);
				}
			MMPivotV[g][v] = Swap(MMPivot[g]);
			All.AddUnique(LV);
			// (one stand-idle database for everyone: every man standing still searched the same idles and one capture won -
			// Idle_Neutral2 on four or more men in a fifth of post-play and pre-snap frames, p80. A third each, by id)
			MMStopV[g][v] = MMStop[g];
			if (UPoseSearchDatabase* IV = Db(FString::Printf(TEXT("Stand_Idles_S%d"), v % 3 + 1)))
			{
				for (UPoseSearchDatabase*& X : MMStopV[g][v]) if (X == Idles) X = IV;
				All.AddUnique(IV);
			}
			// by body class: the set's loops as his class's own (with the general captures) and the other classes' at a cost
			// (Tools/Art/mm_style_sets_hero.py), in place of the set's mixed loops
			static const TCHAR* const ClassName[3] = {TEXT("Big"), TEXT("Med"), TEXT("Agile")};
			for (int32 c = 0; c < 3; ++c)
			{
				MMMoveC[g][v][c].Reset();
				MMStartC[g][v][c].Reset();
				MMPivotC[g][v][c].Reset();
				if (SetNo <= 0 || !ClassSetsLoad()) continue; // (not loaded unless asked for: LoadMotionMatching)
				UPoseSearchDatabase* Own = Db(FString::Printf(TEXT("%s_Loops_S%d_%s"), Gait[g], SetNo, ClassName[c]));
				UPoseSearchDatabase* Other = Db(FString::Printf(TEXT("%s_Loops_S%d_%s_Off"), Gait[g], SetNo, ClassName[c]));
				// (an empty database is never searched: its index fails, and a failed index turns motion matching off)
				if (Other && Other->GetNumAnimationAssets() == 0) Other = nullptr;
				if (!Own || Own->GetNumAnimationAssets() == 0) continue;
				// (and every start / pivot set that has its own split, PSD_TAG_Stand_<Gait>_<Part>_<Class>[_Off], in place of it:
				// the loops alone left a lineman's start out of his stance on Loco_Start_Agile)
				auto Split = [LV, Own, Other, &Db, &All, c](const TArray<UPoseSearchDatabase*>& From)
				{
					TArray<UPoseSearchDatabase*> O;
					for (UPoseSearchDatabase* X : From)
					{
						if (X == LV)
						{
							O.Add(Own);
							if (Other) O.Add(Other);
							continue;
						}
						const FString Short = X->GetName().RightChop(8); // ("PSD_TAG_")
						UPoseSearchDatabase* XOwn = Short.StartsWith(TEXT("Stand_")) ? Db(FString::Printf(TEXT("%s_%s"), *Short, ClassName[c])) : nullptr;
						if (!XOwn || XOwn->GetNumAnimationAssets() == 0) { O.Add(X); continue; }
						O.Add(XOwn);
						All.AddUnique(XOwn);
						if (UPoseSearchDatabase* XOff = Db(FString::Printf(TEXT("%s_%s_Off"), *Short, ClassName[c])); XOff && XOff->GetNumAnimationAssets() > 0)
						{
							O.Add(XOff);
							All.AddUnique(XOff);
						}
					}
					return O;
				};
				MMMoveC[g][v][c] = Split(MMMoveV[g][v]);
				MMStartC[g][v][c] = Split(MMStartV[g][v]);
				MMPivotC[g][v][c] = Split(MMPivotV[g][v]);
				All.AddUnique(Own);
				if (Other) All.AddUnique(Other);
				bMMStyle = true;
			}
		}
		MMFatigued[g] = ClassSetsLoad() ? Db(FString::Printf(TEXT("%s_Loops_Fatigued"), Gait[g])) : nullptr;
		if (MMFatigued[g] && MMFatigued[g]->GetNumAnimationAssets() == 0) MMFatigued[g] = nullptr;
		if (MMFatigued[g]) All.AddUnique(MMFatigued[g]);
	}
	// crouched footwork: the sample's crouch walk (~1.5-2 m/s) plus, with the TAG database, the pack's kick slides,
	// shuffles and crouched runs (to 4.4 m/s)
	bMMPack = bOk && FPackageName::DoesPackageExist(MM + TEXT("PSD_TAG_Crouch_Loops"));
	if (bOk)
	{
		for (TArray<UPoseSearchDatabase*>& C : MMCrouch) C.Reset();
		UPoseSearchDatabase* CLoops = Db(TEXT("Crouch_Loops"));
		UPoseSearchDatabase* CIdles = Db(TEXT("Crouch_Idles"));
		if (CLoops && CIdles)
		{
			MMCrouch[0] = {CLoops};
			MMCrouch[1] = {CLoops};
			MMCrouch[2] = {CLoops};
			// crouch starts: with the TAG databases the pack's own (PSD_TAG_Crouch_Starts: a lineman's first steps out of
			// his crouch, forward, sideways and back); the sample's generic walk starts only without them (they kept
			// playing for their full 2 s against the lineman's kick slide, -TagMMTrace)
			if (UPoseSearchDatabase* X = Db(TEXT("Crouch_Starts")))
				MMCrouch[1].Add(X);
			if (UPoseSearchDatabase* X = Db(TEXT("Crouch_Walk_Pivots"))) MMCrouch[2].Add(X);
			if (UPoseSearchDatabase* X = Db(TEXT("Crouch_Walk_Stops"))) MMCrouch[3].Add(X);
			MMCrouch[3].Add(CIdles);
			for (const TArray<UPoseSearchDatabase*>& C : MMCrouch) for (UPoseSearchDatabase* X : C) All.AddUnique(X);
		}
	}
	MMAll = All;
	bMotionMatch = bOk;
#if WITH_EDITOR
	// every entry must be on the source mesh's skeleton: a clip of the other tree plays through skeleton remapping
	// (bent, sunk bodies at a third of the frame rate: the first hero databases still held the UEFN clips, 12 Nov)
	if (bOk && Mesh)
	{
		int32 Foreign = 0;
		FString First;
		for (UPoseSearchDatabase* X : All)
			for (int32 i = 0; i < X->GetNumAnimationAssets(); ++i)
				if (const UAnimationAsset* An = Cast<UAnimationAsset>(X->GetAnimationAsset(i)))
					if (An->GetSkeleton() != Mesh->GetSkeleton())
					{
						if (!Foreign++) First = FString::Printf(TEXT("%s in %s"), *An->GetPathName(), *X->GetName());
					}
		if (Foreign) UE_LOG(LogTemp, Error, TEXT("TAG: %d motion matching entries are on another skeleton than %s (first: %s)"), Foreign, *GetNameSafe(Mesh->GetSkeleton()), *First);
	}
#endif
	// the continuing pose's cost bias (a runtime value, not part of the search index): the pack has several clips of
	// each gait from different men, and at the sample's -0.01 the search hopped between them every few tenths of a
	// second (-TagMoveTest: 17 clip changes in 27 samples of a sprint route), each 0.3 s blend dragging the planted
	// foot; at -0.15 (search costs run 0.05-0.4) the sprint held its clip and the route's slide fell by a third.
	// -TagMMCont=<bias> to try others.
	{
		static float Cont = FParse::Value(FCommandLine::Get(), TEXT("TagMMCont="), Cont) ? Cont : -0.3f; // (-0.15 until 12 Nov: A/B -0.3 held clips longer, hands steadier)
		if (bOk) for (UPoseSearchDatabase* X : All) X->ContinuingPoseCostBias = Cont;
	}
	UE_LOG(LogTemp, Display, TEXT("TAG: motion matching %s (%d databases; body-class sets %s, tired gaits %d/%d/%d)"), bMotionMatch ? TEXT("enabled") : TEXT("unavailable"), All.Num(),
		bMMStyle ? (StyleSetsOn() ? TEXT("on (-TagStyleSets)") : TEXT("the stars' only (signature)")) : StyleSetsOn() ? TEXT("not built") : TEXT("off (opt in: -TagStyleSets)"),
		MMFatigued[0] ? 1 : 0, MMFatigued[1] ? 1 : 0, MMFatigued[2] ? 1 : 0);
	if (!bLoadSync) UE_LOG(LogTemp, Display, TEXT("TAG: motion matching databases in %.1f s behind the game"), FPlatformTime::Seconds() - MMLoadT0);
}

bool FAthleteAssets::MotionMatchReady()
{
	if (!bMotionMatch || bMMLoading) return false; // (still loading: the blend spaces drive, as while the indexes build)
	if (bMMReady) return true;
#if WITH_EDITOR
	// uncooked runs build the search indexes through the DDC in the background (deferred until their animations have
	// loaded; minutes the first time, cached after that). Locomotion stays on the blend space until all are built.
	if (MMCheckedFrame == GFrameCounter) return false;
	MMCheckedFrame = GFrameCounter;
	using namespace UE::PoseSearch;
	int32 Done = 0;
	for (UPoseSearchDatabase* X : MMAll)
	{
		const EAsyncBuildIndexResult R = FAsyncPoseSearchDatabasesManagement::RequestAsyncBuildIndex(X, ERequestAsyncBuildFlag::ContinueRequest);
		if (R == EAsyncBuildIndexResult::Failed)
		{
			UE_LOG(LogTemp, Warning, TEXT("TAG: motion matching index failed for %s; staying on blend spaces"), *X->GetName());
			bMotionMatch = false;
			return false;
		}
		Done += R == EAsyncBuildIndexResult::Success;
	}
	if (Done < MMAll.Num()) return false;
#endif
	bMMReady = true;
	UE_LOG(LogTemp, Display, TEXT("TAG: motion matching ready (%d databases indexed, %.1f s after start)"), MMAll.Num(), FPlatformTime::Seconds() - GStartTime);
	return true;
}

bool FAthleteAssets::LoadHero()
{
	FString Text;
	const FString File = FPaths::ProjectContentDir() / TEXT("TAG/Hero/hero_catalog.json");
	if (!FFileHelper::LoadFileToString(Text, *File)) return false;
	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid()) return false;
	HeroItems.Reset();
	const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
	if (Root->TryGetArrayField(TEXT("items"), Items))
		for (const TSharedPtr<FJsonValue>& V : *Items)
		{
			const TSharedPtr<FJsonObject> O = V.IsValid() ? V->AsObject() : nullptr;
			if (!O.IsValid()) continue;
			FHeroItem I;
			I.Kind = O->GetStringField(TEXT("kind"));
			I.Name = O->GetStringField(TEXT("name"));
			I.Path = O->GetStringField(TEXT("path"));
			O->TryGetStringField(TEXT("build"), I.Build);
			O->TryGetStringField(TEXT("style"), I.Style);
			O->TryGetStringField(TEXT("top"), I.Top);
			O->TryGetStringField(TEXT("shell"), I.Shell);
			O->TryGetNumberField(TEXT("tone"), I.Tone);
			O->TryGetNumberField(TEXT("cells"), I.Cells);
			O->TryGetBoolField(TEXT("hat"), I.bHat);
			O->TryGetStringField(TEXT("rig"), I.Rig);
			O->TryGetStringField(TEXT("weather"), I.Weather);
			O->TryGetNumberField(TEXT("height"), I.Height);
			O->TryGetNumberField(TEXT("far"), I.Far);
			O->TryGetBoolField(TEXT("nohead"), I.bNoHead);
			if (I.Rig.IsEmpty()) I.Rig = TEXT("hero");
			I.Tone = FMath::Clamp(I.Tone, 1, 8);
			HeroItems.Add(MoveTemp(I));
		}
	auto Textures = [&Root](const TCHAR* Field, TArray<TObjectPtr<UTexture>>& Out)
	{
		const TArray<TSharedPtr<FJsonValue>>* L = nullptr;
		if (Root->TryGetArrayField(Field, L))
			for (const TSharedPtr<FJsonValue>& V : *L)
				Out.Add(LoadAsset<UTexture>(*V->AsString(), false));
	};
	Textures(TEXT("skin_arm"), HeroSkinArm);
	Textures(TEXT("skin_arm_rsm"), HeroSkinArmRSM);
	Textures(TEXT("skin_legs"), HeroSkinLegs);
	Textures(TEXT("eyes"), HeroEyes);
	const TSharedPtr<FJsonObject>* Masks = nullptr;
	if (Root->TryGetObjectField(TEXT("masks"), Masks))
		for (TPair<const TCHAR*, TArray<TObjectPtr<UTexture>>*> M : {TPair<const TCHAR*, TArray<TObjectPtr<UTexture>>*>(TEXT("Jersey"), &HeroJerseyMasks),
			TPair<const TCHAR*, TArray<TObjectPtr<UTexture>>*>(TEXT("Pants"), &HeroPantsMasks), TPair<const TCHAR*, TArray<TObjectPtr<UTexture>>*>(TEXT("Helmet"), &HeroHelmetMasks)})
		{
			const TArray<TSharedPtr<FJsonValue>>* L = nullptr;
			if ((*Masks)->TryGetArrayField(M.Key, L))
				for (const TSharedPtr<FJsonValue>& V : *L)
					if (UTexture* T = LoadAsset<UTexture>(*V->AsString(), false)) M.Value->Add(T);
		}
	// the UEFN tree reaches the pack bodies through these; the native tree (bNativeAnim) copies the hero rig's pose
	if (!bNativeAnim)
	{
		HeroRetargeter = LoadAsset<UIKRetargeter>(TEXT("/Game/TAG/Hero/Rig/RTG_TAG_UEFN_to_Hero.RTG_TAG_UEFN_to_Hero"), false);
		CrowdRetargeter = LoadAsset<UIKRetargeter>(TEXT("/Game/TAG/Hero/Rig/RTG_TAG_UEFN_to_Crowd.RTG_TAG_UEFN_to_Crowd"), false);
	}
	const bool bOk = (bNativeAnim || HeroRetargeter) && HeroOf(TEXT("Kit")).Num() && HeroOf(TEXT("Head")).Num() && HeroOf(TEXT("Helmet")).Num();
	if (const UPhysicsAsset* PA = LoadObject<UPhysicsAsset>(nullptr, TEXT("/Game/TAG/Hero/Rig/SKM_TAG_HeroRig_PhysicsAsset.SKM_TAG_HeroRig_PhysicsAsset"), nullptr, LOAD_NoWarn | LOAD_Quiet))
	{
		FString Bones;
		for (const USkeletalBodySetup* B : PA->SkeletalBodySetups)
			if (B) Bones += B->BoneName.ToString() + TEXT(" ");
		UE_LOG(LogTemp, Display, TEXT("TAG: model pack ragdoll %d bodies, %d constraints: %s"), PA->SkeletalBodySetups.Num(), PA->ConstraintSetup.Num(), *Bones);
	}
	UE_LOG(LogTemp, Display, TEXT("TAG: model pack catalog %d items: kits %d, heads %d, helmets %d, coaches %d+%d, officials %d, crew %d, fans %d"),
		HeroItems.Num(), HeroOf(TEXT("Kit")).Num(), HeroOf(TEXT("Head")).Num(), HeroOf(TEXT("Helmet")).Num(), HeroOf(TEXT("Coach")).Num(),
		HeroOf(TEXT("CoachHead")).Num(), HeroOf(TEXT("Ref")).Num(), HeroOf(TEXT("Crew")).Num(), HeroOf(TEXT("Fan")).Num());
	return bOk;
}

UIKRetargeter* FAthleteAssets::RetargeterFor(const FString& Rig)
{
	if (bNativeAnim)
	{
		// the rigs on the hero rig's bind pose (hero, male, side player; the crowd rig is a 30-bone subset of it) copy
		// its pose bone for bone (nullptr); the female and child rigs are built differently (up to 14 cm) and retarget
		// from it (Tools/Art/hero_retarget.py, TAG_HERO_SOURCE=hero)
		static const TMap<FString, FString> Own = {{TEXT("female"), TEXT("Female")}, {TEXT("child"), TEXT("Child")}};
		const FString* T = Own.Find(Rig);
		if (!T) return nullptr;
		if (const TObjectPtr<UIKRetargeter>* R = HeroRetargeters.Find(Rig)) return *R;
		UIKRetargeter* R = LoadAsset<UIKRetargeter>(*FString::Printf(TEXT("/Game/TAG/Hero/Rig/RTG_TAG_Hero_to_%s.RTG_TAG_Hero_to_%s"), **T, **T), false);
		HeroRetargeters.Add(Rig, R);
		return R;
	}
	if (Rig == TEXT("hero") || Rig.IsEmpty()) return HeroRetargeter;
	if (Rig == TEXT("crowd")) return CrowdRetargeter;
	if (const TObjectPtr<UIKRetargeter>* R = HeroRetargeters.Find(Rig)) return *R;
	static const TMap<FString, FString> Tags = {{TEXT("male"), TEXT("Male")}, {TEXT("female"), TEXT("Female")}, {TEXT("child"), TEXT("Child")},
		{TEXT("sideplayer"), TEXT("SidePlayer")}};
	const FString* T = Tags.Find(Rig);
	UIKRetargeter* R = T ? LoadAsset<UIKRetargeter>(*FString::Printf(TEXT("/Game/TAG/Hero/Rig/RTG_TAG_UEFN_to_%s.RTG_TAG_UEFN_to_%s"), **T, **T), false) : nullptr;
	HeroRetargeters.Add(Rig, R);
	return R ? R : HeroRetargeter.Get();
}

UAnimationAsset* FAthleteAssets::HeroClip(const FString& Rig, const TCHAR* Clip)
{
	static const TMap<FString, FString> Prefix = {{TEXT("hero"), TEXT("Hero")}, {TEXT("crowd"), TEXT("Fan")}, {TEXT("male"), TEXT("Male")},
		{TEXT("female"), TEXT("Female")}, {TEXT("child"), TEXT("Child")}, {TEXT("sideplayer"), TEXT("SidePlayer")}};
	const FString* P = Prefix.Find(Rig.IsEmpty() ? FString(TEXT("hero")) : Rig);
	if (!P) return nullptr;
	const FString Key = *P + TEXT("_") + Clip;
	if (const TObjectPtr<UAnimationAsset>* A = HeroClips.Find(Key)) return *A;
	UAnimationAsset* A = LoadAsset<UAnimationAsset>(*FString::Printf(TEXT("/Game/TAG/Hero/Crowd/Anims/A_%s.A_%s"), *Key, *Key), false);
	HeroClips.Add(Key, A);
	return A;
}

USkeletalMesh* FAthleteAssets::HeroMesh(int32 Index)
{
	if (!HeroItems.IsValidIndex(Index)) return nullptr;
	FHeroItem& I = HeroItems[Index];
	if (!I.Mesh) I.Mesh = LoadAsset<USkeletalMesh>(*I.Path);
	return I.Mesh;
}

TArray<int32> FAthleteAssets::HeroOf(const TCHAR* Kind, TFunctionRef<bool(const FHeroItem&)> Pred) const
{
	TArray<int32> Out;
	for (int32 i = 0; i < HeroItems.Num(); ++i)
		if (HeroItems[i].Kind == Kind && Pred(HeroItems[i])) Out.Add(i);
	return Out;
}

int32 FAthleteAssets::ArchetypeFor(int32 PosIndex)
{
	const FAthleteAssets& A = Get();
	switch (static_cast<tag::Pos>(PosIndex))
	{
	case tag::Pos::OT: case tag::Pos::OG: case tag::Pos::C:
		return 0;
	case tag::Pos::DE: case tag::Pos::DT:
		return A.MH[3].Body ? 3 : 0;
	case tag::Pos::QB:
		return A.MH[4].Body ? 4 : 2;
	case tag::Pos::K: case tag::Pos::P:
		return A.MH[4].Body ? 4 : 1;
	case tag::Pos::TE: case tag::Pos::LB: case tag::Pos::FB:
		return 2;
	default:
		return 1;
	}
}

/** Reference-pose (bind) position of a bone in mesh space. */
static FVector RefBonePos(const FReferenceSkeleton& R, const TCHAR* Bone)
{
	int32 I = R.FindBoneIndex(FName(Bone));
	FTransform T = FTransform::Identity;
	const TArray<FTransform>& L = R.GetRefBonePose();
	while (I != INDEX_NONE)
	{
		T = T * L[I];
		I = R.GetParentIndex(I);
	}
	return T.GetLocation();
}

UMaterialInstanceDynamic* TagColorMat(UObject* Outer, const FLinearColor& C, float Roughness)
{
	FAthleteAssets& A = FAthleteAssets::Get();
	A.Load();
	UMaterialInstanceDynamic* M = UMaterialInstanceDynamic::Create(A.ShapeMat, Outer);
	M->SetVectorParameterValue(TEXT("Color"), C);
	M->SetScalarParameterValue(TEXT("Roughness"), Roughness);
	return M;
}

AAthlete::AAthlete()
{
	PrimaryActorTick.bCanEverTick = false;
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent = Root;
	Body = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("Body"));
	Body->SetupAttachment(Root);
	Body->SetRelativeRotation(FRotator(0, -90, 0)); // mannequins face +Y
	Body->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Body->bCastDynamicShadow = true;
	Body->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;

	Helmet = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Helmet"));
	Facemask = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Facemask"));
	Pads = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Pads"));
	for (UStaticMeshComponent* C : {Helmet.Get(), Facemask.Get(), Pads.Get()})
	{
		C->SetupAttachment(Body);
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}
	BackNumber = CreateDefaultSubobject<UTextRenderComponent>(TEXT("BackNumber"));
	FrontNumber = CreateDefaultSubobject<UTextRenderComponent>(TEXT("FrontNumber"));
	for (UTextRenderComponent* T : {BackNumber.Get(), FrontNumber.Get()})
	{
		T->SetupAttachment(Body);
		T->SetHorizontalAlignment(EHTA_Center);
		T->SetVerticalAlignment(EVRTA_TextCenter);
	}
	Ring = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Ring"));
	Ring->SetupAttachment(Root);
	Ring->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Ring->SetCastShadow(false);
	Ring->SetVisibility(false);
	Label = CreateDefaultSubobject<UTextRenderComponent>(TEXT("Label"));
	Label->SetupAttachment(Root);
	Label->SetHorizontalAlignment(EHTA_Center);
	Label->SetVerticalAlignment(EVRTA_TextCenter);
	Label->SetRelativeLocation(FVector(0, 0, 255));
	Label->SetWorldSize(70.f);
	Label->SetTextRenderColor(FColor(255, 212, 0));
	Label->SetVisibility(false);
}

void AAthlete::TickAfter(AActor* Driver)
{
	if (!Driver) return;
	Body->PrimaryComponentTick.AddPrerequisite(Driver, Driver->PrimaryActorTick);
	if (MHBody) MHBody->PrimaryComponentTick.AddPrerequisite(Driver, Driver->PrimaryActorTick);
}

void AAthlete::Setup(const tag::Player* InPlayer, const FUniform& U)
{
	Player = InPlayer;
	FAthleteAssets& A = FAthleteAssets::Get();
	A.Load();
	// body: scale to height and build (mannequins ~ 180 cm)
	const float HeightCm = static_cast<float>(InPlayer->heightIn * 2.54);
	const float S = HeightCm / 180.f;
	const float Bulk = FMath::Clamp(static_cast<float>(InPlayer->weightLb) / 215.f, 0.9f, 1.35f);
	if (A.Mesh) Body->SetSkeletalMesh(A.Mesh);
	if (A.bMotionMatch)
	{
		// single node playback plus motion matched locomotion (the instance keeps the single node API)
		Body->SetAnimationMode(EAnimationMode::AnimationBlueprint);
		Body->SetAnimInstanceClass(UTagMotionMatchInstance::StaticClass());
	}
	Body->SetRelativeScale3D(FVector(S * FMath::Sqrt(Bulk), S * FMath::Sqrt(Bulk), S));
	BodyRelLoc = Body->GetRelativeLocation();
	BodyRelRot = Body->GetRelativeRotation();
	const int32 Arch = FAthleteAssets::ArchetypeFor(static_cast<int32>(InPlayer->pos));
	// stable per-player style ("signature"): arm slot and timing/height variation (from his own number, SetupSignature;
	// by roster id with -TagNoSignature)
	SetupSignature();
	{
		uint32 H = static_cast<uint32>(FAthleteAssets::SignatureOn() ? static_cast<int32>(SigId) : InPlayer->id) * 2654435761u;
		ArmSlot = static_cast<float>((H >> 8) % 1000) / 500.f - 1.f;
		StyleJitter = static_cast<float>((H >> 18) % 1000) / 500.f - 1.f;
	}
	float Depth = 1.f;
	if (A.bHero || A.bMetaHumans)
	{
		// the mannequin only plays the mocap now; the model pack character (or MetaHuman) is what you see
		Body->SetRelativeScale3D(FVector::OneVector);
		Body->SetForcedLOD(1);
		if (FParse::Param(FCommandLine::Get(), TEXT("TagShowSource")))
		{
			// debug: show the mocap mannequin beside its MetaHuman
			BodyRelLoc = FVector(0, 90, 0);
			Body->SetRelativeLocation(BodyRelLoc);
		}
		else
		{
			Body->SetVisibility(false);
			Body->SetCastShadow(false);
			Body->bComponentUseFixedSkelBounds = true; // never drawn: no bounds pass over its pose each frame
		}
		if (A.bHero)
		{
			SetupHero(U);
		}
		else
		{
			SetupMetaHuman(Arch, U);
			Depth = A.MH[Arch].Depth;
		}
	}
	else
	{
		// uniform: two-tone jersey (primary) / pants (secondary)
		for (int32 i = 0; i < Body->GetNumMaterials(); ++i)
		{
			UMaterialInstanceDynamic* M = A.UniformMat ? UMaterialInstanceDynamic::Create(A.UniformMat, this) : Body->CreateDynamicMaterialInstance(i);
			if (!M) continue;
			if (A.UniformMat) Body->SetMaterial(i, M);
			M->SetVectorParameterValue(TEXT("Primary Color"), U.Jersey);
			M->SetVectorParameterValue(TEXT("Secondary Color"), U.Pants);
			M->SetVectorParameterValue(TEXT("Paint Tint"), i == 0 ? U.Jersey : U.Pants);
		}
	}
	USkeletalMeshComponent* Vis = Visible();
	UMaterialInstanceDynamic* MaskMat = TagColorMat(this, FLinearColor(0.72f, 0.72f, 0.74f), 0.25f);
	// helmet shell + facemask on the head bone (head bone: +X up, +Y forward, Z lateral)
	if (A.HelmetMesh)
	{
		// TAG gear meshes (Tools/Art/gear_build.py), authored in the head bone frame around the shell centre
		const FVector GearLoc(11.f, 1.f, 0.f);
		Helmet->SetStaticMesh(A.HelmetMesh);
		Helmet->AttachToComponent(Vis, FAttachmentTransformRules::SnapToTargetNotIncludingScale, TEXT("head"));
		Helmet->SetRelativeLocationAndRotation(GearLoc, FRotator::ZeroRotator);
		Helmet->SetRelativeScale3D(FVector::OneVector);
		Helmet->SetMaterial(0, TagColorMat(this, U.Helmet, 0.12f));
		Helmet->SetMaterial(1, TagColorMat(this, U.Trim, 0.18f));
		const tag::Pos P = InPlayer->pos;
		const int32 Style = (P == tag::Pos::OT || P == tag::Pos::OG || P == tag::Pos::C || P == tag::Pos::DE || P == tag::Pos::DT) ? 2
			: (P == tag::Pos::RB || P == tag::Pos::FB || P == tag::Pos::TE || P == tag::Pos::LB) ? 1 : 0;
		UStaticMesh* MaskMesh = A.FacemaskMesh[Style] ? A.FacemaskMesh[Style].Get() : A.FacemaskMesh[0].Get();
		Facemask->SetStaticMesh(MaskMesh);
		Facemask->AttachToComponent(Vis, FAttachmentTransformRules::SnapToTargetNotIncludingScale, TEXT("head"));
		Facemask->SetRelativeLocationAndRotation(GearLoc, FRotator::ZeroRotator);
		Facemask->SetRelativeScale3D(FVector::OneVector);
		Facemask->SetMaterial(0, MaskMat);
	}
	else
	{
	Helmet->SetStaticMesh(A.Sphere);
	Helmet->AttachToComponent(Vis, FAttachmentTransformRules::SnapToTargetNotIncludingScale, TEXT("head"));
	Helmet->SetRelativeLocation(FVector(10, 1, 0));
	Helmet->SetRelativeScale3D(FVector(0.28f, 0.26f, 0.25f));
	Helmet->SetMaterial(0, TagColorMat(this, U.Helmet, 0.15f));
	}
	for (UStaticMeshComponent* G : Gear)
		if (G) G->DestroyComponent();
	Gear.Reset();
	auto AddGear = [&](UStaticMesh* Mesh, const TCHAR* Bone, const FVector& Loc, const FRotator& Rot, const FVector& Scale, UMaterialInterface* Mat)
	{
		UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(this);
		C->SetStaticMesh(Mesh);
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		C->SetupAttachment(Vis, FName(Bone));
		C->RegisterComponent();
		C->SetRelativeLocationAndRotation(Loc, Rot);
		C->SetRelativeScale3D(Scale);
		C->SetMaterial(0, Mat);
		Gear.Add(C);
		return C;
	};
	if (!A.HelmetMesh)
	{
	// center vertical bar (reuses the Facemask component)
	Facemask->SetStaticMesh(A.Cylinder);
	Facemask->AttachToComponent(Vis, FAttachmentTransformRules::SnapToTargetNotIncludingScale, TEXT("head"));
	Facemask->SetRelativeLocationAndRotation(FVector(3.5f, 15.5f, 0), FRotator(90, 0, 0));
	Facemask->SetRelativeScale3D(FVector(0.011f, 0.011f, 0.10f));
	Facemask->SetMaterial(0, MaskMat);
	for (float X : {-1.f, 3.5f, 8.f}) // chin, mouth, nose bars
		AddGear(A.Cylinder, TEXT("head"), FVector(X, 15.f, 0), FRotator::ZeroRotator, FVector(0.011f, 0.011f, 0.17f), MaskMat);
	for (float Z : {-8.5f, 8.5f}) // side struts back to the shell
		AddGear(A.Cylinder, TEXT("head"), FVector(3.5f, 13.f, Z), FRotator(90, 0, 0), FVector(0.011f, 0.011f, 0.11f), MaskMat);
	}
	// shoulder pads under the jersey: chest/back plate plus a cap over each shoulder
	const float PadK = A.bMetaHumans ? Depth : FMath::Sqrt(Bulk);
	UMaterialInstanceDynamic* PadMat = TagColorMat(this, U.Jersey, 0.7f);
	Pads->AttachToComponent(Vis, FAttachmentTransformRules::SnapToTargetNotIncludingScale, TEXT("spine_05"));
	if (A.PadsMesh)
	{
		// TAG pad mesh (Tools/Art/gear_build.py): yoke plus shoulder caps, authored in the spine_05 frame
		Pads->SetStaticMesh(A.PadsMesh);
		Pads->SetRelativeLocationAndRotation(FVector(2, 0, 0), FRotator::ZeroRotator);
		Pads->SetRelativeScale3D(FVector(1.f, PadK, FMath::Sqrt(PadK)));
	}
	else
	{
		Pads->SetStaticMesh(A.Sphere);
		Pads->SetRelativeLocation(FVector(6, 0, 0));
		Pads->SetRelativeScale3D(FVector(0.13f, 0.29f * PadK, 0.44f * FMath::Sqrt(PadK)));
	}
	Pads->SetMaterial(0, PadMat);
	if (A.bMetaHumans && !A.PadsMesh)
	{
		for (const TCHAR* Bone : {TEXT("upperarm_l"), TEXT("upperarm_r")})
			AddGear(A.Sphere, Bone, FVector(2, 0, 0), FRotator::ZeroRotator, FVector(0.19f, 0.2f, 0.2f) * FMath::Sqrt(PadK), PadMat);
	}
	// numbers
	const FText Num = FText::AsNumber(InPlayer->number);
	for (UTextRenderComponent* T : {BackNumber.Get(), FrontNumber.Get()})
	{
		T->AttachToComponent(Vis, FAttachmentTransformRules::SnapToTargetNotIncludingScale, TEXT("spine_04"));
		T->SetText(Num);
		T->SetTextRenderColor(U.Number.ToFColor(true));
		T->SetWorldSize(T == BackNumber ? 26.f : 16.f);
		T->SetVisibility(!bMaterialNumbers); // the MetaHuman uniform material draws the numbers itself
	}
	BackNumber->SetRelativeLocation(FVector(6, -19 * Depth, 0));
	BackNumber->SetRelativeRotation(FRotator(0, 90, 90));
	FrontNumber->SetRelativeLocation(FVector(6, 17 * Depth, 0));
	// (0,-90,90) faces into the chest; spin it about its own up axis so it reads from the front
	FrontNumber->SetRelativeRotation((FRotator(0, -90, 90).Quaternion() * FQuat(FVector::ZAxisVector, PI)).Rotator());
	if (A.bMetaHumans)
	{
		// cleats: rounded black shoes fitted to each foot from the bind pose (heel -> ball of the foot)
		const FReferenceSkeleton& R = Vis->GetSkeletalMeshAsset()->GetRefSkeleton();
		UMaterialInstanceDynamic* ShoeMat = TagColorMat(this, FLinearColor(0.012f, 0.012f, 0.014f), 0.35f);
		for (const TCHAR* Side : {TEXT("l"), TEXT("r")})
		{
			const FName FootN(*FString::Printf(TEXT("foot_%s"), Side));
			const FName BallN(*FString::Printf(TEXT("ball_%s"), Side));
			const int32 FI = R.FindBoneIndex(FootN), BI = R.FindBoneIndex(BallN);
			if (FI == INDEX_NONE || BI == INDEX_NONE) continue;
			auto CS = [&R](int32 I)
			{
				FTransform T = FTransform::Identity;
				while (I != INDEX_NONE) { T = T * R.GetRefBonePose()[I]; I = R.GetParentIndex(I); }
				return T;
			};
			const FTransform FootCS = CS(FI);
			const FVector Ankle = FootCS.GetLocation(), Ball = CS(BI).GetLocation();
			FVector Fwd = Ball - Ankle;
			Fwd.Z = 0;
			Fwd = Fwd.GetSafeNormal();
			const FVector Center = FVector((Ankle.X + Ball.X) * 0.5f, (Ankle.Y + Ball.Y) * 0.5f, 5.f) + Fwd * 1.5f;
			// sphere: X across, Y along the foot, Z up (sizes in metres of a 1 m sphere)
			const FTransform Want(FRotationMatrix::MakeFromYZ(Fwd, FVector::UpVector).ToQuat(), Center);
			const FTransform Rel = Want.GetRelativeTransform(FootCS);
			AddGear(A.Sphere, *FootN.ToString(), Rel.GetLocation(), Rel.Rotator(), FVector(0.115f, 0.30f, 0.12f), ShoeMat);
		}
	}
	if (A.bHero)
	{
		// the pack's helmet, pads (in the jersey), cleats and gloves are part of the character: no stand-in gear
		// (and off the body: hidden but still on its head and spine sockets, each was moved with the bones every frame.
		// Unattached and unregistered they cost nothing; a later Setup attaches them again above and lands here again.)
		for (UStaticMeshComponent* C : {Helmet.Get(), Facemask.Get(), Pads.Get()})
			if (C)
			{
				C->SetVisibility(false);
				C->DetachFromComponent(FDetachmentTransformRules::KeepRelativeTransform);
				if (C->IsRegistered()) C->UnregisterComponent();
			}
		for (UStaticMeshComponent* G : Gear)
			if (G) G->DestroyComponent();
		Gear.Reset();
	}
	Ring->SetStaticMesh(A.Cylinder);
	Ring->SetRelativeScale3D(FVector(1.3f, 1.3f, 0.01f));
	Ring->SetRelativeLocation(FVector(0, 0, 1));
	Ring->SetMaterial(0, TagColorMat(this, FLinearColor(1.f, 0.83f, 0.f), 0.5f));
	CurrentAnim.Reset();
	CurrentClip = nullptr;
}

void AAthlete::SetupMetaHuman(int32 Arch, const FUniform& U)
{
	FAthleteAssets& A = FAthleteAssets::Get();
	const FMHArchetype& M = A.MH[Arch];
	if (!MHBody)
	{
		MHBody = NewObject<USkeletalMeshComponent>(this, TEXT("MHBody"));
		MHBody->SetupAttachment(Root);
		MHBody->RegisterComponent();
		MHFace = NewObject<USkeletalMeshComponent>(this, TEXT("MHFace"));
		MHFace->SetupAttachment(MHBody);
		MHFace->RegisterComponent();
		AddInstanceComponent(MHBody);
		AddInstanceComponent(MHFace);
	}
	MHBody->SetSkeletalMesh(M.Body);
	MHBody->SetRelativeLocationAndRotation(FVector::ZeroVector, FRotator(0, -90, 0)); // MetaHumans face +Y
	// fine-tune to the player's listed height around the archetype (proportions come from the body type)
	const float HeightCm = Player ? static_cast<float>(Player->heightIn * 2.54) : M.HeightCm;
	VisRelScale = FVector(FMath::Clamp(HeightCm / M.HeightCm, 0.94f, 1.06f));
	MHBody->SetRelativeScale3D(VisRelScale);
	MHBody->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	MHBody->bCastDynamicShadow = true;
	MHBody->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	MHBody->SetAnimInstanceClass(UTagRetargetAnimInstance::StaticClass());
	if (UTagRetargetAnimInstance* RI = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()))
	{
		RI->Configure(M.Retargeter, Body);
	}
	MHBody->AddTickPrerequisiteComponent(Body); // mocap pose first, then retarget

	MHFace->SetSkeletalMesh(M.Face);
	MHFace->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	// the face runs its own rig: copies the body's head and neck, drives the expression controls; Epic's RigLogic
	// post-process turns them into the facial joints (leader-pose following left every face frozen in neutral)
	MHFace->SetAnimInstanceClass(UTagFaceAnimInstance::StaticClass());
	if (UTagFaceAnimInstance* FI = Cast<UTagFaceAnimInstance>(MHFace->GetAnimInstance())) FI->Configure(MHBody);
	MHFace->AddTickPrerequisiteComponent(MHBody);
	MHFace->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::OnlyTickPoseWhenRendered;
	{
		const uint32 H = Player ? static_cast<uint32>(Player->id) * 2246822519u : 1u;
		NextBlink = 1.5f + static_cast<float>(H % 1000u) / 300.f; // players don't blink in unison
	}

	// uniform painted by body region; boundaries measured from this body's skeleton
	if (A.MHUniformMat)
	{
		UMaterialInstanceDynamic* Mat = UMaterialInstanceDynamic::Create(A.MHUniformMat, this);
		const FReferenceSkeleton& R = M.Body->GetRefSkeleton();
		const FVector Pelvis = RefBonePos(R, TEXT("pelvis"));
		const FVector Neck = RefBonePos(R, TEXT("neck_01"));
		const FVector Knee = RefBonePos(R, TEXT("calf_l"));
		const FVector Ankle = RefBonePos(R, TEXT("foot_l"));
		const FVector Shoulder = RefBonePos(R, TEXT("upperarm_l"));
		const FVector Elbow = RefBonePos(R, TEXT("lowerarm_l"));
		const FVector Hand = RefBonePos(R, TEXT("hand_l"));
		const FVector Thigh = RefBonePos(R, TEXT("thigh_l"));
		Mat->SetScalarParameterValue(TEXT("WaistZ"), Pelvis.Z + 7.f);
		Mat->SetScalarParameterValue(TEXT("NeckZ"), Neck.Z + 1.f);
		Mat->SetScalarParameterValue(TEXT("KneeZ"), Knee.Z - 7.f);
		Mat->SetScalarParameterValue(TEXT("ShoeZ"), Ankle.Z + 4.f);
		const float Sh = FMath::Abs(Shoulder.X), El = FMath::Abs(Elbow.X);
		Mat->SetScalarParameterValue(TEXT("SleeveX"), Sh + 0.42f * (El - Sh));
		Mat->SetScalarParameterValue(TEXT("ThighX"), FMath::Abs(Thigh.X));
		Mat->SetScalarParameterValue(TEXT("LegX"), FMath::Abs(Thigh.X) + 17.f);
		Mat->SetScalarParameterValue(TEXT("LegY"), Thigh.Y);
		Mat->SetScalarParameterValue(TEXT("HandX"), FMath::Abs(Hand.X) - 3.f);
		if (M.SkinBC) Mat->SetTextureParameterValue(TEXT("SkinBC"), M.SkinBC);
		if (M.SkinN) Mat->SetTextureParameterValue(TEXT("SkinN"), M.SkinN);
		Mat->SetVectorParameterValue(TEXT("Jersey"), U.Jersey);
		Mat->SetVectorParameterValue(TEXT("Pants"), U.Pants);
		Mat->SetVectorParameterValue(TEXT("Trim"), U.Trim);
		Mat->SetVectorParameterValue(TEXT("Socks"), U.Helmet);
		Mat->SetVectorParameterValue(TEXT("Shoe"), FLinearColor(0.015f, 0.015f, 0.015f));
		Mat->SetVectorParameterValue(TEXT("Glove"), FLinearColor(0.03f, 0.03f, 0.035f));
		// jersey numbers drawn by the material from the TAG digit atlas (front and back)
		Mat->SetScalarParameterValue(TEXT("Number"), Player ? static_cast<float>(Player->number) : 0.f);
		Mat->SetVectorParameterValue(TEXT("NumColor"), U.Number);
		Mat->SetScalarParameterValue(TEXT("TorsoY"), 0.5f * (Pelvis.Y + Neck.Y));
		bMaterialNumbers = true;
		for (int32 i = 0; i < MHBody->GetNumMaterials(); ++i) MHBody->SetMaterial(i, Mat);
		static bool bLogged = false;
		if (!bLogged)
		{
			bLogged = true;
			UE_LOG(LogTemp, Display, TEXT("TAG: MH regions pelvis=%s neck=%s knee=%s ankle=%s shoulder=%s elbow=%s hand=%s thigh=%s"),
				*Pelvis.ToString(), *Neck.ToString(), *Knee.ToString(), *Ankle.ToString(), *Shoulder.ToString(), *Elbow.ToString(), *Hand.ToString(), *Thigh.ToString());
		}
	}
}

void AAthlete::SetupHero(const FUniform& U)
{
	FAthleteAssets& A = FAthleteAssets::Get();
	using tag::Pos;
	const Pos P = Player ? Player->pos : Pos::WR;
	const bool bLine = P == Pos::OT || P == Pos::OG || P == Pos::C || P == Pos::DE || P == Pos::DT;
	const double Lb = Player ? Player->weightLb : 215.0;
	// body type from the build (the pack's thin / default / muscular / heavy), gear from the position
	const FString Build = (bLine || Lb >= 275.0) ? TEXT("h") : Lb >= 235.0 ? TEXT("m") : Lb >= 200.0 ? TEXT("d") : TEXT("t");
	const FString Style = (bLine || P == Pos::TE || P == Pos::FB) ? TEXT("line") : P == Pos::QB ? TEXT("qb")
		: (P == Pos::K || P == Pos::P) ? TEXT("kick") : TEXT("skill");
	const FString Mask = bLine ? TEXT("cage") : (P == Pos::RB || P == Pos::FB || P == Pos::TE || P == Pos::LB) ? TEXT("std")
		: (P == Pos::K || P == Pos::P) ? TEXT("kick") : TEXT("open");
	const uint32 H = (Player ? static_cast<uint32>(Player->id) : 7u) * 2654435761u;
	TArray<int32> Kits = A.HeroOf(TEXT("Kit"), [&](const FHeroItem& I) { return I.Build == Build && I.Style == Style; });
	if (!Kits.Num()) Kits = A.HeroOf(TEXT("Kit"), [&](const FHeroItem& I) { return I.Build == Build; });
	if (!Kits.Num()) Kits = A.HeroOf(TEXT("Kit"));
	TArray<int32> Helmets = A.HeroOf(TEXT("Helmet"), [&](const FHeroItem& I) { return I.Style == Mask; });
	if (!Helmets.Num()) Helmets = A.HeroOf(TEXT("Helmet"));
	const TArray<int32> Heads = A.HeroOf(TEXT("Head"));
	// (a created player's look: his face and helmet as picked on the Create-a-Player screen; everybody else's from his id)
	const uint32 FacePick = Player && Player->face >= 0 ? static_cast<uint32>(Player->face) : (H >> 5);
	const uint32 HelmetPick = Player && Player->helmet >= 0 ? static_cast<uint32>(Player->helmet) : (H >> 13);
	const int32 Head = Heads.Num() ? Heads[FacePick % Heads.Num()] : INDEX_NONE;
	HeroTone = Head != INDEX_NONE ? A.HeroItems[Head].Tone : 4;
	DressHero(Kits.Num() ? A.HeroMesh(Kits[(H >> 9) % Kits.Num()]) : nullptr, A.HeroMesh(Head),
		Helmets.Num() ? A.HeroMesh(Helmets[HelmetPick % Helmets.Num()]) : nullptr, TEXT("hero"));
	SetHelmetOn(true);
	PaintHero(U);
}

void AAthlete::DressHero(USkeletalMesh* BodyMesh, USkeletalMesh* HeadMesh, USkeletalMesh* HelmetMesh, const FString& Rig)
{
	FAthleteAssets& A = FAthleteAssets::Get();
	if (!BodyMesh) return;
	if (!MHBody)
	{
		MHBody = NewObject<USkeletalMeshComponent>(this, TEXT("MHBody"));
		MHBody->SetupAttachment(Root);
		MHBody->RegisterComponent();
		AddInstanceComponent(MHBody);
	}
	if (!MHFace)
	{
		MHFace = NewObject<USkeletalMeshComponent>(this, TEXT("MHFace"));
		MHFace->SetupAttachment(MHBody);
		MHFace->RegisterComponent();
		AddInstanceComponent(MHFace);
	}
	if (!HeroHelmet)
	{
		HeroHelmet = NewObject<USkeletalMeshComponent>(this, TEXT("HeroHelmet"));
		HeroHelmet->SetupAttachment(MHBody);
		HeroHelmet->RegisterComponent();
		AddInstanceComponent(HeroHelmet);
	}
	// a new body (a staff role, another rig) gets a fresh retarget instance for its skeleton
	MHBody->SetAnimInstanceClass(nullptr);
	MHBody->SetSkeletalMesh(BodyMesh);
	MHBody->EmptyOverrideMaterials();
	MHBody->SetRelativeLocationAndRotation(FVector::ZeroVector, FRotator(0, -90, 0)); // the pack characters face +Y
	const float HeightCm = Player && Player->heightIn > 0 ? static_cast<float>(Player->heightIn * 2.54) : A.HeroHeightCm;
	VisRelScale = FVector(FMath::Clamp(HeightCm / A.HeroHeightCm, 0.93f, 1.08f));
	MHBody->SetRelativeScale3D(VisRelScale);
	MHBody->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	MHBody->bCastDynamicShadow = true;
	MHBody->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	static const bool bRefPose = FParse::Param(FCommandLine::Get(), TEXT("TagHeroRefPose")); // debug: the bind pose, no retarget
	if (!bRefPose) MHBody->SetAnimInstanceClass(UTagRetargetAnimInstance::StaticClass());
	if (UTagRetargetAnimInstance* RI = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()))
		RI->Configure(A.RetargeterFor(Rig), Body);
	MHBody->AddTickPrerequisiteComponent(Body); // mocap pose first, then retarget
	// head and helmet: same skeleton, they wear the body's pose
	USkeletalMeshComponent* Comps[2] = {MHFace.Get(), HeroHelmet.Get()};
	USkeletalMesh* Meshes[2] = {HeadMesh, HelmetMesh};
	for (int32 k = 0; k < 2; ++k)
	{
		USkeletalMeshComponent* C = Comps[k];
		C->SetAnimInstanceClass(nullptr);
		C->SetSkeletalMesh(Meshes[k]);
		C->EmptyOverrideMaterials();
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		C->bCastDynamicShadow = true;
		C->SetVisibility(Meshes[k] != nullptr);
		C->SetLeaderPoseComponent(Meshes[k] ? MHBody.Get() : nullptr, true);
		C->bUseBoundsFromLeaderPoseComponent = true; // the body's bounds hold the head and the helmet: no bounds pass of their own
	}
	bFaceOnLeader = true;
	bMaterialNumbers = false;
}

void AAthlete::SetHelmetOn(bool bOn)
{
	bHeroHelmetOn = bOn;
	if (HeroHelmet) HeroHelmet->SetVisibility(bOn && HeroHelmet->GetSkeletalMeshAsset() != nullptr);
	HideHair(bOn);
}

void AAthlete::WearCap(int32 Variant)
{
	FAthleteAssets& A = FAthleteAssets::Get();
	const TArray<int32> Caps = A.HeroOf(TEXT("Cap"));
	if (!Caps.Num() || !HeroHelmet || !MHBody) return;
	HeroHelmet->SetSkeletalMesh(A.HeroMesh(Caps[Variant % Caps.Num()]));
	HeroHelmet->EmptyOverrideMaterials();
	HeroHelmet->SetLeaderPoseComponent(MHBody.Get(), true);
	HeroHelmet->SetVisibility(true);
	bHeroHelmetOn = false;
	HideHair(true); // the cap sits over the hair
}

void AAthlete::HideHair(bool bHide)
{
	// the hair (not the cap of short hair painted on the scalp) would show through a helmet or a cap
	const bool bOn = bHide;
	USkeletalMesh* M = MHFace ? MHFace->GetSkeletalMeshAsset() : nullptr;
	FSkeletalMeshRenderData* RD = M ? M->GetResourceForRendering() : nullptr;
	if (!RD) return;
	const TArray<FSkeletalMaterial>& Mats = M->GetMaterials();
	for (int32 L = 0; L < RD->LODRenderData.Num(); ++L)
		for (int32 S = 0; S < RD->LODRenderData[L].RenderSections.Num(); ++S)
		{
			const int32 Mi = RD->LODRenderData[L].RenderSections[S].MaterialIndex;
			if (Mats.IsValidIndex(Mi) && Mats[Mi].MaterialSlotName == FName(TEXT("Hair")))
				MHFace->ShowMaterialSection(Mi, S, !bOn, L);
		}
}

/** True when a slot's material paints a team colour over a placeholder (the hero master's colour Mode 2). */
static bool TeamPainted(USkeletalMeshComponent* C, const FName& Slot)
{
	const int32 I = C ? C->GetMaterialIndex(Slot) : INDEX_NONE;
	UMaterialInterface* M = I != INDEX_NONE ? C->GetMaterial(I) : nullptr;
	float Mode = 0.f;
	return M && M->GetScalarParameterValue(FHashedMaterialParameterInfo(TEXT("Mode")), Mode) && Mode > 1.5f && Mode < 2.5f;
}

/** A scalar of the material a mesh slot carries (the import's flags: Packed, TeamGlove); 0 when absent. */
static float SlotScalar(USkeletalMeshComponent* C, const FName& Slot, const TCHAR* Param)
{
	UMaterialInterface* M = C ? C->GetMaterialByName(Slot) : nullptr;
	float V = 0.f;
	return M && M->GetScalarParameterValue(FHashedMaterialParameterInfo(FName(Param)), V) ? V : 0.f;
}

void AAthlete::PaintHero(const FUniform& U)
{
	FAthleteAssets& A = FAthleteAssets::Get();
	CurUniform = U;
	auto Each = [](USkeletalMeshComponent* C, TFunctionRef<void(const FName&, TFunctionRef<UMaterialInstanceDynamic*()>)> Fn)
	{
		if (!C || !C->GetSkeletalMeshAsset()) return;
		const TArray<FSkeletalMaterial>& Mats = C->GetSkeletalMeshAsset()->GetMaterials();
		for (int32 i = 0; i < Mats.Num(); ++i)
			Fn(Mats[i].MaterialSlotName, [C, i]() { return C->CreateDynamicMaterialInstance(i); });
	};
	const int32 Tone = FMath::Clamp(HeroTone, 1, 8) - 1;
	UTexture* Arm = A.HeroSkinArm.IsValidIndex(Tone) ? A.HeroSkinArm[Tone].Get() : nullptr;
	UTexture* ArmRSM = A.HeroSkinArmRSM.IsValidIndex(Tone) ? A.HeroSkinArmRSM[Tone].Get() : nullptr;
	UTexture* Legs = A.HeroSkinLegs.IsValidIndex(Tone) ? A.HeroSkinLegs[Tone].Get() : nullptr;
	const bool bKit = MHBody && MHBody->GetSkeletalMeshAsset() && MHBody->GetSkeletalMeshAsset()->GetName().StartsWith(TEXT("Kit_"));
	// numbers are placed from this body's bind pose (neck height, the torso's front / back divide)
	float NeckZ = 157.f, TorsoY = 0.f;
	if (MHBody && MHBody->GetSkeletalMeshAsset())
	{
		const FReferenceSkeleton& R = MHBody->GetSkeletalMeshAsset()->GetRefSkeleton();
		if (R.FindBoneIndex(TEXT("neck_01")) != INDEX_NONE && R.FindBoneIndex(TEXT("pelvis")) != INDEX_NONE)
		{
			const FVector Neck = RefBonePos(R, TEXT("neck_01")), Pelvis = RefBonePos(R, TEXT("pelvis"));
			NeckZ = Neck.Z;
			TorsoY = 0.5f * (Neck.Y + Pelvis.Y);
		}
	}
	// the team's stripe layouts (the pack's uniform sets), fixed per team: picked from its colours
	const uint32 TeamHash = GetTypeHash(U.Jersey.ToFColor(true).ToPackedARGB()) ^ (GetTypeHash(U.Helmet.ToFColor(true).ToPackedARGB()) * 31u);
	auto MaskFor = [TeamHash](const TArray<TObjectPtr<UTexture>>& L, uint32 Salt) -> UTexture*
	{
		return L.Num() ? L[((TeamHash >> 3) + Salt) % L.Num()].Get() : nullptr;
	};
	UTexture* JerseyMask = MaskFor(A.HeroJerseyMasks, 0), *PantsMask = nullptr, *HelmetMask = MaskFor(A.HeroHelmetMasks, 5);
	if (JerseyMask && A.HeroPantsMasks.Num() == A.HeroJerseyMasks.Num()) PantsMask = A.HeroPantsMasks[A.HeroJerseyMasks.IndexOfByKey(JerseyMask)];
	const tag::Pos P = Player ? Player->pos : tag::Pos::WR;
	const bool bDarkGloves = P == tag::Pos::OT || P == tag::Pos::OG || P == tag::Pos::C || P == tag::Pos::DE || P == tag::Pos::DT || P == tag::Pos::TE;
	Each(MHBody, [&](const FName& Slot, TFunctionRef<UMaterialInstanceDynamic*()> Mid)
	{
		if (Slot == TEXT("Skin") && Arm && (bKit || MHFace->GetSkeletalMeshAsset()))
		{
			// the tone's colour with its own roughness / specular / scatter (the pack ships one RSM per tone)
			UMaterialInstanceDynamic* M = Mid();
			M->SetTextureParameterValue(TEXT("BaseColor"), Arm);
			if (ArmRSM) M->SetTextureParameterValue(TEXT("RSM"), ArmRSM);
		}
		else if (Slot == TEXT("SkinLegs") && Legs) Mid()->SetTextureParameterValue(TEXT("BaseColor"), Legs);
		else if (Slot == TEXT("Jersey"))
		{
			UMaterialInstanceDynamic* M = Mid();
			M->SetVectorParameterValue(TEXT("Tint"), U.Jersey);
			M->SetVectorParameterValue(TEXT("Trim"), U.Trim);
			M->SetVectorParameterValue(TEXT("Trim2"), U.Trim);
			if (JerseyMask) M->SetTextureParameterValue(TEXT("Mask"), JerseyMask);
			M->SetVectorParameterValue(TEXT("NumColor"), U.Number);
			M->SetScalarParameterValue(TEXT("Number"), Player ? static_cast<float>(Player->number) : 0.f);
			M->SetScalarParameterValue(TEXT("NumOn"), Player && Player->number > 0 ? 1.f : 0.f);
			M->SetScalarParameterValue(TEXT("NeckZ"), NeckZ);
			M->SetScalarParameterValue(TEXT("TorsoY"), TorsoY);
			// front numbers 9 in tall (NFL 8-10 in), their top 13 cm under the neck: at 19 cm they did not read on the field
			M->SetScalarParameterValue(TEXT("NumHF"), 23.f);
			M->SetScalarParameterValue(TEXT("NumTopF"), 13.f);
			// TV numbers on the shoulder tops (the kits only: the pads give them a top to sit on)
			if (bKit)
			{
				static float TvH = 9.f, TvX = 15.5f, TvY = 0.f, TvZ = 11.f;
				static const bool bTvOnce = [&]()
				{
					FParse::Value(FCommandLine::Get(), TEXT("TagTvNumH="), TvH);
					FParse::Value(FCommandLine::Get(), TEXT("TagTvNumX="), TvX);
					FParse::Value(FCommandLine::Get(), TEXT("TagTvNumY="), TvY);
					FParse::Value(FCommandLine::Get(), TEXT("TagTvNumZ="), TvZ);
					return true;
				}();
				M->SetScalarParameterValue(TEXT("TvOn"), Player && Player->number > 0 ? 1.f : 0.f);
				M->SetScalarParameterValue(TEXT("TvH"), TvH);
				M->SetScalarParameterValue(TEXT("TvX"), TvX);
				M->SetScalarParameterValue(TEXT("TvY"), TvY);
				M->SetScalarParameterValue(TEXT("TvZ"), TvZ);
			}
			bMaterialNumbers = true;
		}
		else if (Slot == TEXT("Pants") && bKit)
		{
			// the side stripe in whichever team colour stands out on the pants (gold trim vanished on gold pants)
			auto Dist = [](const FLinearColor& X, const FLinearColor& Y) { return FMath::Abs(X.R - Y.R) + FMath::Abs(X.G - Y.G) + FMath::Abs(X.B - Y.B); };
			const bool bJerseyEdge = Dist(U.Jersey, U.Pants) > Dist(U.Trim, U.Pants);
			UMaterialInstanceDynamic* M = Mid();
			M->SetVectorParameterValue(TEXT("Tint"), U.Pants);
			M->SetVectorParameterValue(TEXT("Trim"), bJerseyEdge ? U.Jersey : U.Trim);
			M->SetVectorParameterValue(TEXT("Trim2"), bJerseyEdge ? U.Trim : U.Jersey);
			if (PantsMask) M->SetTextureParameterValue(TEXT("Mask"), PantsMask);
		}
		else if (Slot == TEXT("Socks")) Mid()->SetVectorParameterValue(TEXT("Tint"), U.Jersey);
		else if (Slot == TEXT("Hands") && bKit && SlotScalar(MHBody, Slot, TEXT("TeamGlove")) > 0.5f)
		{
			// gloves: the team colour for the skill players, black for the line; taped hands and wraps keep their white
			Mid()->SetVectorParameterValue(TEXT("Tint"), bDarkGloves ? FLinearColor(0.03f, 0.03f, 0.035f) : U.Jersey * 0.85f);
		}
		else if (Slot == TEXT("Shoes") && SlotScalar(MHBody, Slot, TEXT("Packed")) > 0.5f)
		{
			// the pack's cleat maps are grey with the sole / heel / brand mark masked: black or white cleats, the
			// marked parts white or in the team colour, per player
			const uint32 Hc = (Player ? static_cast<uint32>(Player->id) : 3u) * 2246822519u;
			const bool bWhite = (Hc >> 7) % 3 == 0;
			UMaterialInstanceDynamic* M = Mid();
			M->SetVectorParameterValue(TEXT("Tint"), bWhite ? FLinearColor(0.85f, 0.85f, 0.85f) : FLinearColor(0.02f, 0.02f, 0.022f));
			M->SetVectorParameterValue(TEXT("Trim"), (Hc >> 11) % 2 ? U.Jersey : (bWhite ? FLinearColor(0.02f, 0.02f, 0.022f) : FLinearColor(0.85f, 0.85f, 0.85f)));
			// the pack's brand marks (white in the decal) read dark on a white cleat
			M->SetVectorParameterValue(TEXT("DecalTint"), bWhite ? FLinearColor(0.03f, 0.03f, 0.035f) : FLinearColor(1.f, 1.f, 1.f));
		}
		else if (!bKit && OfficialPatch >= 0 && Slot == TEXT("Top"))
		{
			static float PatchTop = 7.f, PatchH = 22.f, PatchW = 22.f;
			static const bool bPatchOnce = [&]()
			{
				FParse::Value(FCommandLine::Get(), TEXT("TagPatchTop="), PatchTop);
				FParse::Value(FCommandLine::Get(), TEXT("TagPatchH="), PatchH);
				FParse::Value(FCommandLine::Get(), TEXT("TagPatchW="), PatchW);
				return true;
			}();
			UMaterialInstanceDynamic* M = Mid();
			M->SetScalarParameterValue(TEXT("PatchOn"), 1.f);
			M->SetScalarParameterValue(TEXT("PatchIdx"), static_cast<float>(OfficialPatch));
			M->SetScalarParameterValue(TEXT("NeckZ"), NeckZ);
			M->SetScalarParameterValue(TEXT("TorsoY"), TorsoY);
			M->SetScalarParameterValue(TEXT("PatchTop"), PatchTop);
			M->SetScalarParameterValue(TEXT("PatchH"), PatchH);
			M->SetScalarParameterValue(TEXT("PatchW"), PatchW);
		}
		else if (!bKit && TeamPainted(MHBody, Slot))
		{
			// coach / staff clothing the pack leaves in placeholder colours: tops and caps in the team colour, the
			// trousers in the bottom colour
			UMaterialInstanceDynamic* M = Mid();
			M->SetVectorParameterValue(TEXT("Tint"), Slot.ToString().StartsWith(TEXT("Bottom")) ? U.Pants : U.Jersey);
			M->SetVectorParameterValue(TEXT("Trim"), U.Trim);
		}
	});
	Each(HeroHelmet, [&](const FName& Slot, TFunctionRef<UMaterialInstanceDynamic*()> Mid)
	{
		if (Slot == TEXT("Shell"))
		{
			UMaterialInstanceDynamic* M = Mid();
			// stripe colours that stand out on the shell (a trim close to the helmet colour vanished)
			auto D = [](const FLinearColor& X, const FLinearColor& Y) { return FMath::Abs(X.R - Y.R) + FMath::Abs(X.G - Y.G) + FMath::Abs(X.B - Y.B); };
			FLinearColor Cand[4] = {U.Trim, U.Number, U.Jersey, U.Pants};
			Algo::Sort(Cand, [&](const FLinearColor& X, const FLinearColor& Y) { return D(X, U.Helmet) > D(Y, U.Helmet); });
			static TSet<uint32> GLoggedTeams;
			if (!GLoggedTeams.Contains(TeamHash))
			{
				GLoggedTeams.Add(TeamHash);
				UE_LOG(LogTemp, Display, TEXT("TAG uniform layout: helmet %s (shell %s, stripe %s), jersey %s, pants %s"), *GetNameSafe(HelmetMask),
					*U.Helmet.ToFColor(true).ToHex(), *Cand[0].ToFColor(true).ToHex(), *GetNameSafe(JerseyMask), *GetNameSafe(PantsMask));
			}
			M->SetVectorParameterValue(TEXT("Tint"), U.Helmet);
			M->SetVectorParameterValue(TEXT("Trim"), Cand[0]);
			M->SetVectorParameterValue(TEXT("Trim2"), D(Cand[1], Cand[0]) > 0.3f ? Cand[1] : FLinearColor(0.92f, 0.92f, 0.92f));
			if (HelmetMask) M->SetTextureParameterValue(TEXT("Mask"), HelmetMask);
			if (U.TeamId >= 0 && U.TeamId < 32)
			{
				// the team mark on both sides: its second colour, outlined in whichever of the trims stands off the shell
				M->SetScalarParameterValue(TEXT("LogoOn"), 1.f);
				M->SetScalarParameterValue(TEXT("LogoIdx"), static_cast<float>(U.TeamId));
				const FLinearColor Fill = D(U.Logo, U.Helmet) > 0.35f ? U.Logo : Cand[0];
				M->SetVectorParameterValue(TEXT("LogoFill"), Fill);
				M->SetVectorParameterValue(TEXT("LogoLine"), D(Cand[1], Fill) > 0.35f ? Cand[1] : (Fill.GetLuminance() > 0.5f ? FLinearColor(0.03f, 0.03f, 0.035f) : FLinearColor(0.92f, 0.92f, 0.92f)));
			}
		}
	});
	Each(MHFace, [&](const FName& Slot, TFunctionRef<UMaterialInstanceDynamic*()> Mid)
	{
		if (bCapTint && Slot == TEXT("Hat"))
		{
			// (the master's recolour mode: the cap's own shading under the new colour; its map is near black, so the
			// shading is read against that)
			UMaterialInstanceDynamic* M = Mid();
			M->SetScalarParameterValue(TEXT("Mode"), 2.f);
			M->SetScalarParameterValue(TEXT("AlphaTint"), 0.f);
			M->SetScalarParameterValue(TEXT("LumRef"), 0.016f); // (the map's median, linear)
			M->SetVectorParameterValue(TEXT("Tint"), CapTint);
			M->SetVectorParameterValue(TEXT("Trim"), CapTint);
			return;
		}
		if (TeamPainted(MHFace, Slot))
		{
			UMaterialInstanceDynamic* M = Mid();
			M->SetVectorParameterValue(TEXT("Tint"), U.Jersey);
			M->SetVectorParameterValue(TEXT("Trim"), U.Trim);
		}
	});
}

bool AAthlete::ArmSweepOff()
{
	static const bool b = FParse::Param(FCommandLine::Get(), TEXT("TagArmSweepOff"));
	return b;
}

float AAthlete::OneShotClipT() const
{
	// (the one-shot's own clock, each frame at that frame's rate: the source instance's GetCurrentTime stays at the start
	// position while the motion matching instance plays a clip, so it cannot be read)
	return InPlanScene() ? PlanClipT : OneShot && OneShotLeft > 0.f ? OneShotPos : -1.f;
}

void AAthlete::AlignKey(float EventIn)
{
	if (ArmSweepOff() || !OneShot || OneShotLeft <= 0.f || OneShotKeyT < 0.f || EventIn < 0.033f) return;
	const float Now = OneShotClipT();
	const float ToKey = OneShotKeyT - Now;
	if (ToKey <= 0.f) return; // (past it: nothing left to align)
	const float Want = FMath::Clamp(ToKey / EventIn, 0.7f, 1.4f);
	// (eased: the rate does not jump from frame to frame)
	const float NewRate = FMath::FInterpTo(OneShotRate, Want, GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.033f, 12.f);
	if (NewRate <= 0.f) return;
	OneShotLeft = OneShotLeft * OneShotRate / NewRate; // (what is left of the clip, at the new rate)
	OneShotRate = NewRate;
	if (CurrentClip == OneShot && Body)
		if (UAnimSingleNodeInstance* I = Body->GetSingleNodeInstance()) I->SetPlayRate(NewRate);
}

float AAthlete::OneShotKeyIn() const
{
	if (InPlanScene()) return PlanKey >= 0.f && PlanRate > 0.f ? (PlanKey - PlanClipT) / PlanRate : NAN;
	if (!OneShot || OneShotLeft <= 0.f || OneShotKeyT < 0.f || OneShotRate <= 0.f) return NAN;
	return (OneShotKeyT - OneShotClipT()) / OneShotRate;
}

void AAthlete::PlayOneShot(UAnimationAsset* Clip)
{
	PlayOneShotFrom(Clip, 0.f);
}

void AAthlete::PlayPreSnapShot(UAnimationAsset* Clip)
{
	if (!Clip || bRagdoll) return;
	PlayOneShotFrom(Clip, 0.f);
	bPreShot = true;
}

void AAthlete::PlayOneShotFrom(UAnimationAsset* Clip, float Start)
{
	if (!Clip || bRagdoll) return;
	DropPlanScene();
	OneShot = Clip;
	bPreShot = false;
	bOneShotCatch = false;
	bOneShotPA = false;
	OneShotAge = 0.f;
	OneShotStart = Start;
	OneShotPos = Start;
	OneShotKeyT = -1.f; // (the timed starts set it after: a throw's release, a catch's contact)
	bOneShotDrop = false;
	RunDblOn = nullptr; // (a run double's part sets it again: PlayRepRunDouble)
	OneShotRate = 1.f + StyleJitter * 0.07f; // each player's own timing, within 7 %
	// (two frames short of the end: several captures' last frame snaps back - the falls already stop a frame short -
	// and a one-shot played to its very end showed it, a 65 cm jump of a rusher's feet on a win's last frame, p36)
	OneShotLeft = FMath::Max(0.05f, Clip->GetPlayLength() - Start - 0.07f) / OneShotRate;
	UE_LOG(LogTemp, Verbose, TEXT("TAG one-shot %s #%d"), *Clip->GetName(), Player ? Player->number : -1);
	// restart if the same clip is already playing - crossfaded: clearing CurrentClip to force the restart also skipped
	// StartBodyAsset's blend (it eases out of a previous clip only), and a rusher whose shed fired twice snapped from
	// mid club back to its first frame, a 93 cm one-frame jump of his feet (to9 c034)
	if (CurrentClip == Clip) bRestartClip = true;
}

void AAthlete::PlayClip(UAnimationAsset* Clip, bool bLoop, float Rate, float StartPos)
{
	if (!Clip) return;
	if (bInMatch || CurrentClip != Clip || bRestartClip)
	{
		const bool bRestart = bRestartClip && CurrentClip == Clip && !bInMatch;
		bRestartClip = false;
		StartBodyAsset(Clip, bLoop);
		if (StartPos > 0.f || bRestart)
			if (UAnimSingleNodeInstance* I = Body->GetSingleNodeInstance()) I->SetPosition(StartPos, false);
	}
	if (UAnimSingleNodeInstance* I = Body->GetSingleNodeInstance()) I->SetPlayRate(Rate);
}

void AAthlete::StartBodyAsset(UAnimationAsset* Asset, bool bLoop)
{
	if (UTagMotionMatchInstance* M = MatchInstance())
	{
		// PlayAnimation would swap in a plain single node instance; drive ours directly
		M->bMatch = false;
		M->SetAnimationAsset(Asset, bLoop);
		M->SetPlaying(true);
	}
	else
	{
		Body->PlayAnimation(Asset, bLoop);
	}
	// ease the visible body out of the previous clip or motion matched move (stance -> snap, throw -> run, ...)
	if ((CurrentClip || bInMatch) && MHBody)
		if (UTagRetargetAnimInstance* R = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance())) ++R->Proc.ClipSerial;
	bInMatch = false;
	CurrentClip = Asset;
}

UTagMotionMatchInstance* AAthlete::MatchInstance() const
{
	return FAthleteAssets::Get().bMotionMatch ? Cast<UTagMotionMatchInstance>(Body->GetAnimInstance()) : nullptr;
}

void AAthlete::RecordTrajectory()
{
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	const FTransform T = Body->GetComponentTransform();
	// a teleport (new play, get-up offset) is not motion: start the history over
	if (TrajPos.Num() && FVector::Dist2D(TrajPos.Last(), T.GetLocation()) > 150.f) { TrajPos.Reset(); TrajRot.Reset(); TrajTime.Reset(); }
	if (TrajTime.Num() && Now - TrajTime.Last() < 0.05) return;
	TrajPos.Add(T.GetLocation());
	TrajRot.Add(T.GetRotation());
	TrajTime.Add(Now);
	while (TrajTime.Num() > 2 && Now - TrajTime[0] > 1.0) { TrajPos.RemoveAt(0); TrajRot.RemoveAt(0); TrajTime.RemoveAt(0); }
}

int32 AAthlete::BodyClass() const
{
	if (!Player) return -1;
	switch (Player->pos)
	{
	case tag::Pos::OT: case tag::Pos::OG: case tag::Pos::C: case tag::Pos::DE: case tag::Pos::DT: return 0;
	case tag::Pos::LB: case tag::Pos::TE: case tag::Pos::FB: return 1;
	case tag::Pos::RB: return Player->weightLb >= 225.0 ? 1 : 2; // (a power back runs like a linebacker, a scat back like a receiver)
	case tag::Pos::WR: case tag::Pos::CB: case tag::Pos::S: return 2;
	default: return Player->weightLb >= 235.0 ? 1 : 2;           // (quarterbacks, kickers, punters by their build)
	}
}

bool FAthleteAssets::StyleSetsOn()
{
	static const bool bOn = FParse::Param(FCommandLine::Get(), TEXT("TagStyleSets")) && !FParse::Param(FCommandLine::Get(), TEXT("TagNoStyleSets"));
	return bOn;
}

bool FAthleteAssets::SignatureOn()
{
	static const bool bOn = !FParse::Param(FCommandLine::Get(), TEXT("TagNoSignature"));
	return bOn;
}

bool FAthleteAssets::SigClassSets()
{
	// (on by default: 25 Nov, 40 clips each, the stars' moving frames in their own class's set 53-80 % -> 89-98 % against
	// 56-66 % for everyone else, and 4+ men on one loop 0.205-0.216 -> 0.191, the old code's 0.191. -TagNoSigClassSets)
	static const bool bOn = SignatureOn() && !FParse::Param(FCommandLine::Get(), TEXT("TagNoSigClassSets")) && !FParse::Param(FCommandLine::Get(), TEXT("TagNoStyleSets"));
	return bOn;
}

bool FAthleteAssets::ClassSetsLoad()
{
	return StyleSetsOn() || SigClassSets();
}

int32 FAthleteAssets::SignatureSet(int32 Gait, int32 Cls, uint32 Sig, int32 Fallback) const
{
	if (Gait < 0 || Gait > 2 || Cls < 0 || Cls > 2) return Fallback;
	if (!bMMSetCensus[Gait])
	{
		// what each style set's loops were filmed on (FAthleteAssets::CaptureClass), once the databases are in
		int32 Any = 0;
		for (int32 v = 0; v < 6; ++v)
			for (const UPoseSearchDatabase* Db : MMMoveV[Gait][v])
				if (Db)
					for (int32 i = 0; i < Db->GetNumAnimationAssets(); ++i)
						if (const UObject* Asset = Db->GetAnimationAsset(i))
						{
							const int32 Cc = CaptureClass(Asset->GetName());
							++MMSetClassN[Gait][v][FMath::Clamp(Cc + 1, 0, 4)];
							++Any;
						}
		if (!Any) return Fallback;
		bMMSetCensus[Gait] = true;
	}
	// his class's share of the set's loops (the tired ones are not his); ties go round by his number
	int32 Best = Fallback;
	float BestShare = -1.f;
	for (int32 k = 0; k < 6; ++k)
	{
		const int32 v = static_cast<int32>((Sig + static_cast<uint32>(k)) % 6u);
		const int32* N = MMSetClassN[Gait][v];
		const int32 Total = N[0] + N[1] + N[2] + N[3];
		if (Total <= 0) continue;
		const float Share = static_cast<float>(N[Cls + 1]) / static_cast<float>(Total);
		if (Share > BestShare + 1e-4f) { BestShare = Share; Best = v; }
	}
	return Best;
}

void AAthlete::SetupSignature()
{
	SigId = 0;
	SigCadence = 1.f;
	SigLeanDeg = 0.f;
	if (!Player) return;
	// FNV-1a over his name and position: the same man the same way every game, whatever order the roster lists him in
	uint32 H = 2166136261u;
	auto Mix = [&H](const std::string& S) { for (const char Ch : S) { H ^= static_cast<uint8>(Ch); H *= 16777619u; } H ^= 0x7cu; H *= 16777619u; };
	Mix(Player->first);
	Mix(Player->last);
	Mix(std::string(tag::posName(Player->pos)));
	SigId = H & 0x3fffffffu;
	if (!FAthleteAssets::SignatureOn()) return;
	// his gait from his frame and his ratings against the men of his position (a body class's look is its captures'):
	// tall and light for the position, and fast rather than quick off the mark, runs long and upright; short and heavy
	// for it, quick feet and power, short, low and quick. (+1 the long strider, -1 compact)
	// (against one league-wide norm, 25 Nov p4new's first minute: every lineman and back came out at 0.99-1.02 - a tall
	// heavy man cancels out - and the spread was all in the secondary)
	// (and with the league's own position norms, Sim/League.cpp arch(): a first try on NFL means put 80 of 111 men past
	// 1.0 - 0.95 the floor for most - since the generator's speed runs above accel and agility for most positions)
	// height mean, sd (in); weight mean, sd (lb); speed - (accel + agility) / 2 at the position's means; break tackle mean
	static const double PosN[15][6] = {
		{75.0, 2.0, 222.0, 10.0, -3.0, 45.0}, {70.5, 1.5, 214.0, 10.0, 1.0, 76.0}, {72.0, 1.0, 245.0, 8.0, 2.0, 70.0},
		{73.0, 2.2, 200.0, 12.0, 3.0, 50.0}, {77.0, 1.2, 252.0, 8.0, 4.0, 66.0}, {78.0, 1.0, 315.0, 10.0, -6.0, 35.0},
		{76.5, 1.0, 315.0, 10.0, -7.0, 35.0}, {75.5, 1.0, 305.0, 8.0, -8.0, 35.0}, {76.5, 1.2, 268.0, 12.0, 0.0, 35.0},
		{75.0, 1.0, 310.0, 12.0, -4.0, 35.0}, {74.0, 1.0, 238.0, 8.0, 3.0, 35.0}, {71.5, 1.4, 192.0, 7.0, 3.5, 35.0},
		{72.5, 1.2, 206.0, 8.0, 4.5, 35.0}, {72.0, 1.5, 195.0, 10.0, -2.5, 35.0}, {74.0, 1.5, 210.0, 10.0, -2.5, 35.0}};
	const double* Nm = PosN[FMath::Clamp(static_cast<int32>(Player->pos), 0, 14)];
	const double Hin = Player->heightIn > 50.0 ? Player->heightIn : Nm[0];
	const double Wlb = Player->weightLb > 120.0 ? Player->weightLb : Nm[2];
	const tag::Ratings& R = Player->r;
	const double Burst = 0.5 * (R.accel + R.agility);
	const double Own = static_cast<double>((SigId >> 4) % 1000) / 500.0 - 1.0; // (a little of his own on top)
	const double Long = FMath::Clamp(0.35 * (Hin - Nm[0]) / Nm[1] - 0.35 * (Wlb - Nm[2]) / Nm[3] + 0.25 * (R.speed - Burst - Nm[4]) / 5.0
		- 0.1 * (R.breakTackle - Nm[5]) / 6.0 + 0.3 * Own, -1.0, 1.0);
	SigCadence = static_cast<float>(1.0 - 0.05 * Long);
	SigLeanDeg = static_cast<float>(-2.5 * Long);
	if (IsStarMan())
	{
		UE_LOG(LogTemp, Display, TEXT("TAG signature #%d %s (star): %08x cadence %.3f lean %.1f"), Player->number, UTF8_TO_TCHAR(tag::posName(Player->pos)), SigId, SigCadence, SigLeanDeg);
	}
	else
	{
		UE_LOG(LogTemp, Display, TEXT("TAG signature #%d %s: %08x cadence %.3f lean %.1f"), Player->number, UTF8_TO_TCHAR(tag::posName(Player->pos)), SigId, SigCadence, SigLeanDeg);
	}
}

bool AAthlete::IsStarMan() const
{
	return Player && Player->grade >= tag::StarGrade::Superstar; // (Superstars and X-Factors: Sim/Abilities.h)
}

int32 AAthlete::SigBase(int32 Slot) const
{
	if (!Player) return 0;
	if (!FAthleteAssets::SignatureOn()) return Player->id;
	uint32 H = (SigId ^ (static_cast<uint32>(Slot) * 0x9E3779B9u)) * 2654435761u;
	H ^= H >> 15;
	return static_cast<int32>(H & 0x3fffffffu);
}

int32 AAthlete::SigSeq(int32 Slot, int32 Seq) const
{
	if (!Player || !FAthleteAssets::SignatureOn()) return Seq;
	const int32 B = SigBase(Slot);
	if (IsStarMan()) return B;                                    // a star's own, every time
	return (FMath::Abs(Seq) % 3 == 2) ? Seq : B + (FMath::Abs(Seq) / 3) % 2; // his two; every third the game's rotation
}

int32 FAthleteAssets::CaptureClass(const FString& Name)
{
	// the pack names its locomotion by the body it filmed (MG_BIGMAN_*, MG_NonBC_BigGuy_*, MG_Loco_Heavy_*, MG_LB_Med_*,
	// MG_NonBC_Bruiser_*, MG_NonBC_Agile_*, MG_NonBC_WR_*, PrePlay_DB_*, KickReturn); the authored loops (A_TAG_Loco_*) by
	// the capture each was cut from (Tools/Anim/mocap_map.LOCO). The same rules as Tools/Art/mm_style_sets_hero.py.
	// (FString::Contains ignores case)
	auto Any = [&Name](std::initializer_list<const TCHAR*> L) { for (const TCHAR* T : L) if (Name.Contains(T)) return true; return false; };
	if (Any({TEXT("Fatigued")})) return 3;
	if (Any({TEXT("BIGMAN"), TEXT("BigGuy"), TEXT("Heavy"), TEXT("Dline"), TEXT("Run_Back_Big"), TEXT("Line_DL_Jog")})) return 0;
	if (Any({TEXT("LB_Med"), TEXT("MG_LB_"), TEXT("Bruiser"), TEXT("Loco_Run_LB"), TEXT("Loco_Jog_LB"), TEXT("Loco_Run_Back"), TEXT("Loco_Run_Side"),
		TEXT("Line_BackDiag_Fast"), TEXT("Line_BackDiag_Run"), TEXT("Line_Side_Run"), TEXT("Walk_Back_Slow"), TEXT("Loco_Walk_Side"),
		TEXT("Shuffle_LB"), TEXT("Line_Back_Walk"), TEXT("Line_Bounce"), TEXT("Idle_LB")})) return 1;
	if (Any({TEXT("Agile"), TEXT("_WR_"), TEXT("_DB_"), TEXT("KickReturn"), TEXT("Backpedal_To_Run"), TEXT("Loco_Run_Diag")})) return 2;
	return -1;
}

void AAthlete::SetSimFuture(const tag::PlaySim& Sim, const tag::Ent& E, int32 Dir, float Alpha)
{
	if (E.userControlled) UserFrame = GFrameCounter;
	if (E.state == tag::EntState::Route) RouteFrame = GFrameCounter; // (the break probe's groups, with or without the forecast)
	static const bool bOff = FParse::Param(FCommandLine::Get(), TEXT("TagNoSimFuture"));
	static const bool bAll = FParse::Param(FCommandLine::Get(), TEXT("TagSimFutureAll"));
	// (a pursuer's want turns with his man every tick: held, it is the least sure of the three forecasts)
	static const bool bNoPursue = FParse::Param(FCommandLine::Get(), TEXT("TagSimFutureNoPursue"));
	if (bOff) return;
	// whose path the sim knows: the stick's man (his want is the stick's, held), a route runner (his route), a pursuer
	const int32 Slot = E.userControlled ? Sim.slotOf(&E) : -1;
	const tag::UserInput* Pad = Slot == 0 ? &Sim.input : (Slot > 0 && Slot - 1 < static_cast<int32>(Sim.mates.size()) ? &Sim.mates[Slot - 1].input : nullptr);
	const bool bStick = Pad && tag::len(Pad->move) >= 0.05;
	uint8 Kind = 0;
	if (bStick) Kind = 2;
	else if (E.state == tag::EntState::Route && !E.route.empty() && Sim.ball.mode != tag::BallMode::Air) Kind = 1;
	else if ((E.state == tag::EntState::Pursue && !bNoPursue) || bAll) Kind = 3;
	if (!Kind) return;
	SimFutFrame = GFrameCounter;
	SimFutLag = (1.f - FMath::Clamp(Alpha, 0.f, 1.f)) * static_cast<float>(tag::SIM_DT);
	if (Kind == SimFutKind && Sim.serial == SimFutSerial && Sim.t == SimFutT) return; // (the sim has not stepped since)
	SimFutKind = Kind;
	SimFutSerial = Sim.serial;
	SimFutT = Sim.t;
	// the sim's own motion law, read only: PlaySim::move steers his velocity toward his want (steerVel: the sprint curve,
	// braking, cornering grip), adds what is left of an impulse (a juke, a catch) and caps it at his top speed; a route
	// runner's want is his route's next point as PlaySim::predictPos has it (the press release first)
	constexpr double H = 1.0 / 30.0;
	tag::V2 P = E.pos, V = E.vel;
	size_t Idx = E.routeIdx;
	double Press = E.pressDelay, ImpLeft = E.impulseT;
	const double Fade = E.hasBall && E.state == tag::EntState::Carrier
		? FMath::Max(0.86, 0.96 - FMath::Max(0.0, E.sprintT - 2.5) * (0.04 - E.r().stamina * 0.0002)) : 1.0;
	const double VCap = E.vmax * Fade;
	SimFut[0] = TagCoords::ToWorld(P.x, P.y, Dir);
	for (int32 k = 1; k < static_cast<int32>(UE_ARRAY_COUNT(SimFut)); ++k)
	{
		tag::V2 Want = E.want;
		if (Kind == 1)
		{
			if (Press > 0) { Want = tag::scale(tag::norm(tag::V2{0.3, -E.outSign * 0.6}), 1.5); Press -= H; }
			else Want = Sim.routeWant(&E, P, V, Idx);
		}
		V = Sim.steerVel(&E, V, Want, H);
		if (ImpLeft > 0) { V = tag::add(V, tag::scale(E.impulseRate, FMath::Min(H, ImpLeft))); ImpLeft -= H; }
		const double Sp = tag::len(V);
		if (Sp > VCap) V = tag::scale(V, VCap / Sp);
		P = tag::add(P, tag::scale(V, H));
		SimFut[k] = TagCoords::ToWorld(P.x, P.y, Dir);
	}
}

bool AAthlete::DriveMotionMatching(const FVector& VelWorld, float SimYaw, float Dt, bool bCrouch)
{
	UTagMotionMatchInstance* M = MatchInstance();
	FAthleteAssets& A = FAthleteAssets::Get();
	if (!M || !A.MotionMatchReady()) return false;
	if (bCrouch && A.MMCrouch[0].IsEmpty()) return false; // no crouch data: the crouch blend space
	// velocity and acceleration as measured by MeasureMotion (the sim's velocity field goes stale when play stops:
	// positions freeze, the velocity keeps its last value, which read to the search as "standing, about to sprint")
	static const bool bNoAccel = FParse::Param(FCommandLine::Get(), TEXT("TagMMNoAccel"));
	if (bNoAccel) SmoothedAccel = FVector::ZeroVector;
	// what he is asked to do: the sim's velocity, plus making up the body's lag behind its spot (3/s of all but the last
	// 8 cm, at most 2 m/s): the search then picks, and the stride stretches, for the body to arrive where the sim is
	static const bool bFollowOn = !FParse::Param(FCommandLine::Get(), TEXT("TagNoFollow"));
	// the matched body's root velocity in the world, as the blend stack played it last evaluation (zero: not known)
	FVector RootVelW = FVector::ZeroVector;
	if (M->bRootDeltaValid && bInMatch && MHBody)
	{
		RootVelW = (M->bRootRotValid ? M->RootRotW : MHBody->GetComponentQuat()).RotateVector(M->RootDelta) / M->RootDeltaDt;
		RootVelW.Z = 0.f;
	}
	if (MHBody)
		if (UTagRetargetAnimInstance* RI = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()))
		{
			// (the capture's root velocity, unwarped: the verdict is taken on the capture's pose before the layers)
			RI->Proc.bRootVelValid = M->bRootDeltaValid && bInMatch;
			RI->Proc.RootVelCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(RootVelW);
		}
	FVector V = PrevVel;
	if (bFollowOn)
	{
		const float L = VisOffset.Size2D();
		if (L > 8.f) V -= VisOffset.GetSafeNormal2D() * FMath::Min((L - 8.f) * 2.5f, CatchUpCm); // (what Drive's drift closes: the legs run it)
	}
	(void)VelWorld;

	// trajectory of the source body component: recorded history, now, and 1.6 s of prediction
	// (accelerate for half a second, never brake through zero, top speed 10.5 m/s; facing keeps its offset from the
	// direction of travel, so a backpedal stays a backpedal and a runner turns with his path)
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	const FTransform Cur = Body->GetComponentTransform();
	const FQuat Rel = Body->GetRelativeRotation().Quaternion();
	FTransformTrajectory& Tr = M->Trajectory;
	Tr.Samples.Reset();
	for (int32 i = 0; i < TrajTime.Num(); ++i)
		if (Now - TrajTime[i] > 1e-3)
		{
			FTransformTrajectorySample S;
			S.Position = TrajPos[i];
			S.Facing = TrajRot[i];
			S.TimeInSeconds = static_cast<float>(TrajTime[i] - Now);
			Tr.Samples.Add(S);
		}
	{
		FTransformTrajectorySample S;
		S.Position = Cur.GetLocation();
		S.Facing = Cur.GetRotation();
		S.TimeInSeconds = 0.f;
		Tr.Samples.Add(S);
	}
	const float Speed = V.Size();
	const float VelYaw0 = Speed > 60.f ? FMath::RadiansToDegrees(FMath::Atan2(V.Y, V.X)) : SimYaw;
	const float FaceOff = FMath::FindDeltaAngleDegrees(VelYaw0, SimYaw); // facing relative to travel
	FVector P = Cur.GetLocation(), Vel = V;
	float Yaw = SmoothedYaw;
	bool bStopped = false;
	float FutSpeed = Speed;
	const float H = 0.05f;
	static const bool bNoIntent = FParse::Param(FCommandLine::Get(), TEXT("TagMMNoIntent"));
	// (only for a start from rest - a release off the line, a back taking the handoff: there the measured acceleration is
	// still nothing. Used all through the play it asked for more than the sim then did, the search picked faster clips
	// than the men ran, and the planted feet of matched runs travelled 19 cm/s against 7 without it - p19 / p20n.)
	// the sim's own forecast where it has one (SetSimFuture, this frame): the route's break, the stick's cut, a pursuer's
	// angle are in the query before the body is into them - the search sees the cut when it is asked for, not once the
	// measured acceleration has turned. The path is the sim's from where his body is (the sim's displacement from its spot
	// as shown, plus the same catch-up of the body's lag as above), on the sim's clock (the shown frame is SimFutLag behind
	// its latest step). The facing rule below is the same.
	const bool bSimFut = SimFutFrame == GFrameCounter && SimFutKind != 0;
	auto SimFutAt = [this](float T) -> FVector
	{
		const float X = T - SimFutLag; // seconds after the sim's latest step
		if (X <= 0.f) return SimFutLag > 1e-4f ? FMath::Lerp(LastSimLoc, SimFut[0], FMath::Clamp(T / SimFutLag, 0.f, 1.f)) : SimFut[0];
		const float F = FMath::Min(X * 30.f, static_cast<float>(static_cast<int32>(UE_ARRAY_COUNT(SimFut)) - 1) - 1e-3f);
		const int32 I0 = FMath::FloorToInt32(F);
		return FMath::Lerp(SimFut[I0], SimFut[I0 + 1], F - static_cast<float>(I0));
	};
	FVector CatchDir = FVector::ZeroVector;
	float CatchLen = 0.f, CatchSp = 0.f;
	if (bSimFut && bFollowOn)
		if (const float L = VisOffset.Size2D(); L > 8.f)
		{
			CatchDir = -VisOffset.GetSafeNormal2D();
			CatchLen = L - 8.f;
			CatchSp = FMath::Min((L - 8.f) * 2.5f, 200.f);
		}
	const bool bIntent = !bNoIntent && !bSimFut && IntentFrame == GFrameCounter && Speed < 150.f && IntentVelW.SizeSquared2D() > 300.f * 300.f;
	for (int32 k = 1; k <= 32; ++k)
	{
		const float t = k * H;
		if (bSimFut)
		{
			FVector D = SimFutAt(t) - LastSimLoc;
			D.Z = 0.f;
			const FVector Pn = Cur.GetLocation() + D + CatchDir * FMath::Min(CatchLen, CatchSp * t);
			Vel = (Pn - P) / H;
			P = Pn;
		}
		else
		{
		const FVector Acc = (t <= 0.5f && !bStopped) ? SmoothedAccel : FVector::ZeroVector;
		FVector Vn = Vel + Acc * H;
		// with the sim's intent: toward the velocity it is steering for, as fast as a man changes his (6 m/s2 speeding
		// up or turning, 9 braking)
		if (bIntent)
		{
			const FVector To = IntentVelW - Vel;
			const bool bBraking = IntentVelW.SizeSquared2D() < Vel.SizeSquared2D();
			Vn = t <= 0.6f ? Vel + To.GetClampedToMaxSize((bBraking ? 900.f : 450.f) * H) : Vel;
		}
		if (Speed > 30.f && FVector::DotProduct(Vn, Vel) <= 0.f) { Vn = FVector::ZeroVector; bStopped = true; }
		Vn = Vn.GetClampedToMaxSize(1050.f);
		P += (Vel + Vn) * 0.5f * H;
		Vel = Vn;
		}
		const float Sp = Vel.Size();
		const float TargetYaw = Sp > 100.f && Speed > 100.f ? FMath::RadiansToDegrees(FMath::Atan2(Vel.Y, Vel.X)) + FaceOff : SimYaw;
		Yaw += FMath::FindDeltaAngleDegrees(Yaw, TargetYaw) * FMath::Clamp(H * 10.f, 0.f, 1.f);
		if (k == 12) FutSpeed = Sp; // 0.6 s out
		if (k % 2 == 0)
		{
			FTransformTrajectorySample S;
			S.Position = P;
			S.Facing = FQuat(FRotator(0.f, Yaw, 0.f)) * Rel;
			S.TimeInSeconds = t;
			Tr.Samples.Add(S);
		}
	}

	// databases, the way the sample's chooser splits them: moving (loops, starts, plants, spins) or stopping / standing
	// (stops, idles, turns in place), by gait with hysteresis (sample speeds ~ walk 2, run 4.5, sprint 7 m/s)
	const float GaitSpeed = FMath::Max(Speed, FutSpeed);
	if (MMGait == 0 && GaitSpeed > 320.f) MMGait = 1;
	if (MMGait == 1 && GaitSpeed < 260.f) MMGait = 0;
	if (MMGait == 1 && GaitSpeed > 680.f) MMGait = 2; // (a wider band: a man running 5.6-6.4 m/s flipped run <-> sprint)
	if (MMGait == 2 && GaitSpeed < 520.f) MMGait = 1;
	// the stop / idle databases only once he is really slowing to a stand: from 4.5 m/s a predicted stop searched them and
	// an idle loop played under a man still moving 1-4 m/s (80-100 cm of slide per plant in the p3 capture)
	// (latched: on above the old line, off only after 0.15 s well below it)
	const bool bMovingRaw = FutSpeed > 50.f || Speed > 250.f;
	M->StillFor = (FutSpeed < 30.f && Speed < 150.f) ? M->StillFor + Dt : 0.f;
	if (bMovingRaw) M->bMovingLatch = true;
	else if (M->StillFor > 0.15f) M->bMovingLatch = false;
	const bool bMoving = M->bMovingLatch;
	// (the back coming out of the two-man handoff with the ball is running already: past the starts, which begin from a
	// stance - on every filmed exchange the start set put him into a crouched first step at 3 m/s, h2)
	if (bMeshBack && !bInMatch && Speed > 250.f && !(OneShot && OneShotLeft > 0.f))
	{
		MovingTime = FMath::Max(MovingTime, 0.6f);
		bMeshBack = false;
	}
	MovingTime = bMoving ? MovingTime + Dt : 0.f;
	// pivot: the predicted path turns sharply in the next half second (cut, plant, break on the ball)
	bool bPivot = false;
	{
		const FTransformTrajectorySample S5 = Tr.GetSampleAtTime(0.5f), S4 = Tr.GetSampleAtTime(0.4f);
		const FVector VFut = (S5.Position - S4.Position) / 0.1f;
		if (Speed > 150.f && VFut.Size2D() > 100.f)
			bPivot = FVector::DotProduct(V.GetSafeNormal2D(), VFut.GetSafeNormal2D()) < 0.7f; // > ~45 deg
	}
	// a fresh pick only when the kind of set changes in a way the playing clip cannot carry over: a start running out, a
	// stop beginning or ending, the crouch coming or going. A new gait band or the pivot set lets the loop play on until
	// the search finds better (UTagMotionMatchInstance::bForceOnDbChange)
	{
		const int32 Fam = !bMoving ? 0 : MovingTime < 0.6f ? 1 : bPivot ? 2 : 3;
		const int32 Last = M->LastDbFamily;
		// (a standing start hands over to the loops softly; a crouched start must end, see bForceOnDbChange)
		// (and the moment he gets the ball or gives it up: a back taking the handoff at a run kept his empty-handed sprint,
		// a soft change letting the playing clip run on)
		const bool bBallNow = bHasBallF && A.MMBallMove[MMGait].Num() > 0;
		M->bForceOnDbChange = Last < 0 || bCrouch != M->bLastDbCrouch || bBallNow != M->bLastDbBall || (Fam != Last && (Fam == 0 || Last == 0 || (Last == 1 && bCrouch)));
		M->LastDbFamily = Fam;
		M->bLastDbCrouch = bCrouch;
		// (a man who has just got the ball: half a second without the continuing pose, so the search lands on a ball-carrier
		// loop - at the default 0.15 s a back taking a handoff at full speed kept his empty-handed sprint for 1.2 s, bc4 c003)
		if (bBallNow && !M->bLastDbBall) { M->ForceHoldSecs = 0.5f; ++M->ForceSerial; }
		if (bBallNow != M->bLastDbBall)
			UE_LOG(LogTemp, Display, TEXT("TAG carrier loops %s: #%d gait %d moving %d t %.2f pivot %d crouch %d fam %d force %d"), bBallNow ? TEXT("on") : TEXT("off"),
				Player ? Player->number : -1, MMGait, bMoving ? 1 : 0, MovingTime, bPivot ? 1 : 0, bCrouch ? 1 : 0, Fam, M->bForceOnDbChange ? 1 : 0);
		M->bLastDbBall = bBallNow;
		// a carrier past his start still on an empty-handed clip: a fresh pick (twice a second at most). The change of set
		// alone let the continuing pose win: a kick returner ran his whole return on a 3 s sprint start, a back taking the
		// handoff kept his empty-handed sprint 1.2 s (bc5 c001 / c003)
		M->BallForceCool -= Dt;
		if (bBallNow && Fam >= 2 && !bCrouch && M->bMatch && M->BallForceCool <= 0.f)
			if (const UAnimationAsset* Ma = M->GetMatchedAsset())
				if (!Ma->GetName().Contains(TEXT("_BC_")))
				{
					M->ForceHoldSecs = 0.3f;
					++M->ForceSerial;
					M->BallForceCool = 0.5f;
					UE_LOG(LogTemp, Display, TEXT("TAG carrier refresh: #%d off %s t %.2f"), Player ? Player->number : -1, *Ma->GetName(), MovingTime);
				}
		// (the dwell lets a search through when the move changes: with the sim's forecast, the move a quarter second ahead,
		// so the pick for a break or a cut is free to change as it starts rather than once he is into it)
		M->SimVel = V;
		if (bSimFut)
		{
			const FVector Ahead = (Tr.GetSampleAtTime(0.3f).Position - Tr.GetSampleAtTime(0.2f).Position) / 0.1f;
			if (Ahead.SizeSquared2D() > 1.f) M->SimVel = FVector(Ahead.X, Ahead.Y, 0.f);
		}
		M->bUserMan = IsUserMan();
	}
	if (bCrouch)
		M->SetDatabases(!bMoving ? A.MMCrouch[3] : MovingTime < 0.6f ? A.MMCrouch[1] : bPivot ? A.MMCrouch[2] : A.MMCrouch[0]);
	else
	{
		// his style's sets (a third of the men on each: the same gait does not mean the same capture)
		// (-TagSigSets: a Superstar or X-Factor on the set with the most captures of his body, the same full-size set -
		// SignatureSet; -TagSigSetsAll: everyone. Otherwise by roster id, which spreads a team over the six)
		static const bool bSigSetsAll = FParse::Param(FCommandLine::Get(), TEXT("TagSigSetsAll"));
		// (opt in, -TagSigSets: 25 Nov, 40 clips, with the stars' class sets in it added nothing to their in-class share
		// - 84-96 % either way - and put 4+ men on one loop 0.184 -> 0.200, the agile stars all on the one set)
		static const bool bNoSigSets = !FParse::Param(FCommandLine::Get(), TEXT("TagSigSets"));
		const int32 SvId = Player ? FMath::Abs(Player->id) % 6 : 0;
		const int32 Sv = Player && !bNoSigSets && FAthleteAssets::SignatureOn() && (bSigSetsAll || IsStarMan()) ? A.SignatureSet(MMGait, BodyClass(), SigId, SvId) : SvId;
		// with the ball: the ball carrier's loops, the ball tucked as Madden captured it
		const bool bBall = bHasBallF && A.MMBallMove[MMGait].Num() > 0;
		// and his body's: the set's loops of his class first, the other classes' at a cost (FAthleteAssets::MMMoveC)
		// (opt-in, -TagStyleSets: measured 24 Nov over 40 clips against the style sets, it took big men off the agile
		// captures 28.5 -> 5.1 % and agile men off the big ones 13.4 -> 2.4 %, and kept every fresh man off the tired gaits
		// (9866 frames -> 0), but with half the captures to choose from more men fell on one loop at once: frames with 4+
		// men on the same loop 0.161 -> 0.175, 0.197 -> 0.246 over the first 8 clips, 0.199 there without the class sets)
		// (a Superstar's or X-Factor's own class first whatever -TagStyleSets says - his signature, few men, so few clones:
		// FAthleteAssets::SigClassSets, -TagNoSigClassSets)
		static const bool bStyleAll = FAthleteAssets::StyleSetsOn();
		const bool bNoStyle = !bStyleAll && !(FAthleteAssets::SigClassSets() && IsStarMan());
		// -TagStyleGaits=<letters>: the gaits whose loops go by body class (W walk, R run, S sprint; all three by default)
		static const FString StyleGaits = [] { FString V = TEXT("WRS"); FParse::Value(FCommandLine::Get(), TEXT("TagStyleGaits="), V); return V.ToUpper(); }();
		const bool bGaitStyled = StyleGaits.Contains(MMGait == 0 ? TEXT("W") : MMGait == 1 ? TEXT("R") : TEXT("S"));
		const int32 Cls = bNoStyle || !A.bMMStyle || !bGaitStyled ? -1 : BodyClass();
		// (Which: 0 the loops, 1 the starts, 2 the pivots)
		auto ByClass = [&A, Cls, Sv, this](int32 Which, const TArray<UPoseSearchDatabase*>& Style) -> const TArray<UPoseSearchDatabase*>&
		{
			if (Cls < 0) return Style;
			const TArray<UPoseSearchDatabase*>& Own = Which == 1 ? A.MMStartC[MMGait][Sv][Cls] : Which == 2 ? A.MMPivotC[MMGait][Sv][Cls] : A.MMMoveC[MMGait][Sv][Cls];
			return Own.Num() ? Own : Style;
		};
		const TArray<UPoseSearchDatabase*>& Set = !bMoving ? (A.MMStopV[MMGait][Sv].Num() ? A.MMStopV[MMGait][Sv] : A.MMStop[MMGait])
			: MovingTime < 0.6f ? (bBall ? A.MMBallStart[MMGait] : ByClass(1, A.MMStartV[MMGait][Sv]))
			: bPivot ? (bBall ? A.MMBallPivot[MMGait] : ByClass(2, A.MMPivotV[MMGait][Sv])) : (bBall ? A.MMBallMove[MMGait] : ByClass(0, A.MMMoveV[MMGait][Sv]));
		// a tired man (late in a long drive: Player::fatigue over 0.35) may take the pack's tired jogs and runs, once the
		// play's first two seconds are past (nobody comes off the snap on a tired gait); a fresh man never sees them
		static float FatigueGait = FParse::Value(FCommandLine::Get(), TEXT("TagFatigueGait="), FatigueGait) ? FatigueGait : 0.35f;
		const bool bTired = Cls >= 0 && bMoving && !bBall && A.MMFatigued[MMGait] && Player && Player->fatigue > FatigueGait && (!bLiveF || LiveT > 2.f);
		if (bTired)
		{
			TArray<UPoseSearchDatabase*, TInlineAllocator<8>> WithTired(Set);
			WithTired.Add(A.MMFatigued[MMGait]);
			M->SetDatabases(WithTired);
		}
		else M->SetDatabases(Set);
		// -TagHlFull / the stats runs: what his matched moving frames are filmed on, by his class (and the tired gait by
		// whether he is tired) - "TAG style share" in the log
		static const bool bStyleStats = TagAnimStats() || FParse::Param(FCommandLine::Get(), TEXT("TagHlFull"));
		if (bStyleStats && bMoving && Speed > 150.f)
		{
			static int64 Frames[4][5] = {}; // [his class + 1: none, big, medium, agile][the clip's: general, big, medium, agile, tired]
			static int64 TiredOn[2] = {0, 0}; // tired-gait frames on a man [fresh, tired]
			static double LastDump = 0.0;
			static TMap<const UAnimationAsset*, int32> ClipClass;
			if (const UAnimationAsset* Ma = M->GetMatchedAsset())
			{
				int32* Cc = ClipClass.Find(Ma);
				if (!Cc) Cc = &ClipClass.Add(Ma, FAthleteAssets::CaptureClass(Ma->GetName()));
				const int32 Mine = BodyClass();
				++Frames[Mine + 1][*Cc + 1 > 4 ? 4 : *Cc + 1];
				if (*Cc == 3) ++TiredOn[Player && Player->fatigue > FatigueGait ? 1 : 0];
			}
			if (Now - LastDump > 20.0)
			{
				LastDump = Now;
				auto Share = [](const int64 (&R)[5], int32 K) { int64 T = 0; for (int64 X : R) T += X; return T ? 100.0 * static_cast<double>(R[K]) / static_cast<double>(T) : 0.0; };
				UE_LOG(LogTemp, Display, TEXT("TAG style share (%s): big men on agile %.1f %% big %.1f %% medium %.1f %% general %.1f %% | medium men on agile %.1f %% big %.1f %% | agile men on big %.1f %% agile %.1f %% | tired gaits on fresh men %lld frames, on tired men %lld"),
					!bStyleAll ? (FAthleteAssets::SigClassSets() ? TEXT("style sets, stars by class") : TEXT("style sets")) : A.bMMStyle ? TEXT("body-class sets") : TEXT("not built"),
					Share(Frames[1], 3), Share(Frames[1], 1), Share(Frames[1], 2), Share(Frames[1], 0), Share(Frames[2], 3), Share(Frames[2], 1),
					Share(Frames[3], 1), Share(Frames[3], 3), TiredOn[0], TiredOn[1]);
			}
		}
	}
	// what the databases cover: with the mocap pack's locomotion (mm_build_dbs.py) 10-11 m/s forward (sprint loops),
	// 4.9 m/s sideways and 6 m/s backwards; crouched 4.4 m/s forward, 3.2 sideways, 3.9 backwards. Without the TAG
	// databases (Epic's sample alone) 7 / 3.5 / 3 m/s and 2 / 1.7 / 1.5. Above those, search a proportionally slower
	// query and play the clip faster (<= 1.5x).
	{
		const FVector Fwd = FRotator(0.f, SimYaw, 0.f).Vector();
		const float C = Speed > 1.f ? FVector::DotProduct(V / Speed, Fwd) : 1.f;
		const bool bPack = A.bMMPack;
		const float AnimMax = bCrouch ? (C >= 0.f ? FMath::Lerp(bPack ? 320.f : 170.f, bPack ? 440.f : 200.f, C) : FMath::Lerp(bPack ? 320.f : 170.f, bPack ? 390.f : 150.f, -C))
			: C >= 0.f ? FMath::Lerp(bPack ? 490.f : 350.f, bPack ? 1000.f : 700.f, C) : FMath::Lerp(bPack ? 490.f : 350.f, bPack ? 450.f : 300.f, -C);
		M->TrajectorySpeedMultiplier = FMath::Clamp(AnimMax / FMath::Max(GaitSpeed, 1.f), 1.f / 1.5f, 1.f);
		// quicker strides up to 1.1x (7 m/s capture -> 7.7 m/s); the rest of a sprinter's speed comes from a longer
		// stride (ApplyStride), not quicker feet: at 1.3x the measured cadence was ~5.5 steps/s against the ~4.6 of
		// a real sprinter at 9.4 m/s (-TagMoveTest gait log), at 1.1x ~5.3 with the step 1.6 -> 1.8 m
		static float RateCap = FParse::Value(FCommandLine::Get(), TEXT("TagMMRateCap="), RateCap) ? RateCap : 1.1f;
		M->MatchPlayRate = FMath::Min(1.f / M->TrajectorySpeedMultiplier, RateCap);
		// with the pack's loops at their true speeds the search picks the clip and a rate within 15 % of it
		static float Spread = FParse::Value(FCommandLine::Get(), TEXT("TagMMSpread="), Spread) ? Spread : 1.f;
		M->RateSpread = bPack ? Spread : 1.f;
		M->SimSpeed = Speed; // speed matching of the picked clip's root speed (UTagMotionMatchInstance)
		M->bCrouchGait = bCrouch;
		// (opt in, -TagSigGait: 25 Nov, full games, it put the held ball 30-60 cm off the hand ~10 more times a game - 84-85
		// against 74-76 with it off - and at broadcast distance the +-5 % cadence and +-2.5 deg lean barely read)
		static const bool bNoSigGait = !FParse::Param(FCommandLine::Get(), TEXT("TagSigGait"));
		M->Cadence = FAthleteAssets::SignatureOn() && !bNoSigGait && !bCrouch ? SigCadence : 1.f; // (his own: SetupSignature; the stride below makes up the speed)
		// faster still (a 10 m/s ball carrier against the 9.1 m/s the sped-up sprint covers): stretch the stride
		if (MHBody && bMoving)
			if (UTagRetargetAnimInstance* RI = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()))
			{
				// what the feet of the playing clip actually cover (its root speed at the play position x the rate it
				// plays at) against the ground the sim covers: the speed match's clamp leaves a remainder that skated
				// the planted foot (sideways, backpedal and crouched gaits most). Each step is stretched or shortened
				// along the direction of travel by that remainder.
				// (the blend stack's own root motion where it reports one: every playing clip, blended, at the rate played.
				// The estimate from the picked clip alone misses the clip being blended out for the first 0.3 s of a pick.)
				const float Eff = RootVelW.IsNearlyZero() ? M->MatchedClipSpeed * M->MatchedWantedRate * M->SpeedRate : static_cast<float>(RootVelW.Size());
				FVector ClipW = FVector::ZeroVector;
				float S = 1.f;
				if (M->bMatch && Eff > 60.f && Speed > 60.f) S = FMath::Clamp(Speed / Eff, 0.7f, bCrouch ? 1.3f : 1.35f);
				else if (!bCrouch)
				{
					const float Covered = AnimMax * RateCap;
					S = GaitSpeed > Covered ? FMath::Min(GaitSpeed / Covered, 1.25f) : 1.f;
				}
				RI->Proc.StrideScale = S;
				TelEff = M->bMatch ? Eff : 0.f;
				TelStride = S;
				// where the playing clip's root travels in the world: its own direction turned by the root's rotation as
				// shown. (Not the component's: the offset node lets a clip's own turn carry the body up to 60 degrees off the
				// sim's facing and eases it back over a quarter second, so through every turn the two differ. Read in the
				// component's frame the clip seemed to travel 25-60 degrees off the man's path - the p14 / p15 captures, a
				// fifth of all matched frames over 40 - and the warp below then turned the legs away from a path they were on.)
				ClipW = RootVelW.IsNearlyZero() ? (M->bRootRotValid ? M->RootRotW : MHBody->GetComponentQuat()).RotateVector(M->MatchedClipDir) : RootVelW;
				ClipW.Z = 0.f;
				ClipW = ClipW.GetSafeNormal();
				if (M->bRootRotValid) TelRootOff = FMath::FindDeltaAngleDegrees(MHBody->GetComponentQuat().Rotator().Yaw, M->RootRotW.Rotator().Yaw);
				// orientation warping: the angle from where the clip's root travels to where he travels, at most 40 degrees
				// (past that the search should have found a different clip), eased so a new match does not snap the hips
				float WarpWant = 0.f;
				float Ang = 0.f;
				if (M->bMatch && !ClipW.IsNearlyZero() && Eff > 80.f && Speed > 80.f)
				{
					const FVector Want2 = V.GetSafeNormal2D();
					Ang = FMath::RadiansToDegrees(FMath::Atan2(ClipW.X * Want2.Y - ClipW.Y * Want2.X, ClipW.X * Want2.X + ClipW.Y * Want2.Y));
					WarpWant = FMath::Clamp(Ang, -40.f, 40.f);
					TelAng = Ang;
				}
				// a clip that cannot cover the move: the play rate (0.75-1.25, crouched 1.5) and the stride (0.7-1.35) make up
				// a clip whose feet cover between 0.6 and 1.6 times the ground he covers, the orientation warp 40 degrees.
				// Outside that the planted foot skates by the difference (the p14 capture: a 0.65 m/s walk loop held under a
				// man jogging 3 m/s by the dwell and the continuing pose's bonus; a sideways sprint under a man who had turned
				// upfield; 36 % of matched frames skated over 1 m/s). After 0.15 s of that the next search is a fresh pick.
				{
					static const bool bNoMisfit = FParse::Param(FCommandLine::Get(), TEXT("TagMMNoMisfit"));
					bool bMisfit = false;
					if (M->bMatch && Speed > 120.f)
					{
						const float ClipSp = M->MatchedClipSpeed * FMath::Max(M->MatchedWantedRate, 0.1f);
						const float Ratio = Speed / FMath::Max(ClipSp, 1.f);
						bMisfit = Ratio > (bCrouch ? 1.85f : 1.6f) || Ratio < 0.6f || FMath::Abs(Ang) > 50.f;
					}
					MMMisfitT = bMisfit ? MMMisfitT + Dt : 0.f;
					MMForceCool -= Dt;
					if (!bNoMisfit && MMMisfitT > 0.15f && MMForceCool <= 0.f)
					{
						++M->ForceSerial;
						MMForceCool = 0.6f; // (if the databases hold nothing better, not a forced pick every search)
						MMMisfitT = 0.f;
						static int32 GForced = 0;
						if (++GForced % 500 == 0) UE_LOG(LogTemp, Display, TEXT("TAG MM misfit: %d forced picks"), GForced);
					}
				}
				// (eased at 5/s: at 10/s a new match swung the hips and both legs 60 degrees in a few frames)
				OrientWarpSm = FMath::FInterpTo(OrientWarpSm, WarpWant, Dt, 5.f);
				RI->Proc.OrientWarpDeg = OrientWarpSm;
				TelOrient = OrientWarpSm;
				// the stride is stretched along the way the feet actually travel: the clip's direction as warped (the
				// man's own path only where there is no clip direction to go by)
				const FVector FeetW = ClipW.IsNearlyZero() ? V.GetSafeNormal2D() : ClipW.RotateAngleAxis(OrientWarpSm, FVector::UpVector);
				RI->Proc.StrideDirCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(FeetW);
			}
	}

	// the body's own velocity for the next frame: where the playing clip's root travels (turned by the orientation warp
	// the legs get), at the speed its feet cover as played times the stride scale they get
	// (motion matched running: only with -TagFollowMM. Its speed match and warps already keep the planted foot on its
	// spot - 7 cm/s of travel on the feet the capture holds planted, p17o - and following there only added lag.)
	static const bool bFollowMM = FParse::Param(FCommandLine::Get(), TEXT("TagFollowMM"));
	if (bFollowOn && bFollowMM && M->bMatch && bInMatch && MHBody && (!RootVelW.IsNearlyZero() || !M->MatchedClipDir.IsNearlyZero() || M->bRootDeltaValid))
		if (const UTagRetargetAnimInstance* RI = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()))
		{
			FVector VelW = RootVelW;
			if (!M->bRootDeltaValid)
			{
				VelW = (M->bRootRotValid ? M->RootRotW : MHBody->GetComponentQuat()).RotateVector(M->MatchedClipDir);
				VelW.Z = 0.f;
				VelW = VelW.GetSafeNormal() * (M->MatchedClipSpeed * M->MatchedWantedRate * M->SpeedRate);
			}
			FollowVel = VelW.RotateAngleAxis(RI->Proc.OrientWarpDeg, FVector::UpVector) * RI->Proc.StrideScale;
			bFollowActive = true;
		}
	if (!bInMatch)
	{
		// ease the visible body out of the clip into the matched move
		if (CurrentClip && MHBody)
			if (UTagRetargetAnimInstance* R = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance())) ++R->Proc.ClipSerial;
		bInMatch = true;
		CurrentClip = nullptr;
	}
	M->bMatch = true;

	// trace one player's query (-TagMMTrace=<jersey number>): speed, accel, predicted path in body space, history, pick
	{
		static int32 TraceNum = FParse::Value(FCommandLine::Get(), TEXT("TagMMTrace="), TraceNum) ? TraceNum : -1;
		static double LastTrace = 0.0;
		if (Player && Player->number == TraceNum && Now - LastTrace > 0.1)
		{
			LastTrace = Now;
			auto Loc = [&Cur](const FVector& W) { return Cur.InverseTransformPosition(W).ToCompactString(); };
			const FTransformTrajectorySample F5 = Tr.GetSampleAtTime(0.5f), F10 = Tr.GetSampleAtTime(1.0f), H3 = Tr.GetSampleAtTime(-0.3f);
			FString DbNames;
			for (UPoseSearchDatabase* X : M->Databases) DbNames += (DbNames.IsEmpty() ? TEXT("") : TEXT("+")) + X->GetName().Replace(TEXT("PSD_"), TEXT(""));
			UE_LOG(LogTemp, Display, TEXT("TAG mm trace t=%.2f v=%s |v|=%.0f a=%s fut=%.0f hist=%d p-0.3=%s p+0.5=%s p+1.0=%s face+1.0=%.0f db=%s mt=%.2f pivot=%d crouch=%d set=%s mm=%s at=%.2f cost=%.3f cont=%d want=%.2f clip=%.0f mul=%.2f"),
				Now, *V.ToCompactString(), Speed, *SmoothedAccel.ToCompactString(), FutSpeed, TrajTime.Num(), *Loc(H3.Position), *Loc(F5.Position), *Loc(F10.Position),
				FMath::RadiansToDegrees((Cur.GetRotation().Inverse() * F10.Facing).GetTwistAngle(FVector::UpVector)),
				bMoving ? TEXT("move") : TEXT("stop"), MovingTime, bPivot ? 1 : 0, bCrouch ? 1 : 0, *DbNames, *GetNameSafe(M->GetMatchedAsset()),
				M->MatchedTime, M->MatchedCost, M->bMatchedContinuing ? 1 : 0, M->MatchedWantedRate, M->MatchedClipSpeed, M->SpeedRate);
		}
	}

	// motion matching usage stats over all players (verbose log every 20 s): which kinds of clips the search picks
	// (TagAnimStats: a name, seven substring tests, a Printf and two string-keyed maps per man per frame otherwise)
	if (TagAnimStats())
	{
		static TMap<FString, int32> Kinds;
		static TMap<FString, int32> Assets;
		static double SpeedSum = 0.0, OffSum = 0.0;
		static int32 N = 0;
		static double LastDump = 0.0;
		const FString Name = GetNameSafe(M->GetMatchedAsset());
		const TCHAR* Kind = Name.Contains(TEXT("Loop")) ? TEXT("loop") : Name.Contains(TEXT("Start")) ? TEXT("start") :
			Name.Contains(TEXT("Stop")) ? TEXT("stop") : Name.Contains(TEXT("Pivot")) ? TEXT("pivot") : Name.Contains(TEXT("Turn")) ? TEXT("turn") :
			Name.Contains(TEXT("Idle")) ? TEXT("idle") : Name.Contains(TEXT("Spin")) ? TEXT("spin") : Name == TEXT("None") ? TEXT("none") : TEXT("other");
		++Kinds.FindOrAdd(FString::Printf(TEXT("%s/%s/g%d"), bMoving ? TEXT("move") : TEXT("stop"), Kind, MMGait));
		++Assets.FindOrAdd(Name);
		SpeedSum += Speed;
		OffSum += Speed > 100.f ? FMath::Abs(FaceOff) : 0.f;
		++N;
		if (Now - LastDump > 20.0)
		{
			LastDump = Now;
			Kinds.ValueSort([](int32 L, int32 R) { return L > R; });
			Assets.ValueSort([](int32 L, int32 R) { return L > R; });
			FString K, As;
			for (const auto& KV : Kinds) K += FString::Printf(TEXT("%s=%d "), *KV.Key, KV.Value);
			int32 i = 0;
			for (const auto& KV : Assets) if (i++ < 12) As += FString::Printf(TEXT("%s=%d "), *KV.Key, KV.Value);
			UE_LOG(LogTemp, Display, TEXT("TAG mm stats n=%d speed=%.0f faceoff=%.0f | %s| top: %s"), N, SpeedSum / FMath::Max(N, 1), OffSum / FMath::Max(N, 1), *K, *As);
			Kinds.Reset(); Assets.Reset(); SpeedSum = OffSum = 0.0; N = 0;
		}
	}
	return true;
}

void AAthlete::ProbeBreaks(const FVector& VelWorld, float Dt)
{
	// a break: the sim's heading turns more than 45 degrees within 0.3 s at over 2 m/s (a route's cut, a juke, the stick).
	// From its onset (the heading's first 8 degrees) the probe times the first matched pick change and the pelvis's own 45
	// degrees, and over the second either side of the onset the clip-to-path angle (mmang), the orientation warp (mmor)
	// and the planted feet's travel as shown. Everything read here is the last frame's (Drive calls it before resetting
	// them), stamped with the last frame's time. -TagNoSimFuture / -TagUserMMSame for the A/B.
	static const bool bOn = TagAnimStats() || FParse::Param(FCommandLine::Get(), TEXT("TagHlFull")) || FParse::Param(FCommandLine::Get(), TEXT("TagPadPlayTest")) ||
		FParse::Param(FCommandLine::Get(), TEXT("TagBreakLog"));
	if (!bOn || Dt <= 0.f) return;
	const float T = BreakClock;
	BreakClock += Dt;
	BreakCool -= Dt;
	// (-TagMoveTest drives its runners without a sim or a live play: its cuts are measured too, on the old prediction -
	// the regression check of the path the forecast does not reach)
	static const bool bMoveTest = FParse::Param(FCommandLine::Get(), TEXT("TagMoveTest"));
	const bool bFree = (bLiveF || bMoveTest) && !bPreSnap && !IsDown() && !bScene && MHBody;
	if (!bFree)
	{
		BreakRing.Reset();
		Brk.bOn = false;
		return;
	}
	// matched pick changes (the pick read now was made in the last update, the frame being stamped)
	{
		const UTagMotionMatchInstance* MI = MatchInstance();
		const UAnimationAsset* Pick = MI && bInMatch && MI->bMatch ? MI->GetMatchedAsset() : nullptr;
		if (Pick && BreakPickAsset.Get() && Pick != BreakPickAsset.Get()) PickTimes.Add(T);
		BreakPickAsset = Pick;
		PickTimes.RemoveAll([T](float X) { return T - X > 1.5f; });
	}
	FAthleteBreakSample Smp;
	Smp.T = T;
	Smp.Speed = static_cast<float>(VelWorld.Size2D());
	Smp.Head = FMath::RadiansToDegrees(FMath::Atan2(VelWorld.Y, VelWorld.X));
	{
		// the hips' facing: square to the line through the thighs (any constant offset falls out of the change)
		const FVector HipL = MHBody->GetSocketLocation(TEXT("thigh_l")), HipR = MHBody->GetSocketLocation(TEXT("thigh_r"));
		Smp.PelYaw = FMath::RadiansToDegrees(FMath::Atan2(HipR.Y - HipL.Y, HipR.X - HipL.X));
	}
	// (the clip-to-path angle and the warp are measured only while a matched clip's feet cover ground: TelEff over 80)
	Smp.bAng = TelEff > 80.f;
	Smp.Ang = FMath::Abs(TelAng);
	Smp.Orient = FMath::Abs(TelOrient);
	Smp.Slide = LastSlideShown;
	Smp.Plant = LastPlantFeet;
	BreakRing.Add(Smp);
	while (BreakRing.Num() > 1 && T - BreakRing[0].T > 0.9f) BreakRing.RemoveAt(0, EAllowShrinking::No);
	auto Fold = [this, Dt](const FAthleteBreakSample& X)
	{
		if (X.bAng)
		{
			Brk.Ang += X.Ang;
			Brk.Orient += X.Orient;
			++Brk.AngN;
		}
		Brk.Slide += X.Slide;
		Brk.PlantT += X.Plant * Dt;
		++Brk.N;
	};
	if (Brk.bOn)
	{
		if (T <= Brk.TEnd) Fold(Smp);
		if (Brk.TMesh < -90.f && FMath::FindDeltaAngleDegrees(Brk.Pel0, Smp.PelYaw) * Brk.Sign >= 45.f) Brk.TMesh = T;
		if (Brk.TRealign < -90.f && Smp.bAng && Smp.Ang < 15.f && T >= Brk.TSim) Brk.TRealign = T;
		if (T > Brk.TEnd && (Brk.TRealign > -90.f || T > Brk.TSim + 1.f))
		{
			// (the first pick change from just before the onset: picks change every few tenths anyway)
			for (float X : PickTimes) if (X >= Brk.T0 - 0.1f && X <= Brk.TEnd) { Brk.TPick = X; break; }
			// pooled over everyone: [group] the man a human drives, a route runner, anyone else
			struct FBreakPool { TArray<float> Pick, Mesh, Realign; double Ang = 0, Orient = 0, AngN = 0, Slide = 0, PlantT = 0, DtSum = 0; int32 Count = 0, NoPick = 0, NoMesh = 0, NoRealign = 0; };
			static FBreakPool Pools[3];
			static int32 Total = 0;
			FBreakPool& Pl = Pools[FMath::Min<int32>(Brk.Group, 2)];
			++Pl.Count;
			if (Brk.TPick > -90.f) Pl.Pick.Add((Brk.TPick - Brk.T0) * 1000.f); else ++Pl.NoPick;
			if (Brk.TMesh > -90.f) Pl.Mesh.Add((Brk.TMesh - Brk.TSim) * 1000.f); else ++Pl.NoMesh;
			if (Brk.TRealign > -90.f) Pl.Realign.Add((Brk.TRealign - Brk.TSim) * 1000.f); else ++Pl.NoRealign;
			Pl.Ang += Brk.Ang; Pl.Orient += Brk.Orient; Pl.AngN += Brk.AngN; Pl.Slide += Brk.Slide; Pl.PlantT += Brk.PlantT; Pl.DtSum += Dt;
			Brk.bOn = false;
			if (++Total <= 10 || Total % 10 == 0) // (every one at first: the move test makes a handful)
			{
				auto Pct = [](TArray<float> V, float Q) { if (!V.Num()) return 0.f; V.Sort(); return V[FMath::Clamp(FMath::FloorToInt32(Q * (V.Num() - 1) + 0.5f), 0, V.Num() - 1)]; };
				FString Line;
				static const TCHAR* const GroupName[3] = {TEXT("user"), TEXT("route"), TEXT("other")};
				for (int32 g = 0; g < 3; ++g)
				{
					const FBreakPool& Q = Pools[g];
					if (!Q.Count) continue;
					const double Fr = Q.DtSum / Q.Count * 1000.0; // ms a frame
					Line += FString::Printf(TEXT(" | %s n=%d realign p50 %.0f p90 %.0f ms (none %d) pick p50 %.0f p90 %.0f ms (none %d) pelvis p50 %.0f ms = %.1f fr, p90 %.0f ms (none %d) |mmang| %.1f mmor %.1f planted slide %.1f cm/s"),
						GroupName[g], Q.Count, Pct(Q.Realign, 0.5f), Pct(Q.Realign, 0.9f), Q.NoRealign, Pct(Q.Pick, 0.5f), Pct(Q.Pick, 0.9f), Q.NoPick,
						Pct(Q.Mesh, 0.5f), Pct(Q.Mesh, 0.5f) / FMath::Max(Fr, 1.0), Pct(Q.Mesh, 0.9f), Q.NoMesh,
						Q.AngN > 0 ? Q.Ang / Q.AngN : 0.0, Q.AngN > 0 ? Q.Orient / Q.AngN : 0.0, Q.PlantT > 1e-3 ? Q.Slide / Q.PlantT : 0.0);
				}
				UE_LOG(LogTemp, Display, TEXT("TAG break lag (%s, %s, %s): %d breaks%s"),
					FParse::Param(FCommandLine::Get(), TEXT("TagNoSimFuture")) ? TEXT("-TagNoSimFuture") : TEXT("sim future"),
					FParse::Param(FCommandLine::Get(), TEXT("TagUserMMSame")) ? TEXT("-TagUserMMSame") : TEXT("user mm own"),
					FParse::Param(FCommandLine::Get(), TEXT("TagMMDeadBlend")) ? TEXT("-TagMMDeadBlend") : TEXT("blend stack"), Total, *Line);
			}
		}
		return;
	}
	if (BreakCool > 0.f || Smp.Speed < 200.f) return;
	// the sample 0.3 s back: a heading turned 45 degrees since, at speed at both ends
	int32 B0 = -1;
	for (int32 i = BreakRing.Num() - 1; i >= 0; --i)
		if (T - BreakRing[i].T >= 0.3f) { B0 = i; break; }
	if (B0 < 0 || BreakRing[B0].Speed < 200.f) return;
	const float Turn = FMath::FindDeltaAngleDegrees(BreakRing[B0].Head, Smp.Head);
	if (FMath::Abs(Turn) < 45.f) return;
	Brk = FAthleteBreak();
	Brk.bOn = true;
	Brk.Sign = Turn > 0.f ? 1.f : -1.f;
	Brk.H0 = BreakRing[B0].Head;
	Brk.TSim = T;
	Brk.T0 = T;
	for (int32 i = B0; i < BreakRing.Num(); ++i)
		if (FMath::Abs(FMath::FindDeltaAngleDegrees(Brk.H0, BreakRing[i].Head)) > 8.f) { Brk.T0 = BreakRing[i].T; break; }
	for (int32 i = B0; i < BreakRing.Num(); ++i)
		if (FMath::FindDeltaAngleDegrees(Brk.H0, BreakRing[i].Head) * Brk.Sign >= 45.f) { Brk.TSim = BreakRing[i].T; break; }
	// the hips before it (their mean over the 0.3 s up to the onset: a stride swings them 10-15 degrees either way)
	{
		double Sum = 0.0;
		int32 N = 0;
		for (const FAthleteBreakSample& X : BreakRing)
			if (X.T >= Brk.T0 - 0.3f && X.T <= Brk.T0) { Sum += FMath::FindDeltaAngleDegrees(BreakRing[B0].PelYaw, X.PelYaw); ++N; }
		Brk.Pel0 = BreakRing[B0].PelYaw + (N ? static_cast<float>(Sum / N) : 0.f);
	}
	Brk.TEnd = Brk.T0 + 0.5f;
	Brk.Group = static_cast<uint8>((UserFrame + 1 >= GFrameCounter) ? 0 : (RouteFrame + 1 >= GFrameCounter) ? 1 : 2);
	Brk.Kind = static_cast<uint8>(SimFutFrame + 1 >= GFrameCounter ? SimFutKind : 0);
	for (const FAthleteBreakSample& X : BreakRing)
	{
		if (X.T >= Brk.T0 - 0.5f) Fold(X);
		if (X.T >= Brk.T0 && Brk.TMesh < -90.f && FMath::FindDeltaAngleDegrees(Brk.Pel0, X.PelYaw) * Brk.Sign >= 45.f) Brk.TMesh = X.T;
		if (X.T >= Brk.TSim && Brk.TRealign < -90.f && X.bAng && X.Ang < 15.f) Brk.TRealign = X.T;
	}
	BreakCool = 1.f;
}

void AAthlete::PoolJerk(TArray<FVector2f>& In)
{
	// xfj over every athlete: [0] the switches into and out of single clips, [1] motion matching's pick changes; logged
	// every 50 (cumulative, so the last line holds the run). 1 = a switch the joints do not show.
	static TArray<float> Vals[2];
	static int32 Next = 50;
	for (const FVector2f& J : In) Vals[J.Y > 0.5f ? 1 : 0].Add(J.X);
	if (Vals[0].Num() + Vals[1].Num() < Next) return;
	Next += 50;
	auto Pct = [](const TArray<float>& V, float Q) { if (!V.Num()) return 0.f; TArray<float> S = V; S.Sort(); return S[FMath::Clamp(FMath::FloorToInt32(Q * (S.Num() - 1) + 0.5f), 0, S.Num() - 1)]; };
	UE_LOG(LogTemp, Display, TEXT("TAG xfj (%s, %s): clip switches n=%d p50 %.2f p95 %.2f | matched pick changes n=%d p50 %.2f p95 %.2f"),
		FParse::Param(FCommandLine::Get(), TEXT("TagFrozenFade")) ? TEXT("-TagFrozenFade") : TEXT("dead blend"),
		FParse::Param(FCommandLine::Get(), TEXT("TagMMDeadBlend")) ? TEXT("-TagMMDeadBlend") : TEXT("mm blend stack"),
		Vals[0].Num(), Pct(Vals[0], 0.5f), Pct(Vals[0], 0.95f), Vals[1].Num(), Pct(Vals[1], 0.5f), Pct(Vals[1], 0.95f));
}

namespace
{
	// a contact-reaction capture as played from where its jolt comes (AAthlete::ReadContacts): the start, its ground speed
	// after the jolt, the way it travels and the way the jolt throws the root (component space of the body, the follower's
	// convention for a capture's root motion)
	struct FStumbleInfo { bool bOk = false; float Start = 0.f, Speed = 0.f; FVector TravelCS = FVector::ZeroVector, JoltCS = FVector::ZeroVector; };
	const FStumbleInfo& StumbleInfo(const UAnimSequence* Seq, float TimedStart)
	{
		static TMap<TPair<const UAnimSequence*, float>, FStumbleInfo> Cache;
		const TPair<const UAnimSequence*, float> Key(Seq, TimedStart);
		if (const FStumbleInfo* Hit = Cache.Find(Key)) return *Hit;
		FStumbleInfo Info;
		const double Len = Seq->GetPlayLength();
		const FAnimExtractContext Ctx(0.0, true);
		constexpr double Fr = 1.0 / 30.0;
		auto RootVel = [Seq, Len, &Ctx](double T0, double T1)
		{
			T0 = FMath::Clamp(T0, 0.0, Len);
			T1 = FMath::Clamp(T1, 0.0, Len);
			if (T1 < T0 + 1e-3) return FVector::ZeroVector;
			FVector V = Seq->ExtractRootMotionFromRange(T0, T1, Ctx).GetTranslation() / (T1 - T0);
			V.Z = 0.f;
			return V;
		};
		if (Seq->HasRootMotion() && Len > 0.9)
		{
			double At = TimedStart;
			if (At <= 0.0)
			{
				// no event marks the jolt in these captures: it is where the root's velocity changes most (0.1 s in, at least
				// 0.8 s before the end), and the capture starts two frames before it
				double Best = -1.0;
				for (double T = 0.1; T + 0.8 < Len; T += Fr)
				{
					const double J = (RootVel(T + Fr, T + 2 * Fr) - RootVel(T - 2 * Fr, T - Fr)).Size();
					if (J > Best) { Best = J; At = T; }
				}
				At = Best > 0.0 ? FMath::Max(0.0, At - 2 * Fr) : -1.0;
			}
			if (At >= 0.0 && At + 0.7 < Len)
			{
				Info.Start = static_cast<float>(At);
				const FVector Travel = RootVel(At, At + 0.6);
				Info.Speed = static_cast<float>(Travel.Size());
				Info.TravelCS = Travel.GetSafeNormal();
				Info.JoltCS = (RootVel(At + 0.1, At + 0.3) - RootVel(FMath::Max(0.0, At - 0.1), At + 0.03)).GetSafeNormal();
				Info.bOk = !Info.JoltCS.IsNearlyZero();
			}
		}
		return Cache.Add(Key, Info);
	}
	int32 GStumbleOver = 0, GStumblePlayed = 0, GStumbleBusy = 0, GStumbleNoFit = 0, GStumbleCooling = 0, GStumbleDelayMax = 0;
	int64 GStumbleDelaySum = 0;
}

void AAthlete::StumbleStats(int32& OutOver, int32& OutPlayed, bool bReset)
{
	OutOver = GStumbleOver;
	OutPlayed = GStumblePlayed;
	if (bReset) GStumbleOver = GStumblePlayed = 0;
}

void AAthlete::ReadContacts(const FString& Anim, const FVector& VelWorld, float Dt)
{
	// PTM-lite: a hard contact that is not a tackle (a receiver jammed off his route, a back bounced off a pile, two men
	// meeting in traffic) on a man free to react - upright, his own man, not locked in a block, not on another capture -
	// plays a capture of a man jolted and recovering: the ball carrier's upright stumbles, everyone else's bumps and jams.
	// Picked by his speed (the follower makes up a capture's steps between 0.55 and 1.4 of them, so it keeps within 0.6-
	// 1.35 of his), the way he goes (40 degrees, the follower's turn) and the way the hit pushes him against the way the
	// capture's jolt throws its man. The sim has already taken the speed off him (PlaySim::collide); the capture is how
	// he looks losing it. 1 s apart per man. -TagNoStumble: off; -TagStumbleDv=<cm/s> (200) the threshold;
	// -TagStumbleSecs=<s> (0.45) how long the capture plays before the locomotion takes him back; -TagStumbleUser: the
	// man a human drives too (by default his body stays on the stick).
	const FTagContacts& Cs = FTagContacts::Get();
	StumbleCool = FMath::Max(0.f, StumbleCool - Dt);
	if (!bContactCursorSet)
	{
		ContactCursor = Cs.LastSerial(); // (from his first frame on: none from before he was on the field)
		bContactCursorSet = true;
		return;
	}
	if (Cs.LastSerial() == ContactCursor || !Player) return;
	const int32 Me = Player->id;
	float BestDv = 0.f;
	FVector PushW = FVector::ZeroVector;
	uint64 HitFrame = 0;
	Cs.ForEachSince(ContactCursor, [&](const FTagContact& C)
	{
		// (only fresh ones: a man the drive did not reach this far for a while - down, on a capture - lets them pass)
		if (!C.Involves(Me) || C.bTackle || C.Frame + 2 < GFrameCounter) return;
		const float Dv = C.DvFor(Me);
		if (Dv > BestDv) { BestDv = Dv; PushW = C.DirFor(Me); HitFrame = C.Frame; }
	});
	static const bool bOff = FParse::Param(FCommandLine::Get(), TEXT("TagNoStumble"));
	// (300 cm/s in the first measured game played none: the contact's share by mass is 0.575 of the closing speed between
	// two equal men, so 300 wanted 5.2 m/s of closing between two free men, which nearly never happens - the census below
	// says how hard the hits on free men are)
	static float StumbleDv = FParse::Value(FCommandLine::Get(), TEXT("TagStumbleDv="), StumbleDv) ? StumbleDv : 200.f;
	static const bool bUserToo = FParse::Param(FCommandLine::Get(), TEXT("TagStumbleUser"));
	const bool bBusy = !bLiveF || bPreSnap || IsDown() || bScene || bRagdoll || (OneShot && OneShotLeft > 0.f) || BlockPartner.IsValid() || TackleOn.IsValid() ||
		CatchHoldLeft > 0.f || !(Anim == TEXT("run") || Anim == TEXT("idle")) || IsThrowing() || (Player->pos == tag::Pos::QB && bHasBallF) || (IsUserMan() && !bUserToo);
	// the census: every contact of 100 cm/s or more on a man free to react, by how hard (logged every 50)
	if (BestDv >= 100.f && !bBusy && bLiveF)
	{
		static int32 Census[4] = {0, 0, 0, 0}; // 100-200, 200-300, 300-450, 450+
		++Census[BestDv < 200.f ? 0 : BestDv < 300.f ? 1 : BestDv < 450.f ? 2 : 3];
		if ((Census[0] + Census[1] + Census[2] + Census[3]) % 50 == 0)
			UE_LOG(LogTemp, Display, TEXT("TAG stumble census: hits on free men 100-200 cm/s %d, 200-300 %d, 300-450 %d, 450+ %d (threshold %.0f; played %d, no capture fits %d, cooling %d)"),
				Census[0], Census[1], Census[2], Census[3], StumbleDv, GStumblePlayed, GStumbleNoFit, GStumbleCooling);
	}
	if (bOff || BestDv < StumbleDv) return;
	++GStumbleOver;
	if (bBusy) { ++GStumbleBusy; return; }
	if (StumbleCool > 0.f) { ++GStumbleCooling; return; }
	const FAthleteAssets& A = FAthleteAssets::Get();
	const TArray<FAthleteAssets::FPackClip>& Pool = bHasBallF ? A.PackStumbles : A.PackBumps;
	if (!Pool.Num() || !MHBody) { ++GStumbleNoFit; return; }
	const FTransform CT = MHBody->GetComponentTransform();
	const FVector PushCS = CT.InverseTransformVectorNoScale(PushW).GetSafeNormal2D();
	const FVector Vel2(VelWorld.X, VelWorld.Y, 0.f);
	const float Sp = static_cast<float>(Vel2.Size());
	const FVector VelCS = Sp > 1.f ? CT.InverseTransformVectorNoScale(Vel2 / Sp) : FVector::ZeroVector;
	// twelve candidates in turn (a game-wide count: two men in one collision do not play one capture), the best fit
	static int32 GBumpSeq = 0;
	const int32 Seq0 = GBumpSeq++;
	const FAthleteAssets::FPackClip* Best = nullptr;
	float BestScore = -1e9f, BestStart = 0.f, BestSpeed = 0.f, BestJolt = 0.f;
	for (int32 k = 0; k < FMath::Min(12, Pool.Num()); ++k)
	{
		const FAthleteAssets::FPackClip& Cand = Pool[(Seq0 + k) % Pool.Num()];
		const UAnimSequence* Seq = Cast<UAnimSequence>(Cand.Anim);
		if (!Seq) continue;
		if (bHasBallF)
		{
			// (the carrier's stumbles that stay on their feet: the others end on the turf the sim has him running past)
			double PzMin = 1.0;
			const TSharedPtr<FJsonObject>* E = A.PackIndex.Find(Cand.Name);
			if (E && E->IsValid() && (*E)->TryGetNumberField(TEXT("pzmin"), PzMin) && PzMin < 0.45) continue;
		}
		const FStumbleInfo& Info = StumbleInfo(Seq, bHasBallF ? Cand.Start : 0.f);
		if (!Info.bOk) continue;
		const bool bSlow = Sp < 80.f && Info.Speed < 120.f;
		const float Ratio = Sp / FMath::Max(Info.Speed, 1.f);
		if (!bSlow && (Ratio < 0.6f || Ratio > 1.35f)) continue;
		const float Along = Sp > 80.f ? static_cast<float>(FVector::DotProduct(Info.TravelCS, VelCS)) : 1.f;
		if (Along < 0.77f) continue; // (40 degrees)
		const float Jolt = static_cast<float>(FVector::DotProduct(Info.JoltCS, PushCS));
		if (Jolt < 0.3f) continue;
		const float Score = Jolt + 0.3f * Along - 0.5f * FMath::Abs(FMath::Loge(FMath::Max(Ratio, 0.05f)));
		if (Score > BestScore) { BestScore = Score; Best = &Cand; BestStart = Info.Start; BestSpeed = Info.Speed; BestJolt = Jolt; }
	}
	if (!Best) { ++GStumbleNoFit; return; }
	PlayOneShotFrom(Best->Anim, BestStart);
	static float StumbleSecs = FParse::Value(FCommandLine::Get(), TEXT("TagStumbleSecs="), StumbleSecs) ? StumbleSecs : 0.45f; // (0.9 until 24 Nov: past the jolt the captured man goes his own way, and 6 of 10 bodies reached the 60 cm follow limit by the end - 17 % of reaction frames at it; 0.45 s: 10 %, voff p95 58.6 cm)
	OneShotLeft = FMath::Min(OneShotLeft, StumbleSecs);
	StumbleCool = 1.f;
	++GStumblePlayed;
	const int32 Delay = static_cast<int32>(GFrameCounter - HitFrame);
	GStumbleDelaySum += Delay;
	GStumbleDelayMax = FMath::Max(GStumbleDelayMax, Delay);
	const float PushDeg = FMath::RadiansToDegrees(FMath::Atan2(PushCS.X, PushCS.Y)); // (0 = from behind him: pushed forward; component +Y is his front)
	UE_LOG(LogTemp, Display, TEXT("TAG stumble #%d dv %.0f cm/s pushed %.0f deg off his front at %.0f cm/s: %s from %.2f s (capture %.0f cm/s, jolt %.0f deg off the push), %d frame(s) after the contact"),
		Player->number, BestDv, PushDeg, Sp, *GetNameSafe(Best->Anim), BestStart, BestSpeed, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(BestJolt, -1.f, 1.f))), Delay);
	if (GStumblePlayed <= 5 || GStumblePlayed % 10 == 0)
		UE_LOG(LogTemp, Display, TEXT("TAG stumbles: %d contacts over %.0f cm/s, %d played, %d busy (not free to react), %d no capture fits, %d cooling; contact to clip start %.2f frames mean, %d max"),
			GStumbleOver, StumbleDv, GStumblePlayed, GStumbleBusy, GStumbleNoFit, GStumbleCooling, static_cast<double>(GStumbleDelaySum) / FMath::Max(GStumblePlayed, 1), GStumbleDelayMax);
}

void AAthlete::StartRagdoll(const FVector& VelWorld)
{
	USkeletalMeshComponent* V = Visible();
	if (bRagdoll || !V->GetPhysicsAsset()) return;
	DropPlanScene();
	bRagdoll = true;
	DownTime = 0.f;
	FaceFollowBody(true);
	V->SetCollisionProfileName(TEXT("Ragdoll"));
	V->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	V->SetAllBodiesSimulatePhysics(true);
	V->SetSimulatePhysics(true);
	V->WakeAllRigidBodies();
	// carry the player's momentum into the fall
	V->SetAllPhysicsLinearVelocity(VelWorld * 0.85f + FVector(0, 0, -50));
}

// Where in a timed library capture (its Start is LeadFrames before the hands are on the ball) to begin so that moment
// comes CatchIn seconds from now. (Begun from Start whenever the director primed it, 0.27-0.3 s out, the hands were on
// the ball 0.13 s in and already coming down to the tuck when it got there.) Rate: the one-shot's own playback rate
// (PlayOneShotFrom: 1 + StyleJitter * 0.07), so CatchIn of real time is CatchIn * Rate of the capture's.
static float TagCatchStart(float Start, int32 LeadFrames, float CatchIn, float Rate = 1.f)
{
	return CatchIn >= 0.f ? FMath::Max(0.f, Start + LeadFrames / 30.f - FMath::Min(CatchIn, 0.6f) * Rate) : Start;
}

// Where to start a timed catch-type capture so its hands-on-the-ball moment comes CatchIn seconds from now, and that moment:
// the capture's measured contact (FPackClip::Contact) when known, else its mark plus the family's lead. CatchIn up to the
// capture's whole run-in (a pass planned from the throw starts it as early as it has frames for). -TagArmSweepOff: the
// old start (TagCatchStart, mark + lead, 0.6 s at most).
static float CatchKeyOf(const FAthleteAssets::FPackClip& P, int32 Lead)
{
	return !AAthlete::ArmSweepOff() && P.Contact >= 0.f ? P.Contact : P.Start + Lead / 30.f;
}
static void PlayAtKey(AAthlete& A, const FAthleteAssets::FPackClip& P, int32 Lead, float CatchIn, float Rate)
{
	const float K = CatchKeyOf(P, Lead);
	const float From = AAthlete::ArmSweepOff() ? TagCatchStart(P.Start, Lead, CatchIn, Rate) : CatchIn >= 0.f ? FMath::Max(0.f, K - FMath::Min(CatchIn * Rate, K)) : P.Start;
	A.PlayOneShotFrom(P.Anim, From);
	A.OneShotKeyT = K;
}

/** The one-man catch capture in the draw that fits this ball: his gait, where the ball comes from, its height. */
/** A capture that puts its man on the turf (his hips under 45 cm, pack_index.json): at some frame ("pzmin") or at its end
 *  ("pz1"). The ball carrier's captures stay off it - the sim has him running on, and a body on the turf is held where it
 *  lies (Drive), metres behind the ball by the time he is up. */
static bool PackGoesDown(const FString& Name, const TCHAR* Field)
{
	const TSharedPtr<FJsonObject>* E = FAthleteAssets::Get().PackIndex.Find(Name);
	double Z = 1.0;
	return E && E->IsValid() && (*E)->TryGetNumberField(Field, Z) && Z < 0.45;
}

static const FAthleteAssets::FPackClip* BestCatchFit(const FVector& LastVelW, const FVector& Fwd, int32 Num, float BallZCm, const FVector& BallVelW, int32 Seq, float CatchIn, const TArray<FAthleteAssets::FPackClip>* Only = nullptr,
	float SideSign = 0.f, bool bStayUp = false)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	// how he is moving: 0 run, 1 strafe, 2 stand, 3 backpedal
	const FVector V(LastVelW.X, LastVelW.Y, 0.f);
	const float Sp = static_cast<float>(V.Size());
	const float Fw = Sp > 1.f ? static_cast<float>(FVector::DotProduct(V / Sp, Fwd)) : 1.f;
	const int32 Gait = Sp < 150.f ? 2 : Fw < -0.4f ? 3 : Fw < 0.5f ? 1 : 0;
	// where the ball comes from, off his facing: 0 at his face, 180 from behind
	const FVector From = -FVector(BallVelW.X, BallVelW.Y, 0.f).GetSafeNormal();
	const float Ang = From.IsNearlyZero() ? 0.f : FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(FVector::DotProduct(From, Fwd)), -1.f, 1.f)));
	// the ball's height as the pack names it
	const float WantH = BallZCm < 45.f ? 0.f : BallZCm < 85.f ? 1.f : BallZCm < 115.f ? 2.f : BallZCm < 150.f ? 3.f : BallZCm < 195.f ? 4.f : 5.f;
	struct FCand { const FAthleteAssets::FPackClip* C; float Cost; };
	TArray<FCand, TInlineAllocator<128>> Cands;
	TSet<const UAnimationAsset*> Seen;
	auto Score = [&](const TArray<FAthleteAssets::FPackClip>& L)
	{
		for (const FAthleteAssets::FPackClip& C : L)
		{
			if (!C.Anim || Seen.Contains(C.Anim.Get())) continue;
			Seen.Add(C.Anim.Get());
			if (bStayUp && PackGoesDown(C.Name, TEXT("pzmin"))) continue; // (a catch he runs on from: none that lays him out)
			const FString& N = C.Name;
			const int32 G = N.Contains(TEXT("Catch_Run_")) ? 0 : N.Contains(TEXT("Catch_Strafe_")) ? 1 : N.Contains(TEXT("Catch_Stand_")) ? 2 : (N.Contains(TEXT("Catch_Backpedal_")) || N.Contains(TEXT("Bkpd"))) ? 3 : -1;
			int32 CA = -1;
			for (const int32 Deg : {180, 135, 90, 45, 0})
				if (N.Contains(FString::Printf(TEXT("_%d_"), Deg))) { CA = Deg; break; }
			const float H = N.Contains(TEXT("Ankles")) ? 0.f : N.Contains(TEXT("Knees")) ? 1.f : N.Contains(TEXT("Waist")) ? 2.f : N.Contains(TEXT("Chest")) ? 3.f
				: N.Contains(TEXT("Helmet")) ? 4.f : (N.Contains(TEXT("AboveHead")) || N.Contains(TEXT("Jump"))) ? 5.f : -1.f;
			// (and one with run-in enough before its hands meet the ball to start now: short of it, it starts at its first
			// frame and its time-warp has to make up the rest)
			const float Lead = CatchKeyOf(C, 4);
			// (arm sweep 3: a capture's measured hands on the ball - how high, and how far out from its root - over its name:
			// a "Chest" fingertip grab had its hands a metre out in front, and the body could only be seated 70 cm of it)
			const bool bHandKnown = !AAthlete::ArmSweepOff() && C.Contact >= 0.f && !C.ContactHand.IsNearlyZero();
			if (bHandKnown && C.Anim && C.Contact > C.Anim->GetPlayLength() - 0.2f) continue; // (its catch in the last frames: over before it)
			// (a contact measured over a second from the index's mark is a guess - the fingertip dives have no frame with the
			// hands together at their named height, and keyed 0.34 s in their hands were 62-93 cm off the ball; arm sweep 4)
			const float MarkCost = bHandKnown && FMath::Abs(C.Contact - (C.Start + 4.f / 30.f)) > 1.f ? 3.f : 0.f;
			// (the name's height first: taken alone the measured height sent 15 of 100 chest-high balls to an above-the-head
			// leap whose arms the reach then bent - catches over tolerance 25 -> 47, p3A3; the measure only breaks a gross miss)
			const float HCost = (H >= 0.f ? FMath::Abs(H - WantH) * 0.8f : 1.f) + (bHandKnown ? FMath::Max(0.f, FMath::Abs(static_cast<float>(C.ContactHand.Z) - BallZCm) - 50.f) / 60.f +
				FMath::Max(0.f, static_cast<float>(C.ContactHand.Size2D()) - 70.f) / 50.f : 0.f);
			// (the hand the ball comes to: a capture whose hands meet the ball well to one side - the one-handers, the reaches -
			// only for a ball on that side of him. The pack's captures are not mirrored, and a one-hander reaching right played
			// for a ball coming in at his left hip met it 116 cm from the hand; pass-3 film, arm sweep 4.)
			const float SideCost = SideSign != 0.f && bHandKnown && FMath::Abs(static_cast<float>(C.ContactHand.X)) > 20.f &&
				(C.ContactHand.X > 0.f) != (SideSign > 0.f) ? 1.5f : 0.f;
			const float Cost = (CA >= 0 ? FMath::Abs(CA - Ang) / 45.f : 1.f) + HCost + SideCost + MarkCost +
				(G < 0 ? 0.8f : G == Gait ? 0.f : (G == 0 && Gait == 1) || (G == 1 && Gait == 0) ? 0.7f : 1.2f) +
				(CatchIn > 0.f && Lead < CatchIn ? (CatchIn - Lead) * 3.f : 0.f) +
				// (and none whose run-in the warp cannot stretch to: started at its first frame it reaches its hands at 0.7x at the
				// slowest - a capture keyed 0.43 s in, started 0.9 s out, had its hands up 0.2-0.3 s before the ball; arm sweep 4)
				(!AAthlete::ArmSweepOff() && CatchIn > 0.f ? FMath::Max(0.f, 0.72f * CatchIn - Lead) * 12.f : 0.f);
			Cands.Add({&C, Cost});
		}
	};
	if (Only) Score(*Only);
	else
	{
		Score(A.PackCatchStride);
		Score(A.PackCatchHigh);
		Score(A.PackCatchLow);
		Score(A.PackCatchOverShoulder);
		Score(A.PackCatchStand);
		Score(A.PackCatchComeback);
	}
	if (!Cands.Num()) return nullptr;
	Cands.Sort([](const FCand& X, const FCand& Y) { return X.Cost < Y.Cost; });
	int32 N = 1;
	while (N < Cands.Num() && N < 3 && Cands[N].Cost <= Cands[0].Cost + 0.3f) ++N;
	const FCand& Pick = Cands[FMath::Abs(Seq) % N];
	UE_LOG(LogTemp, Display, TEXT("TAG catch fit #%d: %s (gait %d, ball from %.0f deg, height %.0f, side %+.0f, its hands %+.0f cm across; cost %.2f of %d)"), Num, *Pick.C->Name, Gait, Ang, WantH,
		SideSign, Pick.C->ContactHand.X, Pick.Cost, Cands.Num());
	return Pick.C;
}

void AAthlete::PlayCatch(float BallZCm, float SpeedCm, const FVector& BallVelW, const FVector& SidelineDirW,
	const FVector& BallPosW, bool bContested, bool bAggressive, float CatchIn)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	const FVector Fwd = GetActorForwardVector(), Right = GetActorRightVector();
	const FVector Rel = BallPosW.IsNearlyZero() ? FVector::ZeroVector : BallPosW - GetActorLocation();
	const float Lateral = FVector::DotProduct(FVector(Rel.X, Rel.Y, 0.f), Right);   // + = ball to his right
	const float Along = FVector::DotProduct(BallVelW.GetSafeNormal2D(), Fwd);         // + = ball travelling his way
	// the side of him the ball meets him on (+1 right, -1 left, 0 square): where it is played against where he will be then,
	// or, played square to him, the side it comes in from (arm sweep 4: picks a one-hander's hand)
	float CatchSide = 0.f;
	if (!BallPosW.IsNearlyZero() && CatchIn >= 0.f)
	{
		const FVector Then = GetActorLocation() + FVector(LastVelW.X, LastVelW.Y, 0.f) * CatchIn;
		const float LatThen = static_cast<float>(FVector::DotProduct(FVector(BallPosW.X - Then.X, BallPosW.Y - Then.Y, 0.f), Right));
		const float FromSide = static_cast<float>(FVector::DotProduct(-BallVelW.GetSafeNormal2D(), Right));
		CatchSide = FMath::Abs(LatThen) > 25.f ? FMath::Sign(LatThen) : FMath::Abs(FromSide) > 0.3f ? FMath::Sign(FromSide) : 0.f;
	}
	const bool bHanded = Player && (Player->id % 2) == 1;
	static int32 GCatchSeq = 0;
	const int32 Seq = GCatchSeq++;
	UAnimationAsset* C = nullptr;
	bool bMirror = bHanded;
	// a hard catch made: a defender on him, the ball over his reach or wide of his body - the pack's one-handers,
	// fingertip grabs and leaps (the aggressive catch, TRIANGLE held with the ball in the air, goes up for them more)
	{
		const int32 Hard = (bContested ? 1 : 0) + (BallZCm > 205.f ? 1 : 0) + (FMath::Abs(Lateral) > 50.f ? 1 : 0) + (FMath::Abs(Lateral) > 75.f ? 1 : 0);
		static const bool bAllSpec = FParse::Param(FCommandLine::Get(), TEXT("TagSpectacularAll")); // look-dev: every catch
		const float Rate = bAllSpec ? 1.f : (Hard >= 2 ? 0.75f : Hard == 1 ? 0.3f : 0.f) + (bAggressive ? (Hard ? 0.35f : 0.15f) : 0.f);
		UE_LOG(LogTemp, Verbose, TEXT("TAG catch #%d hard %d (contested %d, ball %.0f cm, lateral %.0f cm)"), Player ? Player->number : -1, Hard, bContested ? 1 : 0, BallZCm, Lateral);
		if (SidelineDirW.IsNearlyZero() && A.PackCatchSpectacular.Num() && FMath::Frac(Seq * 0.6180339f + 0.13f) < Rate)
			// (the one that fits where the ball comes from and its height, as the everyday catches: drawn at random, a leap to
			// the left played for a ball dropping over the right shoulder, its hands 0.15-0.2 s off the ball; arm sweep 2)
			if (const FAthleteAssets::FPackClip* P = !ArmSweepOff() && CatchIn >= 0.f
				? BestCatchFit(LastVelW, GetActorForwardVector(), Player ? Player->number : -1, BallZCm, BallVelW, Seq * 5 + 1, CatchIn, &A.PackCatchSpectacular, CatchSide, true)
				: FAthleteAssets::PickOr(A.PackCatchSpectacular, Seq * 5 + 1))
			{
				UE_LOG(LogTemp, Display, TEXT("TAG spectacular catch #%d: %s (hard %d%s)"), Player ? Player->number : -1, *GetNameSafe(P->Anim), Hard, bAggressive ? TEXT(", aggressive") : TEXT(""));
				PlayAtKey(*this, *P, 4, CatchIn, 1.f + StyleJitter * 0.07f);
				bOneShotCatch = true;
				return;
			}
	}
	if (!SidelineDirW.IsNearlyZero() && A.CatchSidelineL && A.CatchSidelineR)
	{
		C = FVector::DotProduct(SidelineDirW, Right) > 0.f ? A.CatchSidelineR.Get() : A.CatchSidelineL.Get(); // reach to the boundary, drag the toes
		bMirror = false;
	}
	else if (bContested && BallZCm > 170.f && A.CatchHighPoint)
		C = A.CatchHighPoint; // jump ball: high point it over the defender
	else if (SpeedCm > 350.f)
	{
		if (Along > 0.5f && A.CatchOverShoulder && A.CatchBackShoulder)
		{
			// thrown over the top from behind: over the shoulder in stride, or back to the outside shoulder
			const bool bBack = FMath::Abs(Lateral) > 45.f || Along < 0.8f;
			C = bBack ? A.CatchBackShoulder.Get() : A.CatchOverShoulder.Get();
			if (bBack) bMirror = Lateral > 0.f; // the keyed one turns back over the left shoulder
		}
		else if (BallZCm < 70.f && A.CatchScoop) C = A.CatchScoop;
		else if (FMath::Abs(Lateral) > 55.f && A.CatchOneHand)
		{
			C = A.CatchOneHand; // thrown wide: stab it with the near hand
			bMirror = Lateral > 0.f;
		}
		else C = A.CatchInStride; // the everyday one: hands out in front, in stride
	}
	else if (Along < -0.5f && A.CatchComeback && Seq % 3 == 0)
		C = A.CatchComeback; // working back to the quarterback
	else
		C = BallZCm > 160.f ? A.CatchHigh.Get() : BallZCm < 80.f ? A.CatchLow.Get() : A.CatchChest.Get();
	// every other catch a library capture of the same kind, from 4 frames before the hands reach
	{
		const TArray<FAthleteAssets::FPackClip>* Lib =
			(C == A.CatchSidelineL || C == A.CatchSidelineR) ? &A.PackCatchSideline :
			(C == A.CatchHighPoint || C == A.CatchHigh) ? &A.PackCatchHigh :
			(C == A.CatchOverShoulder || C == A.CatchBackShoulder) ? &A.PackCatchOverShoulder :
			(C == A.CatchScoop || C == A.CatchLow) ? &A.PackCatchLow :
			(C == A.CatchComeback) ? &A.PackCatchComeback :
			(C == A.CatchChest) ? &A.PackCatchStand : &A.PackCatchStride;
		// (timed to the ball, CatchIn: always a library capture - the placed keyed one has no known hands-on-the-ball
		// frame, and played from its first frame its hands met the ball whenever they happened to)
		const FAthleteAssets::FPackClip* P = nullptr;
		// the capture that fits this ball best, from every one-man catch the draw holds: by how he is moving (Run, Strafe,
		// Stand, Backpedal), where the ball comes from (0 in front .. 180 behind) and its height - the pack's names carry
		// all three. (Picked by height alone within a family chosen by speed, a ball dropped over his shoulder from
		// behind played a catch of one coming at his face.)
		// (at the boundary: the pack's toe drags first)
		if (CatchIn >= 0.f && !ArmSweepOff() && !SidelineDirW.IsNearlyZero() && A.PackCatchSideline.Num()) P = FAthleteAssets::Pick(A.PackCatchSideline, Seq);
		// (a catch he runs on from: none that lays him on the turf - the B1 dive of the review; the sim's own diving catches
		// end the play and are PlayDiveAttempt's)
		if (!P && CatchIn >= 0.f && !ArmSweepOff()) P = BestCatchFit(LastVelW, GetActorForwardVector(), Player ? Player->number : -1, BallZCm, BallVelW, Seq, CatchIn, nullptr, CatchSide, true);
		// (and one whose hands meet its ball at this one's height: the pack names each by it - Knees, Waist, Chest,
		// Helmet, AboveHead. Picked in turn from the family, a strafing catch with the hands in front of the helmet
		// played for a ball at the waist, filmed 37 cm off his hands)
		if (!P && CatchIn >= 0.f && Lib->Num())
		{
			const TCHAR* Want = BallZCm > 200.f ? TEXT("AboveHead") : BallZCm > 160.f ? TEXT("Helmet") : BallZCm > 112.f ? TEXT("Chest") : BallZCm > 72.f ? TEXT("Waist") : TEXT("Knees");
			TArray<const FAthleteAssets::FPackClip*, TInlineAllocator<32>> Fit;
			for (const FAthleteAssets::FPackClip& Cl : *Lib)
				if (Cl.Name.Contains(Want)) Fit.Add(&Cl);
			if (Fit.Num()) P = Fit[FMath::Abs(Seq) % Fit.Num()];
		}
		if (!P) P = CatchIn >= 0.f ? FAthleteAssets::Pick(*Lib, Seq) : FAthleteAssets::PickOr(*Lib, Seq);
		if (P) { PlayAtKey(*this, *P, 4, CatchIn, 1.f + StyleJitter * 0.07f); bOneShotCatch = true; return; }
	}
	if (C) PlayOneShot(A.Side(C, bMirror));
	bOneShotCatch = C != nullptr;
}

namespace
{
	/** The pack's throws a kind of throw is picked from (the set throws stand in for a kind the pack has none of). */
	const TArray<FAthleteAssets::FPackClip>& ThrowLibOf(const FAthleteAssets& A, int32 Kind)
	{
		const TArray<FAthleteAssets::FPackClip>* Lib = Kind == 1 ? &A.PackThrowsQuick : Kind == 2 ? &A.PackThrowsDeep : Kind == 6 ? &A.PackThrowsRollR : Kind == 7 ? &A.PackThrowsRollL : &A.PackThrowsSet;
		return Lib->Num() ? *Lib : A.PackThrowsSet;
	}

	/** How a throw capture carries its man through the windup shown (the 0.3 s up to its release): its root's speed (cm/s)
	 *  and way (flat, component space, as the follower reads a capture's root). Kept per clip. */
	struct FThrowMove { float Speed = 0.f; FVector DirCS = FVector::ZeroVector; };
	FThrowMove ThrowMoveOf(const FAthleteAssets::FPackClip& P)
	{
		static TMap<const UAnimationAsset*, FThrowMove> Seen;
		if (const FThrowMove* Hit = Seen.Find(P.Anim.Get())) return *Hit;
		FThrowMove M;
		if (const UAnimSequence* S = Cast<UAnimSequence>(P.Anim.Get()); S && S->HasRootMotion())
		{
			// (its release as PlayThrowTimed keys it: the family's mark, or the capture's own release near it)
			const FThrowMeasure TM = ThrowReleaseMeasure(S);
			float Rel = P.Start + 7.f / 30.f;
			const float MRel = TM.Rel < 0.f ? TM.Peak : TM.Rel;
			if (MRel > 0.f && FMath::Abs(MRel - Rel) <= 0.25f) Rel = MRel;
			const float T0 = FMath::Max(0.f, Rel - 0.3f);
			if (Rel - T0 > 0.1f)
			{
				FVector Tr = S->ExtractRootMotionFromRange(T0, Rel, FAnimExtractContext(0.0, true)).GetTranslation();
				Tr.Z = 0.f;
				M.Speed = static_cast<float>(Tr.Size()) / (Rel - T0);
				M.DirCS = Tr.GetSafeNormal();
			}
		}
		Seen.Add(P.Anim.Get(), M);
		return M;
	}

	/**
	 * The throw capture for Kind and how the quarterback moves through the windup (AAthlete::PlayThrowTimed); null: the
	 * placed one, Throws[Kind]. Set feet: of the kind's family, only captures whose own feet stay set through the windup -
	 * the families are by name, and "Pass_" took the rollouts and the running throws into the set family: a standing
	 * quarterback hopped through a Pass_Run_Med or drifted off a rollout on 117 of 250 standing throws (review 04, A).
	 * On the move: of every throw capture that travels, the one that goes the way he goes off his aim, at his speed.
	 */
	const FAthleteAssets::FPackClip* PickThrowCapture(const FAthleteAssets& A, int32 Kind, const FVector& MoveW, const FVector& AimW, const FVector& FwdCS, int32 Seq,
		float& OutWantDeg, float& OutDeg, float& OutSpeed)
	{
		OutWantDeg = OutDeg = OutSpeed = 0.f;
		auto DegOff = [](const FVector& F, const FVector& D) { return FMath::RadiansToDegrees(FMath::Atan2(F.X * D.Y - F.Y * D.X, F.X * D.X + F.Y * D.Y)); };
		// (measured: a set throw's step into the release carries its root 0.5-1.65 m/s through the windup; the rollouts and
		// running throws 2-4 m/s. Under SetCm its feet are set, from MoveCm it is a throw on the move, between it is neither.)
		// (165: MADNMAY04_0080's back-step deep throw carries its root 1.63 m/s and was the one set deep throw left out)
		constexpr float SetCm = 165.f, MoveCm = 200.f;
		{
			// (-TagHlFull: each family as measured, once per draw - how deep the set and moving pools are)
			static int32 LoggedN = -1;
			const int32 AllN = A.PackThrowsSet.Num() + A.PackThrowsQuick.Num() + A.PackThrowsDeep.Num() + A.PackThrowsRollR.Num() + A.PackThrowsRollL.Num();
			static const bool bDiag = FParse::Param(FCommandLine::Get(), TEXT("TagHlFull"));
			if (bDiag && AllN != LoggedN)
			{
				LoggedN = AllN;
				const TCHAR* Names[] = {TEXT("set"), TEXT("quick"), TEXT("deep"), TEXT("rollR"), TEXT("rollL")};
				const TArray<FAthleteAssets::FPackClip>* Ls[] = {&A.PackThrowsSet, &A.PackThrowsQuick, &A.PackThrowsDeep, &A.PackThrowsRollR, &A.PackThrowsRollL};
				for (int32 f = 0; f < 5; ++f)
				{
					int32 NSet = 0, NMove = 0;
					FString Row;
					for (const FAthleteAssets::FPackClip& P : *Ls[f])
					{
						const FThrowMove M = ThrowMoveOf(P);
						NSet += M.Speed < SetCm;
						NMove += M.Speed >= MoveCm;
						Row += FString::Printf(TEXT(" %s=%.2f"), *P.Name.Replace(TEXT("A_TAG_Pack_"), TEXT("")).Left(40), M.Speed / 100.f);
					}
					UE_LOG(LogTemp, Display, TEXT("TAG throw pool %s: %d, set feet %d, on the move %d:%s"), Names[f], Ls[f]->Num(), NSet, NMove, *Row);
				}
			}
		}
		const bool bMoving = Kind == FAthleteAssets::ThrowRunRK || Kind == FAthleteAssets::ThrowRunLK;
		if (!bMoving)
		{
			TArray<const FAthleteAssets::FPackClip*, TInlineAllocator<48>> Fit;
			for (const TArray<FAthleteAssets::FPackClip>* L : {&ThrowLibOf(A, Kind), &A.PackThrowsSet})
			{
				for (const FAthleteAssets::FPackClip& P : *L)
					if (P.Anim && ThrowMoveOf(P).Speed < SetCm) Fit.Add(&P);
				if (Fit.Num()) break;
			}
			// (the placed one is one among them, as FAthleteAssets::PickOr: the placed set throws are set captures)
			const int32 i = Fit.Num() ? FMath::Abs(Seq) % (Fit.Num() + 1) : 0;
			if (i) OutSpeed = ThrowMoveOf(*Fit[i - 1]).Speed;
			return i ? Fit[i - 1] : nullptr;
		}
		const FVector Mv = FVector(MoveW.X, MoveW.Y, 0.f).GetSafeNormal(), Am = FVector(AimW.X, AimW.Y, 0.f).GetSafeNormal();
		const float Sp = static_cast<float>(MoveW.Size2D());
		const float WantDeg = Am.IsNearlyZero() || Mv.IsNearlyZero() ? 0.f : DegOff(Am, Mv);
		OutWantDeg = WantDeg;
		struct FCand { const FAthleteAssets::FPackClip* P; float Cost, Deg, Speed; };
		TArray<FCand, TInlineAllocator<64>> Cands;
		TSet<const UAnimationAsset*> Seen;
		for (const TArray<FAthleteAssets::FPackClip>* L : {&A.PackThrowsRollR, &A.PackThrowsRollL, &A.PackThrowsSet, &A.PackThrowsQuick, &A.PackThrowsDeep})
			for (const FAthleteAssets::FPackClip& P : *L)
			{
				if (!P.Anim || Seen.Contains(P.Anim.Get())) continue;
				Seen.Add(P.Anim.Get());
				const FThrowMove M = ThrowMoveOf(P);
				if (M.Speed < MoveCm) continue;
				const float Deg = DegOff(FwdCS, M.DirCS);
				Cands.Add({&P, FMath::Abs(FMath::FindDeltaAngleDegrees(WantDeg, Deg)) / 30.f + FMath::Abs(M.Speed - Sp) / 150.f, Deg, M.Speed});
			}
		if (!Cands.Num()) return nullptr;
		Cands.Sort([](const FCand& X, const FCand& Y) { return X.Cost < Y.Cost; });
		int32 N = 1;
		while (N < Cands.Num() && N < 3 && Cands[N].Cost <= Cands[0].Cost + 0.5f) ++N;
		const FCand& C = Cands[FMath::Abs(Seq) % N];
		OutDeg = C.Deg;
		OutSpeed = C.Speed;
		return C.P;
	}
}

void AAthlete::PlayThrow(int32 Kind, const FVector& MoveW, const FVector& AimW)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (Kind < 0 || Kind >= FAthleteAssets::ThrowCount || !A.Throws[Kind]) return;
	CurrentClip = nullptr; // restart cleanly in the chosen throw
	static int32 GThrowSeq = 0;
	const int32 Seq = SigSeq(SigThrow, GThrowSeq++); // (his own throws of the kind: SigSeq)
	const FVector FwdCS = MHBody ? MHBody->GetComponentTransform().InverseTransformVectorNoScale(GetActorForwardVector()).GetSafeNormal2D() : FVector::ForwardVector;
	float WantDeg, Deg, Speed;
	if (const FAthleteAssets::FPackClip* P = PickThrowCapture(A, Kind, MoveW, AimW, FwdCS, Seq, WantDeg, Deg, Speed))
	{
		PlayClip(P->Anim, false, 1.f, P->Start);
		return;
	}
	PlayClip(A.Throws[Kind], false, 1.f, A.ThrowStart[Kind]);
}

bool AAthlete::RetimeThrow(int32 Kind, float ReleaseIn)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!IsThrowing() || Kind < 0 || Kind >= FAthleteAssets::ThrowCount || !A.Throws[Kind]) return false;
	// (the windup already from Kind's family - the same pack library, e.g. a lob from the set throws, whichever of them or
	// its stand-in played - needs nothing)
	const TArray<FAthleteAssets::FPackClip>& Lib = ThrowLibOf(A, Kind);
	if (ThrowTimedKind >= 0 && (Lib.Num() ? &Lib == &ThrowLibOf(A, ThrowTimedKind) : A.Throws[Kind] == A.Throws[ThrowTimedKind])) return false;
	UAnimationAsset* const WasClip = ThrowTimedClip;
	PlayThrowTimed(Kind, ReleaseIn, ThrowMoveW, ThrowAimW);
	UE_LOG(LogTemp, Display, TEXT("TAG throw retimed #%d: %s -> %s, the release still in %.2f s"), Player ? Player->number : -1, *GetNameSafe(WasClip), *GetNameSafe(ThrowTimedClip), ReleaseIn);
	return true;
}

void AAthlete::PlayThrowTimed(int32 Kind, float ReleaseIn, const FVector& MoveW, const FVector& AimW)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (Kind < 0 || Kind >= FAthleteAssets::ThrowCount || !A.Throws[Kind]) return;
	static int32 GThrowSeq = 0;
	const int32 Seq = SigSeq(SigThrow, GThrowSeq++); // (a quarterback throws his own way: SigSeq)
	ThrowMoveW = MoveW;
	ThrowAimW = AimW;
	const FVector FwdCS = MHBody ? MHBody->GetComponentTransform().InverseTransformVectorNoScale(GetActorForwardVector()).GetSafeNormal2D() : FVector::ForwardVector;
	float PickWantDeg = 0.f, PickDeg = 0.f, PickSpeed = 0.f;
	// (the families start 7 frames before the capture's release: its release is there + 7/30 s)
	UAnimationAsset* Clip = A.Throws[Kind];
	float ReleaseAt = A.ThrowStart[Kind] + 7.f / 30.f;
	if (const FAthleteAssets::FPackClip* P = PickThrowCapture(A, Kind, MoveW, AimW, FwdCS, Seq, PickWantDeg, PickDeg, PickSpeed)) { Clip = P->Anim; ReleaseAt = P->Start + 7.f / 30.f; }
	// (ReleaseIn of real time is ReleaseIn x his own rate of the capture's: PlayOneShotFrom; it was taken 1:1 and his release
	// came up to 7 % of the lead early or late)
	const float RelRate = ArmSweepOff() ? 1.f : 1.f + StyleJitter * 0.07f;
	// (-TagThrowKeyShift=<s>: the release keyed that far off the index's release, a look-dev knob for the release study)
	static const float KeyShift = [] { float V = 0.f; FParse::Value(FCommandLine::Get(), TEXT("TagThrowKeyShift="), V); return V; }();
	if (!ArmSweepOff())
	{
		// (released on the capture's own measured release - its throwing hand's fastest frame - where the index's mark is
		// off it by no more than 0.15 s: a set throw's mark was 0.1 s before its hand came through)
		const FThrowMeasure M = ThrowReleaseMeasure(Cast<UAnimSequence>(Clip));
		static const bool bOldThrowKey = FParse::Param(FCommandLine::Get(), TEXT("TagOldThrow"));
		static const bool bPeakKey = FParse::Param(FCommandLine::Get(), TEXT("TagThrowPeakKey")); // (A/B: pass 5's release on the hand's fastest frame)
		const float MRel = bPeakKey || M.Rel < 0.f ? M.Peak : M.Rel;
		if (!bOldThrowKey && MRel > 0.f && FMath::Abs(MRel - ReleaseAt) <= 0.25f) ReleaseAt = MRel;
		ReleaseAt = FMath::Max(0.05f, ReleaseAt + KeyShift);
	}
	PlayOneShotFrom(Clip, FMath::Max(0.f, ReleaseAt - FMath::Max(0.f, ReleaseIn) * RelRate));
	OneShotKeyT = ReleaseAt;
	bThrowTimed = true;
	ThrowTimedClip = Clip;
	ThrowTimedKind = Kind;
	{
		static const bool bThrowDiag = FParse::Param(FCommandLine::Get(), TEXT("TagHlFull"));
		if (bThrowDiag)
		{
			const FThrowMeasure M = ThrowReleaseMeasure(Cast<UAnimSequence>(Clip));
			UE_LOG(LogTemp, Display, TEXT("TAG throw clip #%d %s: key %.2f, hand fastest %.2f, furthest forward %.2f, ball joint off the hand %.2f, top of the arc %.2f (kind %d, from %.2f, rate %.2f)"),
				Player ? Player->number : -1, *GetNameSafe(Clip), ReleaseAt, M.Peak, M.Fwd, M.BallOff, M.Rel, Kind, OneShotStart, OneShotRate);
			UE_LOG(LogTemp, Display, TEXT("TAG throw feet #%d %s: %s, he moves %.2f m/s at %+.0f deg off the aim, it %.2f m/s at %+.0f deg"), Player ? Player->number : -1, *GetNameSafe(Clip),
				Kind == FAthleteAssets::ThrowRunRK || Kind == FAthleteAssets::ThrowRunLK ? TEXT("moving") : TEXT("set"), MoveW.Size2D() / 100.f, PickWantDeg, PickSpeed / 100.f, PickDeg);
		}
	}
	UE_LOG(LogTemp, Verbose, TEXT("TAG throw timed: %s, release in %.2f s (clip from %.2f)"), *GetNameSafe(Clip), ReleaseIn, FMath::Max(0.f, ReleaseAt - ReleaseIn));
}

bool AAthlete::PlayBallDefense(int32 Gait, bool bInt, float CatchIn, float BallZCm)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	const TArray<FAthleteAssets::FPackClip>& L = bInt ? A.PackIntCatch : Gait == 0 ? A.PackSwatRun : Gait == 1 ? A.PackSwatStrafe : A.PackSwatBack;
	if (!L.Num()) return false;
	static int32 GSeq = 0;
	// (arm sweep 5: one whose run-in the warp can stretch to - its moment on the ball at least 0.72x of the time left, the
	// 0.7x floor - or none yet: started 0.88 s out a swat keyed 0.18 s in reached its hands half a second early and was
	// over before the ball; the director asks again next frame)
	const FAthleteAssets::FPackClip* Pp = nullptr;
	static const bool bFc5OffBd = FParse::Param(FCommandLine::Get(), TEXT("TagFc5Off")); // (the pass-5 A/B: the pass-4 pick)
	static const bool bFc6OffBd = bFc5OffBd || FParse::Param(FCommandLine::Get(), TEXT("TagFc6Off"));
	if (!ArmSweepOff() && !bFc5OffBd && CatchIn > 0.f)
	{
		// (arm sweep 6: and, of those, the one whose hand meets the ball's height - a swat high over his head for a ball at
		// the waist was filmed in pass 5; the nearest by more than 25 cm, else the next in turn)
		float BestDz = 1e9f, AnyDz = 1e9f;
		for (int32 k = 0; k < L.Num(); ++k)
		{
			const FAthleteAssets::FPackClip& C = L[(GSeq + k) % L.Num()];
			if (bInt && PackGoesDown(C.Name, TEXT("pzmin"))) continue; // (he runs the return from it: none that puts him on the turf)
			const float Dz = BallZCm > 0.f && !bFc6OffBd && !C.ContactHand.IsNearlyZero() ? FMath::Abs(static_cast<float>(C.ContactHand.Z) - BallZCm) : 0.f;
			AnyDz = FMath::Min(AnyDz, Dz);
			if (C.Contact < 0.72f * CatchIn) continue;
			if (Dz < BestDz - 25.f) { BestDz = Dz; Pp = &C; }
		}
		// (the right height there is, but too short a run-in for the time left yet: none now - the director asks again
		// each frame, and from 0.35 s out takes the nearest that fits. Taking what fitted at 0.9 s out put the one long
		// capture, a jumping desperation swat 231 cm up, on balls at the knees)
		if (Pp && BestDz > AnyDz + 40.f && CatchIn > 0.35f && !bFc6OffBd) return false;
		if (!Pp) return false;
		++GSeq;
	}
	else Pp = &L[(GSeq++) % L.Num()];
	const FAthleteAssets::FPackClip& P = *Pp;
	// (arm sweep 3: from its measured moment on the ball, SwatContactT / CatchContactT, where it has one)
	if (!ArmSweepOff() && P.Contact >= 0.f) PlayAtKey(*this, P, 4, CatchIn, 1.f + StyleJitter * 0.07f);
	else
	{
		PlayOneShotFrom(P.Anim, TagCatchStart(P.Start, 4, CatchIn, 1.f + StyleJitter * 0.07f));
		OneShotKeyT = P.Start + 4.f / 30.f;
	}
	// (a play on the ball: not cut for lagging his sim spot before it gets there - a defender at 9 m/s on a swat timed from
	// 0.6 s out was cut 0.1 s short of its hands and met the breakup on his sprint; arm sweep 4)
	if (!ArmSweepOff()) bOneShotDrop = true;
	bOneShotCatch = bInt;
	UE_LOG(LogTemp, Display, TEXT("TAG ball defense #%d: %s (hand %.0f cm, ball %.0f cm%s)"), Player ? Player->number : -1, *GetNameSafe(P.Anim),
		P.ContactHand.IsNearlyZero() ? -1.f : static_cast<float>(P.ContactHand.Z), BallZCm, bInt ? TEXT(", interception") : TEXT(""));
	return true;
}

bool AAthlete::PlaySpike()
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (ArmSweepOff() || !A.QBSpike.IsValid() || bFalling || bRagdoll) return false;
	PlayOneShotFrom(A.QBSpike.Get(), 0.f);
	OneShotRate = 1.f;
	OneShotKeyT = FAthleteAssets::SpikeRelease;
	bOneShotPA = true; // (held whatever the follow says: he spikes it where he stands)
	UE_LOG(LogTemp, Display, TEXT("TAG spike #%d: %s"), Player ? Player->number : -1, *GetNameSafe(A.QBSpike.Get()));
	return true;
}

bool AAthlete::PlayHandsUp(float BallIn)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (ArmSweepOff() || bFalling || bRagdoll || !A.PackDLHandsUp.Num()) return false;
	// on the move the arms-up jog, set or engaged the shuffle in place
	const bool bMoving = LastVelW.Size2D() > 220.f;
	const FAthleteAssets::FPackClip* P = nullptr;
	for (const FAthleteAssets::FPackClip& C : A.PackDLHandsUp)
		if ((C.Name.Contains(TEXT("Jog")) || C.Name.Contains(TEXT("Sprint"))) == bMoving) { P = &C; break; }
	if (!P) P = &A.PackDLHandsUp[0];
	PlayAtKey(*this, *P, 4, BallIn, 1.f + StyleJitter * 0.07f);
	bOneShotDrop = true;
	UE_LOG(LogTemp, Display, TEXT("TAG hands up #%d: %s, %.2f s out"), Player ? Player->number : -1, *P->Name, BallIn);
	return true;
}

bool AAthlete::PlayBat(float BatIn)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (ArmSweepOff() || bFalling || bRagdoll) return false;
	static int32 GSeq = 0;
	const int32 Sq = GSeq++;
	const FAthleteAssets::FPackClip* P = FAthleteAssets::Pick(A.PackDLBat, Sq);
	if (!P)
		for (int32 k = 0; k < A.PackSwatRun.Num() && !P; ++k)
			if (A.PackSwatRun[(Sq + k) % A.PackSwatRun.Num()].Name.Contains(TEXT("Jump"))) P = &A.PackSwatRun[(Sq + k) % A.PackSwatRun.Num()];
	if (!P) return false;
	PlayAtKey(*this, *P, 4, BatIn, 1.f + StyleJitter * 0.07f);
	bOneShotDrop = true; // (a play on the ball: kept through the rush's lag until the ball is there)
	UE_LOG(LogTemp, Display, TEXT("TAG bat #%d: %s, %.2f s out"), Player ? Player->number : -1, *P->Name, BatIn);
	return true;
}

bool AAthlete::PlayMiss(float BallZCm, const FVector& BallVelW, float CatchIn)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (ArmSweepOff() || !A.PackCatchMiss.Num() || bFalling || bRagdoll) return false;
	static int32 GSeq = 0;
	const FAthleteAssets::FPackClip* P = BestCatchFit(LastVelW, GetActorForwardVector(), Player ? Player->number : -1, BallZCm, BallVelW, GSeq++, CatchIn, &A.PackCatchMiss);
	if (!P) return false;
	PlayAtKey(*this, *P, 4, CatchIn, 1.f + StyleJitter * 0.07f);
	UE_LOG(LogTemp, Display, TEXT("TAG miss #%d: %s, %.2f s out"), Player ? Player->number : -1, *P->Name, CatchIn);
	return true;
}

bool AAthlete::PlayPitchCatch(const FVector& BallVelW, float CatchIn)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (ArmSweepOff() || !A.PackCatchPitch.Num() || bFalling || bRagdoll) return false;
	static int32 GSeq = 0;
	// (the pitch names say where it comes from - 45, 90, 135 off his heading - and its height: chest for a toss)
	const FAthleteAssets::FPackClip* P = BestCatchFit(LastVelW, GetActorForwardVector(), Player ? Player->number : -1, 120.f, BallVelW, GSeq++, CatchIn, &A.PackCatchPitch);
	if (!P) return false;
	PlayAtKey(*this, *P, 4, CatchIn, 1.f + StyleJitter * 0.07f);
	bOneShotCatch = true;
	UE_LOG(LogTemp, Display, TEXT("TAG pitch catch #%d: %s, %.2f s out"), Player ? Player->number : -1, *P->Name, CatchIn);
	return true;
}

bool AAthlete::PlayKickCatch(bool bRunning, float CatchIn)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	const TArray<FAthleteAssets::FPackClip>& L = bRunning && A.PackKickCatchRun.Num() ? A.PackKickCatchRun : A.PackKickCatchStand.Num() ? A.PackKickCatchStand : A.PackKickCatchRun;
	if (!L.Num()) return false;
	static int32 GSeq = 0;
	const FAthleteAssets::FPackClip& P = L[(GSeq++) % L.Num()];
	PlayAtKey(*this, P, 6, CatchIn, 1.f + StyleJitter * 0.07f);
	bOneShotCatch = true;
	UE_LOG(LogTemp, Display, TEXT("TAG kick catch #%d: %s"), Player ? Player->number : -1, *GetNameSafe(P.Anim));
	return true;
}

void AAthlete::PlayShovelTimed(bool bMoving, float ReleaseIn)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	const TArray<FAthleteAssets::FPackClip>& L = bMoving && A.PackShovelMove.Num() ? A.PackShovelMove : A.PackShovelSet.Num() ? A.PackShovelSet : A.PackShovelMove;
	if (!L.Num()) { PlayThrowTimed(FAthleteAssets::ThrowQuickK, ReleaseIn, FVector::ZeroVector, FVector::ZeroVector); return; }
	static int32 GSeq = 0;
	const FAthleteAssets::FPackClip& P = L[(GSeq++) % L.Num()];
	const float ReleaseAt = P.Start + 7.f / 30.f;
	PlayOneShotFrom(P.Anim, FMath::Max(0.f, ReleaseAt - FMath::Max(0.f, ReleaseIn) * (ArmSweepOff() ? 1.f : 1.f + StyleJitter * 0.07f)));
	OneShotKeyT = ReleaseAt;
	bThrowTimed = true;
	ThrowTimedClip = P.Anim;
	ThrowTimedKind = -1;
	UE_LOG(LogTemp, Display, TEXT("TAG shovel pass: %s"), *GetNameSafe(P.Anim));
}

void AAthlete::PlayPumpFake()
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!A.PackPumpFakes.Num()) return;
	static int32 GSeq = 0;
	const FAthleteAssets::FPackClip& P = A.PackPumpFakes[(GSeq++) % A.PackPumpFakes.Num()];
	PlayOneShotFrom(P.Anim, 0.f);
	UE_LOG(LogTemp, Display, TEXT("TAG pump fake: %s"), *GetNameSafe(P.Anim));
}

bool AAthlete::IsThrowing() const { return bThrowTimed && ThrowTimedClip && OneShot == ThrowTimedClip && OneShotLeft > 0.f; }

void AAthlete::ApplyHit(const FVector& TacklerVelW, float TacklerKg, const FVector& TacklerLoc)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (bHitApplied || TackledLeft <= 0.f) return;
	bHitApplied = true;
	// where the hit comes from: the tackler's motion, or his position if he was nearly still
	FVector HitDir = FVector(TacklerVelW.X, TacklerVelW.Y, 0.f);
	if (HitDir.Size() < 150.f) HitDir = GetActorLocation() - TacklerLoc;
	HitDir.Z = 0.f;
	HitDir = HitDir.GetSafeNormal();
	const float Front = FVector::DotProduct(HitDir, GetActorForwardVector());  // + = pushed the way he faces (from behind)
	const float Side = FVector::DotProduct(HitDir, GetActorRightVector());     // + = pushed to his right
	UAnimationAsset* R = A.TackledHit;                                         // head on
	if (Front > 0.5f && A.TackledFromBehind) R = A.TackledFromBehind;
	else if (FMath::Abs(Front) <= 0.5f && A.TackledFromSide) R = A.Side(A.TackledFromSide, Side > 0.f); // knocked to the side the hit drives him
	// every other hit the carrier's reaction is a library capture hit from that side, from 2 frames before he goes down
	static int32 GHitSeq = 0;
	float Start = 0.f;
	if (const FAthleteAssets::FPackClip* P = FAthleteAssets::PickOr(Front > 0.5f ? A.PackTackledBehind : FMath::Abs(Front) <= 0.5f ? A.PackTackledSide : A.PackTackledFront, GHitSeq++))
		{ R = P->Anim; Start = P->Start; }
	if (R && R != CurrentClip)
	{
		PlayClip(R, false, 1.f, Start);
		TackledLeft = R->GetPlayLength() - Start;
	}
	// the pile moves with both players' momentum (kg * cm/s), the fall carries it
	const float CarrierKg = Player ? static_cast<float>(Player->weightLb) * 0.4536f : 100.f;
	const FVector P = LastVelW * CarrierKg + FVector(TacklerVelW.X, TacklerVelW.Y, 0.f) * TacklerKg;
	const FVector V = P / FMath::Max(1.f, CarrierKg + TacklerKg);
	PileVel = V.GetClampedToMaxSize(650.f) + HitDir * 120.f - FVector(0, 0, 60);
	UE_LOG(LogTemp, Verbose, TEXT("TAG hit on #%d: %s (front %.2f side %.2f), pile %.0f cm/s"), Player ? Player->number : -1,
		R ? *R->GetName() : TEXT("-"), Front, Side, PileVel.Size2D());
}

void AAthlete::PlayMissedTackle(bool bCarrierLeft)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!A.TackleMiss || bRagdoll) return;
	bMissing = true;
	static int32 GWhiffSeq = 0;
	if (const FAthleteAssets::FPackClip* P = FAthleteAssets::PickOr(A.PackWhiffs, GWhiffSeq++)) { PlayOneShotFrom(P->Anim, P->Start); return; }
	PlayOneShot(A.Side(A.TackleMiss, !bCarrierLeft));
	UE_LOG(LogTemp, Verbose, TEXT("TAG missed tackle #%d"), Player ? Player->number : -1);
}

void AAthlete::PlayBrokenTackle(bool bHitFromRight)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!A.BrokenStumble || bRagdoll) return;
	static int32 GStumbleSeq = 0;
	// (the carrier runs on from a broken tackle: of the stumbles, those that keep him off the turf - one that laid him out
	// was played on a carrier the sim had running at 7 m/s, p6A_139 c18)
	const int32 Seq = GStumbleSeq++;
	const int32 N = A.PackStumbles.Num();
	const int32 i = N ? FMath::Abs(Seq) % (N + 1) : 0; // (PickOr: the placed one is one among them)
	for (int32 k = 0; i && k < N; ++k)
	{
		const FAthleteAssets::FPackClip& P = A.PackStumbles[(i - 1 + k) % N];
		if (!PackGoesDown(P.Name, TEXT("pzmin"))) { PlayOneShotFrom(P.Anim, P.Start); return; }
	}
	PlayOneShot(A.Side(A.BrokenStumble, !bHitFromRight)); // the keyed one is hit on his right, stumbles left
}

void AAthlete::BeginTackleOn(AAthlete* Carrier)
{
	if (!Carrier || Carrier == this) return;
	TackleOn = Carrier;
	AlignT = 0.f;
	UE_LOG(LogTemp, Verbose, TEXT("TAG paired tackle #%d on #%d at %.0f cm"), Player ? Player->number : -1, Carrier->Player ? Carrier->Player->number : -1,
		FVector::Dist2D(GetActorLocation(), Carrier->GetActorLocation()));
}

void AAthlete::PlayDiveAttempt(float CatchIn)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	static int32 GDiveSeq = 0;
	// (timed to the ball: a library capture, whose layout's hands-on-the-ball frame is known; see PlayCatch)
	const int32 DiveSeq = GDiveSeq++;
	if (const FAthleteAssets::FPackClip* P = CatchIn >= 0.f ? FAthleteAssets::Pick(A.PackCatchDive, DiveSeq) : FAthleteAssets::PickOr(A.PackCatchDive, DiveSeq))
		{ PlayAtKey(*this, *P, 6, CatchIn, 1.f + StyleJitter * 0.07f); return; }
	if (A.CatchDive) PlayOneShot(A.Side(A.CatchDive, Player && (Player->id % 2) == 1));
}

void AAthlete::PlaySlide()
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	static int32 GSlideSeq = 0;
	// (Pick, not PickOr: there is no placed slide clip to take turns with - PickOr's null fell through to the catch dive)
	if (const FAthleteAssets::FPackClip* P = FAthleteAssets::Pick(A.PackQBSlide, GSlideSeq++))
	{
		PlayOneShotFrom(P->Anim, P->Start);
		UE_LOG(LogTemp, Display, TEXT("TAG slide #%d: %s from %.2f s"), Player ? Player->number : -1, *P->Name, P->Start);
		return;
	}
	PlayDiveAttempt();  // (no slide capture in this pack: the layout at least takes him to the turf)
}

bool AAthlete::PlayLooseDive(float TouchIn, const FVector& AtW)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!A.PackDives.Num() || bRagdoll || bFalling || bGettingUp) return false;
	// (nor a man still on the turf from the last one: a running dive played from there sprang him off his back, hips 15 ->
	// 111 cm in five frames - to14 c032)
	if (PelvisZ() < 45.f) return false;
	// the capture whose travel from where it would start to its touch is what is left between him and the ball, and whose
	// run-in speed is nearest his (a man standing over the ball does not go down off a sprinter's dive)
	FVector To = AtW - GetActorLocation();
	To.Z = 0.f;
	const float Gap = static_cast<float>(To.Size());
	const float Sp = static_cast<float>(LastVelW.Size2D()) / 100.f;
	const float Lead = FMath::Clamp(TouchIn, 0.1f, 0.6f);
	const FAthleteAssets::FPackDive* Best = nullptr;
	float BestCost = 1e9f, BestFrom = 0.f;
	static int32 GDiveSeq = 0;
	const int32 Seq = GDiveSeq++;
	for (int32 k = 0; k < A.PackDives.Num(); ++k)
	{
		const FAthleteAssets::FPackDive& D = A.PackDives[(k + Seq) % A.PackDives.Num()];
		const float From = FMath::Max(0.f, D.Touch - Lead);
		const FVector Tr = D.Anim->ExtractRootMotionFromRange(From, D.Touch, FAnimExtractContext(0.0, true)).GetTranslation();
		// (the capture's hands are ahead of its root at the touch: a dive reaches about a body length past where the root is)
		const float Left = static_cast<float>(Tr.Size2D()) + 90.f;
		const float Cost = FMath::Abs(Left - Gap) + 40.f * FMath::Abs(D.V0 - Sp) + (k ? 1.f : 0.f);
		if (Cost < BestCost) { BestCost = Cost; Best = &D; BestFrom = From; }
	}
	if (!Best) return false;
	// face the ball: the dive goes where he faces. A little of the turn now, the rest at the man's turn rate in Drive (the
	// sim faces him down the dive): put on the ball's heading in one frame, a man 120-190 deg off it swung his whole body
	// round, head and feet 50-90 cm (to13 c002, c026)
	if (Gap > 30.f)
	{
		SmoothedYaw += FMath::Clamp(FMath::FindDeltaAngleDegrees(SmoothedYaw, To.Rotation().Yaw), -25.f, 25.f);
		SetActorRotation(FRotator(0, SmoothedYaw, 0));
	}
	PlayOneShotFrom(Best->Anim, BestFrom);
	OneShotRate = 1.f;
	OneShotLeft = FMath::Max(0.05f, Best->Anim->GetPlayLength() - BestFrom - 0.07f);
	UE_LOG(LogTemp, Display, TEXT("TAG loose ball dive #%d: %s from %.2f s (touch in %.2f s, %.0f cm to the ball, cost %.0f)"), Player ? Player->number : -1,
		*Best->Name, BestFrom, Lead, Gap, BestCost);
	return true;
}

bool AAthlete::PlayScoop()
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	static int32 GScoopSeq = 0;
	const FAthleteAssets::FPackClip* P = FAthleteAssets::Pick(A.PackCatchLow, GScoopSeq++);
	if (!P) { if (A.CatchScoop) { PlayOneShot(A.CatchScoop); bOneShotCatch = true; return true; } return false; }
	// (the low catch's hands at the ball now: from its reach, less a few frames)
	PlayOneShotFrom(P->Anim, FMath::Max(0.f, P->Start + 1.f / 30.f));
	bOneShotCatch = true;
	UE_LOG(LogTemp, Display, TEXT("TAG loose ball scooped #%d: %s"), Player ? Player->number : -1, *GetNameSafe(P->Anim));
	return true;
}

bool AAthlete::PlayStripPunch(const AAthlete* Carrier)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!A.PackStrips.Num() || bFalling || bRagdoll) return false;
	// the stripper's part of the strip capture whose man comes from where this one is (relative to the carrier), from a
	// beat before the punch
	const FVector Rel = Carrier ? GetActorLocation() - Carrier->GetActorLocation() : -GetActorForwardVector();
	const FVector Fc = Carrier ? Carrier->GetActorForwardVector() : GetActorForwardVector();
	const float Ang = FMath::RadiansToDegrees(FMath::Atan2(FVector::CrossProduct(Fc, Rel.GetSafeNormal2D()).Z, FVector::DotProduct(Fc, Rel.GetSafeNormal2D())));
	const FAthleteAssets::FPackStrip* Best = nullptr;
	float BestCost = 1e9f;
	static int32 GStripSeq = 0;
	const int32 Seq = GStripSeq++;
	for (int32 k = 0; k < A.PackStrips.Num(); ++k)
	{
		const FAthleteAssets::FPackStrip& S = A.PackStrips[(k + Seq) % A.PackStrips.Num()];
		if (S.bSack) continue;
		// where the capture has the stripper relative to the carrier: the carrier sits at (Ox, Oy) in the stripper's frame
		// (x left, y back), heading Yaw off him (+ left). The stripper from the carrier, in the stripper's frame as (fwd,
		// left) = (Oy, -Ox), turned into the carrier's frame (by -Yaw); its bearing is + left, Ang above is + right.
		const float Yr = FMath::DegreesToRadians(S.Yaw);
		const float Fs = S.Oy, Ls = -S.Ox;
		const float Fc2 = Fs * FMath::Cos(Yr) + Ls * FMath::Sin(Yr), Lc2 = -Fs * FMath::Sin(Yr) + Ls * FMath::Cos(Yr);
		const float CapAng = -FMath::RadiansToDegrees(FMath::Atan2(Lc2, Fc2));
		const float Cost = FMath::Abs(FMath::FindDeltaAngleDegrees(Ang, CapAng)) + k * 0.5f;
		if (Cost < BestCost) { BestCost = Cost; Best = &S; }
	}
	if (!Best) return false;
	PlayOneShotFrom(Best->T, FMath::Max(0.f, Best->Out - 0.25f));
	OneShotRate = 1.f;
	UE_LOG(LogTemp, Display, TEXT("TAG strip punch #%d: %s"), Player ? Player->number : -1, *Best->Name);
	return true;
}

bool AAthlete::PlayIntPair(AAthlete* D, AAthlete* R, float CatchIn, float BallZCm, int32 Which)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!D || !A.PackInts.Num() || D->bFalling || D->bRagdoll) return false;
	const bool bWithR = R && !R->bFalling && !R->bRagdoll && FVector::Dist2D(D->GetActorLocation(), R->GetActorLocation()) < 320.f;
	// the receiver in the defender's frame (x left, y back, m), the defender's speed (m/s), the ball's height (m)
	float Rx = 0.f, Ry = 0.f;
	if (bWithR)
	{
		const FVector Rel = R->GetActorLocation() - D->GetActorLocation();
		Rx = static_cast<float>(-FVector::DotProduct(Rel, D->GetActorRightVector())) / 100.f;
		Ry = static_cast<float>(-FVector::DotProduct(Rel, D->GetActorForwardVector())) / 100.f;
	}
	const float Dv = static_cast<float>(D->LastVelW.Size2D()) / 100.f;
	const float Bz = BallZCm / 100.f;
	const float Lead = FMath::Clamp(CatchIn, 0.f, 0.6f);
	TArray<TPair<float, const FAthleteAssets::FPackInt*>, TInlineAllocator<64>> Cands;
	for (const FAthleteAssets::FPackInt& I : A.PackInts)
	{
		if (I.T < Lead) continue;
		const float Cost = (bWithR ? FMath::Sqrt(FMath::Square(I.Rx - Rx) + FMath::Square(I.Ry - Ry)) : 0.f) + 0.25f * FMath::Abs(I.DSpeed - Dv) + 0.6f * FMath::Abs(I.Bz - Bz);
		Cands.Add(TPair<float, const FAthleteAssets::FPackInt*>(Cost, &I));
	}
	if (!Cands.Num()) return false;
	Cands.Sort([](const TPair<float, const FAthleteAssets::FPackInt*>& X, const TPair<float, const FAthleteAssets::FPackInt*>& Y) { return X.Key < Y.Key; });
	int32 NGood = 1;
	while (NGood < Cands.Num() && NGood < 3 && Cands[NGood].Key < Cands[0].Key + 0.3f) ++NGood;
	const FAthleteAssets::FPackInt& I = *Cands[FMath::Abs(Which) % NGood].Value;
	const float From = I.T - Lead;
	// each man his part in sync, from the same moment of the capture; the defender comes out of it running with the ball
	// (the catch hands over to the return once he is away), the receiver plays his reaction then chases
	D->PlayOneShotFrom(I.D.Get(), From);
	D->OneShotKeyT = I.T;
	D->OneShotRate = 1.f;
	D->OneShotLeft = FMath::Min(D->OneShotLeft, Lead + 1.4f);
	D->bOneShotCatch = true;
	if (bWithR)
	{
		R->PlayOneShotFrom(I.R.Get(), From);
		R->OneShotRate = 1.f;
		R->OneShotLeft = FMath::Min(R->OneShotLeft, Lead + 1.1f);
	}
	UE_LOG(LogTemp, Display, TEXT("TAG interception pair: #%d %s #%d - %s (catch in %.2f s, receiver at (%.2f, %.2f) vs (%.2f, %.2f), ball %.0f cm, cost %.2f)"),
		D->Player ? D->Player->number : -1, bWithR ? TEXT("over") : TEXT("alone, no"), bWithR && R->Player ? R->Player->number : -1, *I.Name, Lead, Rx, Ry, I.Rx, I.Ry,
		BallZCm, Cands[0].Key);
	return true;
}

bool AAthlete::PlayDrop(float CatchIn, float DropBallZ, const FVector& DropBallVelW)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	static int32 GDropSeq = 0;
	const int32 DropSeq = GDropSeq++;
	// (arm sweep 3: the drop that fits how he is moving, where the ball comes from and its height, as the catches)
	const FAthleteAssets::FPackClip* P = !ArmSweepOff() && CatchIn >= 0.f && DropBallZ > 0.f
		? BestCatchFit(LastVelW, GetActorForwardVector(), Player ? Player->number : -1, DropBallZ, DropBallVelW, DropSeq, CatchIn, &A.PackCatchDrops)
		: FAthleteAssets::Pick(A.PackCatchDrops, DropSeq);
	if (!P || bFalling || bRagdoll) return false;
	// (the family starts 4 frames before the hands reach: the reach is at Start + 4/30)
	if (ArmSweepOff()) { PlayOneShotFrom(P->Anim, FMath::Max(0.f, P->Start + 4.f / 30.f - FMath::Clamp(CatchIn, 0.f, 0.5f))); OneShotKeyT = P->Start + 4.f / 30.f; }
	else PlayAtKey(*this, *P, 4, FMath::Max(0.f, CatchIn), 1.f);
	OneShotRate = 1.f;
	// (a catch attempt: not cut for lagging its sim spot - three drops were, 0.3-0.4 s before the ball got there. Not a
	// catch for the reach: with it the drops' arms popped on 18 % of their frames, p3A5)
	if (!ArmSweepOff()) bOneShotDrop = true;
	UE_LOG(LogTemp, Display, TEXT("TAG drop #%d: %s"), Player ? Player->number : -1, *GetNameSafe(P->Anim));
	return true;
}

float AAthlete::GetUpElapsed() const
{
	return bGettingUp && CurrentClip ? CurrentClip->GetPlayLength() - GetUpLeft : -1.f;
}

void AAthlete::StartGetUp(const FVector& SimLoc)
{
	FAthleteAssets& A = FAthleteAssets::Get();
	USkeletalMeshComponent* V = Visible();
	if (!V || !V->GetSkeletalMeshAsset()) return;
	// which way did the body land? F = U x L (UE: forward = up x left); face down when the chest points at the turf
	const FVector Pel = V->GetBoneLocation(TEXT("pelvis"));
	const FVector U = (V->GetBoneLocation(TEXT("neck_01")) - Pel).GetSafeNormal();
	const FVector L = (V->GetBoneLocation(TEXT("upperarm_l")) - V->GetBoneLocation(TEXT("upperarm_r"))).GetSafeNormal();
	const bool bFaceDown = FVector::CrossProduct(U, L).Z < 0.f;
	FVector H(U.X, U.Y, 0.f);
	if (!H.Normalize()) H = GetActorForwardVector();
	// the keyed get-ups lie along the actor axis: face down with the head forward, face up with the head behind
	const float NewYaw = (bFaceDown ? H : -H).Rotation().Yaw;
	UAnimationAsset* Clip = bFaceDown ? A.GetUpDown.Get() : A.GetUpUp.Get();
	static int32 GUpSide = 0;
	const bool bUpMirror = (GUpSide++ % 2) == 1; // come up over either shoulder
	static int32 GGetUpSeq = 0; // every other face-up landing rolls to the side and up instead
	if (!bFaceDown && A.GetUpRoll && (GGetUpSeq++ % 2)) Clip = A.GetUpRoll.Get();
	// one in three from the pack library's get-ups of that landing (in place, low intensity)
	{
		static int32 GLibSeq = 0;
		const TArray<TObjectPtr<UAnimationAsset>>& Lib = bFaceDown ? A.PackGetUpsFaceDown : A.PackGetUpsFaceUp;
		if (Lib.Num() && (GLibSeq++ % 3) == 2) Clip = Lib[(GLibSeq / 3) % Lib.Num()].Get();
	}
	static int32 GSlowSeq = 0;  // now and then a player is shaken up and slow to get up (hand on the ribs)
	bInjuredChain = false;
	if (bFaceDown && A.GetUpSlow && ((GSlowSeq++ % 5) == 4 || bForceInjury))
	{
		Clip = A.GetUpSlow.Get();
		// every other one of those (and on request) he is hurt: stays down clutching the leg before getting up
		static int32 GHurtSeq = 0;
		if (A.InjuredDown && ((GHurtSeq++ % 2) == 1 || bForceInjury))
		{
			Clip = A.InjuredDown.Get();
			if (A.PackInjuries.Num() && (GHurtSeq % 3) != 1) Clip = A.PackInjuries[GHurtSeq % A.PackInjuries.Num()].Get(); // the pack's field injuries
			bInjuredChain = true;
			bInjuredMirror = bUpMirror;
			bForceInjury = false;
			InjuredLeft = Clip->GetPlayLength();
			UE_LOG(LogTemp, Verbose, TEXT("TAG injury: #%d stays down"), Player ? Player->number : -1);
		}
	}
	if (!Clip) return;

	const int32 NB = V->GetNumBones();
	TArray<FTransform> W;
	W.SetNum(NB);
	for (int32 i = 0; i < NB; ++i) W[i] = V->GetBoneTransform(i); // ragdoll pose, world space
	ClearReplayHold(); // (or the pose a replay left him in)

	bRagdoll = false;
	FaceFollowBody(false);
	V->SetSimulatePhysics(false);
	V->SetAllBodiesSimulatePhysics(false);
	V->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	V->AttachToComponent(Root, FAttachmentTransformRules::SnapToTargetNotIncludingScale);
	V->SetRelativeLocationAndRotation(BodyRelLoc, BodyRelRot);
	if (MHBody) MHBody->SetRelativeScale3D(VisRelScale);

	// stand the actor where the body actually lies; the gap to the sim position eases out after the get-up
	const FVector NewLoc(Pel.X, Pel.Y, SimLoc.Z);
	VisOffset = FVector(NewLoc.X - SimLoc.X, NewLoc.Y - SimLoc.Y, 0.f);
	NoteShownMesh(0.f);
	ReseatFrame = GFrameCounter; // (the ball stays with the body shown until the get-up's first pose: GetBallHold)
	SetActorLocation(NewLoc);
	SmoothedYaw = NewYaw;
	SetActorRotation(FRotator(0, NewYaw, 0));

	// snapshot: world -> new component space -> parent relative (mesh order); the get-up crossfades out of it
	const FTransform C = V->GetComponentTransform();
	const FReferenceSkeleton& R = V->GetSkeletalMeshAsset()->GetRefSkeleton();
	TArray<FTransform> CS, Loc;
	CS.SetNum(NB);
	Loc.SetNum(NB);
	for (int32 i = 0; i < NB; ++i) CS[i] = W[i].GetRelativeTransform(C);
	for (int32 i = 0; i < NB; ++i)
	{
		const int32 P = R.GetParentIndex(i);
		Loc[i] = P == INDEX_NONE ? CS[i] : CS[i].GetRelativeTransform(CS[P]);
	}
	if (UTagRetargetAnimInstance* RI = MHBody ? Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()) : nullptr)
	{
		RI->SnapshotMesh = MoveTemp(Loc);
		++RI->SnapshotSerial;
	}
	CurrentClip = nullptr; // restart cleanly; the snapshot (not the last pose) is the blend source
	Clip = A.Side(Clip, bUpMirror);
	PlayClip(Clip, false);
	GetUpLeft = Clip->GetPlayLength() + (bInjuredChain && A.GetUpSlow ? A.GetUpSlow->GetPlayLength() : 0.f);
	bGettingUp = true;
	bStoodUp = true;
	CurrentAnim.Reset();
	UE_LOG(LogTemp, Verbose, TEXT("TAG one-shot %s #%d"), *Clip->GetName(), Player ? Player->number : -1);
}

void AAthlete::StandOnSideline(const FVector& Loc, float Yaw, int32 Variant)
{
	SidelineVariant = Variant;
	if (bDormantNow) SetDormant(false);
	SetActorLocationAndRotation(Loc, FRotator(0, Yaw, 0));
	// bench players are small in frame and helmeted: the face follows the head (leader pose) instead of running the
	// facial rig, and the visible body updates at a reduced rate when it is small on screen
	if (MHFace && MHBody)
	{
		MHFace->SetAnimInstanceClass(nullptr);
		MHFace->SetLeaderPoseComponent(MHBody);
		bFaceOnLeader = true;
	}
	if (MHBody) MHBody->bEnableUpdateRateOptimizations = true;
	// model pack players: about four in ten on the bench have the helmet off
	if (FAthleteAssets::Get().bHero && HeroHelmet && HeroHelmet->GetSkeletalMeshAsset() && Player && Player->id < 900000)
	{
		SetHelmetOn(FMath::Frac(Variant * 0.618f + 0.11f) >= 0.4f);
		if (!bHeroHelmetOn && Variant % 3 == 0) WearCap(Variant / 3); // some wear a cap on the bench
	}
	SidelineCheer(false);
}

void AAthlete::SetDormant(bool bDormant)
{
	if (bDormant == bDormantNow) return;
	// (a body on the turf, in a fall or a get-up, or showing a replay is somebody's to finish: he stays awake, and the
	// next call asks again. The director resets the pose before it hides a man.)
	if (bDormant && (IsDown() || bReplaying || bReplayHold)) return;
	bDormantNow = bDormant;
	USkeletalMeshComponent* Bodies[4] = {Body.Get(), MHBody.Get(), MHFace.Get(), HeroHelmet.Get()};
	for (int32 k = 0; k < 4; ++k)
	{
		USkeletalMeshComponent* C = Bodies[k];
		if (bDormant)
		{
			// as it ticks now (a bench man's SleepWhenOffscreen may have it off already): that is what waking restores
			DormantTick[k] = C ? C->IsComponentTickEnabled() : true;
			if (C) C->SetComponentTickEnabled(false);
		}
		else if (C && DormantTick[k]) C->SetComponentTickEnabled(true);
	}
	if (!bDormant)
	{
		// awake: the bodies tick again this frame, after the director that woke him (TickAfter), on whatever Drive asks
		// for now, so the first frame he is seen is a pose evaluated for it. What he was measured doing before he went
		// off is not where he starts from: the motion history and the measured velocity start over, as at a new play.
		TrajPos.Reset();
		TrajRot.Reset();
		TrajTime.Reset();
		bHavePrevVel = false;
		SmoothedAccel = FVector::ZeroVector;
		LeanSmoothed = FVector::ZeroVector;
	}
}

void AAthlete::SleepWhenOffscreen(float Dt)
{
	if (!Body || !MHBody) return;
	if (bDormantNow) return; // (off the field altogether: SetDormant holds the ticks, and what it restores)
	SleepClock += Dt;
	// on screen this frame or the last (the shadow pass alone does not count: a bench shadow holding still reads fine)
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	auto Seen = [Now](const UPrimitiveComponent* C) { return C && C->IsVisible() && Now - C->GetLastRenderTimeOnScreen() < 0.12; };
	const bool bAwake = SleepClock < 1.f || Seen(MHBody) || Seen(MHFace) || Seen(HeroHelmet);
	if (bAwake == bAnimAwake) return;
	bAnimAwake = bAwake;
	Body->SetComponentTickEnabled(bAwake);
	MHBody->SetComponentTickEnabled(bAwake);
}

/** -TagFc5Off / -TagFc6Off: the pass-5 (or pass-4) defenders - the arm sweep 6 changes to the plays on the ball off */
static bool PassSixOff()
{
	static const bool bOff = FParse::Param(FCommandLine::Get(), TEXT("TagFc5Off")) || FParse::Param(FCommandLine::Get(), TEXT("TagFc6Off"));
	return bOff;
}

void AAthlete::PlayRushMove(const FString& Move, const AAthlete* Blocker)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	// the side he beats his man on: with the blocker on his right he goes past on the left, the side the swim, long
	// arm, club and dip-rip are keyed to (the rip is keyed to the right)
	const bool bBlockerRight = !Blocker || FVector::DotProduct(Blocker->GetActorLocation() - GetActorLocation(), GetActorRightVector()) > 0.f;
	UAnimationAsset* C = nullptr;
	if (Move == TEXT("swim")) C = A.Side(A.ShedSwim, !bBlockerRight);
	else if (Move == TEXT("rip")) C = A.Side(A.ShedRip, bBlockerRight);
	else if (Move == TEXT("club")) C = A.Side(A.RushClub, !bBlockerRight);
	else if (Move == TEXT("longarm")) C = A.Side(A.LongArm, !bBlockerRight);
	else if (Move == TEXT("diprip")) C = A.Side(A.DipRip, !bBlockerRight);
	else if (Move == TEXT("spin")) C = bBlockerRight ? A.RushSpinR.Get() : A.RushSpinL.Get();
	else if (Move == TEXT("bull")) C = A.RushBull;
	if (!C) C = A.Side(A.ShedSwim, !bBlockerRight);
	// every other rush a library win past the blocker on the open side
	static int32 GRushSeq = 0;
	if (const FAthleteAssets::FPackClip* P = FAthleteAssets::PickOr(bBlockerRight ? A.PackRushWinsL : A.PackRushWinsR, GRushSeq++)) C = P->Anim;
	// (the same move he is in the middle of plays on: the sim can report one shed twice, and starting the club over
	// 0.6 s into it is a second club nobody threw)
	if (C && OneShot == C && OneShotLeft > 0.f) return;
	// (arm sweep 6: nor over his play on the ball - a lineman's hands up, bat or interception at the line was replaced by
	// the sim's next shed report, and the breakup met him on a rush-win capture)
	if (InBallPlay() && !PassSixOff()) return;
	UE_LOG(LogTemp, Display, TEXT("TAG rush move #%d: %s (%s)"), Player ? Player->number : -1, *Move, C ? *C->GetName() : TEXT("-"));
	if (C) PlayOneShot(C);
}

bool AAthlete::PlayRepWin(AAthlete* Rusher, AAthlete* Blocker, int32 Which, bool bBig)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	const TArray<FAthleteAssets::FLineRep>& Pool = bBig && A.RepBigWins.Num() ? A.RepBigWins : A.RepWins;
	if (!Rusher || !Blocker || !Pool.Num()) return false;
	// the pack's two-man wins all beat the blocker to the rusher's left: a shed the sim sends to his right plays the
	// one-man move for that side instead (played either way, the capture went left while the sim went right and the
	// follower dragged the rusher across the turf - the most sliding capture in the arm audit's games; arm sweep 2)
	if (!ArmSweepOff())
	{
		const FVector V = Rusher->IntentFrame + 1 >= GFrameCounter && !Rusher->IntentVelW.IsNearlyZero() ? Rusher->IntentVelW : Rusher->LastVelW;
		if (FVector::DotProduct(FVector(V.X, V.Y, 0.f), Rusher->GetActorRightVector()) > 40.f) return false;
	}
	if ((Rusher->InBallPlay() || Blocker->InBallPlay()) && !PassSixOff()) return false; // (arm sweep 6: not over a play on the ball)
	const FAthleteAssets::FLineRep& R = Pool[FMath::Abs(Which) % Pool.Num()];
	// both from the capture's first frame: the two start it squared up at arm's length, as the stand-off leaves them
	Rusher->PlayOneShotFrom(R.D.Get(), 0.f);
	Rusher->OneShotRate = 1.f;
	Rusher->OneShotLeft = R.D->GetPlayLength() - 0.07f;
	Rusher->bOneShotRep = true;
	Blocker->PlayOneShotFrom(R.O.Get(), 0.f);
	Blocker->OneShotRate = 1.f;
	Blocker->OneShotLeft = R.O->GetPlayLength() - 0.07f;
	Blocker->bOneShotRep = true;
	UE_LOG(LogTemp, Display, TEXT("TAG rush win #%d past #%d: %s"), Rusher->Player ? Rusher->Player->number : -1, Blocker->Player ? Blocker->Player->number : -1, *R.D->GetName());
	return true;
}

bool AAthlete::PlayRepHold(AAthlete* Rusher, AAthlete* Blocker, int32 Which, bool bPower)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	const TArray<FAthleteAssets::FLineRep>& Pool = bPower && A.RepPowerHolds.Num() ? A.RepPowerHolds : A.RepHolds;
	if (!Rusher || !Blocker || !Pool.Num()) return false;
	const FAthleteAssets::FLineRep& R = Pool[FMath::Abs(Which) % Pool.Num()];
	// from the capture's first frame, both men, as a win is played; it runs out back into the stand-off
	Rusher->PlayOneShotFrom(R.D.Get(), 0.f);
	Rusher->OneShotRate = 1.f;
	Rusher->OneShotLeft = R.D->GetPlayLength() - 0.07f;
	Rusher->bOneShotRep = true;
	Blocker->PlayOneShotFrom(R.O.Get(), 0.f);
	Blocker->OneShotRate = 1.f;
	Blocker->OneShotLeft = R.O->GetPlayLength() - 0.07f;
	Blocker->bOneShotRep = true;
	UE_LOG(LogTemp, Display, TEXT("TAG rush stoned #%d by #%d: %s"), Rusher->Player ? Rusher->Player->number : -1, Blocker->Player ? Blocker->Player->number : -1, *R.D->GetName());
	return true;
}

float AAthlete::PlayRepDouble(AAthlete* Rusher, AAthlete* B1, AAthlete* B2, int32 Which)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!Rusher || !B1 || !B2 || !A.RepDoubles.Num()) return 0.f;
	const FAthleteAssets::FDoubleRep& R = A.RepDoubles[FMath::Abs(Which) % A.RepDoubles.Num()];
	// the blocker more to the rusher's left takes the capture's left man
	const FVector Rt = Rusher->GetActorRightVector();
	const bool bB1Left = FVector::DotProduct(B1->GetActorLocation() - Rusher->GetActorLocation(), Rt) < FVector::DotProduct(B2->GetActorLocation() - Rusher->GetActorLocation(), Rt);
	AAthlete* L = bB1Left ? B1 : B2;
	AAthlete* Rr = bB1Left ? B2 : B1;
	const float Len = R.T1 - R.T0;
	auto Go = [&](AAthlete* Who, UAnimSequence* Part)
	{
		Who->PlayOneShotFrom(Part, R.T0);
		Who->OneShotRate = 1.f;
		Who->OneShotLeft = Len - 0.05f;
		Who->bOneShotRep = true;
	};
	Go(Rusher, R.D.Get());
	Go(L, R.A.Get());
	Go(Rr, R.B.Get());
	UE_LOG(LogTemp, Display, TEXT("TAG double team on #%d by #%d and #%d: %s (%.1f s)"), Rusher->Player ? Rusher->Player->number : -1, L->Player ? L->Player->number : -1,
		Rr->Player ? Rr->Player->number : -1, *R.D->GetName(), Len);
	return Len;
}

bool AAthlete::PlayRepHandoff(AAthlete* QB, AAthlete* Back, bool bGun, float ExchangeIn, int32 Which)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!QB || !Back || !A.RepHandoffs.Num()) return false;
	// (the captures cannot be mirrored: one with the back on the same side of the quarterback as ours, from the same
	// alignment if there is one)
	const bool bBackLeft = FVector::DotProduct(Back->GetActorLocation() - QB->GetActorLocation(), QB->GetActorRightVector()) < 0.f;
	TArray<const FAthleteAssets::FHandoffRep*> Fit;
	for (const FAthleteAssets::FHandoffRep& R : A.RepHandoffs) if (R.bGun == bGun && (R.Bx > 0.f) == bBackLeft) Fit.Add(&R);
	if (!Fit.Num()) for (const FAthleteAssets::FHandoffRep& R : A.RepHandoffs) if ((R.Bx > 0.f) == bBackLeft) Fit.Add(&R);
	if (!Fit.Num()) for (const FAthleteAssets::FHandoffRep& R : A.RepHandoffs) if (R.bGun == bGun) Fit.Add(&R);
	if (!Fit.Num()) for (const FAthleteAssets::FHandoffRep& R : A.RepHandoffs) Fit.Add(&R);
	const FAthleteAssets::FHandoffRep& R = *Fit[FMath::Abs(Which) % Fit.Num()];
	const float From = FMath::Max(0.f, R.T - FMath::Max(0.f, ExchangeIn));
	QB->PlayOneShotFrom(R.Q.Get(), From);
	QB->OneShotLeft = FMath::Min(QB->OneShotLeft, R.T - From + 0.9f);  // the exchange and the carry-out, then his own motion
	Back->PlayOneShotFrom(R.B.Get(), From);
	Back->OneShotLeft = FMath::Min(Back->OneShotLeft, R.T - From + 0.6f); // the mesh and the first steps with it, then the run
	UE_LOG(LogTemp, Display, TEXT("TAG handoff mesh: %s (exchange in %.2f s)"), *R.Q->GetName(), ExchangeIn);
	return true;
}

bool AAthlete::PlayRepHandoffFit(AAthlete* QB, AAthlete* Back, bool bGun, bool bQbLeft, int32 RunKind, float ArmCm, float ExchangeIn, int32 Which, bool& bNone,
	int32 FakeSide, float BackMs, float QbMs)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	bNone = true;
	if (!QB || !Back || !A.RepHandoffs.Num() || !QB->GetWorld()) return false;
	// The captures cannot be mirrored, so the one thing a capture must have right is the side of the back's path the
	// quarterback stands on: with that wrong the ball is held out to nobody. (The old pick went by which side of the
	// quarterback the back's root was on at the exchange - 8 to 77 cm, noise - and then took turns.) Of those, the same
	// alignment first, then the nearest to the play's spacing; the best three take turns.
	struct FCand { const FAthleteAssets::FHandoffRep* R; float Cost; };
	TArray<FCand> Fit;
	for (const FAthleteAssets::FHandoffRep& R : A.RepHandoffs)
	{
		if (FMath::Abs(R.Lat) < 0.25f || (R.Lat > 0.f) != bQbLeft) continue;
		// (a capture whose own hands do not meet - the back's hands over 26 cm off the ball hand at its contact frame - or
		// whose two men pass within 55 cm of each other around it cannot give a clean exchange: never used)
		if (R.Dc > 0.26f || (R.MinSep >= 0.f && R.MinSep < 0.55f)) continue;
		FCand Cd;
		Cd.R = &R;
		// (a draw's capture - the quarterback drops and hands it back to a waiting man - only for a draw, and a draw
		// nothing else if there is one; a from-the-snap capture is worth more than a mesh alone)
		Cd.Cost = (R.bGun == bGun ? 0.f : 1.5f) + FMath::Abs(FMath::Abs(R.Lat) * 100.f - ArmCm) / 40.f + FMath::Abs(R.Along) * 100.f / 60.f +
			((R.Kind == 2) != (RunKind == 2) ? 2.f : R.Kind != RunKind ? 0.5f : 0.f) - (R.bSnap ? 0.4f : 0.f);
		// (and the two men moving as the sim has them: a capture's back slower than ours lagged his sim spot by 65 cm at the
		// exchange and his hands missed the ball - h2; an under-center capture's quarterback still backing out at 4 m/s
		// where ours has settled. The carry-out to the side the sim takes him: a boot the other way spun him round.)
		if (BackMs > 0.f && R.Vb >= 0.f) Cd.Cost += FMath::Abs(R.Vb - BackMs) / 1.2f;
		if (QbMs >= 0.f && R.Vq >= 0.f) Cd.Cost += FMath::Max(0.f, FMath::Abs(R.Vq - QbMs) - 0.8f) / 2.f;
		if (R.Fake != FakeSide) Cd.Cost += R.Fake != 0 && FakeSide != 0 ? 2.f : 1.2f;
		if (R.Dc > 0.f) Cd.Cost += R.Dc * 4.f; // (the cleaner the capture's own contact the better)
		Fit.Add(Cd);
	}
	if (!Fit.Num()) return false;
	bNone = false;
	Fit.Sort([](const FCand& Lhs, const FCand& Rhs) { return Lhs.Cost < Rhs.Cost; });
	int32 NTop = 1;
	while (NTop < Fit.Num() && NTop < 3 && Fit[NTop].Cost < Fit[0].Cost + 0.6f) ++NTop;
	const FAthleteAssets::FHandoffRep& R = *Fit[FMath::Abs(Which) % NTop].R;
	// (not before the capture has that long to its own exchange: started early it would play from its first frame and
	// put the ball out with the back still coming)
	if (ExchangeIn > R.T + 0.02f) return false;
	const float From = FMath::Max(0.f, R.T - FMath::Max(0.f, ExchangeIn));
	QB->PlayOneShotFrom(R.Q.Get(), From);
	QB->OneShotRate = 1.f; // (the two parts in step, and on the sim's clock)
	QB->OneShotLeft = FMath::Min(R.Q->GetPlayLength() - From - 0.07f, R.T - From + 0.9f); // the exchange and the carry-out, then his own motion
	QB->bOneShotPA = true; // (held through the mesh: the follow keeps the body with the sim)
	Back->PlayOneShotFrom(R.B.Get(), From);
	Back->OneShotRate = 1.f;
	Back->OneShotLeft = FMath::Min(R.B->GetPlayLength() - From - 0.07f, R.T - From + 0.45f); // the mesh and the first steps with it, then the run
	Back->bOneShotPA = true;
	// the pair's own spacing at the exchange, for Drive to close them onto (the json's x left / y back to forward / right)
	const double AtW = QB->GetWorld()->GetTimeSeconds() + FMath::Max(0.f, ExchangeIn);
	for (AAthlete* Man : {QB, Back})
	{
		Man->MeshMate = Man == QB ? Back : QB;
		Man->bMeshQB = Man == QB;
		Man->MeshOff = FVector2D(-R.By * 100.f, -R.Bx * 100.f);
		Man->MeshYawRel = -R.BYaw;
		Man->MeshClipT = R.T;
		Man->MeshAtW = AtW;
		Man->MeshSepMate = Man->MeshMate;
	}
	Back->bMeshBack = true;
	QB->bMeshFake = true;
	UE_LOG(LogTemp, Display, TEXT("TAG handoff mesh: %s from %.2f s (exchange in %.2f s, %s, quarterback on the back's %s, capture %.0f cm beside / %.0f cm ahead, play %.0f cm)"),
		*R.Q->GetName(), From, ExchangeIn, bGun ? TEXT("gun") : TEXT("under center"), bQbLeft ? TEXT("left") : TEXT("right"), FMath::Abs(R.Lat) * 100.f, R.Along * 100.f, ArmCm);
	return true;
}

void AAthlete::MeshRetime(float ExchangeIn)
{
	if (!MeshMate.IsValid() || !OneShot || OneShotLeft <= 0.f || !Body || !GetWorld()) return;
	UAnimSingleNodeInstance* I = Body->GetSingleNodeInstance();
	if (!I || I->GetCurrentAsset() != OneShot) return;
	const float Left = MeshClipT - I->GetCurrentTime();
	// (inside the last tenth of a second the capture is left alone: a rate from two small numbers swings)
	OneShotRate = Left > 0.1f && ExchangeIn > 0.1f ? FMath::Clamp(Left / ExchangeIn, 0.85f, 1.18f) : 1.f;
	MeshAtW = GetWorld()->GetTimeSeconds() + FMath::Max(0.f, ExchangeIn);
}

void AAthlete::BreakMesh()
{
	if (!bOneShotPA || !OneShot) return;
	OneShotLeft = FMath::Min(OneShotLeft, 0.2f);
	MeshMate.Reset();
	MeshSepMate.Reset();
	bMeshFake = false;
	bMeshBack = false;
}

float AAthlete::MeshContactIn() const
{
	if (!bOneShotPA || MeshClipT <= 0.f || !OneShot || OneShotLeft <= 0.f || !Body) return 99.f;
	UAnimSingleNodeInstance* I = Body->GetSingleNodeInstance();
	if (!I || I->GetCurrentAsset() != OneShot) return 99.f;
	return MeshClipT - I->GetCurrentTime();
}

FVector AAthlete::HandsMid() const
{
	if (!MHBody) return GetActorLocation() + FVector(0.f, 0.f, 105.f);
	return (MHBody->GetSocketLocation(TEXT("hand_r")) + MHBody->GetSocketLocation(TEXT("hand_l"))) * 0.5f;
}

bool AAthlete::PlayRepToss(AAthlete* QB, AAthlete* Back, bool bGun, bool bLeft, float ReleaseIn, int32 Which)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (ArmSweepOff() || !QB || !Back || !A.RepTosses.Num()) return false;
	// where the back is around the quarterback now (m: x to his left, y behind him), against each capture's at its release
	const FVector Rel = Back->GetActorLocation() - QB->GetActorLocation();
	const float Lx = static_cast<float>(-FVector::DotProduct(Rel, QB->GetActorRightVector())) / 100.f;
	const float Ly = static_cast<float>(-FVector::DotProduct(Rel, QB->GetActorForwardVector())) / 100.f;
	const FAthleteAssets::FTossRep* Best = nullptr;
	const FAthleteAssets::FTossRep* Second = nullptr;
	float BestCost = 1e9f, SecondCost = 1e9f;
	for (const FAthleteAssets::FTossRep& R : A.RepTosses)
	{
		if (R.bLeft != bLeft) continue; // (the captures cannot be mirrored: pitched the wrong way it goes to nobody)
		const float Cost = (R.bGun == bGun ? 0.f : 1.5f) + FMath::Sqrt(FMath::Square(R.Bx - Lx) + FMath::Square(R.By - Ly)) / 2.f;
		if (Cost < BestCost) { Second = Best; SecondCost = BestCost; Best = &R; BestCost = Cost; }
		else if (Cost < SecondCost) { Second = &R; SecondCost = Cost; }
	}
	// (the best two take turns when they are as good as each other)
	const FAthleteAssets::FTossRep* R = (Second && SecondCost < BestCost + 0.4f && (Which & 1)) ? Second : Best;
	// (and not before the capture has that long to its own release: from its first frame it would pitch it early)
	if (!R || ReleaseIn > R->Tr + 0.02f) return false;
	const float From = FMath::Max(0.f, R->Tr - FMath::Max(0.f, ReleaseIn));
	QB->PlayOneShotFrom(R->Q.Get(), From);
	QB->OneShotRate = 1.f; // (the two parts in step; AlignKey keeps each on the sim's moments)
	QB->OneShotLeft = FMath::Min(R->Q->GetPlayLength() - From - 0.07f, R->Tr - From + 0.7f); // the pitch and its follow-through, then his own motion
	QB->OneShotKeyT = R->Tr;
	Back->PlayOneShotFrom(R->B.Get(), From);
	Back->OneShotRate = 1.f;
	Back->OneShotLeft = FMath::Min(R->B->GetPlayLength() - From - 0.07f, R->Tc - From + 0.35f); // the catch and the tuck, then the run
	Back->OneShotKeyT = R->Tc;
	UE_LOG(LogTemp, Display, TEXT("TAG toss pair: %s from %.2f s (release in %.2f s, catch at %.2f; back %.1f m left / %.1f m back of him, capture %.1f / %.1f)"),
		*GetNameSafe(R->Q.Get()), From, ReleaseIn, R->Tc, Lx, Ly, R->Bx, R->By);
	return true;
}

bool AAthlete::PlayRepPaFake(AAthlete* QB, AAthlete* Back, bool bGun, bool bBoot, float MeshIn, int32 Which)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!QB || !Back || !A.RepPaFakes.Num()) return false;
	// one from the same alignment, with the back on the same side as ours and the same finish (a drop or a boot); the
	// captures cannot be mirrored, so a near fit beats none
	const bool bBackLeft = FVector::DotProduct(Back->GetActorLocation() - QB->GetActorLocation(), QB->GetActorRightVector()) < 0.f;
	TArray<const FAthleteAssets::FPaFakeRep*> Fit;
	for (int32 Pass = 0; Pass < 4 && !Fit.Num(); ++Pass)
		for (const FAthleteAssets::FPaFakeRep& R : A.RepPaFakes)
		{
			const bool bSide = (R.Bx > 0.f) == bBackLeft, bAlign = R.bGun == bGun, bFin = R.bBoot == bBoot;
			if (Pass == 0 ? (bSide && bAlign && bFin) : Pass == 1 ? (bAlign && bFin) : Pass == 2 ? bFin : true) Fit.Add(&R);
		}
	if (!Fit.Num()) return false;
	const FAthleteAssets::FPaFakeRep& R = *Fit[FMath::Abs(Which) % Fit.Num()];
	const float From = FMath::Max(0.f, R.T - FMath::Max(0.f, MeshIn));
	// the quarterback plays on through his fake into the drop or the boot (the sim's path is the same), the back through
	// the mesh and a few steps of the carry-out
	QB->PlayOneShotFrom(R.Q.Get(), From);
	QB->bOneShotPA = true;
	QB->OneShotLeft = FMath::Min(QB->OneShotLeft, R.T - From + (bBoot ? 1.4f : 1.1f));
	Back->PlayOneShotFrom(R.B.Get(), From);
	Back->OneShotLeft = FMath::Min(Back->OneShotLeft, R.T - From + 0.7f);
	Back->bOneShotPA = true;
	UE_LOG(LogTemp, Display, TEXT("TAG play-action fake: %s from %.2f s (mesh in %.2f s, %s%s)"), *R.Q->GetName(), From, MeshIn, bGun ? TEXT("gun") : TEXT("under center"),
		bBoot ? TEXT(", boot") : TEXT(""));
	return true;
}

void AAthlete::PlayBeaten(const AAthlete* Rusher)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!A.Beaten || !Rusher) return;
	// keyed with the rusher getting by on his left
	const bool bRusherLeft = FVector::DotProduct(Rusher->GetActorLocation() - GetActorLocation(), GetActorRightVector()) < 0.f;
	static int32 GBeatenSeq = 0;
	if (const FAthleteAssets::FPackClip* P = FAthleteAssets::PickOr(bRusherLeft ? A.PackBeatenL : A.PackBeatenR, GBeatenSeq++)) { PlayOneShot(P->Anim); return; }
	PlayOneShot(A.Side(A.Beaten, !bRusherLeft));
}

void AAthlete::PlayPancakeFinish()
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	static int32 GPancakeSeq = 0;
	if (const FAthleteAssets::FPackClip* P = FAthleteAssets::PickOr(A.PackPancakes, GPancakeSeq++)) { PlayOneShotFrom(P->Anim, P->Start); return; }
	if (A.BlockFinish) PlayOneShot(A.BlockFinish);
}

void AAthlete::FaceFollowBody(bool bFollow)
{
	if (!MHFace || !MHBody || bFaceOnLeader) return;
	MHFace->SetLeaderPoseComponent(bFollow ? MHBody.Get() : nullptr);
}

void AAthlete::BeginPairedFall(UAnimationAsset* Clip, const FVector& From, const FVector& To, float YawW, float DriveTime,
	float LieTime, bool bEaseIn, float Start, bool bRootDrive)
{
	if (!Clip || bRagdoll) return;
	ClearReplayHold();
	DropPlanScene();
	OneShot = nullptr;
	OneShotLeft = 0.f;
	TackledLeft = 0.f;
	FallHoldLeft = 0.f;
	TackleOn = nullptr;
	bMissing = false;
	bGettingUp = false;
	CatchHoldLeft = 0.f;
	bFalling = true;
	FallClip = Clip;
	FallStart = Start;
	bFallRoot = bRootDrive && Cast<UAnimSequence>(Clip) != nullptr;
	FallT = 0.f;
	FallLen = Clip->GetPlayLength() - Start;
	FallLie = LieTime;
	FallDrive = FMath::Max(0.05f, DriveTime);
	FallFrom = GetActorLocation();
	// his run carries into the hit: the glide onto the capture starts at his speed (the smoothstep from a standing
	// start stopped a man at full speed dead in a frame, a 6 m/s jump at the contact) and the speed bleeds off like a
	// hit's (about 0.12 s), handing over to the capture's own motion
	FallV0 = bEaseIn ? FVector(LastVelW.X, LastVelW.Y, 0.f).GetClampedToMaxSize(1000.f) : FVector::ZeroVector;
	FallFromYaw = GetActorRotation().Yaw;
	AnchorA = FVector(From.X, From.Y, FallFrom.Z);
	AnchorB = FVector(To.X, To.Y, FallFrom.Z);
	// where his body comes to rest, until the paired / gang tackle that started this fall says better (StartPairedTackle,
	// StartGangTackle set it after this call). Left alone, a man down any other way - a solo fall, a catch going down - kept
	// the last pile's spot or the world origin, and a pile-on aimed at him flew two men 60 m to the origin in 0.6 s
	// (26 Nov overnight, seed 11 clip 6: StartPileOn lands on PileBodyEnd)
	PileBodyEnd = AnchorB;
	FallYaw = YawW;
	bFallEase = bEaseIn;
	FallEaseT = 0.2f;
	VisOffset = FVector::ZeroVector;
	// restart the clip even if it is already playing, and crossfade out of the pose shown now (the run, the tackle,
	// the hit). Clearing CurrentClip alone skipped the blend (StartBodyAsset only blends from a playing clip): the body
	// snapped into the fall's first frame, a 60-140 cm jump of the head in one frame.
	CurrentClip = nullptr;
	PlayClip(Clip, false, 1.f, Start);
	if (MHBody)
		if (UTagRetargetAnimInstance* RI = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance())) ++RI->Proc.ClipSerial;
	if (!bEaseIn) SetActorLocationAndRotation(AnchorA, FRotator(0, YawW, 0));
	SmoothedYaw = YawW;
	UE_LOG(LogTemp, Verbose, TEXT("TAG fall #%d: %s, drive %.0f cm, lie %.2f s"), Player ? Player->number : -1, *Clip->GetName(),
		FVector::Dist2D(AnchorA, AnchorB), LieTime);
}

void AAthlete::ShiftFallTarget(const FVector& Delta)
{
	// the pile ends somewhere else than first thought (help stopped it): where the drive is still going, it goes there
	if (!bFalling || FallT >= FallDrive) return;
	// from where the drive has him now: moving only the end point jumped him by the shift times the progress (a 35 cm
	// pop of the pelvis); the start moves back by as much so this frame's spot stays put and the rest of the drive carries it
	// (and no more than the rest of the drive carries at a pile's walking pace: a shift arriving with 0.07 s of drive
	// left went by in two frames, the whole pile jumping 30 cm; what is left over only moves the umpire's spot)
	const float D = FMath::Clamp(FallT / FallDrive, 0.f, 1.f);
	const float P = 1.f - FMath::Square(1.f - D);
	if (1.f - P < 1e-3f) return;
	const FVector Dl = FVector(Delta.X, Delta.Y, 0.f).GetClampedToMaxSize(150.f * (FallDrive - FallT));
	AnchorB += Dl;
	AnchorA -= Dl * (P / (1.f - P));
	PileBodyEnd += Dl;
}

float AAthlete::MassKg() const
{
	return Player ? static_cast<float>(Player->weightLb) * 0.4536f : 100.f;
}

void AAthlete::BeginScene(UAnimSequence* Clip, const FVector& AnchorW, float YawW, float Start, bool bLoop)
{
	if (!Clip || bRagdoll) return;
	ClearReplayHold();
	bPlanScene = false; // (BeginPlanScene sets it again after)
	OneShot = nullptr;
	OneShotLeft = 0.f;
	TackledLeft = 0.f;
	FallHoldLeft = 0.f;
	bFalling = false;
	bGettingUp = false;
	bMissing = false;
	bScene = true;
	bSceneLoop = bLoop;
	SceneClip = Clip;
	SceneStart = Start;
	SceneT = 0.f;
	SceneRate = 1.f;
	SceneYaw = YawW;
	SceneAnchor = FVector(AnchorW.X, AnchorW.Y, GetActorLocation().Z);
	// a man a step from the capture's start is eased onto it, not put there in a frame (the helper of a help-up began
	// 43 cm short of his mark and jumped, p64 c026); a placement from far off (a kick's set-up) is still a cut
	SceneEaseOff = GetActorLocation() - SceneAnchor;
	SceneEaseOff.Z = 0.f;
	// (and his facing: turned to the capture's in a frame, the crossfaded pose swung his feet 60+ cm, p71 c004)
	SceneEaseYaw = FMath::FindDeltaAngleDegrees(YawW, GetActorRotation().Yaw);
	if (bLoop || SceneEaseOff.SizeSquared2D() > 80.f * 80.f) { SceneEaseOff = FVector::ZeroVector; SceneEaseYaw = 0.f; }
	VisOffset = FVector::ZeroVector;
	CurrentClip = nullptr; // (restart and crossfade out of the pose shown now)
	PlayClip(Clip, bLoop, 1.f, Start);
	if (MHBody)
		if (UTagRetargetAnimInstance* RI = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance())) ++RI->Proc.ClipSerial;
	SetActorLocationAndRotation(SceneAnchor + SceneEaseOff, FRotator(0, YawW + SceneEaseYaw, 0)); // (from where he stands: the ease starts there)
	SmoothedYaw = YawW + SceneEaseYaw;
}

void AAthlete::TickScene(float DeltaTime)
{
	UAnimSequence* Seq = SceneClip.Get();
	if (!Seq) { bScene = false; return; }
	SceneT += DeltaTime;
	if (bSceneLoop)
	{
		// a wait in place: the loop runs on its own clock, the body on its anchor
		SetActorLocationAndRotation(SceneAnchor, FRotator(0, SceneYaw, 0));
		PlayClip(Seq, true, 1.f, SceneStart);
		return;
	}
	// the capture's root carries the body (the same transform a library fall uses: TickFall), the pose set at the time
	// the root was taken at, held a frame short of the end
	// (a planned play on the ball keeps its own clock: its rate is nudged to keep the contact on the sim's moment)
	if (bPlanScene) PlanClipT += DeltaTime * PlanRate;
	const float Tc = FMath::Clamp(bPlanScene ? PlanClipT : SceneStart + SceneT * SceneRate, 0.f, FMath::Max(SceneStart, Seq->GetPlayLength() - 1.f / 30.f));
	const FTransform RM = Seq->ExtractRootMotionFromRange(SceneStart, Tc, FAnimExtractContext(0.0, true));
	const USkeletalMeshComponent* V = Visible();
	FTransform Crel = V ? V->GetComponentTransform().GetRelativeTransform(GetActorTransform()) : FTransform::Identity;
	Crel.SetScale3D(FVector::OneVector);
	const FTransform Now = Crel.Inverse() * RM * Crel * FTransform(FRotator(0, SceneYaw, 0), SceneAnchor);
	const float Yaw = Now.Rotator().Yaw;
	const float EaseA = bPlanScene ? PlanEaseAt(SceneT) : 1.f - FMath::SmoothStep(0.f, 0.3f, SceneT);
	const FVector Ease = SceneEaseOff * EaseA;
	SetActorLocationAndRotation(FVector(Now.GetLocation().X + Ease.X, Now.GetLocation().Y + Ease.Y, SceneAnchor.Z), FRotator(0, Yaw + SceneEaseYaw * EaseA, 0));
	SmoothedYaw = Yaw + SceneEaseYaw * EaseA;
	PlayClip(Seq, false, 0.f, SceneStart);
	if (UAnimSingleNodeInstance* SI = Body->GetSingleNodeInstance()) SI->SetPosition(Tc, true);
}

void AAthlete::BeginPlanScene(UAnimSequence* Clip, const FVector& AnchorW, float YawW, float Start, float Key, float EaseSecs, bool bDrop)
{
	if (!Clip || bRagdoll) return;
	// (from where he stands and the way he faces: the scene's own ease takes both out by the contact - not the 0.3 s of a
	// staged scene, and not cut at 80 cm, the planner having capped what it asks of it)
	const FVector Was = GetActorLocation();
	const float WasYaw = static_cast<float>(GetActorRotation().Yaw);
	BeginScene(Clip, AnchorW, YawW, Start, false);
	bPlanScene = true;
	bPlanDrop = bDrop;
	PlanClipT = Start;
	PlanRate = 1.f;
	PlanKey = Key;
	OneShotKeyT = Key; // (the telemetry's key moment: OneShotKeyIn)
	PlanEaseDur = FMath::Max(0.05f, EaseSecs);
	SceneEaseOff = FVector(Was.X - SceneAnchor.X, Was.Y - SceneAnchor.Y, 0.f);
	SceneEaseYaw = FMath::FindDeltaAngleDegrees(YawW, WasYaw);
	SetActorLocationAndRotation(FVector(Was.X, Was.Y, SceneAnchor.Z), FRotator(0, WasYaw, 0));
	SmoothedYaw = WasYaw;
	CatchHoldLeft = 0.f;
}

void AAthlete::DropPlanScene()
{
	if (!bPlanScene) return;
	bPlanScene = false;
	if (!bScene) return;
	bScene = false;
	VisOffset = (GetActorLocation() - LastSimLoc).GetClampedToMaxSize2D(300.f);
	VisOffset.Z = 0.f;
	SmoothedYaw = static_cast<float>(GetActorRotation().Yaw);
	CurrentAnim.Reset();
}

float AAthlete::PlanEaseAt(float T) const
{
	return 1.f - FMath::SmoothStep(0.f, PlanEaseDur, T);
}

bool AAthlete::ShiftPlanScene(const FVector& DeltaW)
{
	if (!InPlanScene()) return false;
	const FVector D(DeltaW.X, DeltaW.Y, 0.f);
	const float W = PlanEaseAt(SceneT);
	// (the body stays put this frame: what the ease puts on him now is the old offset less the shift, taken out by the
	// contact as before - too little of the ease left, and that would be a dash)
	if (W < 0.25f) return false;
	SceneAnchor += D;
	SceneEaseOff -= D / W;
	return true;
}

void AAthlete::HandBackPlanScene()
{
	if (!InPlanScene()) return;
	UAnimSequence* Seq = SceneClip.Get();
	const float T = FMath::Clamp(PlanClipT, 0.f, Seq ? FMath::Max(0.f, Seq->GetPlayLength() - 1.f / 30.f) : 0.f);
	bScene = false;
	bPlanScene = false;
	VisOffset = (GetActorLocation() - LastSimLoc).GetClampedToMaxSize2D(300.f);
	VisOffset.Z = 0.f;
	SmoothedYaw = static_cast<float>(GetActorRotation().Yaw);
	CurrentAnim.Reset();
	if (!Seq) return;
	// the same capture plays on as his one-shot, from where it is (CurrentClip is it already: no restart, no crossfade);
	// the follower steers its steps onto his sim spot from here, and its catch tail / drop cut rules end it
	OneShot = Seq;
	bPreShot = false;
	bOneShotPA = false;
	bOneShotRep = false;
	RunDblOn = nullptr;
	bOneShotCatch = !bPlanDrop;
	bOneShotDrop = bPlanDrop;
	OneShotRate = 1.f;
	OneShotStart = OneShotPos = T;
	OneShotAge = 1.f;
	OneShotKeyT = PlanKey;
	OneShotLeft = FMath::Max(0.05f, Seq->GetPlayLength() - T - 0.07f);
	if (UAnimSingleNodeInstance* SI = Body->GetSingleNodeInstance()) { SI->SetPosition(T, false); SI->SetPlayRate(1.f); }
	// (and its own steps this frame for the follower's first: else the first frame back is the drift onto the spot)
	if (Seq->HasRootMotion())
	{
		const double S = FMath::Clamp(T - 0.05, 0.0, static_cast<double>(Seq->GetPlayLength())), E = FMath::Clamp(T + 0.05, 0.0, static_cast<double>(Seq->GetPlayLength()));
		if (E > S + 1e-3 && MHBody)
		{
			FVector V = MHBody->GetComponentTransform().TransformVectorNoScale(Seq->ExtractRootMotionFromRange(S, E, FAnimExtractContext(0.0, true)).GetTranslation() / (E - S));
			V.Z = 0.f;
			FollowVel = V.GetClampedToMaxSize(1100.f);
			bFollowActive = true;
		}
	}
}

float AAthlete::FallClipTime() const
{
	const float Len = FallClip ? FallClip->GetPlayLength() : 0.f;
	return FMath::Clamp(FallStart + FallT, 0.f, FMath::Max(FallStart, Len - 1.f / 30.f));
}

FVector AAthlete::SceneTravel(const UAnimSequence* Seq, float From, float To, float Yaw) const
{
	if (!Seq) return FVector::ZeroVector;
	const FTransform RM = Seq->ExtractRootMotionFromRange(From, To, FAnimExtractContext(0.0, true));
	const USkeletalMeshComponent* V = Visible();
	FTransform Crel = V ? V->GetComponentTransform().GetRelativeTransform(GetActorTransform()) : FTransform::Identity;
	Crel.SetScale3D(FVector::OneVector);
	const FVector T = (Crel.Inverse() * RM * Crel).GetLocation();
	return FRotator(0, Yaw, 0).RotateVector(FVector(T.X, T.Y, 0.f));
}

FVector AAthlete::FallRootTravel(const UAnimationAsset* Clip, float Start, float Yaw) const
{
	const UAnimSequence* Seq = Cast<UAnimSequence>(Clip);
	if (!Seq) return FVector::ZeroVector;
	// to where he comes to rest on the turf, not to the clip's end: some captures lie still and then get up and walk on
	// (the momentum tackle lies from 1.6 s and walks 2.5 m from 3.5 s), and the ball is spotted where he went down
	static TMap<TPair<const UAnimSequence*, int32>, double> RestAt;
	const double Len = FMath::Max<double>(Start, Seq->GetPlayLength() - 1.0 / 30.0);
	const TPair<const UAnimSequence*, int32> Key(Seq, FMath::RoundToInt(Start * 100.f));
	double End = Len;
	if (const double* Found = RestAt.Find(Key)) End = *Found;
	else
	{
		constexpr double Step = 1.0 / 15.0, Hold = 0.5;
		auto RootAt = [&](double T) { return Seq->ExtractRootMotionFromRange(Start, T, FAnimExtractContext(0.0, true)).GetLocation(); };
		for (double T = Start + 0.4; T + Hold <= Len; T += Step)
			if (FVector::Dist2D(RootAt(T), RootAt(T + Hold)) < 10.0) { End = T; break; }
		RestAt.Add(Key, End);
	}
	const FTransform RM = Seq->ExtractRootMotionFromRange(Start, End, FAnimExtractContext(0.0, true));
	const USkeletalMeshComponent* V = Visible();
	FTransform Crel = V ? V->GetComponentTransform().GetRelativeTransform(GetActorTransform()) : FTransform::Identity;
	Crel.SetScale3D(FVector::OneVector);
	const FVector T = (Crel.Inverse() * RM * Crel).GetLocation();
	return FRotator(0, Yaw, 0).RotateVector(FVector(T.X, T.Y, 0.f));
}

void AAthlete::TickFall(const FVector& SimLoc, float DeltaTime)
{
	FallT += DeltaTime;
	// the pile drives onto the spot early in the fall (most of the momentum is spent by the time they land)
	const float D = FMath::Clamp(FallT / FallDrive, 0.f, 1.f);
	FVector At = FMath::Lerp(AnchorA, AnchorB, 1.f - FMath::Square(1.f - D));
	float Yaw = FallYaw;
	// a library capture: its root carries the body through the fall, its travel and its turn (the placed cuts travel
	// within the pose). The captures are root locked, so the body is drawn as Pc(t) Q(t)^-1 Rest Crel Actor(t) (Pc the
	// capture's pose, Q its root track, Rest the root's rest, Crel the mesh in the actor); for the capture's world to stay
	// put, Actor(t) = Crel^-1 Rest^-1 Q(t) Q(s)^-1 Rest Crel Actor(s), and ExtractRootMotionFromRange(s, t) is exactly
	// Rest^-1 Q(t) Q(s)^-1 Rest. The old code took only the translation (turned by the root's rest) and kept the heading
	// fixed: each man travelled along a direction that depended on his own root heading (the hero root rests turned
	// 180, and the pack's tackles turn a median 155 deg), so the two men of a pair drifted apart at ~1 m/s against the
	// capture's own pelvis-to-pelvis distances (Tools/Art/pair_truth.py, -TagPairLog).
	if (bFallRoot)
		if (const UAnimSequence* Seq = Cast<UAnimSequence>(FallClip.Get()))
		{
			const double End = FallClipTime();
			const FTransform RM = Seq->ExtractRootMotionFromRange(FallStart, End, FAnimExtractContext(0.0, true));
			const USkeletalMeshComponent* V = Visible();
			FTransform Crel = V ? V->GetComponentTransform().GetRelativeTransform(GetActorTransform()) : FTransform::Identity;
			// the capture's own distances, not scaled with this man's body (0.93-1.08): two men of a pair scaled apart
			// travelled their shared root paths by different amounts and the pair drifted into each other (13 cm)
			Crel.SetScale3D(FVector::OneVector);
			const FTransform Now = Crel.Inverse() * RM * Crel * FTransform(FRotator(0, FallYaw, 0), At);
			At = FVector(Now.GetLocation().X, Now.GetLocation().Y, At.Z);
			Yaw = Now.Rotator().Yaw;
		}
	if (bFallEase && FallT < FallEaseT)
	{
		const float E = FMath::SmoothStep(0.f, 1.f, FallT / FallEaseT);
		constexpr float Tau = 0.12f;
		At = FMath::Lerp(FallFrom, At, E) + FallV0 * (Tau * (1.f - FMath::Exp(-FallT / Tau)) * (1.f - E));
		Yaw = FallFromYaw + FMath::FindDeltaAngleDegrees(FallFromYaw, Yaw) * E;
	}
	SetActorLocationAndRotation(At, FRotator(0, Yaw, 0));
	SmoothedYaw = Yaw;
	// the clip's time is set here, the time the root motion above was taken at: left to play on its own the pose ran a
	// frame ahead of the root, and where a capture's root steps (the pose making up for it) that frame showed as a
	// 20-30 cm jump of the head mid-fall. Held one frame short of the end (several captures' last frame snaps 1-4 m).
	PlayClip(FallClip, false, 0.f, FallStart);
	if (UAnimSingleNodeInstance* SI = Body->GetSingleNodeInstance()) SI->SetPosition(FallClipTime(), true);
	if (FallT >= FallLen + FallLie)
	{
		bFalling = false;
		StartGetUp(SimLoc);
	}
}

void AAthlete::BeginSoloFall(const FVector& SimLoc, const FVector& MoveDirW)
{
	// nobody paired him (a knockdown, a pancake without its blocker): fall the way he was going. Backward onto his back
	// when knocked against his facing, forward onto his face otherwise.
	const FAthleteAssets& A = FAthleteAssets::Get();
	const FVector F = GetActorForwardVector();
	const bool bBack = FVector::DotProduct(MoveDirW.GetSafeNormal2D(), F) < -0.3f;
	UAnimationAsset* Clip = bBack ? A.PairC[FAthleteAssets::PairDrive].Get() : A.PairC[FAthleteAssets::PairBehind].Get();
	if (!Clip) return;
	const FVector Here = GetActorLocation();
	const FVector Travel = F * (bBack ? -100.f : 100.f);
	const FVector Want = FVector(SimLoc.X, SimLoc.Y, Here.Z) - Travel;
	BeginPairedFall(Clip, Here, Here + (Want - Here).GetClampedToMaxSize2D(150.f), GetActorRotation().Yaw, 0.35f, 0.7f, false);
}

void AAthlete::SetCivilian(ECivilian Who, int32 Index)
{
	FAthleteAssets& A = FAthleteAssets::Get();
	bOfficialBody = Who == ECivilian::Official;
	if (A.bHero && Who != ECivilian::Generic)
	{
		const int32 W = A.HeroWeather; // 0 warm, 1 cold, 2 rain
		const uint32 H = static_cast<uint32>(Index + 1) * 2654435761u;
		auto Pick = [&](const TCHAR* Kind, TFunctionRef<bool(const FHeroItem&)> Pred) -> int32
		{
			TArray<int32> L = A.HeroOf(Kind, Pred);
			if (!L.Num()) L = A.HeroOf(Kind);
			return L.Num() ? L[(H >> 7) % L.Num()] : INDEX_NONE;
		};
		const TCHAR* Weather = W == 2 ? TEXT("rain") : W == 1 ? TEXT("cold") : TEXT("warm");
		USkeletalMesh* BodyM = nullptr;
		int32 HeadI = INDEX_NONE;
		int32 BodyI = INDEX_NONE;
		FString Rig = TEXT("hero");
		if (Who == ECivilian::Coach)
		{
			// every coach character of the pack is in the rotation: a named coach in his own warm / cold clothes, or a
			// coach body (coach-referee polo / windbreaker / rain jacket, create-a-coach outfits) with one of the heads
			const FString Wx = W == 0 ? TEXT("warm") : TEXT("cold");
			const FString Top = W == 2 ? TEXT("rainjacket") : W == 1 ? TEXT("windbreaker") : TEXT("poloshirt");
			if ((H >> 3) % 2 == 0)
			{
				BodyI = Pick(TEXT("CoachFull"), [&](const FHeroItem& I) { return I.Weather == Wx; });
			}
			if (BodyI == INDEX_NONE)
			{
				BodyI = Pick(TEXT("Coach"), [&](const FHeroItem& I) { return I.Top == Top || (I.Top.IsEmpty() && I.Weather == Wx); });
				HeadI = Pick(TEXT("CoachHead"), [](const FHeroItem& I) { return !I.bNoHead; });
			}
			BodyM = A.HeroMesh(BodyI);
		}
		else if (Who == ECivilian::Official)
		{
			BodyM = A.HeroMesh(Pick(TEXT("Ref"), [&](const FHeroItem& I) { return I.Name.EndsWith(W == 0 ? TEXT("warm") : TEXT("cold")); }));
			HeadI = Pick(TEXT("RefHead"), [](const FHeroItem&) { return true; });
		}
		else
		{
			// crowd rig people: the chain crew carry their own rods and down box
			const TCHAR* Part = Who == ECivilian::Crew ? (Index >= 2 ? TEXT("chaingangdownmarker") : TEXT("chaingangscrimage"))
				: Who == ECivilian::Assistant ? (Index % 2 ? TEXT("asstcoachnegative") : TEXT("asstcoachpositive"))
				: (Index % 2 ? TEXT("teamtrainernegative") : TEXT("teamtrainerpositive"));
			int32 I = Pick(TEXT("Crew"), [&](const FHeroItem& It) { return It.Name.Contains(Part) && It.Name.Contains(Weather); });
			if (I == INDEX_NONE || !A.HeroItems[I].Name.Contains(Part)) I = Pick(TEXT("Crew"), [&](const FHeroItem& It) { return It.Name.Contains(Part); });
			BodyM = A.HeroMesh(I);
			Rig = TEXT("crowd");
		}
		if (BodyM)
		{
			// arms in the head's skin tone (coaches' and officials' arms use the players' tone textures)
			HeroTone = HeadI != INDEX_NONE ? A.HeroItems[HeadI].Tone : BodyI != INDEX_NONE ? A.HeroItems[BodyI].Tone : 4;
			DressHero(BodyM, A.HeroMesh(HeadI), nullptr, Rig);
			// the referee's white cap: the pack's official's cap (black, on the head mesh) repainted for the crew chief
			bCapTint = Who == ECivilian::Official && Index == 0;
			// his patch: the referee, the umpire, the down and line judges, the side, field and back judges (the crew in
			// the director's order) on the pack's strip
			static const int32 PatchOf[7] = {2, 3, 0, 1, 5, 6, 4};
			OfficialPatch = Who == ECivilian::Official && Index >= 0 && Index < 7 ? PatchOf[Index] : -1;
			CapTint = FLinearColor(0.8f, 0.8f, 0.8f);
			PaintHero(CurUniform);
		}
	}
	for (UStaticMeshComponent* C : {Helmet.Get(), Facemask.Get(), Pads.Get()})
		if (C) C->SetVisibility(false);
	for (UStaticMeshComponent* C : Gear)
	{
		if (!C) continue;
		const FString S = C->GetAttachSocketName().ToString();
		if (!S.Contains(TEXT("foot")) && !S.Contains(TEXT("ball"))) C->SetVisibility(false); // keep the shoes
	}
	for (UTextRenderComponent* T : {BackNumber.Get(), FrontNumber.Get()})
		if (T) T->SetVisibility(false);
}

void AAthlete::SidelineCheer(bool bCheer)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	const int32 V = SidelineVariant;
	const bool bMirror = (V / 3) % 2 == 1;
	UAnimationAsset* Clip = nullptr;
	if (bCheer && A.Celebrations.Num())
		Clip = A.Side(A.Celebrations[V % A.Celebrations.Num()], bMirror);
	else
		Clip = (V % 3 == 1 && A.IdleHandsHips) ? A.Side(A.IdleHandsHips, bMirror) : A.Idle.Get(); // standing idles, a few hands on hips
	if (!Clip) return;
	// each bench player on his own beat: random phase, a little tempo spread (the cheer starts staggered too)
	const float Phase = FMath::Frac(V * 0.618f) * Clip->GetPlayLength();
	PlayClip(Clip, true, 0.9f + 0.2f * FMath::Frac(V * 0.377f), bCheer ? FMath::Frac(V * 0.29f) * 0.6f : Phase);
}

bool AAthlete::CaptureReplayPose(FTransform& OutWorld, TArray<FTransform>& OutLocal) const
{
	if (!MHBody) return false;
	OutWorld = MHBody->GetComponentTransform();
	OutLocal = MHBody->GetBoneSpaceTransforms();
	return OutLocal.Num() > 0;
}

void AAthlete::ShowReplayPose(const FTransform& World, const TArray<FTransform>& Local)
{
	if (!MHBody) return;
	UTagRetargetAnimInstance* R = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance());
	if (!R) return;
	if (bDormantNow) SetDormant(false); // (the recording plays through the body's own tick)
	if (!bReplaying)
	{
		bReplaying = true;
		bReplayHold = false;
		ReplayRel = MHBody->GetRelativeTransform();
		if (MHBody->IsSimulatingPhysics())
		{
			MHBody->SetSimulatePhysics(false); // a downed player's ragdoll is replaced by the recording
			MHBody->SetAllBodiesSimulatePhysics(false);
		}
	}
	MHBody->SetWorldTransform(World);
	R->ReplayMesh = Local;
	R->bReplay = true;
}

void AAthlete::EndReplay()
{
	if (!bReplaying || !MHBody) return;
	bReplaying = false;
	UTagRetargetAnimInstance* R = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance());
	if (bRagdoll)
	{
		bReplayHold = true; // stays down in the replay's last pose; the get-up blends out of it
		return;
	}
	MHBody->SetRelativeTransform(ReplayRel);
	if (R)
	{
		R->bReplay = false;
		R->SnapshotMesh = R->ReplayMesh;
		R->SnapshotBlend = 0.3f;
		++R->SnapshotSerial;
	}
}

void AAthlete::ClearReplayHold()
{
	if (!bReplayHold || !MHBody) return;
	bReplayHold = false;
	if (UTagRetargetAnimInstance* R = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance())) R->bReplay = false;
}

void AAthlete::ResetPose()
{
	ClearReplayHold();
	bReplaying = false;
	if (bPlanScene) { bPlanScene = false; bScene = false; } // (a planned play on the ball never outlives its play)
	VisOffset = FVector::ZeroVector;
	bGettingUp = false;
	bStoodUp = false;
	TackledLeft = 0.f;
	bHitApplied = false;
	bMissing = false;
	TackleOn = nullptr;
	BlockPartner = nullptr;
	MeshMate = nullptr;
	MeshSepMate = nullptr;
	bMeshBack = bMeshFake = false;
	PunchedPartner = nullptr;
	PunchedThisPlay.Reset();
	SincePunch = 99.f;
	LineLoop = 0;
	SmoothedPush = 0.f;
	BlockAlign = FVector::ZeroVector;
	AlignT = -1.f;
	DownTime = 0.f;
	// new play: the players are teleported to the formation, so the motion history starts over
	TrajPos.Reset();
	TrajRot.Reset();
	TrajTime.Reset();
	bHavePrevVel = false;
	SmoothedAccel = FVector::ZeroVector;
	LeanSmoothed = FVector::ZeroVector;
	bDropped = false;
	DropLeft = 0.f;
	// a fall still running (a long library capture with its lie) ends here too: otherwise TickFall keeps the actor at
	// the last play's pile, root motion and all, and the next play starts from wherever he lies
	if (bFalling || FallHoldLeft > 0.f)
	{
		bFalling = false;
		bFallRoot = false;
		FallClip = nullptr;
		FallHoldLeft = 0.f;
		CurrentClip = nullptr;
		CurrentAnim.Reset();
	}
	if (!bRagdoll) return;
	bRagdoll = false;
	FaceFollowBody(false);
	USkeletalMeshComponent* V = Visible();
	V->SetSimulatePhysics(false);
	V->SetAllBodiesSimulatePhysics(false);
	V->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	V->AttachToComponent(Root, FAttachmentTransformRules::SnapToTargetNotIncludingScale);
	V->SetRelativeLocationAndRotation(BodyRelLoc, BodyRelRot);
	if (MHBody) MHBody->SetRelativeScale3D(VisRelScale);
	CurrentClip = nullptr;
	CurrentAnim.Reset();
}

static double GSlideRaw = 0.0, GSlideShown = 0.0;
static double GFastSec = 0.0, GFastM = 0.0;
static int32 GFastSteps = 0;
static double GFastHips = 0.0, GFastHead = 0.0;

static double GGazeSum = 0.0, GGazeMin = 90.0;
static int32 GGazeN = 0;

void AAthlete::GazeStats(double& OutMeanDeg, double& OutMinDeg, int32& OutSamples, bool bReset)
{
	OutSamples = GGazeN;
	OutMeanDeg = GGazeN ? GGazeSum / GGazeN : 0.0;
	OutMinDeg = GGazeN ? GGazeMin : 0.0;
	if (bReset) { GGazeSum = 0.0; GGazeMin = 90.0; GGazeN = 0; }
}

void AAthlete::HeightStats(double& OutHipsM, double& OutHeadM, bool bReset)
{
	OutHipsM = GFastHips;
	OutHeadM = GFastHead;
	if (bReset) GFastHips = GFastHead = 0.0;
}

void AAthlete::GaitStats(double& OutSeconds, double& OutMetres, int32& OutSteps, bool bReset)
{
	OutSeconds = GFastSec;
	OutMetres = GFastM;
	OutSteps = GFastSteps;
	if (bReset) { GFastSec = GFastM = 0.0; GFastSteps = 0; }
}

void AAthlete::SlideStats(double& OutRaw, double& OutShown, bool bReset)
{
	OutRaw = GSlideRaw;
	OutShown = GSlideShown;
	if (bReset) GSlideRaw = GSlideShown = 0.0;
}

void AAthlete::MeasureMotion(const FVector& SimPos, float Dt)
{
	// velocity and acceleration of the man's spot in the sim (smoothed): the lean, and motion matching's query. (Not of
	// the body: the body follows the sim on its own feet, and its lag must not feed back into what it is asked to do.)
	const FVector Pos = SimPos;
	if (bHavePrevVel && Dt > 1e-4f)
	{
		FVector Raw = (Pos - PrevPos) / Dt;
		Raw.Z = 0.f;
		if (Raw.Size() > 1500.f) Raw = PrevVel; // teleport
		const FVector NewVel = FMath::Lerp(PrevVel, Raw, FMath::Clamp(Dt * 15.f, 0.f, 1.f));
		const FVector Acc = ((NewVel - PrevVel) / Dt).GetClampedToMaxSize(1500.f);
		SmoothedAccel = FMath::Lerp(SmoothedAccel, Acc, FMath::Clamp(Dt * 6.f, 0.f, 1.f));
		PrevVel = NewVel;
	}
	else
	{
		PrevVel = LastVelW;
		SmoothedAccel = FVector::ZeroVector;
	}
	PrevPos = Pos;
	bHavePrevVel = true;
}

// every man Drive has had (AvoidOthers: who is near whom)
static TArray<TWeakObjectPtr<AAthlete>> GAvoidAll;

void AAthlete::AvoidOthers(const FVector& Location, const FVector& VelWorld, float DeltaTime)
{
	// where each would pass closest to the other over the next Look seconds, both on their sim paths (velocities held):
	// inside Room, each steps half of what is missing aside, the more the sooner it comes. Taken from the places without
	// the step-asides (theirs and his), so the two settle on what is missing instead of chasing their own push.
	// (25 Nov p4nfnew2: at 52 cm / 0.6 s / 120 cm/s two linemen walking out of the huddle head on, 5.5 m/s closing, still
	// passed with pelvises 13 cm apart - the body sways 10-15 cm off the actor - so more room, sooner, quicker)
	constexpr float RoomLive = 66.f, LookLive = 0.8f, Reach = 450.f, MaxOffLive = 45.f, RateLive = 160.f;
	// (tried in arm sweep 2: for two men walking before the snap or after the whistle, 1.3 s / 95 cm / 75 cm / 280 cm/s. Over
	// the four audit games the overlaps went 42 -> 36 but the hard ones 19 -> 25 - the step-aside moves the actor, and the
	// shown pelvis rides the capture's own sway on top of it. Left off: the walk-up needs routing, not a bigger push.
	// -TagWalkUpAvoid turns the profile on for A/B.)
	static const bool bWalkUpAvoid = FParse::Param(FCommandLine::Get(), TEXT("TagWalkUpAvoid"));
	const bool bWalkUp = bWalkUpAvoid && (bPreSnap || !bLiveF) && AvoidVelW.SizeSquared2D() > FMath::Square(60.f) && !ArmSweepOff();
	const float Room = bWalkUp ? 95.f : RoomLive, Look = bWalkUp ? 1.3f : LookLive, MaxOff = bWalkUp ? 75.f : MaxOffLive, Rate = bWalkUp ? 280.f : RateLive;
	// (the actors' places: tried 25 Nov with each body's pelvis offset off its actor as last shown - motion matching's root
	// offset and the capture's sway put it up to 40 cm off - and the overlaps doubled, 12 -> 24 in 40 clips: the sway
	// swings the push from step to step)
	const FVector Me = Location + VisOffset;
	FVector Want = FVector::ZeroVector;
	// (a man set before the snap keeps his spot - the formation's spacing is the sim's, the quarterback under centre stands
	// closer than this - and a man in motion past him takes all of what is missing)
	auto IsSetMan = [this](const AAthlete* W) { return bPreSnap && W->AvoidVelW.SizeSquared2D() < 900.f; };
	const bool bMeSet = IsSetMan(this);
	for (int32 i = GAvoidAll.Num() - 1; i >= 0; --i)
	{
		const AAthlete* O = GAvoidAll[i].Get();
		if (!O) { GAvoidAll.RemoveAtSwap(i); continue; }
		if (O == this || !O->bAvoidUpright || O->AvoidFrame + 1 < GFrameCounter || O->IsHidden()) continue;
		if (O == BlockPartner.Get() || O == MeshMate.Get() || O == MeshSepMate.Get() || O->GetBlockPartner() == this) continue;
		FVector P = Me - (O->GetActorLocation() - O->AvoidOff);
		P.Z = 0.f;
		if (P.SizeSquared() > Reach * Reach) continue;
		// (but no formation stands two men on one spot: 25 Nov p4nf8, two defensive ends coming on stood up on the same
		// point and walked off it together)
		if (bMeSet && P.SizeSquared() > 25.f * 25.f) continue;
		const bool bHimSet = IsSetMan(O);
		FVector V = VelWorld - O->AvoidVelW;
		V.Z = 0.f;
		const float V2 = static_cast<float>(V.SizeSquared());
		const float Ts = V2 > 1.f ? FMath::Clamp(static_cast<float>(-FVector::DotProduct(P, V)) / V2, 0.f, Look) : 0.f;
		const FVector Pc = P + V * Ts;
		const float Dmin = static_cast<float>(Pc.Size());
		if (Dmin >= Room) continue;
		// away from the closest pass; straight at each other, each to his own side of the closing line (opposite ways)
		FVector Away = Dmin > 2.f ? Pc / Dmin : V2 > 1.f ? FVector(-V.Y, V.X, 0.f).GetSafeNormal() : FVector(this < O ? 1.f : -1.f, 0.f, 0.f);
		Want += Away * ((Room - Dmin) * (bHimSet ? 1.f : 0.5f) * (1.f - 0.3f * Ts / Look));
	}
	Want = Want.GetClampedToMaxSize2D(MaxOff);
	Want.Z = 0.f;
	AvoidOff = FMath::VInterpConstantTo(AvoidOff, Want, DeltaTime, Rate);
}

int32 AAthlete::RunBlockersOn(AAthlete* Out[2]) const
{
	// the men driven this frame (or the last) whose block partner he is, run blocking (SetLinePush: not pass pro)
	int32 N = 0;
	for (const TWeakObjectPtr<AAthlete>& W : GAvoidAll)
	{
		AAthlete* B = W.Get();
		if (!B || B == this || B->AvoidFrame + 1 < GFrameCounter || B->GetBlockPartner() != this || B->bLinePassPro || B->bLineDefender || B->bFalling) continue;
		if (N < 2) Out[N] = B;
		++N;
	}
	return N;
}

AAthlete* AAthlete::CoBlocker() const
{
	const AAthlete* On = BlockPartner.Get();
	if (!On || bLineDefender) return nullptr;
	for (const TWeakObjectPtr<AAthlete>& W : GAvoidAll)
	{
		AAthlete* B = W.Get();
		if (B && B != this && B->AvoidFrame + 1 >= GFrameCounter && B->GetBlockPartner() == On && !B->bLineDefender && !B->bFalling) return B;
	}
	return nullptr;
}

bool AAthlete::RunDblHeld() const
{
	const AAthlete* D = RunDblOn.Get();
	if (!D) return false;
	if (D == this)
	{
		AAthlete* Two[2] = {nullptr, nullptr};
		return RunBlockersOn(Two) >= 2;
	}
	return BlockPartner.Get() == D;
}

bool AAthlete::TryRunDouble()
{
	static const bool bNoRunDbl = FParse::Param(FCommandLine::Get(), TEXT("TagNoRunDouble"));
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (bNoRunDbl || !A.RepRunDoubles.Num() || !bLineDefender || bFalling || (OneShot && OneShotLeft > 0.f) || !GetWorld()) return false;
	const double Now = GetWorld()->GetTimeSeconds();
	if (Now < RunDblNext) return false;
	AAthlete* Two[2] = {nullptr, nullptr};
	if (RunBlockersOn(Two) != 2 || !Two[0] || !Two[1] || Two[0]->bOneShotRep || Two[1]->bOneShotRep) return false;
	// (the blockers winning the rep drive him off the ball; otherwise the stand-off, or the double before one climbs)
	static int32 GRunDblSeq = 0;
	const float Len = PlayRepRunDouble(this, Two[0], Two[1], GRunDblSeq++, LinePush < -0.2f);
	RunDblNext = Now + FMath::Max(0.5f, Len - 0.1f);
	return Len > 0.f;
}

float AAthlete::PlayRepRunDouble(AAthlete* Down, AAthlete* B1, AAthlete* B2, int32 Which, bool bDrive)
{
	const FAthleteAssets& A = FAthleteAssets::Get();
	if (!Down || !B1 || !B2 || !A.RepRunDoubles.Num()) return 0.f;
	TArray<const FAthleteAssets::FDoubleRep*, TInlineAllocator<64>> Fit;
	for (const FAthleteAssets::FDoubleRep& R : A.RepRunDoubles) if ((R.Out == 0) == bDrive) Fit.Add(&R);
	if (!Fit.Num()) for (const FAthleteAssets::FDoubleRep& R : A.RepRunDoubles) Fit.Add(&R);
	const FAthleteAssets::FDoubleRep& R = *Fit[FMath::Abs(Which) % Fit.Num()];
	// the blocker more to the down lineman's left takes the capture's left man (as the pass doubles: PlayRepDouble)
	const FVector Rt = Down->GetActorRightVector();
	const bool bB1Left = FVector::DotProduct(B1->GetActorLocation() - Down->GetActorLocation(), Rt) < FVector::DotProduct(B2->GetActorLocation() - Down->GetActorLocation(), Rt);
	AAthlete* L = bB1Left ? B1 : B2;
	AAthlete* Rr = bB1Left ? B2 : B1;
	const float Len = R.T1 - R.T0;
	auto Go = [&](AAthlete* Who, UAnimSequence* Part)
	{
		Who->PlayOneShotFrom(Part, R.T0);
		Who->OneShotRate = 1.f;
		Who->OneShotLeft = Len - 0.05f;
		Who->bOneShotRep = true;
		Who->RunDblOn = Down;
	};
	Go(Down, R.D.Get());
	Go(L, R.A.Get());
	Go(Rr, R.B.Get());
	UE_LOG(LogTemp, Display, TEXT("TAG run double team on #%d by #%d and #%d: %s (%s, %.1f s)"), Down->Player ? Down->Player->number : -1, L->Player ? L->Player->number : -1,
		Rr->Player ? Rr->Player->number : -1, *R.D->GetName(), R.Out == 0 ? TEXT("drive") : R.Out == 1 ? TEXT("hold") : TEXT("climb"), Len);
	return Len;
}

void AAthlete::Drive(const FVector& Location, float Yaw, const FVector& VelWorld, float VMaxYds, const FString& Anim, float AnimT, float DeltaTime, bool bLineman)
{
	FAthleteAssets& A = FAthleteAssets::Get();
	if (bDormantNow) SetDormant(false); // (driven is on the field, whoever unhid him)
	NoteShownMesh(static_cast<float>(VelWorld.Size2D()) * DeltaTime); // (where his last pose shows, for the ball: GetBallHold)
	// personal space off the live play (AvoidOthers): who he is to the others this frame, and whether he steps aside
	// himself - walking or standing, not live, nothing else holding his body. Scripted test scenes (their men are meant
	// to meet) and -TagNoAvoid: never.
	static const bool bNoAvoid = FParse::Param(FCommandLine::Get(), TEXT("TagNoAvoid")) || FParse::Param(FCommandLine::Get(), TEXT("TagMoveTest")) ||
		FParse::Param(FCommandLine::Get(), TEXT("TagTackleTest")) || FParse::Param(FCommandLine::Get(), TEXT("TagLineTest")) || FParse::Param(FCommandLine::Get(), TEXT("TagGapTest"));
	if (!bAvoidListed) { GAvoidAll.Add(this); bAvoidListed = true; }
	AvoidFrame = GFrameCounter;
	AvoidVelW = FVector(VelWorld.X, VelWorld.Y, 0.f);
	bAvoidUpright = !bRagdoll && !bFalling && Anim != TEXT("down") && Anim != TEXT("tackle") && Anim != TEXT("dive");
	const bool bAvoidMe = !bNoAvoid && !bLiveF && bAvoidUpright && !bGettingUp && (Anim == TEXT("run") || Anim == TEXT("idle")) &&
		CatchHoldLeft <= 0.f && FallHoldLeft <= 0.f && TackledLeft <= 0.f && !(bOneShotRep && OneShot && OneShotLeft > 0.f) &&
		!BlockPartner.IsValid() && !MeshMate.IsValid() && !MeshSepMate.IsValid();
	if (!AvoidOff.IsNearlyZero(0.5f))
	{
		// the director handed back his body's own place as his spot (a man left where he stands after the whistle): the
		// step-aside is in it already. Otherwise, no longer his to keep: the offset that eases out takes it over.
		if (FVector::DistSquared2D(Location, GetActorLocation()) < 0.25f) AvoidOff = FVector::ZeroVector;
		else if (!bAvoidMe) { VisOffset += AvoidOff; AvoidOff = FVector::ZeroVector; }
	}
	if (!PendingCarry.IsNearlyZero(1.f))
	{
		// a capture's travel handed to the actor last frame (the layout dive): his body is there, the offset to the sim
		// spot eases out as after any capture
		SetActorLocation(GetActorLocation() + FVector(PendingCarry.X, PendingCarry.Y, 0.f));
		VisOffset += FVector(PendingCarry.X, PendingCarry.Y, 0.f);
		PendingCarry = FVector::ZeroVector;
	}
	const FVector PrevActorLoc = GetActorLocation();
	const FVector SimDelta = Location - LastSimLoc;
	const bool bFollowed = bFollowActive && SimDelta.SizeSquared2D() < 150.f * 150.f; // (a teleport is not followed)
	const bool bClipTravel = bFollowActive; // (the capture's own steps last frame, whatever the sim did)
	bFollowActive = false;
	LastSimLoc = Location;
	if (!bFollowed) ClipStrideSm = 1.f; // (a newly followed clip starts from its own stride)
	UTagRetargetAnimInstance* RI = MHBody ? Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()) : nullptr;
	if (RI)
	{
		LastSlideRaw = RI->SlideRaw;
		LastSlideShown = RI->SlideShown;
		for (int32 k = 0; k < 7; ++k) LastDev[k] = RI->Dev[k];
		for (int32 k = 0; k < 17; ++k) LastArm[k] = RI->Arm[k];
		LastPlantFeet = RI->PlantFeet;
		// (the measures of the last frame as shown, before this frame's drive resets them: the break probe on the frame they
		// describe - last frame's sim heading, pick, warps, slide and pelvis - and the transition jerk)
		ProbeBreaks(ProbeVelW, DeltaTime);
		ProbeVelW = VelWorld;
		if (RI->JerkOut.Num())
		{
			for (const FVector2f& Jk : RI->JerkOut)
				if (Jk.Y < 0.5f) { LastClipXfj = Jk.X; ++ClipXfjN; } // (his own last clip switch: the feel test's throw switch)
			PoolJerk(RI->JerkOut);
			RI->JerkOut.Reset();
		}
		// the clip's root travel for the layer's planted-foot verdict: zero (a clip played in place) unless motion matching
		// reports its own below; unknown while the body is driven some other way (falls, get-ups)
		RI->Proc.RootVelCS = FVector::ZeroVector;
		RI->Proc.bRootVelValid = false;
		TelEff = 0.f; TelStride = 1.f; TelAng = 0.f; TelOrient = 0.f; TelRootOff = 0.f;
		GSlideRaw += RI->SlideRaw; // foot slide over all athletes (SlideStats)
		GSlideShown += RI->SlideShown;
		RI->SlideRaw = RI->SlideShown = 0.f;
		if (FVector(VelWorld.X, VelWorld.Y, 0.f).Size() > 800.f) // sprinting: cadence and step length (GaitStats)
		{
			GFastSec += DeltaTime;
			GFastM += FVector(VelWorld.X, VelWorld.Y, 0.f).Size() * DeltaTime / 100.0;
			GFastSteps += RI->Touchdowns;
			if (TagAnimStats()) // (HeightStats: two socket lookups a frame per sprinting man)
			{
				const float Ground = GetActorLocation().Z;
				GFastHips += (MHBody->GetSocketLocation(TEXT("pelvis")).Z - Ground) / 100.0 * DeltaTime;
				GFastHead += (MHBody->GetSocketLocation(TEXT("head")).Z - Ground) / 100.0 * DeltaTime;
			}
		}
		RI->Touchdowns = 0;
		// body physics are off while the body is down: falls, get-ups and ragdolls own the pose (set again below)
		RI->Proc.bFootLock = false;
		RI->Proc.LeanCS = FVector::ZeroVector;
		RI->Proc.StrideScale = 1.f; // motion matching sets it when the man outruns the capture
		OrientWarpSm = FMath::FInterpTo(OrientWarpSm, 0.f, DeltaTime, 4.f); // and the orientation warp while he moves
		RI->Proc.OrientWarpDeg = OrientWarpSm;
	}
	if (bPreSnap)
	{
		bDropped = false; DropLeft = 0.f; // a new play: the quarterback has his drop again
		// and nothing left over from the last one: a one-shot started as the whistle blew (a receiver laying out for an
		// incompletion) never got to play, waited through the huddle and the stance and went off at the next snap - a
		// wide receiver diving out of his stance on a run play, then a 3.3 m jump back (p14-p19, clip 3)
		// (not one asked for here, before the snap: the quarterback's audible, a hard count - they were dropped too,
		// and no call at the line was ever seen)
		if (!bPreShot)
		{
			OneShot = nullptr;
			OneShotLeft = 0.f;
		}
		bMissing = false;
	}
	LiveT = bLiveF && !bPreSnap ? LiveT + DeltaTime : 0.f;
	if (Anim != TEXT("down") && FVector(VelWorld.X, VelWorld.Y, 0.f).SizeSquared() > 100.f) LastVelW = FVector(VelWorld.X, VelWorld.Y, 0.f);
	if (bRagdoll)
	{
		// physics owns the body; after a beat the player gets up with a keyed get-up out of the ragdoll pose
		DownTime += DeltaTime;
		if (DownTime > 0.6f && A.GetUpDown && A.GetUpUp) StartGetUp(Location); // ragdoll settled: get up before the next play resets him
		if (bRagdoll) return;
	}
	if (bFalling)
	{
		TickFall(Location, DeltaTime);
		return;
	}
	if (bScene)
	{
		// (a planned play on the ball runs until the planner hands him back, whatever the sim calls his state meanwhile -
		// never into the next play)
		if (bPlanScene && bPreSnap) DropPlanScene();
		if (Anim == TEXT("scene") || bPlanScene)
		{
			TickScene(DeltaTime);
			return;
		}
		// someone else drives him again: from where the capture left his body (the offset eases out below)
		bScene = false;
		VisOffset = (GetActorLocation() - Location).GetClampedToMaxSize2D(300.f);
		VisOffset.Z = 0.f;
		CurrentAnim.Reset();
	}
	if (CatchHoldLeft > 0.f)
	{
		// hit as he caught it: the catch plays out where he made it (the sim has already put him where the tackle ends;
		// the director's pair takes him from here). The one-shot catch ran before the tackled-carrier branch, so the
		// fall hold never held him and he jumped 2 m to the sim's spot (p92 clip 36)
		CatchHoldLeft -= DeltaTime;
		SetActorLocation(CatchHoldAt);
		if (CatchHoldLeft > 0.f) return;
		VisOffset = (CatchHoldAt - Location).GetClampedToMaxSize2D(300.f);
		VisOffset.Z = 0.f;
	}
	if (FallHoldLeft > 0.f)
	{
		// down, held where the hit landed while the director pairs the tackle (same frame, normally); a keyed solo
		// fall if nobody claims him
		FallHoldLeft -= DeltaTime;
		SetActorLocation(Location + VisOffset);
		if (FallHoldLeft <= 0.f) BeginSoloFall(Location, PileVel);
		return;
	}
	if (TackledLeft > 0.f)
	{
		TackledLeft -= DeltaTime;
		SetActorLocation(Location + VisOffset);
		if (TackledLeft <= 0.f) BeginSoloFall(Location, PileVel);
		return;
	}
	const bool bGroundHold = !bGettingUp && OneShot && OneShotLeft > 0.f && !bPreSnap && OneShotAge > 0.25f && BodyOnTurf();
	if (bGettingUp)
	{
		GetUpLeft -= DeltaTime;
		if (bInjuredChain)
		{
			InjuredLeft -= DeltaTime;
			if (InjuredLeft <= 0.f && A.GetUpSlow)
			{
				bInjuredChain = false;
				PlayClip(A.Side(A.GetUpSlow, bInjuredMirror), false); // the injury beat ends in the slow get-up's first pose
			}
		}
		// he gets up where he lies: the sim's man may be up and running already, and the body went with him at his speed
		// while it knelt and stood (the review's B2: an interceptor gliding 23 m upfield on an in-place get-up). What the sim
		// did meanwhile is his to make up once he is on his feet, running (the drift below).
		VisOffset = FVector(GetActorLocation().X - Location.X, GetActorLocation().Y - Location.Y, 0.f);
		SetActorLocation(Location + VisOffset);
		if (GetUpLeft > 0.f) return;
		bGettingUp = false;
		CurrentAnim.Reset();
	}
	else if (bGroundHold)
	{
		// on the turf in a capture (a dive, a whiff, a knockdown, an interception that ends lying): he goes where its root
		// takes him and nowhere else - held off the sim's man, who may be running on, for as long as it takes; never pulled
		// along the turf by the follow limit. (A get-up, or the capture's own, stands him up; then he runs to the sim spot.)
		VisOffset += (bClipTravel ? FollowVel * DeltaTime : FVector::ZeroVector) - FVector(SimDelta.X, SimDelta.Y, 0.f);
		VisOffset.Z = 0.f;
	}
	else if (bFollowed)
	{
		// on his own feet: the body moved by what the clip's feet covered, the sim by what it did; the difference is the
		// lag (or lead) he carries. Past FollowMax the sim pulls him along (and only then a foot slides).
		static float FollowMax = FParse::Value(FCommandLine::Get(), TEXT("TagFollowMax="), FollowMax) ? FollowMax : 60.f;
		const float Was = static_cast<float>(VisOffset.Size2D());
		VisOffset += FollowVel * DeltaTime - FVector(SimDelta.X, SimDelta.Y, 0.f);
		VisOffset.Z = 0.f;
		// (an offset already past the limit when the following starts - a dive's travel, a get-up - comes in at 1.5 m/s,
		// not in one frame)
		// (a catch's capture is now planned from the throw, its root carrying him - Game/PassPlan.h - and handed back here at
		// the frame nearest his sim spot: the 20 cm catch hold over it is gone)
		const float Max = FMath::Max(FollowMax, Was - 150.f * DeltaTime);
		if (VisOffset.SizeSquared2D() > Max * Max) VisOffset = VisOffset.GetClampedToMaxSize2D(Max);
	}
	else
	{
		// drift back onto the sim position (after a get-up, a dive's travel): all but the last few centimetres (a man
		// standing 8 cm off his spot is nobody's concern; easing it out slid his planted feet)
		// (a man standing still keeps up to 25 cm: nobody lines up on a grid, and the walk-in ends where his feet do)
		// (and no faster than he can run it down: a man metres off his spot after a get-up closes at most CatchUpCm a
		// second on top of what the sim does - motion matching is asked for the same, so his legs run it. At the 2.5/s
		// ease alone, 14 m off his spot came in at 30 m/s: the review's p6A_97 c4)
		const float L = VisOffset.Size2D();
		const float Keep = DeltaTime > 1e-4f && SimDelta.Size2D() / DeltaTime < 40.f ? 25.f : 8.f;
		if (L > Keep) VisOffset *= FMath::Max(Keep, FMath::Max(L * FMath::Exp(-2.5f * DeltaTime), L - CatchUpCm * DeltaTime)) / L;
	}
	// two locked-up men keep their bodies apart whatever each one's lag behind the sim: with both up to 60 cm off their
	// spots toward each other, pairs the sim holds 90 cm apart stood inside one another (pelvises under 30 cm in 1.8 %
	// of live frames, p23, against 0.3 % before the follower). Each gives back half of what is missing to 95 cm.
	if (const AAthlete* Bp = bGroundHold ? nullptr : BlockPartner.Get())
	{
		FVector Apart = Location + VisOffset - Bp->GetActorLocation();
		Apart.Z = 0.f;
		const float Gap = static_cast<float>(Apart.Size());
		if (Gap > 1.f && Gap < 95.f) VisOffset += Apart / Gap * FMath::Min((95.f - Gap) * 0.5f, 400.f * DeltaTime);
	}
	// the handoff (PlayRepHandoffFit): the two men of the capture close onto where it has them around each other as the
	// ball changes hands - the back's belly at the quarterback's hand, not a step wide of it. Each takes half of what is
	// missing, at a step's pace, eased in over the 0.4 s before the exchange and let go a beat after it; the lag to the
	// sim that leaves them with eases out as after any capture. (They played their two parts each on his own sim spot,
	// 20-40 cm from where the capture's hands meet.)
	float MeshW = 0.f;
	FVector MeshGoal = FVector::ZeroVector; // (the offset off his sim spot the handoff wants him at: the follower below steps him to it)
	if (AAthlete* Mate = MeshMate.Get())
	{
		const float Tm = GetWorld() ? static_cast<float>(GetWorld()->GetTimeSeconds() - MeshAtW) : 1.f;
		if (Tm > 0.2f || bFalling || Mate->bFalling || Anim == TEXT("down") || !(OneShot && OneShotLeft > 0.f)) MeshMate = nullptr;
		else
		{
			MeshW = FMath::SmoothStep(0.f, 1.f, FMath::Clamp(1.f + Tm / 0.4f, 0.f, 1.f));
			const AAthlete* Qm = bMeshQB ? this : Mate;
			const FVector MyAt = Location + VisOffset;
			const FVector QAt = bMeshQB ? MyAt : Mate->GetActorLocation();
			const FVector BAt = bMeshQB ? Mate->GetActorLocation() : MyAt;
			FVector Miss = QAt + FRotator(0.f, Qm->SmoothedYaw, 0.f).RotateVector(FVector(MeshOff.X, MeshOff.Y, 0.f)) - BAt;
			// (tried 2026-11-21, h4: closing the back's hands onto the ball in the quarterback's hand over the last 0.3 s
			// instead of the capture's spacing. It pulled the bodies 16-42 cm apart - inside each other - and the back
			// backwards through the exchange, 1.5-3 m/s under the sim. The capture's own spacing it is.)
			Miss.Z = 0.f;
			// (the back goes to it, the quarterback the other way)
			// His capture's own steps take him there where they can: the follower's catch-up is aimed at MeshGoal rather
			// than at his sim spot, so the stride and the turn of the steps close the gap with the feet; what they do not
			// make up is slid in, at most 1.5 m/s (it was all slid, at up to 2.2 m/s under planted feet).
			const FVector Half = Miss * 0.5f * (bMeshQB ? -1.f : 1.f);
			MeshGoal = VisOffset + Half * MeshW;
			VisOffset += (Half * MeshW).GetClampedToMaxSize(150.f * DeltaTime);
			VisOffset = VisOffset.GetClampedToMaxSize2D(90.f);
		}
	}
	// and the two of a handoff never inside each other, from the capture's start to 0.8 s after the exchange: each keeps
	// half of what is missing to 60 cm (the pistol mesh had the quarterback's carry-out run through his back for a third
	// of a second, h5 c005 - the sim's boot and the capture's drop going different ways)
	if (const AAthlete* Sm = MeshSepMate.Get())
	{
		if (!GetWorld() || GetWorld()->GetTimeSeconds() > MeshAtW + 0.8 || bFalling || Sm->bFalling || Anim == TEXT("down")) MeshSepMate = nullptr;
		else
		{
			FVector SepV = Location + VisOffset - Sm->GetActorLocation();
			SepV.Z = 0.f;
			const float SepGap = static_cast<float>(SepV.Size());
			if (SepGap > 1.f && SepGap < 60.f) VisOffset += SepV / SepGap * FMath::Min((60.f - SepGap) * 0.5f, 300.f * DeltaTime);
		}
	}
	const bool bFall = Anim == TEXT("down") || Anim == TEXT("tackle") || Anim == TEXT("dive");
	bRepClip = false; // (set again below while his part of a two-man capture plays)
	if (bAvoidMe) AvoidOthers(Location, VelWorld, DeltaTime);
	SetActorLocation(Location + VisOffset + AvoidOff);
	RecordTrajectory();
	MeasureMotion(Location, DeltaTime);
	if (RI)
	{
		// body physics: the lean from the ankles into the measured acceleration (tan a = a / g: a 5 m/s2 start is
		// ~27 deg; capped and scaled down since the capture's starts, plants and stops carry some of their own),
		// and planted feet pinned to the turf. -TagNoLean / -TagNoFootLock for A/B.
		static const bool bNoLean = FParse::Param(FCommandLine::Get(), TEXT("TagNoLean"));
		static const bool bNoFootLock = FParse::Param(FCommandLine::Get(), TEXT("TagNoFootLock"));
		FVector Want = FVector::ZeroVector;
		FVector Ah(SmoothedAccel.X, SmoothedAccel.Y, 0.f);
		const float Mag = Ah.Size();
		if (!bNoLean && !bPreSnap && Mag > 40.f)
		{
			// the capture's starts, plants and breaks already lean ~20 deg of their own, so this adds the part the clip
			// can't know: a little over a third of the physical angle, at most 12 deg (a 5 m/s2 start adds ~10)
			float Deg = FMath::RadiansToDegrees(FMath::Atan(FMath::Min(Mag, 700.f) / 981.f)) * 0.38f;
			Deg = FMath::Min(Deg, 12.f);
			if (OneShot && OneShotLeft > 0.f) Deg *= 0.5f; // a keyed catch / move has its own body
			Want = MHBody->GetComponentTransform().InverseTransformVectorNoScale(Ah / Mag) * Deg;
		}
		// and his posture at speed, along his travel (SetupSignature: + low and compact, - upright), in from 3.5 m/s
		{
			const FVector SigVh(PrevVel.X, PrevVel.Y, 0.f);
			const float SigSp = static_cast<float>(SigVh.Size());
			static const bool bNoSigGait = !FParse::Param(FCommandLine::Get(), TEXT("TagSigGait")); // (opt in: see the cadence)
			if (!bNoLean && !bPreSnap && !bNoSigGait && FAthleteAssets::SignatureOn() && SigLeanDeg != 0.f && SigSp > 350.f && !(OneShot && OneShotLeft > 0.f) && Anim == TEXT("run"))
				Want += MHBody->GetComponentTransform().InverseTransformVectorNoScale(SigVh / SigSp) * (SigLeanDeg * FMath::Clamp((SigSp - 350.f) / 400.f, 0.f, 1.f));
		}
		LeanSmoothed = FMath::VInterpTo(LeanSmoothed, Want, DeltaTime, 7.f);
		RI->Proc.LeanCS = LeanSmoothed;
		// a collision's jolt (AddImpact) handed to the body layer once, in its own frame
		if (!ImpactAccW.IsNearlyZero(1.f))
		{
			RI->Proc.ImpactCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(ImpactAccW);
			++RI->Proc.ImpactSerial;
			ImpactAccW = FVector::ZeroVector;
		}
		RI->Proc.bFootLock = !bNoFootLock;
		// a plain clip: in place (root velocity zero) unless it is a travelling capture played with its root locked (a
		// drop, a locomotion loop): then its own root travel at the play position; a blend space: unknown
		RI->Proc.bRootVelValid = true;
		if (!bInMatch)
			if (const UAnimSingleNodeInstance* SN = Body->GetSingleNodeInstance())
			{
				const UAnimationAsset* Cur = const_cast<UAnimSingleNodeInstance*>(SN)->GetCurrentAsset();
				if (const UAnimSequence* Seq = Cast<UAnimSequence>(Cur))
				{
					if (Seq->HasRootMotion())
					{
						const double Len = Seq->GetPlayLength(), T = const_cast<UAnimSingleNodeInstance*>(SN)->GetCurrentTime();
						const double S = FMath::Clamp(T - 0.05, 0.0, Len), E = FMath::Clamp(T + 0.05, 0.0, Len);
						if (E > S + 1e-3)
							RI->Proc.RootVelCS = Seq->ExtractRootMotionFromRange(S, E, FAnimExtractContext(0.0, true)).GetTranslation() / (E - S) *
								const_cast<UAnimSingleNodeInstance*>(SN)->GetPlayRate();
						// and the body travels with it (the follower): a lineman's set, a first step off the ball, a drop, a
						// juke are captures of men covering ground; played in place under the sim's own path their planted feet
						// skated 1-2.7 m/s (p17: one-shots 109 cm/s on the feet the capture holds planted, against 7 for
						// motion matched running). The body now takes the capture's steps; where that leaves it off the sim's
						// spot (at most FollowMax) the locomotion that follows makes up.
						static const bool bFollowClips = !FParse::Param(FCommandLine::Get(), TEXT("TagNoFollow"));
						if (bFollowClips && !bPreSnap)
						{
							FVector ClipVelW = MHBody->GetComponentTransform().TransformVectorNoScale(RI->Proc.RootVelCS);
							ClipVelW.Z = 0.f;
							ClipVelW = ClipVelW.GetClampedToMaxSize(1100.f);
							// steered at the sim like a matched run: the capture's steps stretched or shortened (0.55-1.4) and turned
							// (up to 40 degrees) toward what the sim does, plus making up the lag. (Unsteered, a guard's angled set
							// travelled back-right at the capture's 45 degrees while the sim took him straight back: 60 cm off in
							// a third of a second, then dragged - p18, a twentieth of all frames at the limit.)
							FVector Ask = PrevVel;
							// (in a handoff the place he steps to is his half of the capture's spacing, not his sim spot: MeshGoal)
							const FVector LagV = VisOffset - MeshGoal;
							const float Lag = LagV.Size2D();
							if (Lag > 8.f) Ask -= LagV.GetSafeNormal2D() * FMath::Min((Lag - 8.f) * 2.5f, 200.f);
							// a locked-up man also steps to hand-fighting distance of his man (the steps keep the spacing; the
							// alignment offset below would slide him there under his planted feet)
							if (const AAthlete* Bp = BlockPartner.Get())
							{
								FVector ToHim = Bp->GetActorLocation() - GetActorLocation();
								ToHim.Z = 0.f;
								const float Dh = static_cast<float>(ToHim.Size());
								if (Dh > 1.f && Dh < 260.f && FMath::Abs(Dh - 110.f) > 10.f) Ask += ToHim / Dh * FMath::Clamp((Dh - 110.f) * 2.5f, -120.f, 120.f);
							}
							const float Eff = static_cast<float>(ClipVelW.Size()), WantSp = static_cast<float>(Ask.Size2D());
							float Sc = 1.f, WarpWant = 0.f;
							if (Eff > 60.f && !bGroundHold) // (on the turf: the capture's own travel, not stretched or turned toward the sim)
							{
								Sc = FMath::Clamp(WantSp / Eff, 0.55f, 1.4f);
								if (WantSp > 60.f)
								{
									const FVector C2 = ClipVelW / Eff, W2 = Ask.GetSafeNormal2D();
									WarpWant = FMath::Clamp(FMath::RadiansToDegrees(FMath::Atan2(C2.X * W2.Y - C2.Y * W2.X, C2.X * W2.X + C2.Y * W2.Y)), -40.f, 40.f);
								}
							}
							OrientWarpSm = FMath::FInterpTo(OrientWarpSm, WarpWant, DeltaTime, 6.f);
							RI->Proc.OrientWarpDeg = OrientWarpSm;
							// (eased: a capture's root speed steps with its feet, and the raw ratio flipped between the limits
							// from one frame to the next - the feet of a centre's first step jumped 65 cm, p19 clip 34)
							ClipStrideSm = FMath::FInterpTo(ClipStrideSm, Sc, DeltaTime, 6.f);
							Sc = ClipStrideSm;
							RI->Proc.StrideScale = Sc;
							const FVector FeetW = ClipVelW.RotateAngleAxis(OrientWarpSm, FVector::UpVector);
							if (Eff > 1.f) RI->Proc.StrideDirCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(FeetW / Eff);
							TelEff = Eff; TelStride = Sc; TelOrient = OrientWarpSm;
							FollowVel = FeetW * Sc;
							bFollowActive = true;
						}
					}
				}
				else if (Cur) RI->Proc.bRootVelValid = false;
			}
	}
	if (!bYawInit)
	{
		SmoothedYaw = Yaw;
		bYawInit = true;
	}
	// (and no faster than a man can turn: 600 deg/s. A blocker meeting his man on the run was swung 60 degrees in one
	// frame, his feet 63 cm across the turf - the one body pop left in a filmed game)
	const float YawFrameStart = SmoothedYaw; // (the turn rate holds for the frame as a whole: see the tackle's square-up)
	// (the handoff's quarterback turns as his capture has him to the back's run - the back keeps his own heading, it is his
	// path - so the hand with the ball is at the belly it is going into)
	float YawAsk = Yaw;
	if (const AAthlete* Mate = MeshMate.Get(); Mate && bMeshQB && MeshW > 0.f)
		YawAsk = Yaw + FMath::FindDeltaAngleDegrees(Yaw, Mate->SmoothedYaw - MeshYawRel) * MeshW;
	// (and once the ball is gone, his turn into the fake is a step-turn on his capture's feet, at most 300 deg/s: at the
	// 600 cap he spun on the spot into every boot - h2, 20 deg a frame for a quarter second)
	if (bMeshFake && !(OneShot && OneShotLeft > 0.f)) bMeshFake = false;
	const float YawRateMax = bMeshFake && !MeshMate.IsValid() ? 300.f : 600.f;
	// (not a body on the turf: it lies the way its capture put it, not turned round on the grass after the sim's man)
	if (!bGroundHold)
		SmoothedYaw += FMath::Clamp(FMath::FindDeltaAngleDegrees(SmoothedYaw, YawAsk) * FMath::Clamp(DeltaTime * 10.f, 0.f, 1.f), -YawRateMax * DeltaTime, YawRateMax * DeltaTime);
	SetActorRotation(FRotator(0, SmoothedYaw, 0));

	const float SpeedCm = FVector(VelWorld.X, VelWorld.Y, 0).Size();
	const bool bChanged = Anim != CurrentAnim;
	// still: told to stand, or not actually moving (a man held off his post-play spot by a body in the way was given a
	// small velocity every frame he never moved on, and stood on the one matched idle instead of his own stand - p69 c005)
	const float MovedCm = DeltaTime > 1e-4f ? static_cast<float>(FVector::Dist2D(PrevActorLoc, StillRef)) / DeltaTime : 0.f;
	StillRef = PrevActorLoc;
	// (only a nudge counts: a man told to run who has not moved yet is starting, and held in a stand that does not move
	// the body he never did - the planted feet slid 1.1 cm/s against 0.7, p70)
	StillTime = (SpeedCm < 20.f || (SpeedCm < 70.f && MovedCm < 20.f)) ? StillTime + DeltaTime : 0.f;
	CurrentAnim = Anim;

	if (A.bMocap && Anim == TEXT("down"))
	{
		if (bStoodUp) // already back on his feet this play: stand until the sim moves him on
		{
			if (A.Idle) PlayClip(A.Idle, true);
			return;
		}
		// tackled ball carrier: the sim resolves the tackle in one tick and moves him forward by the yards after
		// contact. Keep the body where the hit landed, play the hit, carry it with the pile, then let it fall.
		const float Jump = FVector::Dist2D(PrevActorLoc, Location);
		if (bChanged && A.TackledHit && Jump < 800.f && PrevActorLoc != FVector::ZeroVector)
		{
			VisOffset = FVector(PrevActorLoc.X - Location.X, PrevActorLoc.Y - Location.Y, 0.f);
			SetActorLocation(Location + VisOffset);
			PileVel = (Location - PrevActorLoc).GetSafeNormal2D() * 320.f + FVector(VelWorld.X, VelWorld.Y, 0.f) * 0.4f - FVector(0, 0, 50);
			if (bPancakePending) // knocked over backward by the blocker's drive, not carried by a pile
			{
				PileVel = PancakeDir * 170.f - FVector(0, 0, 40);
				bPancakePending = false;
			}
			bHitApplied = true; // the paired fall plays the hit
			FallHoldLeft = FMath::Max(0.12f, CatchHold); // (longer when the director holds the tackle for a catch)
			CatchHold = 0.f;
			UE_LOG(LogTemp, Verbose, TEXT("TAG tackled #%d held %.0f cm behind the sim spot"), Player ? Player->number : -1, Jump);
			return;
		}
		BeginSoloFall(Location, FVector(VelWorld.X, VelWorld.Y, 0.f));
		return;
	}
	// hand keyed contact and evasion clips (in place; the sim moves the actor)
	if (Anim == TEXT("tackle") && A.TackleKeyed && !bMissing)
	{
		if (bChanged)
		{
			// variety: rotate wrap / high / low, starting from a per-player offset so a gang tackle mixes heights
			UAnimationAsset* Pool[6] = {A.TackleKeyed.Get(), A.TackleHigh.Get(), A.TackleLow.Get(), A.TackleShoulder.Get(),
				A.TackleArm.Get(), A.TackleAssist.Get()};
			// game-wide rotation: every tackle takes the next variant, so simultaneous gang tacklers and consecutive
			// plays never show the same one (a per-player hash over three variants collides too often)
			static int32 GTackleSeq = 0;
			++TackleCount;
			const int32 Seq = GTackleSeq++;
			UAnimationAsset* T = A.Side(Pool[Seq % 6], (Seq / 6 + (Player ? Player->id : 0)) % 2 == 1); // wrap from either side
			float Start = 0.f;
			// a library tackler by default (the placed six are one entry among them), from 6 frames before his arms close
			if (const FAthleteAssets::FPackClip* P = FAthleteAssets::PickOr(A.PackTacklers, Seq)) { T = P->Anim; Start = P->Start; }
			PlayClip(T ? T : A.TackleKeyed.Get(), false, OneShotRate, Start);
		}
		// paired: ease into wrap distance of the carrier (his body, not the sim spot) and square up to him
		if (AAthlete* C = TackleOn.Get(); C && AlignT >= 0.f && AlignT < 0.6f)
		{
			AlignT += DeltaTime;
			const FVector Me = Location + VisOffset, Him = C->GetActorLocation();
			FVector To = Him - Me;
			To.Z = 0.f;
			const float D = To.Size();
			if (D > 1.f)
			{
				const FVector Want = (Him - To / D * 62.f) - Location; // wrap distance, chest to chest
				const FVector Off = FVector(Want.X, Want.Y, 0.f).GetClampedToMaxSize(250.f); // the pairing window is 3 yd
				VisOffset = FMath::Lerp(VisOffset, Off, 1.f - FMath::Exp(-14.f * DeltaTime));
				SetActorLocation(Location + VisOffset);
				// (at a man's turn rate, as in Drive: a receiver going after the man who picked him off, still on his part of
				// the interception capture with the carrier behind him, was squared up 75 deg in a frame - to15 c030)
				// (counted from the frame's start: on top of Drive's own turn to the sim's facing it made 40 deg a frame)
				const float Sq = SmoothedYaw + FMath::FindDeltaAngleDegrees(SmoothedYaw, To.Rotation().Yaw) * FMath::Clamp(DeltaTime * 14.f, 0.f, 1.f);
				SmoothedYaw = YawFrameStart + FMath::Clamp(FMath::FindDeltaAngleDegrees(YawFrameStart, Sq), -600.f * DeltaTime, 600.f * DeltaTime);
				SetActorRotation(FRotator(0, SmoothedYaw, 0));
			}
		}
		// pileup: once the wrap clip has played out on a carrier who went down, the tackler goes down with him (a
		// ragdoll driven onto the carrier; ragdolls collide, so gang tacklers land on and around him) instead of
		// freezing upright in the clip's last pose until the next play
		return;
	}
	if (Anim == TEXT("dive") && A.TackleDive)
	{
		if (bChanged) PlayClip(A.TackleDive, false);
		return;
	}
	// a ball carrier's move: "juke" (no move named: picked from the runner, as before the highlight stick) or the sim's
	// own move, "mv_<juke|spin|truck|stiffarm|hurdle>_<l|r>" (the side he cuts to; a stiff arm's arm)
	const bool bNamedMove = Anim.StartsWith(TEXT("mv_"));
	if ((Anim == TEXT("juke") || bNamedMove) && A.JukeL && A.JukeR)
	{
		// cut direction from the carrier's lateral velocity relative to his facing (a named move says it)
		float Side = FVector::DotProduct(FVector(VelWorld.X, VelWorld.Y, 0), GetActorRightVector());
		if (bNamedMove) Side = Anim.EndsWith(TEXT("_r")) ? 1.f : -1.f;
		if (bChanged)
		{
			// the move fits the runner: elusive backs juke and spin, power backs lower the shoulder or stiff arm,
			// the most agile occasionally hurdle; a game-wide counter keeps consecutive moves from repeating
			// (and the man's own: which move he favours and his captures of it, SigSeq)
			static int32 GMoveSeq = 0;
			const int32 Seq = SigSeq(SigMove, GMoveSeq++);
			UAnimationAsset* Move = Side > 0.f ? A.JukeR.Get() : A.JukeL.Get();
			if (bNamedMove)
			{
				// the highlight stick: exactly the move the sim made
				if (Anim.Contains(TEXT("_spin"))) Move = Side > 0.f ? A.SpinR.Get() : A.SpinL.Get();
				else if (Anim.Contains(TEXT("_truck"))) Move = A.Side(A.Truck, Side > 0.f);
				else if (Anim.Contains(TEXT("_stiffarm"))) Move = Side > 0.f ? A.StiffArmR.Get() : A.StiffArmL.Get();
				else if (Anim.Contains(TEXT("_hurdle"))) Move = A.Side(A.Hurdle, Side > 0.f);
				if (!Move) Move = Side > 0.f ? A.JukeR.Get() : A.JukeL.Get();
			}
			if (Player)
			{
				const tag::Ratings& R = Player->r;
				if (bNamedMove) {}
				else if (A.Hurdle && R.agility > 85 && Seq % 7 == 3) Move = A.Side(A.Hurdle, Side > 0.f);
				else if (R.breakTackle > R.elusiveness + 5)
					Move = (Seq % 2) ? A.Side(A.Truck, Side > 0.f) : (Side > 0.f ? A.StiffArmR.Get() : A.StiffArmL.Get());
				else if (Seq % 3 == 1)
					Move = Side > 0.f ? A.SpinR.Get() : A.SpinL.Get();
				if (!Move) Move = Side > 0.f ? A.JukeR.Get() : A.JukeL.Get();
				// every other move a library capture of the same move to the same side, from 5 frames before its first step
				{
					const bool bR = Side > 0.f;
					const TArray<FAthleteAssets::FPackClip>* Lib =
						(Move == A.Hurdle || Move == A.Side(A.Hurdle, true)) ? &A.PackHurdles :
						(Move == A.Truck || Move == A.Side(A.Truck, true)) ? &A.PackTrucks :
						(Move == A.StiffArmR || Move == A.StiffArmL) ? (bR ? &A.PackStiffArmsR : &A.PackStiffArmsL) :
						(Move == A.SpinR || Move == A.SpinL) ? (bR ? &A.PackSpinsR : &A.PackSpinsL) : (bR ? &A.PackJukesR : &A.PackJukesL);
					if (const FAthleteAssets::FPackClip* P = FAthleteAssets::PickOr(*Lib, Seq)) { PlayClip(P->Anim, false, 1.f, P->Start); return; }
				}
			}
			PlayClip(Move, false);
		}
		return;
	}
	// kicks (the director starts them so foot contact meets the ball leaving; AnimT = start position in the clip)
	if (Anim == TEXT("kickoff") || Anim == TEXT("punt") || Anim == TEXT("fgkick"))
	{
		UAnimationAsset* K = Anim == TEXT("kickoff") ? A.KickKickoff.Get() : Anim == TEXT("punt") ? A.KickPunt.Get() : A.KickFieldGoal.Get();
		// the kicker's own library capture (every other kicker), its contact moved onto the placed clip's contact
		const TArray<FAthleteAssets::FPackClip>& Lib = Anim == TEXT("kickoff") ? A.PackKickoffs : Anim == TEXT("punt") ? A.PackPunts : A.PackFieldGoals;
		const float Contact = Anim == TEXT("kickoff") ? FAthleteAssets::KickoffContact : Anim == TEXT("punt") ? FAthleteAssets::PuntContact : FAthleteAssets::FieldGoalContact;
		float Shift = 0.f;
		if (Player)
			if (const FAthleteAssets::FPackClip* P = FAthleteAssets::PickOr(Lib, SigBase(SigKick))) { K = P->Anim; Shift = P->Start - Contact; }
		if (K)
		{
			if (bChanged) PlayClip(K, false, 1.f, FMath::Max(0.f, AnimT + Shift));
			return;
		}
	}
	if (Anim == TEXT("kneel") && A.Kneel)
	{
		if (bChanged) PlayClip(A.Kneel, false);
		return;
	}
	if (bFall)
	{
		if (A.bMocap) PlayClip(A.Jump, false, 1.4f); // diving lunge
		else if (bChanged) PlayClip(Player && (Player->id % 2) ? A.FallFront : A.FallFront2, false, 1.3f);
		return;
	}
	if (Anim == TEXT("throw") && IsThrowing())
	{
		// (the throw timed to the sim's release is playing: no restart over it.) Its clock runs on here: it stood still
		// while the sim said "throw", and when his state changed after the release the one-shot - still "full" - was
		// started again from its windup: a second throw with no ball, every completed pass (arm audit, 27 Nov)
		if (!ArmSweepOff())
		{
			OneShotLeft -= DeltaTime;
			OneShotAge += DeltaTime;
			OneShotPos += DeltaTime * OneShotRate;
			// (and shown: arm sweep 5 found the body playing the keyed A_TAG_QB_Throw on every pass - 200 of 210 throw frames
			// logged. The sim turns the passer to "throw" as the windup starts, Drive started the keyed throw on that change,
			// the director's PlayThrowTimed then set this capture the same frame, and this branch returned before anything
			// played it: the timed, warped pack throw was a clock with nothing on screen, and the keyed throw let go of the
			// ball at its own moment. Played from where its clock is, at its rate, a crossfade out of the keyed frame.)
			static const bool bOldThrow = FParse::Param(FCommandLine::Get(), TEXT("TagOldThrow")); // (A/B: the pass-4 throw on screen)
			if (!bOldThrow) PlayClip(OneShot, false, OneShotRate, OneShotPos);
		}
		return;
	}
	if (Anim == TEXT("throw"))
	{
		// the set throw from 7 frames before its release: plant, hip-shoulder separation, release ~0.23 s after the sim's
		if (A.ThrowKeyed) { if (bChanged) PlayClip(A.ThrowKeyed, false, 1.f, FAthleteAssets::ThrowKeyedStart); }
		else if (bChanged) PlayClip(A.Throw, false, 1.6f);
		return;
	}
	const bool bLine = Player && (Player->pos == tag::Pos::OT || Player->pos == tag::Pos::OG || Player->pos == tag::Pos::C ||
		Player->pos == tag::Pos::DE || Player->pos == tag::Pos::DT);
	// the snap: linemen explode out of the stance (get-off), the shotgun QB catches the snap; both are one-shots
	// a lineman's first step: the capture that goes his way. The pools hold sets and steps to every side (a vertical set,
	// angled sets left and right, steps down the line); taken in turn, a guard the sim sends straight back played a set
	// angled 45 degrees to his right. The pick waits up to three frames (a lineman's reaction to the snap is longer) for
	// the sim to steer him, then takes, of eight candidates in turn, the one whose first 0.7 s travels nearest that way.
	// the snap ends a call still being made at the line
	if (bPreShot && !bPreSnap)
	{
		bPreShot = false;
		OneShot = nullptr;
		OneShotLeft = 0.f;
	}
	if (bWasPreSnap && !bPreSnap && bLine && A.GetOff) GetOffPending = 3;
	if (bPreSnap) GetOffPending = 0;
	if (GetOffPending > 0 && !bPreSnap)
	{
		const bool bSteered = IntentFrame == GFrameCounter && IntentVelW.SizeSquared2D() > 50.f * 50.f;
		if (bSteered || --GetOffPending == 0)
		{
			GetOffPending = 0;
			static int32 GGetOffSeq = 0;
			// the pool for this man's job at the snap; the shared pool only when the job's pool is empty
			const TArray<FAthleteAssets::FPackClip>& Pool = GetOffKind == 1 && A.PackGetOffsPass.Num() ? A.PackGetOffsPass
				: GetOffKind == 2 && A.PackGetOffsRun.Num() ? A.PackGetOffsRun : GetOffKind == 3 && A.PackGetOffsDL.Num() ? A.PackGetOffsDL : A.PackGetOffs;
			const int32 Seq = GGetOffSeq++;
			const FAthleteAssets::FPackClip* P = FAthleteAssets::PickOr(Pool, Seq);
			if (bSteered && MHBody && Pool.Num() > 1)
			{
				const FVector WantCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(IntentVelW.GetSafeNormal2D());
				float BestDot = -2.f;
				for (int32 k = 0; k < 8; ++k)
				{
					const FAthleteAssets::FPackClip* C = FAthleteAssets::Pick(Pool, Seq + k);
					const UAnimSequence* Sq = C ? Cast<UAnimSequence>(C->Anim) : nullptr;
					if (!Sq || !Sq->HasRootMotion()) continue;
					FVector T = Sq->ExtractRootMotionFromRange(C->Start, FMath::Min(C->Start + 0.7f, Sq->GetPlayLength()), FAnimExtractContext(0.0, true)).GetTranslation();
					T.Z = 0.f;
					const float Dot = T.Size() > 12.f ? static_cast<float>(FVector::DotProduct(T.GetSafeNormal(), WantCS)) : 0.f; // (a set that stays put fits any way a little)
					if (Dot > BestDot) { BestDot = Dot; P = C; }
				}
			}
			if (P) PlayOneShotFrom(P->Anim, P->Start);
			else PlayOneShot(A.GetOff);
		}
	}
	if (bWasPreSnap && !bPreSnap)
	{
		if (bLine && A.GetOff) {}
		else if (Player && Player->pos == tag::Pos::QB && bUnderCenter && A.UnderCenterSnap) PlayOneShot(A.UnderCenterSnap);
		else if (Player && Player->pos == tag::Pos::QB && A.SnapCatch) PlayOneShot(A.SnapCatch);
	}
	bWasPreSnap = bPreSnap;
	// a hard contact that is not a tackle (Game/TagContact.h): a man knocked off his line stumbles and recovers on a capture
	// of it, as a one-shot from here (ReadContacts; the sim has already taken the speed off him)
	ReadContacts(Anim, VelWorld, DeltaTime);
	if (OneShotLeft > 0.f && OneShot && (!bPreSnap || bPreShot))
	{
		OneShotLeft -= DeltaTime;
		OneShotAge += DeltaTime;
		OneShotPos += DeltaTime * OneShotRate;
		// a catch is over once he is away with the ball: a returner or receiver sprinting off does not keep the crouched
		// catch pose for the clip's full length (the run crossfades in from where the catch is)
		const bool bDiveClip = OneShot == A.CatchDive || OneShot == A.Side(A.CatchDive, true);
		// (a timed catch plays to 0.35 s past its own hands-on-the-ball frame - its tail tucks the ball and turns him upfield -
		// not 0.3 s from its start: begun 0.4-0.6 s out it was cut before the ball got there, and the tuck was eased on over
		// the run instead; arm sweep 2)
		const bool bCatchTail = !ArmSweepOff() && OneShotKeyT >= 0.f;
		const TCHAR* CutWhy = TEXT("end");
		// (and not while the ball is still coming to him: the director names where it will meet him every frame of its flight)
		const bool bBallComing = !ArmSweepOff() && BallComingFrame + 2 >= GFrameCounter;
		// (no cut ever takes a man the capture has put on the turf: cut there he stood up out of his back in one crossfade
		// - a blocker run over by a bull rush snapping into a shuffle, p37; a receiver on all fours after a one-handed dive
		// into a sprint in four frames, the review's B1. The capture plays on to its own get-up, or ends him lying and a
		// get-up follows, below.)
		const bool bOnTurf = BodyOnTurf();
		if (bOneShotCatch && !bDiveClip && !bBallComing && !bOnTurf && (bCatchTail ? OneShotPos > OneShotKeyT + 0.35f : OneShotAge > 0.3f) && SpeedCm > 450.f) { OneShotLeft = 0.f; CutWhy = TEXT("tail"); } // a layout dive plays out
		// (and once he has scored: a three-second catch capture played on through the celebration it should have given way to)
		if (bOneShotCatch && !bDiveClip && !bOnTurf && OneShotAge > 0.45f && Anim == TEXT("celebrate")) { OneShotLeft = 0.f; CutWhy = TEXT("celebrate"); }
		// and a move made on the spot is over once the sim has him running: a beaten blocker turning to chase played his
		// lunge for a second while covering 4 m/s (a capture that travels is followed instead and keeps its feet)
		if (!bOneShotCatch && !bOneShotRep && !bOneShotDrop && !bDiveClip && !bOnTurf && OneShotAge > 0.35f && SpeedCm > 320.f)
			if (const UAnimSequence* OSq = Cast<UAnimSequence>(OneShot); OSq && !OSq->HasRootMotion()) { OneShotLeft = 0.f; CutWhy = TEXT("moving"); }
		// and a capture that travels gives way once it cannot keep the body with the sim: at the follow limit for a
		// quarter second the man is being dragged (a rush win curling left while the sim sends him straight at the
		// quarterback, a set angled away from where the pocket goes); what follows (the run, the pass-block walk) is
		// steered at where he should be
		LagTime = VisOffset.SizeSquared2D() > 52.f * 52.f ? LagTime + DeltaTime : 0.f;
		// (not a play-action fake: the two-man capture plays its mesh and the follow keeps the body with the sim)
		if (!bOneShotCatch && !bOneShotDrop && !bDiveClip && !bOnTurf && !bOneShotPA && OneShotAge > 0.4f && LagTime > 0.25f) { OneShotLeft = 0.f; CutWhy = TEXT("lag"); }
		// (a play on the ball past its moment, on a man running on: over 0.3 s after its key, as a catch's tail)
		if (bOneShotDrop && !bBallComing && !bOnTurf && OneShotKeyT >= 0.f && OneShotPos > OneShotKeyT + 0.3f && SpeedCm > 450.f) { OneShotLeft = 0.f; CutWhy = TEXT("tail"); }
		// (his part of a run double team, PlayRepRunDouble, once the sim takes the double apart: the climber off to his
		// backer, the down lineman left with one man on him - a crossfade's worth more)
		if (bOneShotRep && RunDblOn.IsValid() && OneShotAge > 0.1f && !RunDblHeld()) OneShotLeft = FMath::Min(OneShotLeft, 0.1f);
		// (started again on the source only when another clip took it over for a frame: then from where it is, not from its
		// first frame - a restart replayed a throw's windup or a catch's reach)
		PlayClip(OneShot, false, OneShotRate, ArmSweepOff() || OneShotAge <= DeltaTime + 1e-4f ? OneShotStart : OneShotPos);
		bRepClip = bOneShotRep;
		if (!BlockAlign.IsNearlyZero(0.5f) && !bGroundHold) SetActorLocation(Location + VisOffset + BlockAlign);
		if (OneShotLeft <= 0.f)
		{
			// (telemetry: a timed capture over before its key moment - the arm audit's "none" at the ball)
			static const bool bKeyLog = FParse::Param(FCommandLine::Get(), TEXT("TagHlFull"));
			if (bKeyLog && OneShotKeyT >= 0.f && OneShotPos < OneShotKeyT - 0.04f)
				UE_LOG(LogTemp, Display, TEXT("TAG one-shot over before its key #%d: %s at %.2f, key %.2f, age %.2f, rate %.2f, speed %.0f (%s)"), Player ? Player->number : -1,
					*GetNameSafe(OneShot), OneShotPos, OneShotKeyT, OneShotAge, OneShotRate, SpeedCm, CutWhy);
			bOneShotRep = false;
			RunDblOn = nullptr;
			// a capture that leaves him on the turf (a pancake, the blocker of a bull rush, a layout dive): he gets up from
			// there (the layout too: on the turf, motion matching stood it up into a run in a few frames)
			if (bOnTurf && A.GetUpDown && A.GetUpUp)
			{
				OneShot = nullptr;
				bMissing = false;
				StartGetUp(Location);
				return;
			}
			// the layout dive ends ~1 m ahead of where it started: hand that travel to the actor so the next pose
			// starts where the body is (VisOffset then eases back onto the sim position)
			// (by where the body actually is: a dive cut short had carried it 1.9 m, and the full 3.3 m put on top threw
			// the man 3 m in a frame - the one pop left in the p33 and p36 games)
			if (OneShot == A.CatchDive || OneShot == A.Side(A.CatchDive, true))
			{
				FVector Carried = MHBody ? MHBody->GetSocketLocation(TEXT("pelvis")) - GetActorLocation() : GetActorForwardVector() * FAthleteAssets::CatchDiveTravel;
				Carried.Z = 0.f;
				// the actor itself goes there, from the next frame (this frame still shows the dive's last pose): an offset
				// alone was thrown away after the whistle, where a man 1.5 m off his sim spot is left where he stands, and the
				// body snapped back 3 m once the sim spotted the catch at the landing
				PendingCarry = Carried.GetClampedToMaxSize(FAthleteAssets::CatchDiveTravel + 60.f);
				// (and the crossfade into the next clip must not carry that travel a second time: it blended out of the
				// dive's pose, 3.3 m ahead of the actor, on top of the actor having moved there - the one pop of p58 / p59)
				if (GetWorld()) DropTravelUntil = GetWorld()->GetTimeSeconds() + 0.4;
			}
			bMissing = false;
			OneShot = nullptr;
			bPreShot = false;
			CurrentAnim.Reset(); // one-shot done: let whatever state follows (re)start next frame (crossfaded)
		}
		return;
	}
	// pre-snap: hand keyed stance loops (three point for the line, shotgun for the QB, two point for the rest)
	if ((bPreSnap || GetOffPending > 0) && SpeedCm < 40.f && Player) // (a lineman holds his stance the beat before his first step)
	{
		const tag::Pos P = Player->pos;
		UAnimationAsset* S = bLine ? A.Stance3pt.Get() : P == tag::Pos::QB ? (bUnderCenter && A.StanceUnderCenter ? A.StanceUnderCenter.Get() : A.StanceShotgun.Get()) : A.Stance2pt.Get();
		if (P == tag::Pos::DT && A.Stance4pt && Player->id % 2) S = A.Stance4pt; // some tackles fire out of a four point
		else if ((P == tag::Pos::RB || P == tag::Pos::FB) && A.StanceRB) S = A.StanceRB;
		else if ((P == tag::Pos::CB || P == tag::Pos::S) && A.StanceDB) S = A.StanceDB;
		else if (P == tag::Pos::LB && A.StanceLB) S = A.StanceLB;
		else if ((P == tag::Pos::K || P == tag::Pos::P) && A.StanceK) S = A.StanceK;
		// the pack library's stances for the position (index 0 keeps the measured cut), the player's own every snap
		if (S && Player)
		{
			const int32 Key = bLine ? ((P == tag::Pos::DE || P == tag::Pos::DT) ? 1001 : 1000) : static_cast<int32>(P);
			if (const TArray<TObjectPtr<UAnimationAsset>>* Lib = A.PackStances.Find(Key))
				if (Lib->Num()) { const int32 i = Player->id % (Lib->Num() + 1); if (i > 0) S = (*Lib)[i - 1].Get(); }
		}
		if (S)
		{
			// per player phase offset so a whole line does not breathe in unison
			PlayClip(S, true, 1.f, FMath::Frac(Player->id * 0.37f) * 2.5f);
			return;
		}
	}
	// the ball covered up (R1): the pack's cover-ball carry at his pace (both arms wrapped on it, as captured)
	if (bCoverBallF && bLiveF && !bPreSnap && (Anim == TEXT("run") || Anim == TEXT("idle")) && A.CoverJog.IsValid())
	{
		bRepClip = true; // (the capture holds the ball: no hands pulled to it)
		if (SpeedCm < 120.f && A.CoverIdle.IsValid())
		{
			PlayClip(A.CoverIdle.Get(), true);
			return;
		}
		const bool bSprint = SpeedCm > 680.f && A.CoverSprint.IsValid(), bRun = !bSprint && SpeedCm > 420.f && A.CoverRun.IsValid();
		UAnimSequence* Sq = bSprint ? A.CoverSprint.Get() : bRun ? A.CoverRun.Get() : A.CoverJog.Get();
		const float Ref = bSprint ? A.CoverSprintSpeed : bRun ? A.CoverRunSpeed : A.CoverJogSpeed;
		PlayClip(Sq, true, FMath::Clamp(SpeedCm / FMath::Max(Ref, 1.f), 0.7f, 1.4f));
		return;
	}
	// the quarterback's drop: the keyed three step (shotgun) or five step (under center) drop while the sim backs him
	// out of the snap with the ball, at the sim's speed; then the pocket (on the toes, ball at the chest, eyes
	// scanning) instead of a standing idle. The throw cuts in from the pocket's pose.
	// an official on the move: the pack's referee runs (MG_Ref_D1..D5 Jog / Run / Sprint), the one that goes his way, at his
	// pace - they ran on the players' matched locomotion (arm sweep 3)
	if (bOfficialBody && !ArmSweepOff() && Anim == TEXT("run") && MHBody && !(OneShot && OneShotLeft > 0.f) && SpeedCm > 150.f && A.RefJogs.Clips.Num())
	{
		const int32 SetId = SpeedCm > 650.f && A.RefSprints.Clips.Num() ? 2 : SpeedCm > 440.f && A.RefRuns.Clips.Num() ? 1 : 0;
		const FAthleteAssets::FWalkSet& Set = SetId == 2 ? A.RefSprints : SetId == 1 ? A.RefRuns : A.RefJogs;
		const FVector VelCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(FVector(VelWorld.X, VelWorld.Y, 0.f).GetSafeNormal());
		const int32 Cur = RefLoco >= 0 && RefLoco / 10 == SetId ? RefLoco % 10 : -1;
		RefLocoT += DeltaTime;
		int32 Best = Cur;
		float BestDot = Cur >= 0 && Set.Clips.IsValidIndex(Cur) ? static_cast<float>(FVector::DotProduct(Set.Dir[Cur], VelCS)) + (RefLocoT < 0.5f ? 2.f : 0.25f) : -2.f;
		for (int32 i = 0; i < Set.Clips.Num(); ++i)
		{
			const float Dot = static_cast<float>(FVector::DotProduct(Set.Dir[i], VelCS));
			if (Dot > BestDot) { BestDot = Dot; Best = i; }
		}
		if (Best >= 0 && Set.Clips.IsValidIndex(Best))
		{
			if (Best != Cur) RefLocoT = 0.f;
			RefLoco = SetId * 10 + Best;
			PlayClip(Set.Clips[Best].Get(), true, FMath::Clamp(SpeedCm / FMath::Max(Set.Speed[Best], 1.f), 0.7f, 1.4f));
			// (telemetry: the officials' moving frames on the loops - they are not in the per-man csv)
			static const bool bRefCount = FParse::Param(FCommandLine::Get(), TEXT("TagHlFull"));
			static int32 GRefLoopFrames = 0;
			if (bRefCount && ++GRefLoopFrames % 3000 == 0)
				UE_LOG(LogTemp, Display, TEXT("TAG referee loops: %d official frames on the pack's jog / run / sprint (now %s at %.0f cm/s)"), GRefLoopFrames, *GetNameSafe(Set.Clips[Best].Get()), SpeedCm);
			return;
		}
	}
	RefLoco = -1;
	if (Player && Player->pos == tag::Pos::QB && bHasBallF && bLiveF && !bPreSnap && A.QBDropShotgun && A.QBDropUnder && A.QBPocket)
	{
		const FVector Fwd = FRotator(0, SmoothedYaw, 0).Vector();
		const float Back = -FVector::DotProduct(FVector(VelWorld.X, VelWorld.Y, 0.f), Fwd);
		const bool bDropping = Anim == TEXT("run") && SpeedCm > 120.f && Back > 0.6f * SpeedCm;
		static const bool bTrace = FParse::Param(FCommandLine::Get(), TEXT("TagQBTrace"));
		if (bTrace) UE_LOG(LogTemp, Display, TEXT("TAG qb #%d anim=%s v=%.0f back=%.0f under=%d dropped=%d left=%.2f oneshot=%.2f"), Player->number, *Anim, SpeedCm, Back, bUnderCenter, bDropped, DropLeft, OneShotLeft);
		if (bDropping && (DropLeft > 0.f || !bDropped))
		{
			UAnimationAsset* D = bUnderCenter ? A.QBDropUnder.Get() : A.QBDropShotgun.Get();
			float DropSpeed = bUnderCenter ? FAthleteAssets::DropUnderSpeed : FAthleteAssets::DropShotgunSpeed;
			// the quarterback's own library drop (the placed one is one entry among them)
			if (const FAthleteAssets::FPackClip* P = FAthleteAssets::PickOr(bUnderCenter ? A.PackDropsUC : A.PackDropsSG, SigBase(SigDrop)))
				{
					D = P->Anim; // at the placed drop's pace: a whole capture's mean speed holds its setup and read far too slow
				}
			const float Rate = FMath::Clamp(SpeedCm / DropSpeed, 0.7f, 1.5f);
			if (!bDropped)
			{
				DropLeft = D->GetPlayLength() / Rate;
				bDropped = true;
				UE_LOG(LogTemp, Display, TEXT("TAG QB drop %s #%d at %.0f cm/s (rate %.2f)"), *D->GetName(), Player->number, SpeedCm, Rate);
			}
			DropLeft -= DeltaTime;
			PlayClip(D, false, Rate);
			return;
		}
		// (only while he stands: the loop is a quarterback on one spot, and under a man sliding or stepping up at
		// 0.4-0.9 m/s its planted feet travelled 78 cm/s - a tenth of all the skating in the p24 game. Moving, he is on
		// the matched locomotion with both hands on the ball.)
		bPocketLoop = !bDropping && (bPocketLoop ? SpeedCm < 55.f : SpeedCm < 30.f) && (Anim == TEXT("idle") || Anim == TEXT("run"));
		// moving in the pocket (a slide, a step up, drifting from the rush): the pack's quarterback walks and jogs to
		// that side, ball held ready as captured, their steps steered at the sim by the follower. (The matched
		// locomotion there was a field player's run with the hands pulled to the ball by IK.)
		if (!bPocketLoop && !bDropping && SpeedCm < 300.f && (Anim == TEXT("idle") || Anim == TEXT("run")) && A.QBWalks.Clips.Num() && MHBody)
		{
			const bool bJog = A.QBJogs.Clips.Num() && (QBWalk >= 100 ? SpeedCm > 170.f : SpeedCm > 230.f);
			const FAthleteAssets::FWalkSet& Set = bJog ? A.QBJogs : A.QBWalks;
			const FVector VelCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(FVector(VelWorld.X, VelWorld.Y, 0.f).GetSafeNormal());
			const int32 Cur = QBWalk >= 100 ? QBWalk - 100 : QBWalk;
			const bool bSameSet = QBWalk >= 0 && (QBWalk >= 100) == bJog && Set.Clips.IsValidIndex(Cur);
			QBWalkT += DeltaTime;
			int32 Best = bSameSet ? Cur : -1;
			float BestDot = bSameSet ? static_cast<float>(FVector::DotProduct(Set.Dir[Cur], VelCS)) + (QBWalkT < 0.5f ? 2.f : 0.25f) : -2.f; // (half a second on a pick, then a real change of way)
			for (int32 i = 0; i < Set.Clips.Num(); ++i)
			{
				const float Dot = static_cast<float>(FVector::DotProduct(Set.Dir[i], VelCS));
				if (Dot > BestDot) { BestDot = Dot; Best = i; }
			}
			if (Best >= 0)
			{
				if (Best != Cur || !bSameSet) QBWalkT = 0.f;
				QBWalk = Best + (bJog ? 100 : 0);
				bRepClip = true; // the capture holds the ball: no hands pulled to it
				PlayClip(Set.Clips[Best].Get(), true, FMath::Clamp(SpeedCm / FMath::Max(Set.Speed[Best], 1.f), 0.5f, 1.2f));
				return;
			}
		}
		QBWalk = -1;
		// out of the pocket at a run: the pack's quarterback scramble (ball in one hand, eyes up) and, flat out, his run.
		// (He kept the pocket's sideways jog up to 4.8 m/s - a man shuffling while the user held the stick to run.)
		if (!bDropping && SpeedCm >= 300.f && Anim == TEXT("run") && A.QBScramble.IsValid())
		{
			const bool bFlat = SpeedCm > 600.f && A.QBRun.IsValid();
			UAnimSequence* Rn = bFlat ? A.QBRun.Get() : A.QBScramble.Get();
			bRepClip = true; // the capture carries the ball itself
			PlayClip(Rn, true, FMath::Clamp(SpeedCm / FMath::Max(bFlat ? A.QBRunSpeed : A.QBScrambleSpeed, 1.f), 0.75f, 1.45f));
			return;
		}
		if (bPocketLoop)
		{
			PlayClip(A.QBPocket, true, 1.f + StyleJitter * 0.08f, FMath::Frac(Player->id * 0.37f) * 1.2f);
			return;
		}
	}
	// a defender closing on the carrier in space breaks down: hips sunk, chest up, arms out, choppy feet
	if (A.Breakdown && bLiveF && !bPreSnap && Player && !bLineman && CarrierDistF > 0.f && CarrierDistF < 320.f && SpeedCm < 230.f &&
		!bHasBallF && (Anim == TEXT("run") || Anim == TEXT("idle")))
	{
		UAnimationAsset* B = A.Breakdowns.Num() ? A.Breakdowns[Player->id % A.Breakdowns.Num()].Get() : A.Breakdown.Get();
		if (CurrentClip != B) UE_LOG(LogTemp, Display, TEXT("TAG breakdown #%d at %.0f cm from the carrier"), Player->number, CarrierDistF);
		PlayClip(B, true, 1.f + StyleJitter * 0.1f, FMath::Frac(Player->id * 0.43f) * 0.8f);
		return;
	}
	if (Anim == TEXT("celebrate"))
	{
		// each player has his own celebration (keyed loops), phase offset so nobody moves in unison
		UAnimationAsset* C = CelebPick ? CelebPick.Get() :
			A.Celebrations.Num() && Player ? A.Side(A.Celebrations[SigBase(SigCeleb) % A.Celebrations.Num()], (SigBase(SigCeleb) / 7) % 2 == 1) : A.Celebrate.Get();
		// (a pack capture is a celebration played once, from its start, and held: looped from a point inside it, a man who
		// dived to the turf to pose was back on his feet in one frame when it wrapped)
		const bool bCapture = C && C->GetName().StartsWith(TEXT("A_TAG_Pack_"));
		if (bChanged) PlayClip(C, !bCapture, A.bCelebrateKeyed || A.Celebrations.Num() ? 1.f : 1.2f, bCapture ? 0.f : Player ? FMath::Frac(Player->id * 0.29f) : 0.f);
		return;
	}
	// locomotion: direction of travel relative to facing, speed-matched so feet don't slide
	const float VelYaw = SpeedCm > 25.f ? FMath::RadiansToDegrees(FMath::Atan2(VelWorld.Y, VelWorld.X)) : SmoothedYaw;
	const float Dir = SpeedCm > 25.f ? FMath::FindDeltaAngleDegrees(SmoothedYaw, VelYaw) : 0.f;
	SmoothedDir += FMath::FindDeltaAngleDegrees(SmoothedDir, Dir) * FMath::Clamp(DeltaTime * 8.f, 0.f, 1.f);
	SmoothedSpeed = FMath::FInterpTo(SmoothedSpeed, SpeedCm, DeltaTime, 10.f);
	// near-stationary blockers: keyed engaged loop (hands on the chest plate) or the pass set before contact;
	// moving blockers keep the crouch blend space
	// paired block: locked-up linemen close to hand fighting distance (each takes half the correction, so the pair
	// meets in the middle) and square their pads to each other; eases back off when they disengage
	{
		// a run double team (the sim's combo: two run blockers on this down lineman): the three of them on a three-man
		// capture of it, again when it runs out (TryRunDouble; -TagNoRunDouble)
		if (Anim == TEXT("block") && bLiveF && !bPreSnap && BlockPartner.IsValid() && bLineDefender && TryRunDouble()) return;
		FVector Want = FVector::ZeroVector;
		if (AAthlete* O = BlockPartner.Get(); O && Anim == TEXT("block"))
		{
			FVector To = O->GetActorLocation() - (Location + VisOffset); // (from where his body is, not his sim spot)
			To.Z = 0.f;
			// two on him (a double team on its ordinary loops: no capture, or between captures): the down lineman squares
			// up to the pair, not to the one the sim lists first
			if (bLineDefender)
			{
				AAthlete* Pair[2] = {nullptr, nullptr};
				if (RunBlockersOn(Pair) == 2 && Pair[0] && Pair[1])
				{
					To = (Pair[0]->GetActorLocation() + Pair[1]->GetActorLocation()) * 0.5f - (Location + VisOffset);
					To.Z = 0.f;
				}
			}
			const float D = To.Size();
			if (D > 1.f && D < 260.f)
			{
				Want = (To / D * (D - 110.f) * 0.5f).GetClampedToMaxSize(80.f); // hip to hip: both lean in, arms on the chest plate
				// (within 20 cm of that the pair is left as it stands: corrected to the centimetre every frame, two men on
				// their own captures were slid under their planted feet all rep - 27-35 cm/s on locked-up pairs, p27)
				if (FMath::Abs(static_cast<float>(FVector::Dist2D(O->GetActorLocation(), GetActorLocation())) - 110.f) < 20.f) Want = BlockAlign;
				// (and while he is on a capture that travels: his steps are steered to the spacing, and the offset working
				// against them halved his ground speed under full-length strides - a cornerback on the pass-block walk
				// covering 51 cm/s on steps of 100, p28)
				if (bFollowActive) Want = BlockAlign;
				// a double team's two blockers side by side, hip to hip but never inside each other: each takes half of
				// what is missing to 62 cm between them, sideways to the man they block (whatever loops or parts they are on)
				if (const AAthlete* Co = CoBlocker())
				{
					FVector Sep = Location + VisOffset + Want - Co->GetActorLocation();
					Sep.Z = 0.f;
					const float SepD = static_cast<float>(Sep.Size2D());
					const FVector Across = FVector(-To.Y, To.X, 0.f) / D;
					const float Lat = static_cast<float>(FVector::DotProduct(Sep, Across));
					if (SepD < 62.f) Want += Across * ((Lat >= 0.f ? 1.f : -1.f) * (62.f - SepD) * 0.5f);
				}
				// squaring up at a human turn rate (a fifth of the angle a frame turned a man 36 degrees in one frame)
				const float DYaw = FMath::FindDeltaAngleDegrees(SmoothedYaw, To.Rotation().Yaw) * FMath::Clamp(DeltaTime * 6.f, 0.f, 1.f);
				SmoothedYaw += FMath::Clamp(DYaw, -240.f * DeltaTime, 240.f * DeltaTime);
				SetActorRotation(FRotator(0, SmoothedYaw, 0));
			}
		}
		// closing to hand-fighting range at a shuffle's pace (1.2 m/s): the old ease covered 80 cm at up to 6 m/s, a glide
		BlockAlign = FMath::VInterpConstantTo(BlockAlign, Want, DeltaTime, 60.f);
		if (!BlockAlign.IsNearlyZero(0.5f)) SetActorLocation(Location + VisOffset + BlockAlign);
		// the strike: both men's hands shoot to the chest plate the moment they meet (once per engagement)
		SincePunch += DeltaTime;
		if (AAthlete* O = BlockPartner.Get(); O && Anim == TEXT("block") && O != PunchedPartner.Get() && A.BlockPunch &&
			SincePunch > 1.f && !PunchedThisPlay.Contains(O) && PunchedThisPlay.Num() < 4)
		{
			PunchedPartner = O;
			PunchedThisPlay.Add(O);
			SincePunch = 0.f;
			LineLoop = 0;
			SmoothedPush = 0.f;
			// three strikes in four from a capture of real first contact (his side's man in it), the keyed punch otherwise
			// (every other one left the keyed punch a quarter of all one-shots)
			const bool bDefender = Player && (Player->pos == tag::Pos::DE || Player->pos == tag::Pos::DT || Player->pos == tag::Pos::LB ||
				Player->pos == tag::Pos::CB || Player->pos == tag::Pos::S);
			const TArray<FAthleteAssets::FPackClip>& EPool = bDefender ? A.PackEngageDef : A.PackEngageOff;
			const int32 PunchSeq = (Player ? Player->id : 0) + PunchedThisPlay.Num();
			const FAthleteAssets::FPackClip* EP = (PunchSeq % 4) ? FAthleteAssets::PickOr(EPool, PunchSeq) : nullptr;
			if (EP)
			{
				PlayOneShotFrom(EP->Anim, EP->Start);
				OneShotLeft = FMath::Min(OneShotLeft, 0.9f); // the strike, then back to the engaged loop
			}
			else PlayOneShot(A.BlockPunch);
			return;
		}
	}
	if (Anim == TEXT("block") && SpeedCm < 220.f && A.BlockEngaged && A.BlockPassSet)
	{
		// locked up only with somebody to be locked up with: a blocker with nobody on him (a lineman uncovered, a back
		// or tight end kept in) stands in the pack's pass-block ready stance, hands up and feet live, not in an
		// engaged clinch with the air
		const bool bBackOrEnd = Player && (Player->pos == tag::Pos::RB || Player->pos == tag::Pos::FB || Player->pos == tag::Pos::TE);
		UAnimationAsset* Ready = bBackOrEnd && A.BlockReadyBack ? A.BlockReadyBack.Get() : A.BlockReadyOL ? A.BlockReadyOL.Get() : A.BlockPassSet.Get();
		UAnimationAsset* Loop = BlockPartner.IsValid() ? A.BlockEngaged.Get() : Ready;
		float Rate = 1.f;
		if (BlockPartner.IsValid())
		{
			// who is winning the rep picks the loop (with hysteresis, so a balanced rep doesn't flicker): the rusher
			// walking his man into the pocket, the blocker anchoring / driving, or the hand fight in between
			SmoothedPush = FMath::FInterpTo(SmoothedPush, LinePush, DeltaTime, 3.f);
			if (LineLoop == 0) LineLoop = SmoothedPush > 0.32f ? 1 : SmoothedPush < -0.32f ? -1 : 0;
			else if ((LineLoop == 1 && SmoothedPush < 0.22f) || (LineLoop == -1 && SmoothedPush > -0.22f)) LineLoop = 0;
			UAnimationAsset* Want = nullptr;
			float Authored = 100.f; // the loop's own ground speed (cm/s): the play rate follows the pile
			if (LineLoop == 1)
			{
				if (bLineDefender) { Want = A.BullDriveLoop; Authored = 120.f; }
				else if (bLinePassPro) { Want = A.AnchorLoop; Authored = 90.f; }
				else { Want = A.DrivenBackLoop; Authored = 140.f; }
			}
			else if (LineLoop == -1)
			{
				if (bLineDefender) { Want = A.DrivenBackLoop; Authored = 140.f; }
				else if (!bLinePassPro) { Want = A.DriveLoop; Authored = 160.f; }
			}
			if (Want)
			{
				Loop = Want;
				Rate = FMath::Clamp(SpeedCm / Authored, 0.6f, 1.4f);
			}
		}
		float StartAt = Player ? FMath::Frac(Player->id * 0.41f) : 0.f;
		// a pass rush locked up and even: the pack's two-man stand-off, each man his own part, both on the pair's clock
		// (the defender's id sets the pair's phase, so the pairs along a line are not in step)
		const AAthlete* Him = BlockPartner.Get();
		if (Him && LineLoop == 0 && bLinePassPro && A.RepLoops.Num() && Player && Him->Player)
		{
			const int32 DefId = bLineDefender ? Player->id : Him->Player->id;
			const FAthleteAssets::FLineRep& R = A.RepLoops[FMath::Abs(DefId) % A.RepLoops.Num()];
			UAnimSequence* Part = bLineDefender ? R.D.Get() : R.O.Get();
			const float Len = FMath::Max(0.1f, static_cast<float>(FMath::Min(R.D->GetPlayLength(), R.O->GetPlayLength())));
			Loop = Part;
			Rate = 1.f;
			StartAt = FMath::Fmod(static_cast<float>(GetWorld()->GetTimeSeconds()) + FMath::Frac(DefId * 0.37f) * Len, Len);
			bRepClip = true;
		}
		// the pile on the move (a pocket giving ground, a bull rush walking his man back): the pass-block walk that goes
		// that way, its steps steered at the sim by the follower; back to the stand-off once it settles
		// (what he has to cover: the pile's motion and whatever his body is behind his spot)
		FVector AskW(VelWorld.X, VelWorld.Y, 0.f);
		if (const float Lag = static_cast<float>(VisOffset.Size2D()); Lag > 8.f) AskW -= VisOffset.GetSafeNormal2D() * FMath::Min((Lag - 8.f) * 2.5f, 200.f);
		if (Him)
		{
			FVector ToHim = Him->GetActorLocation() - GetActorLocation();
			ToHim.Z = 0.f;
			const float Dh = static_cast<float>(ToHim.Size());
			if (Dh > 1.f && Dh < 260.f && FMath::Abs(Dh - 110.f) > 10.f) AskW += ToHim / Dh * FMath::Clamp((Dh - 110.f) * 2.5f, -120.f, 120.f);
		}
		const float AskSp = static_cast<float>(AskW.Size());
		// (on the walk he stays on it until there has been nothing to cover for 0.4 s: slow steps at 0.4 of the capture's
		// pace stand in for a shuffle, and the pick no longer alternates with the stand-off every half second)
		LineStillT = AskSp < 22.f ? LineStillT + DeltaTime : 0.f;
		// (with nobody on him too: an uncovered man sliding with the pocket walks it in his set, he does not skate in the stance)
		const bool bWalk = A.BlockWalks.Num() && MHBody && (LineWalk >= 0 ? LineStillT < 0.4f : AskSp > 60.f);
		if (bWalk)
		{
			const FVector VelCS = MHBody->GetComponentTransform().InverseTransformVectorNoScale(AskW.GetSafeNormal());
			int32 Best = LineWalk;
			float BestDot = A.BlockWalkDir.IsValidIndex(LineWalk) ? static_cast<float>(FVector::DotProduct(A.BlockWalkDir[LineWalk], VelCS)) + 0.25f : -2.f; // (hold the walk he is on)
			for (int32 i = 0; i < A.BlockWalks.Num(); ++i)
			{
				const float Dot = static_cast<float>(FVector::DotProduct(A.BlockWalkDir[i], VelCS));
				if (Dot > BestDot) { BestDot = Dot; Best = i; }
			}
			LineWalk = Best;
			Loop = A.BlockWalks[Best].Get();
			// (slower steps for a slower pile: the walks cover 1.3-1.7 m/s, a pocket gives ground at a third of that)
			Rate = FMath::Clamp(AskSp / FMath::Max(A.BlockWalkSpeed[Best], 1.f), 0.4f, 1.15f);
			StartAt = Player ? FMath::Frac(Player->id * 0.41f) : 0.f;
			bRepClip = true; // (the walks are captured with the hands up in the block: no reach over them either)
		}
		else LineWalk = -1;
		// a line clip gets half a second before another replaces it: the pick flipped with every wobble of the pile (a
		// pass-block walk lasted a median 7 frames, 957 of them in 40 plays), and nearly all of the line's skating was
		// in the 3-12 frames after a change - the crossfade and the released foot pins (p29: 2.1 cm a planted foot a frame
		// there, 0.09 once a clip had run 12 frames)
		LineHeldT += DeltaTime;
		if (UAnimationAsset* Held = LineHeld.Get(); Held && Held != Loop && Held == CurrentClip && LineHeldT < 0.5f)
		{
			Loop = Held;
			Rate = LineHeldRate;
		}
		else if (LineHeld.Get() != Loop)
		{
			LineHeld = Loop;
			LineHeldT = 0.f;
		}
		LineHeldRate = Rate;
		PlayClip(Loop, true, Rate, StartAt);
		return;
	}
	const bool bCrouched = A.bMocap && A.Crouch && (Anim == TEXT("block") || (bLineman && SpeedCm < 260.f && !bPreSnap)); // (walking to his spot he walks upright)
	// after the whistle, standing around: hands on the hips (winded players bend over, hands on the knees)
	// (half a second: the whistle stops a dozen men at once, and for the first second they all stood on the one matched
	// idle - 4 or more men on it in 10-12 % of post-play frames, p65 / p66)
	// (and a man the sim still has on "run" but who stands still: most of those clones were that, p67)
	if (!bPreSnap && !bLiveF && StillTime > 0.5f && (Anim == TEXT("idle") || Anim == TEXT("run")) && A.IdleHandsHips && A.IdleHandsKnees && Player) // (after the whistle only: a zone defender waiting on the play is not resting; and a second, not 2.5: until then every man stood on the one matched idle)
	{
		// (bent over with his hands on his knees while he gets his wind: eight seconds of it, not the whole huddle)
		UAnimationAsset* I = Player->r.stamina < 70 && StillTime < 8.f ? A.IdleHandsKnees.Get() : A.IdleHandsHips.Get();
		if (Player->r.stamina >= 70 && A.PackPostPlayIdles.Num()) // the pack's post-play stands, the player's own
			if (const int32 i = Player->id % (A.PackPostPlayIdles.Num() + 1)) I = A.PackPostPlayIdles[i - 1].Get();
		PlayClip(I, true, 1.f, FMath::Frac(Player->id * 0.53f) * 2.f);
		return;
	}
	// standing through a live play (a deep safety, a corner on the far side, a back who stayed in): his own ready stance
	// from the pack's set for his position, not the one matched idle every standing man shared (4 or more men on it in
	// 6 % of all frames of the p33 game)
	if (bLiveF && !bPreSnap && !bHasBallF && !bLine && Anim == TEXT("idle") && StillTime > 0.6f && Player)
		if (const TArray<TObjectPtr<UAnimationAsset>>* Lib = A.PackStances.Find(static_cast<int32>(Player->pos)); Lib && Lib->Num())
		{
			// (a held stance, not one of the set's pre-snap fidgets: nobody resets his feet or taps his helmet mid play)
			for (int32 k = 0; k < Lib->Num(); ++k)
			{
				UAnimationAsset* St = (*Lib)[(FMath::Abs(Player->id) + k) % Lib->Num()].Get();
				if (!St || St->GetName().Contains(TEXT("Fidget")) || St->GetName().Contains(TEXT("Adjust")) || St->GetName().Contains(TEXT("Tap"))) continue;
				PlayClip(St, true, 1.f, FMath::Frac(Player->id * 0.37f) * 2.5f);
				return;
			}
		}
	// open field locomotion and standing: motion matching (crouched line footwork keeps its blend space)
	if (DriveMotionMatching(VelWorld, Yaw, DeltaTime, bCrouched)) return;
	// standing still: play the idle clip itself (the blend space's zero-speed row leaves the rig in its bind pose)
	if (!bCrouched && A.Idle && SpeedCm < 20.f && SmoothedSpeed < 40.f)
	{
		PlayClip(A.Idle, true, 1.f);
		return;
	}
	UBlendSpace* BS = bCrouched ? A.Crouch.Get() : A.Locomotion.Get();
	const float MaxSp = bCrouched ? A.CrouchMaxSpeed : A.LocoMaxSpeed;
	if (!BS) return;
	if (bInMatch || CurrentClip != BS) StartBodyAsset(BS, true); // crossfaded (keyed clip -> run)
	if (UAnimSingleNodeInstance* I = Body->GetSingleNodeInstance())
	{
		const float AxisSpeed = FMath::Min(SmoothedSpeed, MaxSp);
		if (A.bMocap)
			I->SetBlendSpacePosition(FVector(SmoothedDir, AxisSpeed, 0));
		else
			I->SetBlendSpacePosition(FVector(AxisSpeed, 0, 0));
		// faster than the fastest clip (NFL top speed ~ 1000 cm/s): quicker strides
		I->SetPlayRate(SmoothedSpeed > MaxSp ? FMath::Clamp(SmoothedSpeed / MaxSp, 1.f, 1.6f) : 1.f);
	}
	(void)AnimT;
	(void)VMaxYds;
}

FVector AAthlete::BoneWorld(FName Bone) const
{
	const USkeletalMeshComponent* V = Visible();
	return V && V->GetBoneIndex(Bone) != INDEX_NONE ? V->GetSocketLocation(Bone) : GetActorLocation() + FVector(0, 0, 120);
}

void AAthlete::UpdateFace(float Dt)
{
	if (!MHFace) return;
	UTagFaceAnimInstance* FI = Cast<UTagFaceAnimInstance>(MHFace->GetAnimInstance());
	if (!FI) return;
	const float Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.f;
	// blinks: every 2-6 s, ~0.16 s each, sometimes a double blink
	BlinkClock += Dt;
	if (BlinkClock > NextBlink)
	{
		BlinkClock = 0.f;
		NextBlink = FMath::FRandRange(2.f, 6.f);
		BlinkPhase = 0.f;
		bDoubleBlink = FMath::FRand() < 0.15f;
	}
	BlinkPhase += Dt;
	auto Tri = [](float T) { return T >= 0.f && T <= 0.16f ? 1.f - FMath::Abs(T - 0.08f) / 0.08f : 0.f; };
	float Blink = Tri(BlinkPhase) + (bDoubleBlink ? Tri(BlinkPhase - 0.26f) : 0.f);
	// effort: sprinting builds it, contact maxes it (tackles, blocks, sheds, getting up)
	const float Sp = SmoothedSpeed; // cm/s
	Exertion = FMath::Clamp(Exertion + (Sp > 500.f ? Dt * 0.12f : -Dt * 0.04f), 0.f, 1.f);
	const bool bContact = CurrentAnim == TEXT("tackle") || CurrentAnim == TEXT("block") || CurrentAnim == TEXT("dive") ||
		(OneShot != nullptr && OneShotLeft > 0.f);
	const float EffortGoal = FMath::Clamp(FMath::Clamp((Sp - 450.f) / 500.f, 0.f, 1.f) * 0.6f + (bContact ? 1.f : 0.f) +
		(bGettingUp ? 0.7f : 0.f) + (bRagdoll ? 0.8f : 0.f), 0.f, 1.f);
	FaceEffort = FMath::FInterpTo(FaceEffort, EffortGoal, Dt, 8.f);
	FaceFocus = FMath::FInterpTo(FaceFocus, bPreSnap ? 1.f : 0.f, Dt, 3.f);
	const bool bCeleb = CurrentAnim == TEXT("celebrate");
	FaceShout = FMath::FInterpTo(FaceShout, bCeleb ? 1.f : 0.f, Dt, 5.f);
	FTagFaceInput& F = FI->Face;
	F.Blink = FMath::Clamp(Blink * (1.f - FaceEffort * 0.3f) + FaceEffort * 0.15f, 0.f, 1.f); // grimacing eyes narrow
	F.Effort = FaceEffort;
	// breathing: faster and deeper after running (mouth breathing)
	F.Breath = (0.5f + 0.5f * FMath::Sin(Now * 2.f * PI * (0.25f + Exertion * 0.45f))) * (0.15f + Exertion);
	F.Focus = FaceFocus;
	F.Shout = FaceShout * (0.65f + 0.35f * FMath::Sin(Now * 5.f + (Player ? Player->id : 0)));
	F.Smile = FaceShout;
}

void AAthlete::SetFootball(const FAthleteFootball& InF, float Dt)
{
	UpdateFace(Dt);
	bPreSnap = InF.bPreSnap;
	bHasBallF = InF.bHasBall;
	bCoverBallF = InF.bHasBall && InF.bCoverBall;
	bLiveF = InF.bLive;
	CarrierDistF = InF.CarrierDist;
	if (InF.bPreSnap) bUnderCenter = InF.bUnderCenter; // keep the alignment through the snap
	if (InF.bPreSnap || InF.GetOffKind) GetOffKind = InF.GetOffKind;
	bEngaged = InF.bReach;
	if (!MHBody) return;
	// pre-snap gaze of a set lineman (GazeStats): the head's bind forward (+Y in component space) as shown now
	GazeSetT = InF.bPreSnap && SmoothedSpeed < 40.f ? GazeSetT + Dt : 0.f;
	if (TagAnimStats() && InF.bPreSnap && Player && GazeSetT > 0.5f && MHBody->GetSkeletalMeshAsset())
	{
		const tag::Pos Pp = Player->pos;
		const int32 Hi = MHBody->GetBoneIndex(TEXT("head"));
		if ((Pp == tag::Pos::OT || Pp == tag::Pos::OG || Pp == tag::Pos::C || Pp == tag::Pos::DE || Pp == tag::Pos::DT) && Hi != INDEX_NONE &&
			MHBody->GetComponentSpaceTransforms().IsValidIndex(Hi))
		{
			const FReferenceSkeleton& R = MHBody->GetSkeletalMeshAsset()->GetRefSkeleton();
			FTransform Ref = FTransform::Identity;
			for (int32 I = Hi; I != INDEX_NONE; I = R.GetParentIndex(I)) Ref = Ref * R.GetRefBonePose()[I];
			const FVector G = MHBody->GetComponentSpaceTransforms()[Hi].GetRotation().RotateVector(Ref.GetRotation().UnrotateVector(FVector(0, 1, 0)));
			const double Pitch = FMath::RadiansToDegrees(FMath::Atan2(G.Z, G.Size2D()));
			if (Pitch < -30.0 && FParse::Param(FCommandLine::Get(), TEXT("TagGazeDebug")))
				UE_LOG(LogTemp, Display, TEXT("TAG gaze low %s pitch %.1f set %.2f s look %.2f oneshot %d left %.2f speed %.0f"), *GetName(), Pitch, GazeSetT, LookA,
					OneShot ? 1 : 0, OneShotLeft, SmoothedSpeed);
			GGazeSum += Pitch;
			GGazeMin = FMath::Min(GGazeMin, Pitch);
			++GGazeN;
		}
	}
	// -TagHeadLog: a head turned up at the stands (the face's bind forward 25 deg or more over the horizon for 0.3 s),
	// with what he is playing and what the look layer is aiming at
	static const bool bHeadLog = FParse::Param(FCommandLine::Get(), TEXT("TagHeadLog"));
	if (bHeadLog && Player && MHBody->GetSkeletalMeshAsset() && !IsHidden())
	{
		const int32 Hi = MHBody->GetBoneIndex(TEXT("head"));
		if (Hi != INDEX_NONE && MHBody->GetComponentSpaceTransforms().IsValidIndex(Hi))
		{
			const FReferenceSkeleton& R = MHBody->GetSkeletalMeshAsset()->GetRefSkeleton();
			FTransform Ref = FTransform::Identity;
			for (int32 K = Hi; K != INDEX_NONE; K = R.GetParentIndex(K)) Ref = Ref * R.GetRefBonePose()[K];
			const FVector G = MHBody->GetComponentTransform().TransformVectorNoScale(
				MHBody->GetComponentSpaceTransforms()[Hi].GetRotation().RotateVector(Ref.GetRotation().UnrotateVector(FVector(0, 1, 0))));
			const float Pitch = FMath::RadiansToDegrees(FMath::Atan2(G.Z, G.Size2D()));
			HeadUpT = Pitch > 25.f ? HeadUpT + Dt : 0.f;
			HeadUpMax = HeadUpT > 0.f ? FMath::Max(HeadUpMax, Pitch) : 0.f;
			if (HeadUpT > 0.3f && HeadUpT - Dt <= 0.3f)
			{
				const FVector Hd = MHBody->GetSocketLocation(TEXT("head"));
				const FVector To = LookSmoothed - Hd;
				UE_LOG(LogTemp, Display, TEXT("TAG head up: #%d %s pitch %.0f anim %s look %.2f(%d) aim %.0f deg %.0f cm presnap %d live %d ball %d | want z %.0f d %.0f, me z %.0f, head z %.0f"),
					Player->number, ANSI_TO_TCHAR(tag::posName(Player->pos)), Pitch, *TelemetryAnim(), LookA, InF.bLook ? 1 : 0,
					FMath::RadiansToDegrees(FMath::Atan2(To.Z, FMath::Max(To.Size2D(), 1.0))), To.Size(), InF.bPreSnap ? 1 : 0, InF.bLive ? 1 : 0, InF.bHasBall ? 1 : 0,
					InF.LookWorld.Z, FVector::Dist2D(InF.LookWorld, Hd), GetActorLocation().Z, Hd.Z);
			}
		}
	}
	UTagRetargetAnimInstance* I = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance());
	if (!I) return;
	auto Ease = [Dt](float& V, float Target, float Rate) { V = FMath::FInterpTo(V, Target, Dt, Rate); };
	const FAthleteAssets& AA = FAthleteAssets::Get();
	FAthleteFootball F = InF;
	// hand keyed clips already carry the throw and the stance: keep the procedural versions off them
	if (AA.ThrowKeyed) F.ThrowT = -1.f;
	// the keyed stance owns the body; the down hand is planted on the turf over it (the rig's arm is too short to
	// reach from a flat back), both hands in a four point
	// On the mocap's own skeleton (bNativeAnim) the captured stance plants its hand on the turf by itself, and the
	// captured blocks, tackles and carries lean as the men who played them leaned: no planted-hand IK, no added drive
	// lean or carrier pad level over them (those made up for the UEFN rig's shorter arm and straighter spine).
	const bool bHandDown = !AA.bNativeAnim && F.bStance && F.bPreSnap && AA.Stance3pt && !(OneShot && OneShotLeft > 0.f);
	if (AA.bNativeAnim) F.Lean = 0.f;
	if (F.bPreSnap && AA.Stance3pt) F.bStance = false;
	const bool bThrow = F.ThrowT >= 0.f;
	// a hand keyed one-shot (catch, handoff, pitch, rush move, ...), a keyed fall or get-up authors its own arms: keep
	// the procedural tuck / secure / reach off it (they would pull the hands off the catch), ease them back after
	// (and a scene - the help-up, a kick's operation: their captures put the arms where the two or three men had them; the
	// carrier being pulled up with the ball had the tuck on top, 19 % of get-up / help-up frames over the arm tolerance;
	// arm sweep 2)
	const bool bKeyedArms = (OneShot && OneShotLeft > 0.f) || bFalling || bGettingUp || (bScene && !ArmSweepOff());
	// (and a ball-carrier capture already carries the ball: no procedural tuck over Madden's own)
	bool bCarryClip = false;
	if (const UTagMotionMatchInstance* MI = MatchInstance())
		if (const UAnimationAsset* Ma = MI->bMatch ? MI->GetMatchedAsset() : CurrentClip.Get())
		{
			// (by its name, once per clip he is on: tested every frame it was a name copy and two searches a man)
			if (CarryClipFor.Get() != Ma)
			{
				const FString Nm = Ma->GetName();
				bCarryClipIs = Nm.Contains(TEXT("_BC_")) && !Nm.Contains(TEXT("NonBC"));
				// (and the quarterback's own captures - the drops, the pocket walks and loop, the scrambles: they hold the ball
				// as the quarterback held it. The tuck and the two-hand secure over them put his right hand 13-21 cm and his
				// elbow up to 40 deg off the capture all through the pocket, and were still easing out as his throw began -
				// the elbow 73 deg off the throw's first frames; arm audit, 27 Nov)
				if (!ArmSweepOff() && !Nm.Contains(TEXT("NonBC")) && (Nm.Contains(TEXT("QB_")) || Nm.Contains(TEXT("InPocket")) || Nm.Contains(TEXT("Scramble")) || Nm.Contains(TEXT("Coverball"))))
					bCarryClipIs = true;
				// (and a celebration: the scorer's captures hold, spike or toss the ball themselves - the tuck over them was the
				// celebrations' 4.6 % of frames over the arm tolerance; arm sweep 3)
				if (!ArmSweepOff() && (Nm.Contains(TEXT("Celeb")) || Nm.Contains(TEXT("Celebrate")))) bCarryClipIs = true;
				CarryClipFor = Ma;
			}
			bCarryClip = bCarryClipIs;
		}
	// a capture that authors its own arms starting now (a throw, a catch, a handoff): the arm layers are off from its first
	// frame - the change of clip is crossfaded from the pose as shown, so they go with it, not after it. (Eased out over
	// the capture they bent its first 0.2 s: a throw's elbow 73 deg off the capture.)
	if (!ArmSweepOff() && OneShot && OneShotLeft > 0.f && OneShotAge <= Dt + 1e-4f && !bRepClip)
	{
		CarryA = 0.f;
		SecureA = 0.f;
		ReachA = 0.f;
	}
	Ease(CarryA, F.bHasBall && !F.bSecure && !bThrow && !bKeyedArms && !bCarryClip ? 1.f : 0.f, bKeyedArms || bCarryClip ? 14.f : 6.f);
	Ease(SecureA, F.bSecure && !bThrow && !bKeyedArms && !bRepClip && !(bCarryClip && !ArmSweepOff()) ? 1.f : 0.f, bCarryClip && !ArmSweepOff() ? 14.f : 9.f);
	// (his part of a two-man capture has its hands where the two men put them: no reach over it. Nor a catch: the capture's
	// own hands meet the ball where the pass plan flew it - Game/PassPlan.h; the catch reach IK that bent them onto it is gone)
	Ease(ReachA, F.bReach && !bKeyedArms && !bRepClip ? 1.f : 0.f, F.bReach && !bKeyedArms && !bRepClip ? 7.f : 10.f);
	Ease(LeanA, F.Lean, 5.f);
	Ease(StanceA, F.bStance ? 1.f : 0.f, 6.f);
	Ease(StanceHandA, bHandDown ? 1.f : 0.f, bHandDown ? 6.f : 12.f);
	// (over a capture that turns its own head - a catch turning upfield, a drop, a throw - the look only nudges it: held on a
	// target that jumps at the catch, the head whipped 400+ deg/s faster than the capture's in 9 % of catch frames; sweep 2)
	Ease(LookA, F.bLook ? (!ArmSweepOff() && bKeyedArms ? 0.35f : 0.85f) : 0.f, 4.f);
	const FTransform& C = MHBody->GetComponentTransform();
	if (F.bReach) ReachSmoothed = ReachSmoothed.IsZero() ? F.ReachWorld : FMath::VInterpTo(ReachSmoothed, F.ReachWorld, Dt, 18.f);
	if (F.bLook) LookSmoothed = LookSmoothed.IsZero() ? F.LookWorld : FMath::VInterpTo(LookSmoothed, F.LookWorld, Dt, 8.f);
	FTagProcInput& P = I->Proc;
	P.ThrowT = F.ThrowT;
	P.CarryAlpha = CarryA;
	P.SecureAlpha = SecureA;
	P.ReachAlpha = ReachA;
	P.ReachTarget = C.InverseTransformPosition(ReachSmoothed);
	static const bool bNoKeepOut = FParse::Param(FCommandLine::Get(), TEXT("TagNoKeepOut"));
	P.KeepOutN = bNoKeepOut ? 0 : KeepOutN;
	P.bDropFromTravel = GetWorld() && GetWorld()->GetTimeSeconds() < DropTravelUntil;
	for (int32 k = 0; k < P.KeepOutN; ++k) P.KeepOut[k] = KeepOut[k];
	P.ReachSpread = F.ReachSpread;
	P.LeanAlpha = LeanA;
	P.StanceAlpha = StanceA;
	P.StanceHandAlpha = StanceHandA;
	P.bStanceBothHands = Player && Player->pos == tag::Pos::DT && AA.Stance4pt && (Player->id % 2);
	P.CarryLeanDeg = AA.bNativeAnim ? 0.f : 7.f;
	P.LookAlpha = LookA;
	P.LookTarget = C.InverseTransformPosition(LookSmoothed);
	Ease(LookUpMax, F.bLookHigh ? 45.f : 20.f, 3.f);
	P.LookUpMaxDeg = LookUpMax;
	P.ArmSlot = ArmSlot;
	P.StyleJitter = StyleJitter;
}

void AAthlete::NoteShownMesh(float ExpectCm)
{
	// (the first call of a frame, before any move: the transform the last evaluated pose was shown at)
	if (!MHBody || ShownMeshFrame == GFrameCounter) return;
	ShownMeshXf = MHBody->GetComponentTransform();
	ShownMeshFrame = GFrameCounter;
	ShownMoveCm = ExpectCm;
}

bool AAthlete::GetBallHold(FVector& OutLoc, FRotator& OutRot) const
{
	if (!GetBallHoldPose(OutLoc, OutRot)) return false;
	// the pose is the last one evaluated, the mesh already where this frame put him: after a re-seat (or any jump well
	// past his drive's own travel) the ball is drawn where that pose was shown, until the new pose comes
	// next frame. (A man running normally keeps the usual read: his pose a frame old, the place current.) -TagNoBallReseat
	static const bool bNoReseat = FParse::Param(FCommandLine::Get(), TEXT("TagNoBallReseat"));
	if (bNoReseat || !MHBody || ShownMeshFrame != GFrameCounter) return true;
	const FTransform Cur = MHBody->GetComponentTransform();
	// (not on a sharp turn alone: 25 Nov, a full game, the falls' quick turns read off the last frame's hand left the ball
	// 30-40 cm off it - ball_off_hand 74 -> 85, the falls 11 -> 15)
	const float Moved = static_cast<float>(FVector::Dist2D(Cur.GetLocation(), ShownMeshXf.GetLocation()));
	if (ReseatFrame != GFrameCounter && Moved < ShownMoveCm + 120.f) return true;
	const FTransform HoldW(OutRot, OutLoc);
	const FTransform Shown = HoldW.GetRelativeTransform(Cur) * ShownMeshXf;
	OutLoc = Shown.GetLocation();
	OutRot = Shown.Rotator();
	return true;
}

bool AAthlete::GetBallHoldPose(FVector& OutLoc, FRotator& OutRot) const
{
	if (!MHBody) return false;
	const FVector HR = MHBody->GetSocketLocation(TEXT("hand_r"));
	const FVector HL = MHBody->GetSocketLocation(TEXT("hand_l"));
	const FVector LR = MHBody->GetSocketLocation(TEXT("lowerarm_r"));
	const FVector Fwd = GetActorForwardVector();
	if (SecureA > 0.5f)
	{
		OutLoc = (HR + HL) * 0.5f + Fwd * 4.f;
		OutRot = GetActorRotation() + FRotator(25, 0, 0);
	}
	else
	{
		// Madden's own ball socket: the pack rig's RightFootball / LeftFootball joints, a fixed 14 cm off the wrist,
		// where the captures put the ball in the hand. Tucked, the carrying hand's joint lies along the inside of the
		// forearm with its Y axis along the arm (probe: Y . forearm 0.92-0.98 on the MG_BC loops). The carrying hand is
		// the one whose socket is nearer the chest. (The ball sat on our own palm point before, 4-5 cm short of the
		// socket and off the palm: from outside it read as fused to the hand, Fred 16 Nov.)
		static const bool bNoSocket = FParse::Param(FCommandLine::Get(), TEXT("TagNoBallSocket"));
		const int32 RS = MHBody->GetBoneIndex(TEXT("RightFootball")), LS = MHBody->GetBoneIndex(TEXT("LeftFootball"));
		if (!bNoSocket && RS != INDEX_NONE && LS != INDEX_NONE && MHBody->GetBoneIndex(TEXT("spine_05")) != INDEX_NONE)
		{
			const FVector Chest = MHBody->GetSocketLocation(TEXT("spine_05"));
			const FTransform TR = MHBody->GetBoneTransform(RS), TL = MHBody->GetBoneTransform(LS);
			// the carrying arm stays tucked while the free one swings: the hands' distances from the chest smoothed over
			// ~0.4 s, the hand latched until the other is clearly the tucked one (a fresh carry starts from this frame)
			const float Side = FVector::Dist(TR.GetLocation(), Chest) - FVector::Dist(TL.GetLocation(), Chest); // > 0: the left nearer
			const uint64 Fr = GFrameCounter;
			if (BallSideFrame + 1 < Fr) { BallSideEma = Side; bBallLeft = Side > 0.f; }
			else if (BallSideFrame != Fr)
			{
				const float Dt = GetWorld() ? FMath::Clamp(GetWorld()->GetDeltaSeconds(), 0.f, 0.1f) : 1.f / 30.f;
				BallSideEma += (Side - BallSideEma) * FMath::Min(1.f, Dt / 0.4f);
				if (bBallLeft ? BallSideEma < -10.f : BallSideEma > 10.f) bBallLeft = !bBallLeft;
			}
			BallSideFrame = Fr;
			// (in the throw the ball is in the throwing hand's grip, fingers on the laces: cocking the arm back put that
			// hand further from the chest, and the latch handed the ball to the other one)
			// (a strip capture's carrying arm, while the ball is punched out of it: the director's ForceBallHand)
			const bool bForced = BallHandForce >= 0 && GetWorld() && GetWorld()->GetTimeSeconds() < BallHandForceUntil;
			const bool bLeft = IsThrowing() ? false : bForced ? BallHandForce == 1 : bBallLeft;
			const FTransform& T = bLeft ? TL : TR;
			const FVector Hand = MHBody->GetSocketLocation(bLeft ? TEXT("hand_l") : TEXT("hand_r"));
			const FVector Elbow = MHBody->GetSocketLocation(bLeft ? TEXT("lowerarm_l") : TEXT("lowerarm_r"));
			FVector Long = T.GetUnitAxis(EAxis::Y);
			if (FVector::DotProduct(Long, Hand - Elbow) < 0.f) Long = -Long; // the nose toward the hand
			OutLoc = T.GetLocation();
			OutRot = FRotationMatrix::MakeFromXZ(Long, T.GetUnitAxis(EAxis::Z)).Rotator();
			return true;
		}
		// in the right hand: the ball sits on the palm, held between the fingers and the thumb (its centre half a ball
		// off the palm, toward the thumb's side), long axis along the forearm (tucked: nose up and forward)
		const FVector Along = (HR - LR).GetSafeNormal();
		if (MHBody->GetBoneIndex(TEXT("middle_01_r")) != INDEX_NONE && MHBody->GetBoneIndex(TEXT("thumb_02_r")) != INDEX_NONE)
		{
			const FVector Mid = MHBody->GetSocketLocation(TEXT("middle_01_r"));
			const FVector Th = MHBody->GetSocketLocation(TEXT("thumb_02_r"));
			const FVector Palm = (HR + Mid) * 0.5f;                       // palm centre, between the wrist and the knuckles
			FVector Up = FVector::CrossProduct(Mid - HR, Th - HR);          // the palm's normal...
			if (FVector::DotProduct(Up, Th - Palm) < 0.f) Up = -Up;         // ...toward the side the thumb curls to
			Up.Normalize();
			OutLoc = Palm + Up * 7.5f + Along * 2.f;
		}
		else OutLoc = HR + Along * 6.f + Fwd * 3.f - GetActorRightVector() * 2.f;
		OutRot = Along.Rotation();
	}
	return true;
}

FString AAthlete::TelemetryAnim() const
{
	if (bRagdoll) return TEXT("ragdoll");
	if (bReplaying) return TEXT("replay");
	if (bFalling) return FString::Printf(TEXT("fall:%s@%.2f"), *GetNameSafe(FallClip), FallT);
	if (bGettingUp) return FString::Printf(TEXT("getup:%s"), *GetNameSafe(CurrentClip));
	// (a planned play on the ball is a timed capture like any one-shot to the measuring tools)
	if (InPlanScene()) return FString::Printf(TEXT("one:%s@%.2f"), *GetNameSafe(SceneClip), PlanClipT);
	if (OneShot && OneShotLeft > 0.f) return FString::Printf(TEXT("one:%s@%.2f"), *GetNameSafe(OneShot), OneShotClipT());
	if (const UTagMotionMatchInstance* M = MatchInstance())
	{
		// the motion matching node also plays plain clips (stances, celebrations, loops): report the clip then
		if (!M->bMatch && CurrentClip) return FString::Printf(TEXT("clip:%s"), *GetNameSafe(CurrentClip));
		return FString::Printf(TEXT("mm:%s"), *GetNameSafe(M->GetMatchedAsset()));
	}
	if (UAnimSingleNodeInstance* I = Body->GetSingleNodeInstance())
		return FString::Printf(TEXT("clip:%s"), *GetNameSafe(I->GetCurrentAsset()));
	return FString::Printf(TEXT("clip:%s"), *GetNameSafe(CurrentClip));
}

FString AAthlete::DebugAnimState() const
{
	const UAnimSingleNodeInstance* I = Body->GetSingleNodeInstance();
	const int32 HI = Body->GetBoneIndex(TEXT("hand_l"));
	const FVector Hand = HI != INDEX_NONE && Body->GetComponentSpaceTransforms().IsValidIndex(HI) ? Body->GetComponentSpaceTransforms()[HI].GetLocation() : FVector::ZeroVector;
	FString Fb;
	if (MHBody)
		if (const UTagRetargetAnimInstance* RI = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance()))
			Fb = FString::Printf(TEXT(" | throw=%.2f carry=%.2f secure=%.2f reach=%.2f@%s lean=%.2f look=%.2f handR=%s"),
				RI->Proc.ThrowT, RI->Proc.CarryAlpha, RI->Proc.SecureAlpha, RI->Proc.ReachAlpha, *RI->Proc.ReachTarget.ToCompactString(),
				RI->Proc.LeanAlpha, RI->Proc.LookAlpha, *MHBody->GetComponentTransform().InverseTransformPosition(MHBody->GetSocketLocation(TEXT("hand_r"))).ToCompactString());
	if (MHBody && MHBody->GetSkeletalMeshAsset() && FAthleteAssets::Get().bHero)
	{
		// model pack body: a spread of bone heights (component space) and the mesh, to check the skinning frame
		Fb += FString::Printf(TEXT(" | hero %s"), *MHBody->GetSkeletalMeshAsset()->GetName());
		{
			const TArray<FTransform>& CS = MHBody->GetComponentSpaceTransforms();
			int32 Hi = 0, Sc = 0, Lo = 0;
			for (int32 i = 1; i < CS.Num(); ++i)
			{
				if (CS[i].GetLocation().Z > CS[Hi].GetLocation().Z) Hi = i;
				if (CS[i].GetLocation().Z < CS[Lo].GetLocation().Z) Lo = i;
				if (CS[i].GetScale3D().GetAbsMax() > CS[Sc].GetScale3D().GetAbsMax() || CS[i].GetScale3D().GetAbsMin() < CS[Sc].GetScale3D().GetAbsMin()) Sc = i;
			}
			if (CS.Num())
				Fb += FString::Printf(TEXT(" top=%s %.0f low=%s %.0f scale=%s %s"), *MHBody->GetBoneName(Hi).ToString(), CS[Hi].GetLocation().Z,
					*MHBody->GetBoneName(Lo).ToString(), CS[Lo].GetLocation().Z, *MHBody->GetBoneName(Sc).ToString(), *CS[Sc].GetScale3D().ToCompactString());
		}
		for (const TCHAR* Bn : {TEXT("root"), TEXT("pelvis"), TEXT("spine_05"), TEXT("thigh_l"), TEXT("calf_l"), TEXT("foot_l"), TEXT("upperarm_l"), TEXT("RM_LeftUpLegTwist1"), TEXT("RM_BackPads"), TEXT("helmetPlacement")})
		{
			const int32 Bi = MHBody->GetBoneIndex(Bn);
			if (Bi != INDEX_NONE && MHBody->GetComponentSpaceTransforms().IsValidIndex(Bi))
			{
				const FTransform& T = MHBody->GetComponentSpaceTransforms()[Bi];
				Fb += FString::Printf(TEXT(" %s=%.0f/%.2f"), Bn, T.GetLocation().Z, T.GetScale3D().GetMax());
			}
		}
		// the hidden source mesh's own heights (what the shown body copies or retargets from)
		Fb += TEXT(" | src");
		for (const TCHAR* Bn : {TEXT("root"), TEXT("pelvis"), TEXT("spine_05"), TEXT("head")})
		{
			const int32 Bi = Body->GetBoneIndex(Bn);
			if (Bi != INDEX_NONE && Body->GetComponentSpaceTransforms().IsValidIndex(Bi))
			{
				const FTransform& T = Body->GetComponentSpaceTransforms()[Bi];
				const FRotator R = T.Rotator();
				Fb += FString::Printf(TEXT(" %s=%.0f(%.0f,%.0f,%.0f)"), Bn, T.GetLocation().Z, R.Pitch, R.Yaw, R.Roll);
			}
		}
	}
	if (const UTagMotionMatchInstance* M = MatchInstance())
		if (bInMatch) Fb += FString::Printf(TEXT(" | mm=%s gait=%d tsm=%.2f at=%.2f cost=%.3f clip=%.0f mul=%.2f"), *GetNameSafe(M->GetMatchedAsset()), MMGait, M->TrajectorySpeedMultiplier,
			M->MatchedTime, M->MatchedCost, M->MatchedClipSpeed, M->SpeedRate);
	return Fb + FString::Printf(TEXT(" anim=%s mode=%d inst=%s asset=%s playing=%d pos=%.2f rate=%.2f hand_l=%s ticking=%d vis=%d"),
		*CurrentAnim, static_cast<int32>(Body->GetAnimationMode()), Body->GetAnimInstance() ? *Body->GetAnimInstance()->GetClass()->GetName() : TEXT("none"),
		I && I->GetAnimationAsset() ? *I->GetAnimationAsset()->GetName() : TEXT("none"), I ? I->IsPlaying() : -1, I ? I->GetCurrentTime() : -1.f,
		I ? I->GetPlayRate() : -1.f, *Hand.ToString(), Body->IsComponentTickEnabled(), Body->IsVisible());
}

void AAthlete::SetSelected(bool bSel)
{
	if (Ring->GetVisibleFlag() == bSel) return; // (asked every frame)
	Ring->SetVisibility(bSel);
}

void AAthlete::SetLabel(const FString& Text)
{
	// (asked every frame, nearly always for the same empty label: SetText marks the render state dirty whatever it is given)
	if (bLabelKnown && LabelShown.Equals(Text, ESearchCase::CaseSensitive)) return;
	bLabelKnown = true;
	LabelShown = Text;
	Label->SetVisibility(!Text.IsEmpty());
	Label->SetText(FText::FromString(Text));
}

int32 AAthlete::BodySpheres(FVector4f* Out) const
{
	USkeletalMeshComponent* M = Visible();
	if (!M) return 0;
	int32 N = 0;
	auto Add = [&](const TCHAR* Bone, const FVector& Off, float R)
	{
		if (M->GetBoneIndex(Bone) == INDEX_NONE) return;
		const FVector W = M->GetBoneTransform(M->GetBoneIndex(Bone)).TransformPosition(Off);
		Out[N++] = FVector4f(static_cast<float>(W.X), static_cast<float>(W.Y), static_cast<float>(W.Z), R);
	};
	Add(TEXT("head"), FVector::ZeroVector, 15.f);   // the helmet
	Add(TEXT("spine_04"), FVector::ZeroVector, 19.f); // the pads
	Add(TEXT("pelvis"), FVector::ZeroVector, 16.f);
	return N;
}

bool AAthlete::Hands(FVector& L, FVector& R) const
{
	USkeletalMeshComponent* M = Visible();
	if (!M || M->GetBoneIndex(TEXT("hand_l")) == INDEX_NONE || M->GetBoneIndex(TEXT("hand_r")) == INDEX_NONE) return false;
	L = M->GetBoneLocation(TEXT("hand_l"));
	R = M->GetBoneLocation(TEXT("hand_r"));
	return true;
}

bool AAthlete::BonePair(const TCHAR* Ln, const TCHAR* Rn, FVector& L, FVector& R) const
{
	USkeletalMeshComponent* M = Visible();
	if (!M || M->GetBoneIndex(Ln) == INDEX_NONE || M->GetBoneIndex(Rn) == INDEX_NONE) return false;
	L = M->GetBoneLocation(Ln);
	R = M->GetBoneLocation(Rn);
	return true;
}

bool AAthlete::Feet(FVector& L, FVector& R) const
{
	USkeletalMeshComponent* M = Visible();
	if (!M || M->GetBoneIndex(TEXT("foot_l")) == INDEX_NONE || M->GetBoneIndex(TEXT("foot_r")) == INDEX_NONE) return false;
	L = M->GetBoneLocation(TEXT("foot_l"));
	R = M->GetBoneLocation(TEXT("foot_r"));
	return true;
}

float AAthlete::PelvisZ() const
{
	USkeletalMeshComponent* M = Visible();
	return M && M->GetBoneIndex(TEXT("pelvis")) != INDEX_NONE ? static_cast<float>(M->GetBoneLocation(TEXT("pelvis")).Z) : 95.f;
}

bool AAthlete::BodyOnTurf() const
{
	if (!MHBody || MHBody->GetBoneIndex(TEXT("pelvis")) == INDEX_NONE || MHBody->GetBoneIndex(TEXT("head")) == INDEX_NONE) return false;
	const double Ground = GetActorLocation().Z;
	// (the head too: a receiver on all fours after a dive had his hips at 60-70 cm and was stood up into a sprint in four
	// frames - the review's B1, seed 23 c002)
	return MHBody->GetSocketLocation(TEXT("pelvis")).Z - Ground < 58.0 || MHBody->GetSocketLocation(TEXT("head")).Z - Ground < 70.0;
}

FVector AAthlete::PelvisAt() const
{
	USkeletalMeshComponent* M = Visible();
	return M && M->GetBoneIndex(TEXT("pelvis")) != INDEX_NONE ? M->GetBoneLocation(TEXT("pelvis")) : GetActorLocation();
}

FVector AAthlete::MarkerFeet() const
{
	const FVector At = GetActorLocation();
	if (MarkerFrame != GFrameCounter)
	{
		const FVector P = PelvisAt();
		const FVector Off(P.X - At.X, P.Y - At.Y, 0.f);
		// the offset is smoothed, not the position: the ring keeps up with a sprinter and only the hip sway is filtered
		const float Dt = FMath::Min(GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.016f, 0.1f);
		MarkerOffSm = MarkerFrame + 2 < GFrameCounter ? Off : FMath::Lerp(MarkerOffSm, Off, 1.f - FMath::Exp(-10.f * Dt));
		MarkerFrame = GFrameCounter;
	}
	return FVector(At.X + MarkerOffSm.X, At.Y + MarkerOffSm.Y, 3.f);
}

void AAthlete::BreakFree()
{
	if (!bFalling) return;
	bFalling = false;
	bGettingUp = false;
	FallHoldLeft = 0.f;
	TackledLeft = 0.f;
	// he goes on from where the capture had him: the gap to the sim's spot is eased off as after any capture
	VisOffset = (GetActorLocation() - LastSimLoc).GetClampedToMaxSize2D(300.f);
	VisOffset.Z = 0.f;
	// crossfade out of the fall pose shown now: with CurrentClip cleared the stumble (or the run) that follows started
	// without a blend, the body snapped from the paired capture's lean to the stumble's first frame (a foot 119 cm in one
	// frame, to11 c129)
	if (MHBody)
		if (UTagRetargetAnimInstance* R = Cast<UTagRetargetAnimInstance>(MHBody->GetAnimInstance())) ++R->Proc.ClipSerial;
	CurrentClip = nullptr;
	CurrentAnim.Reset();
}
