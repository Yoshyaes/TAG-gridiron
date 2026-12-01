// -TagPadPlayTest: the new in-game pad controls pressed into the player controller, the way a pad presses them, in a user
// game (the play calls are made for the user, a run on offense and Cover 3 on defense). Each check reads what the sim or
// the director did with the press: R1 with the ball covers it up, R1 on defense goes for the strip, L2 held strafes,
// CROSS held after the whistle hurries up (no call screen: the last play again), TRIANGLE held spikes it, VIEW tapped
// keeps the camera and VIEW held changes it. Before all that, on the first runs, the move buffer: a second move pressed
// before the sim allows it still comes within 150 ms. And TRIANGLE for a pass in the air, by the user's receiver and by his
// defender: the sim re-commits the play and the pass plan plans it as a human's. PASS / FAIL lines, "TAG padplaytest done",
// then the game exits.
#include "Game/MatchDirector.h"
#include "Game/PassPlan.h"

#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/InputDeviceSubsystem.h"
#include "Sim/PlaySim.h"
#include "UI/GridironOverlay.h"

void AMatchDirector::PadKey(const FKey& Key, bool bDown)
{
	APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
	FViewport* VP = GEngine && GEngine->GameViewport ? GEngine->GameViewport->Viewport : nullptr;
	if (PC) PC->InputKey(FInputKeyEventArgs(VP, IPlatformInputDeviceMapper::Get().GetDefaultInputDevice(), Key, bDown ? IE_Pressed : IE_Released, 1.f, true, FPlatformTime::Cycles64()));
}

void AMatchDirector::TickPadPlayTest(float Dt)
{
	if (!bPadPlayTest || !Game || PadPlay.Step == 99) return;
	FPadPlay& T = PadPlay;
	T.Clock += Dt;
	auto Check = [&](bool bOk, const TCHAR* What)
	{
		(bOk ? T.Pass : T.Fail)++;
		UE_LOG(LogTemp, Display, TEXT("TAG padplaytest %s: %s"), bOk ? TEXT("PASS") : TEXT("FAIL"), What);
	};
	auto Done = [&]()
	{
		UE_LOG(LogTemp, Display, TEXT("TAG padplaytest done: %d pass, %d fail"), T.Pass, T.Fail);
		FPlatformMisc::RequestExit(false);
	};
	if (T.Clock > 600.f) { Check(false, TEXT("the test ran out of time")); Done(); T.Clock = -1e9f; return; }
	tag::PlaySim* S = Sim.get();
	if (!S || !S->isLive()) { if (PadPlay.Step == 0 && PadPlay.HoldT > 0.f) { PadKey(EKeys::Gamepad_RightShoulder, false); PadPlay.HoldT = 0.f; } }
	// a tackler on him: a defender within 1.5 yd of the carrier (closing at 8 yd/s the next 0.15 s may wrap him up, and then no move comes)
	auto TackleNear = [S](const tag::Ent* U)
	{
		if (!S || !U) return false;
		for (const tag::Ent* E : S->ents)
			if (E->side != U->side && E->state != tag::EntState::Down && tag::dist(E->pos, U->pos) < 1.5) return true;
		return false;
	};
	// the snap: CROSS once the men are set (the user's offense), once a play. (It was once until the next snap: a press
	// that drew a pre-snap flag - a false start on the cadence - never went live, so the replayed down was never snapped
	// and the user's offense took a delay of game every 40 s until the gate's timeout: padplay 2026-11-24 13:23.)
	if (S && S->serial != T.SnapSerial)
	{
		T.SnapSerial = S->serial;
		T.bSnapSent = false;
	}
	if (State == EMatchState::Presnap && UserOff() && S && !S->walking() && PresnapClock > 1.2f && !T.bSnapSent)
	{
		T.bSnapSent = true;
		PadKey(EKeys::Gamepad_FaceButton_Bottom, true);
		T.ReleaseCross = 0.08f;
	}
	if (T.ReleaseCross > 0.f && (T.ReleaseCross -= Dt) <= 0.f) PadKey(EKeys::Gamepad_FaceButton_Bottom, false);
	if (State == EMatchState::Live) T.bSnapSent = false;

	// first of all, on the user's first snap: a false start drawn by his own snap press (the flag held back until the press,
	// PreFlagAt), and then the down played again - the next snap has to come (that one never did, above)
	if (T.FlagStage == 0 && State == EMatchState::Presnap && UserOff() && S && !PendingPreFlag && Game->phase == tag::GamePhase::Scrimmage)
	{
		tag::Penalty Pen;
		Pen.name = "False Start";
		Pen.on = tag::Side::Off;
		Pen.yards = 5;
		Pen.spot = tag::PenaltySpot::Los;
		Pen.replayDown = true;
		PendingPreFlag = Pen;
		PreFlagAt = 1e9f; // (only his press draws it)
		T.FlagStage = 1;
		UE_LOG(LogTemp, Display, TEXT("TAG padplaytest: a false start set to come on the user's snap press"));
	}
	else if (T.FlagStage == 1 && State != EMatchState::Presnap)
	{
		if (State == EMatchState::Live)
		{
			Check(false, TEXT("the user's snap press did not draw the false start set for it"));
			T.FlagStage = 3;
		}
		else
		{
			T.FlagStage = 2;
			T.FlagT = 0.f;
		}
	}
	else if (T.FlagStage == 2)
	{
		T.FlagT += Dt;
		if (State == EMatchState::Live)
		{
			Check(true, *FString::Printf(TEXT("after a false start on the user's own snap press the down is snapped again (%.1f s later)"), T.FlagT));
			T.FlagStage = 3;
		}
		else if (T.FlagT > 30.f)
		{
			Check(false, TEXT("after a false start on the user's own snap press the down was never snapped again (30 s)"));
			T.FlagStage = 3;
		}
	}
	if (T.FlagStage == 1 || T.FlagStage == 2) return; // (nothing else until it is settled)

	// TRIANGLE for the ball in the air (UserInput::playBall), first on the user's offense - Spread Verts, the quarterback the
	// CPU's from the snap (the user goes to his center), the user put on the man the pass is for once it is thrown - and on
	// his defense, on the defender the sim plays the ball with. Two checks a side:
	//  - the press is wired: pressed before the sim's freeze by a man in the sim's roll for the ball, it reaches the sim
	//    (Ent::ballPressT) and the pass is committed again (Ball::fcCommits) - the first such press passes it; any such press
	//    that does not is a FAIL at once (so TRIANGLE not wired to playBall fails);
	//  - the play is planned as a human's: when the play is then his man's, the pass plan plans it as a human's
	//    (FPassPlan::UserPlans, Game/PassPlan.h).
	// Passes keep coming until the side is settled or the test's clock reaches kBallBudget s; then a side with no press at
	// all is a FAIL (nothing proved the button), one whose presses all reached the sim but whose play never became his is
	// logged, not failed - who plays the ball is the sim's roll, not the button's.
	// Who is pressed with on defense: the man the sim already has playing it (fcBy on a breakup or interception), else the
	// man contesting the catch (fcContBy) - only those are in the sim's catch roll (the first defender within reach at the
	// ball, or the nearest one within the contest radius); a pass with neither, an open receiver, is passed over. (The gate
	// of 2026-11-30 04:07 pressed with fcDefBy - #50, #72, #50 - men never in the roll: each press re-committed the pass, the
	// play stayed the receiver's or went to the defender who was, and the fixed three tries ran out.) The press is worth
	// Tune::userPlayBall on his odds - half a logit; for the test's own presses it is made decisive and put back when the
	// press's play is over: the press is what is tested, not the odds.
	constexpr float kBallBudget = 470.f;
	static double GPressWas = -1.0;
	static bool GWired[2] = {false, false};
	static int32 GPresses[2] = {0, 0};
	if (S && State == EMatchState::Live && Game->phase == tag::GamePhase::Scrimmage && !S->cfg.kick && (UserOff() || UserDef()))
	{
		const int32 Si = UserOff() ? 0 : 1;
		const TCHAR* SideName = Si == 0 ? TEXT("receiver") : TEXT("defender");
		const tag::Side Mine = Si == 0 ? tag::Side::Off : tag::Side::Def;
		int32& Stg = T.BallStage[Si];
		const tag::Ball& B = S->ball;
		FPassPlan& PP = FPassPlan::Of(this);
		if (Stg == 0 && Si == 0 && S->user == S->qb && S->t > 0.15 && B.mode == tag::BallMode::Held && B.holder == S->qb &&
			S->cfg.offPlay && S->cfg.offPlay->type == tag::PlayType::Pass)
			for (tag::Ent* E : S->ents)
				if (E->side == tag::Side::Off && E->p && E->p->pos == tag::Pos::C) { S->setSlotEnt(0, E); break; }
		if (Stg == 0 && T.BallSerial != S->serial && B.mode == tag::BallMode::Air && B.thrower && B.thrower == S->qb && !B.away)
		{
			T.BallSerial = S->serial;
			// the man in the sim's roll for this ball on the user's side, if any
			tag::Ent* Pick = B.fcBy && B.fcBy->side == Mine ? B.fcBy : Si == 0 ? B.target : B.fcContBy;
			const TCHAR* Skip = !(B.fcFate >= 1 && B.fcFate <= 4) ? TEXT("nobody plays it")
				: S->t >= B.fcFreezeT - 0.1 ? TEXT("already past its freeze")
				: !Pick ? TEXT("no defender in the roll for it (an open receiver)")
				: Pick->state == tag::EntState::Down ? TEXT("his man is down") : nullptr;
			if (Skip)
			{
				++T.BallSkips[Si];
				UE_LOG(LogTemp, Display, TEXT("TAG padplaytest: a pass the %s cannot press for (fate %d, %.2f s to the freeze): %s; the next"), SideName, B.fcFate,
					B.fcFreezeT - S->t, Skip);
			}
			else if (S->setSlotEnt(0, Pick))
			{
				T.BallWho = Pick;
				T.BallPlans0 = PP.UserPlans();
				T.BallCommits0 = B.fcCommits;
				T.BallT = 0.f;
				PadKey(EKeys::Gamepad_FaceButton_Top, true);
				if (GPressWas < 0.0) GPressWas = tag::tune().userPlayBall;
				tag::tune().userPlayBall = 8.0;
				Stg = 1;
				UE_LOG(LogTemp, Display, TEXT("TAG padplaytest: TRIANGLE for the ball, the user on #%d (%s, %s), %.2f s before the freeze"), Pick->p ? Pick->p->number : -1, SideName,
					Pick == B.fcBy ? TEXT("the man playing it") : Si == 0 ? TEXT("the target") : TEXT("the man contesting it"), B.fcFreezeT - S->t);
			}
		}
		else if (Stg == 1 && (T.BallT += Dt) > 0.1f)
		{
			PadKey(EKeys::Gamepad_FaceButton_Top, false);
			Stg = 2;
		}
	}
	for (int32 Si = 0; Si < 2; ++Si)
	{
		int32& Stg = T.BallStage[Si];
		if (Stg >= 9 || !S) continue;
		const TCHAR* SideName = Si == 0 ? TEXT("receiver") : TEXT("defender");
		if (Stg == 1 || Stg == 2)
		{
			// (the press's play over - the ball out of the air, or the down ended or replayed: what the sim and the plan made of it)
			const bool bOver = S->serial != T.BallSerial || !S->isLive() || S->ball.mode != tag::BallMode::Air;
			if (!bOver) continue;
			if (Stg == 1) PadKey(EKeys::Gamepad_FaceButton_Top, false);
			if (GPressWas >= 0.0) { tag::tune().userPlayBall = GPressWas; GPressWas = -1.0; }
			const tag::Ball& B = S->ball;
			const bool bSame = S->serial == T.BallSerial;
			const bool bPressed = bSame && T.BallWho && T.BallWho->ballPressT > 0.0;
			const bool bRecommit = bSame && B.fcCommits > T.BallCommits0;
			const bool bHis = bSame && B.fcBy == T.BallWho;
			const int32 Plans = FPassPlan::Of(this).UserPlans() - T.BallPlans0;
			Stg = 0;
			if (!bSame)
			{
				UE_LOG(LogTemp, Display, TEXT("TAG padplaytest: the %s's press for the ball lost its play; again on the next pass"), SideName);
				continue;
			}
			++GPresses[Si];
			if (!bPressed || !bRecommit)
			{
				// (a qualifying press - before the freeze, by a man in the sim's roll - that did not reach the sim)
				Check(false, *FString::Printf(TEXT("TRIANGLE with the pass in the air never reached the sim for the user's %s (ballPressT %s, %d re-commits)"),
					SideName, bPressed ? TEXT("set") : TEXT("not set"), B.fcCommits - T.BallCommits0));
				Stg = 9;
				continue;
			}
			if (!GWired[Si])
			{
				GWired[Si] = true;
				Check(true, *FString::Printf(TEXT("TRIANGLE with the pass in the air presses for the ball (Ent::ballPressT) and re-commits it (the user's %s, %d re-commits)"),
					SideName, B.fcCommits - T.BallCommits0));
			}
			if (bHis)
			{
				Check(Plans > 0, *FString::Printf(TEXT("the user's %s's play on the ball (%s) is the pass plan's, planned as a human's (%d user plans)"),
					SideName, UTF8_TO_TCHAR(tag::catchClassName(B.fcClass)), Plans));
				Stg = 9;
			}
			else
			{
				const int32 ByNum = B.fcBy && B.fcBy->p ? B.fcBy->p->number : -1;
				UE_LOG(LogTemp, Display, TEXT("TAG padplaytest: the user's %s pressed for the ball (%d re-commits); the sim's roll gave the play to #%d (fate %d); again on the next pass"),
					SideName, B.fcCommits - T.BallCommits0, ByNum, B.fcFate);
			}
		}
		if (Stg == 0 && T.Clock > kBallBudget)
		{
			// (the budget's end, between presses)
			if (!GPresses[Si])
				Check(false, *FString::Printf(TEXT("TRIANGLE for the ball: no pass the user's %s could press for in %.0f s (%d passed over)"), SideName, kBallBudget, T.BallSkips[Si]));
			else
				UE_LOG(LogTemp, Display, TEXT("TAG padplaytest: the user's %s pressed for %d passes, each reached the sim; the sim's roll never gave him the play, so the plan as a human's went unchecked on this side"),
					SideName, GPresses[Si]);
			Stg = 9;
		}
	}

	// first, on the first runs: the move buffer (Game/TagMoveBuffer.h). F (truck) once he has the ball, then G (stiff arm)
	// pressed 0.47-0.55 s into the truck - before the 0.6 s the sim wants between a carrier's moves (PlaySim::startMove),
	// so it is refused when pressed - must still come, from the buffer, within its 150 ms. -TagNoMoveBuffer: it fails.
	// Only a qualifying run counts: the truck pressed in space - the sim's 0.6 s after his catch or handoff gone by
	// (PlaySim::startMove refuses a carrier's move before it), no tackle meeting open on him (Sim/Tackle.cpp commits a human's
	// meeting up to 0.7 s out) freezing within 0.8 s and no tackler within 1.5 yd - and the stiff arm pressed in its window on a carrier still free
	// (no meeting past or within 0.25 s of its freeze, where startMove refuses every move). A run a tackle ends first is no
	// verdict on the buffer and is tried again, up to kBufRuns runs; the check fails when a qualifying press is not played
	// from the buffer (or no run in kBufRuns qualified). (It took the truck on the first frame with the ball - inside the
	// handoff's 0.6 s, refused - and counted every run a committed tackle ended: 4 of 4 in the 1 Dec 06:29 quick gate.)
	static struct FBufTest { int32 Stage = 0, Tries = 0; float T = 0.f; double PressAnimT = 0.0; unsigned long long Serial = 0, Seen = 0; } BT;
	constexpr int32 kBufRuns = 16;
	constexpr float kBufClock = 300.f;
	if (T.Step == 0 && BT.Stage < 9)
	{
		tag::Ent* U = S ? S->user : nullptr;
		const bool bRun = State == EMatchState::Live && S && UserOff() && U && U->hasBall && U != S->qb && S->ball.mode == tag::BallMode::Held &&
			U->state != tag::EntState::Down && !U->protecting;
		// (a meeting open on him, and how soon it freezes: s; huge when none)
		auto MeetFreezeIn = [S](const tag::Ent* E)
		{
			double In = 1e9;
			if (S && E)
				for (const tag::PlaySim::TackleCommit& K : S->tks)
					if (K.tkFate != 0 && !K.tkDone && (K.tkCar == E || K.tkBy == E || K.tkAssist == E)) In = FMath::Min(In, K.tkFreezeT - S->t);
			return In;
		};
		auto Again = [&](const TCHAR* Why)
		{
			PadKey(EKeys::F, false);
			PadKey(EKeys::G, false);
			UE_LOG(LogTemp, Display, TEXT("TAG padplaytest: the move buffer's run did not qualify at stage %d (%s), again on the next run"), BT.Stage, Why);
			BT.Stage = 0;
			if (++BT.Tries >= kBufRuns) { Check(false, *FString::Printf(TEXT("the move buffer: no run in %d qualified for the check (a truck in space, a free carrier at the second press)"), kBufRuns)); BT.Stage = 9; }
		};
		// (and a clock: the move buffer may not hold the rest of the test - past kBufClock s it gives up, failing, and the
		// checks after it still run)
		if (BT.Stage < 9 && T.Clock > kBufClock)
		{
			PadKey(EKeys::F, false);
			PadKey(EKeys::G, false);
			Check(false, *FString::Printf(TEXT("the move buffer: no run qualified for the check in %.0f s of the test (%d runs)"), kBufClock, BT.Tries));
			BT.Stage = 9;
		}
		else if (BT.Stage == 0 && BT.Seen != 0 && (!bRun || S->serial != BT.Seen))
		{
			// (a run that never gave the truck a moment in space: counted, so a game of crowded runs ends the check)
			BT.Seen = 0;
			Again(TEXT("no moment in space for the first press"));
		}
		else if (BT.Stage > 0 && (!bRun || S->serial != BT.Serial))
		{
			// the run ended before the check could finish (a tackle, a pile): again on the next one
			Again(TEXT("the run ended"));
		}
		else if (bRun)
		{
			BT.T += Dt;
			switch (BT.Stage)
			{
			case 0:
				// (in space, and past the sim's own gap after his catch / handoff: else the truck is refused and proves nothing)
				BT.Seen = S->serial;
				// (a meeting may be open - a human's is committed up to 0.7 s out and a move before its freeze commits it again -
				// as long as its freeze is more than 0.8 s off: the truck's 0.5 s, the buffer's 150 ms and a margin. With no meeting
				// open and no defender within 3 yd asked for, 12 of 13 runs never qualified and the test ran out of time, 1 Dec 07:29)
				if (U->animT > 0.65 && MeetFreezeIn(U) > 0.8 && !TackleNear(U) && !S->inWrap(U) && !U->engaged && U->stun <= 0)
				{
					PadKey(EKeys::F, true);
					BT.Serial = S->serial;
					BT.Seen = 0;
					BT.T = 0.f;
					BT.Stage = 1;
				}
				break;
			case 1: PadKey(EKeys::F, false); BT.Stage = 2; break;
			case 2: // the truck on: wait for the window
				// (a carrier a tackle has wrapped up - or about to: a tackler within 1.5 yd - gets no move from the sim at all,
				// PlaySim::startMove; a press then is rightly refused and proves nothing about the buffer. Seed 7's first run
				// was wrapped 0.23 s into the truck and the check failed, 26 Nov overnight: wait for a free carrier instead)
				if (S->inWrap(U) || U->engaged || U->stun > 0) { Again(TEXT("wrapped or engaged in the truck")); break; }
				if (U->move == tag::Move::Truck && U->animT >= 0.47 && U->animT <= 0.55)
				{
					// (the second press only on a carrier still free through the buffer's 150 ms and the 0.6 s gap: no tackler
					// within 1.5 yd, no meeting frozen or about to be)
					if (TackleNear(U) || MeetFreezeIn(U) < 0.25) { Again(TEXT("a tackle on him at the second press")); break; }
					BT.PressAnimT = U->animT;
					PadKey(EKeys::G, true);
					BT.T = 0.f;
					BT.Stage = 3;
				}
				else if (BT.T > 1.5f) Again(TEXT("no truck came, or its window went by")); // (press again)
				break;
			case 3: PadKey(EKeys::G, false); BT.Stage = 4; break;
			case 4:
				if (U->move != tag::Move::StiffArm && (S->inWrap(U) || U->engaged || U->stun > 0 || MeetFreezeIn(U) <= 0.0))
				{
					// (wrapped up, or his meeting frozen, inside the buffer's 150 ms: the sim refuses any move then, rightly - not
					// a lost press)
					Again(TEXT("wrapped up or his tackle frozen before the buffered stiff arm could come"));
				}
				else if (U->move == tag::Move::StiffArm)
				{
					Check(true, *FString::Printf(TEXT("a stiff arm pressed %.2f s into the truck (refused before 0.60) came from the move buffer %.0f ms later"), BT.PressAnimT, BT.T * 1000.f));
					BT.Stage = 9;
				}
				else if (BT.T > 0.35f)
				{
					Check(false, *FString::Printf(TEXT("a stiff arm pressed %.2f s into the truck never came (the move buffer: -TagNoMoveBuffer?)"), BT.PressAnimT));
					BT.Stage = 9;
				}
				break;
			default: break;
			}
		}
		if (BT.Stage < 9) return; // (the cover-up check waits: R1 held is no moves)
	}

	switch (T.Step)
	{
	case 0: // R1 with the ball: the carrier covers up
		if (State == EMatchState::Live && S && UserOff() && S->user && S->user->hasBall && S->user != S->qb)
		{
			// (a carrier wrapped up or down takes no stick input from the sim: hold R1 on a free carrier, and if a tackle takes
			// him during the hold, let go and try again on the next run - seed 7's rerun was wrapped mid-hold, 26 Nov)
			// (nor one the sim has in a committed tackle meeting (PlaySim::tks, Sim/Tackle.cpp): the meeting drives him from its
			// commit - without stick input, or past its freeze - and PlaySim::applyUser, where R1 sets Ent::protecting, is not
			// run for him; one fast padplay run in three held R1 over a commit and failed)
			bool bMet = false;
			for (const tag::PlaySim::TackleCommit& K : S->tks)
				bMet |= K.tkFate != 0 && !K.tkDone && (K.tkCar == S->user || K.tkBy == S->user || K.tkAssist == S->user);
			if (S->inWrap(S->user) || S->user->state == tag::EntState::Down || bMet)
			{
				if (T.HoldT > 0.f) { PadKey(EKeys::Gamepad_RightShoulder, false); T.HoldT = 0.f; }
				break;
			}
			if (T.HoldT == 0.f) PadKey(EKeys::Gamepad_RightShoulder, true);
			if ((T.HoldT += Dt) > 0.3f)
			{
				Check(S->user->protecting, TEXT("R1 held with the ball covers it up (Ent::protecting)"));
				PadKey(EKeys::Gamepad_RightShoulder, false);
				T.HoldT = 0.f;
				T.Step = 1;
			}
		}
		break;
	case 1: // CROSS held after the whistle: the hurry-up
		// (not after a fourth down: one short of the line is the other side's ball, and no tempo of ours comes next)
		if (State == EMatchState::Post && UserOff() && S && !S->isReturn() && S->result && !S->result->td && !S->result->turnover && Game->phase == tag::GamePhase::Scrimmage && Game->down < 4)
		{
			if (T.HoldT == 0.f) PadKey(EKeys::Gamepad_FaceButton_Bottom, true);
			if ((T.HoldT += Dt) > 0.5f)
			{
				Check(bHurryNext, TEXT("CROSS held after the whistle asks for the hurry-up"));
				PadKey(EKeys::Gamepad_FaceButton_Bottom, false);
				T.HoldT = 0.f;
				T.Step = 2;
			}
		}
		break;
	case 2: // ... and the next snap comes up with no call screen, the same play
		if (State == EMatchState::Presnap && S)
		{
			Check(!Overlay->HasModal() && S->cfg.offPlay == LastUserPlay, TEXT("the hurry-up goes to the line with the last play, no call screen"));
			T.Step = 3;
		}
		break;
	case 3: // TRIANGLE held after the whistle: the spike
		// (not after a kick return: the director takes no tempo there)
		if (State == EMatchState::Post && UserOff() && S && !S->isReturn() && S->result && !S->result->td && !S->result->turnover && Game->phase == tag::GamePhase::Scrimmage && Game->down < 4)
		{
			if (T.HoldT == 0.f) PadKey(EKeys::Gamepad_FaceButton_Top, true);
			if ((T.HoldT += Dt) > 0.5f)
			{
				Check(bSpikeNext, TEXT("TRIANGLE held after the whistle asks for the spike"));
				PadKey(EKeys::Gamepad_FaceButton_Top, false);
				T.HoldT = 0.f;
				T.Step = 4;
			}
		}
		break;
	case 4:
		if (State == EMatchState::Presnap && S)
		{
			Check(S->cfg.offPlay && S->cfg.offPlay->type == tag::PlayType::Spike, TEXT("the spike is the next play"));
			T.Step = 5;
		}
		break;
	case 5: // VIEW tapped: the camera stays
		if (State == EMatchState::Presnap || State == EMatchState::Live || State == EMatchState::Post)
		{
			if (T.HoldT == 0.f) { T.CamWas = static_cast<int32>(CamMode); PadKey(EKeys::Gamepad_Special_Left, true); }
			if ((T.HoldT += Dt) > 0.1f)
			{
				PadKey(EKeys::Gamepad_Special_Left, false);
				T.HoldT = 0.f;
				T.Wait = 0.3f;
				T.Step = 6;
			}
		}
		break;
	case 6:
		if ((T.Wait -= Dt) <= 0.f)
		{
			Check(static_cast<int32>(CamMode) == T.CamWas, TEXT("VIEW tapped keeps the camera"));
			T.Step = 7;
		}
		break;
	case 7: // VIEW held: the camera changes
		if (T.HoldT == 0.f) { T.CamWas = static_cast<int32>(CamMode); PadKey(EKeys::Gamepad_Special_Left, true); }
		if ((T.HoldT += Dt) > 0.7f)
		{
			PadKey(EKeys::Gamepad_Special_Left, false);
			Check(static_cast<int32>(CamMode) != T.CamWas, TEXT("VIEW held half a second changes the camera"));
			CamMode = static_cast<ECamMode>(T.CamWas); // (back to the camera the test started on)
			T.HoldT = 0.f;
			T.Step = 8;
			UserTeam = tag::other(Game->poss); // the user goes over to the defense for the next snap
		}
		break;
	case 8: // on defense: R1 goes for the strip
		// (a scrimmage down's defense: the side switched to punted on the next snap, the user then had the ball for a
		// 15-play drive, and the two checks landed on his kickoff's cover men, who do not strafe - gate 2026-11-25 16:17)
		if (State == EMatchState::Presnap && UserOff() && Game->phase == tag::GamePhase::Scrimmage) UserTeam = tag::other(Game->poss);
		// (and not a field goal's or a kick's: the place kick play drives both units (Sim/PlaceKick.cpp, PlaySim::thinkPlace)
		// and the sim reads no stick for them - the strip is taken before that, the L2 strafe is not, and the quick gate of
		// 1 Dec 04:48 failed "L2 held on defense strafes" on the field goal block unit)
		if (State == EMatchState::Live && S && UserDef() && S->user && S->t > 0.5 && Game->phase == tag::GamePhase::Scrimmage && S->user->side == tag::Side::Def &&
			!S->cfg.place && !S->cfg.kick)
		{
			if (T.HoldT == 0.f) PadKey(EKeys::Gamepad_RightShoulder, true);
			if ((T.HoldT += Dt) > 0.1f)
			{
				PadKey(EKeys::Gamepad_RightShoulder, false);
				Check(S->user->stripT > 0.0, TEXT("R1 on defense goes for the ball (Ent::stripT)"));
				T.HoldT = 0.f;
				T.Step = 9;
			}
		}
		break;
	case 9: // L2 held: the strafe
		if (State == EMatchState::Live && S && UserDef() && S->user)
		{
			// (a defender the sim has in a committed tackle meeting runs the meeting's plan, not the stick - PlaySim::applyUser,
			// where L2 sets Ent::strafing, is not run for him: let go and hold it again once he is free, as the R1 cover-up does)
			bool bMet = false;
			for (const tag::PlaySim::TackleCommit& K : S->tks)
				bMet |= K.tkFate != 0 && !K.tkDone && (K.tkBy == S->user || K.tkAssist == S->user || K.tkCar == S->user);
			if (bMet || S->inWrap(S->user))
			{
				if (T.HoldT > 0.f) { PadKey(EKeys::Gamepad_LeftTrigger, false); T.HoldT = 0.f; }
				T.Wait = 1.f; // (step 9's: held off by a meeting this play - the play ending is no failure then, see below)
				break;
			}
			if (T.HoldT == 0.f) PadKey(EKeys::Gamepad_LeftTrigger, true);
			if ((T.HoldT += Dt) > 0.3f)
			{
				Check(S->user->strafing, TEXT("L2 held on defense strafes (Ent::strafing)"));
				PadKey(EKeys::Gamepad_LeftTrigger, false);
				T.HoldT = 0.f;
				T.Step = 10;
			}
		}
		else if (State != EMatchState::Live && T.Step == 9 && S && !S->isLive() && S->result)
		{
			// (a meeting had him to the whistle: the strip and the strafe again on the next defensive play)
			if (T.Wait > 0.f) { T.Wait = 0.f; T.Step = 8; UE_LOG(LogTemp, Display, TEXT("TAG padplaytest: the defender was in a tackle meeting to the whistle; R1 and L2 again on the next play")); }
			else { Check(false, TEXT("the play ended before L2 was held")); T.Step = 10; }
		}
		break;
	default:
		if (T.BallStage[0] == 0)
		{
			// (the user's offense is over: a receiver whose presses reached the sim but whose play the roll never made his is
			// logged, as at the budget's end; no press at all fails)
			if (!GPresses[0]) Check(false, TEXT("TRIANGLE for the ball: the user's offense was done before its receiver could press for a pass"));
			else UE_LOG(LogTemp, Display, TEXT("TAG padplaytest: the user's receiver pressed for %d passes, each reached the sim; the play was never his"), GPresses[0]);
			T.BallStage[0] = 9;
		}
		// (the defender's TRIANGLE for the ball still to come: more of the CPU's passes against his defense)
		if (T.BallStage[1] < 9)
		{
			if (State == EMatchState::Presnap && UserOff() && Game->phase == tag::GamePhase::Scrimmage) UserTeam = tag::other(Game->poss);
			break;
		}
		Done();
		T.Step = 99;
		T.Clock = -1e9f;
		break;
	}
}
