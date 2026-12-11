#include "Game/PlayArtStrokes.h"

#include "Sim/Game.h"
#include "Sim/PlaySim.h"
#include "Sim/Playbook.h"
#include "UI/GridironOverlay.h"
#include <algorithm>

namespace
{
	// play art in the style of the current Madden games: thin flat lines on the turf - every route yellow, the first
	// read's red, the ball carrier's path red, blocking in pale grey with a bar across its end - and the receivers'
	// button colours on their markers, not on the lines. (The lines were ribbons a yard wide in five colours, with a
	// halo: they hid the formation they were drawn on.)
	const FLinearColor RouteC(1.f, 0.95f, 0.12f);
	const FLinearColor PrimaryC(1.f, 0.13f, 0.10f);
	const FLinearColor RunPath(1.f, 0.13f, 0.10f);
	const FLinearColor RunBlockC(0.88f, 0.90f, 0.93f, 0.92f);
	const FLinearColor PassProC(0.88f, 0.90f, 0.93f, 0.80f);
	const FLinearColor QbDrop(0.92f, 0.94f, 1.f, 0.45f);
	const FLinearColor MotionC(0.86f, 0.90f, 0.98f, 0.75f);
	const FLinearColor Unlabeled(0.75f, 0.78f, 0.84f);
	const FLinearColor DeepC(0.18f, 0.46f, 1.f);
	const FLinearColor FlatC(0.22f, 0.86f, 1.f);
	const FLinearColor HookC(1.f, 0.84f, 0.12f);
	const FLinearColor MidHookC(0.72f, 0.40f, 1.f);
	const FLinearColor RushC(1.f, 0.20f, 0.16f);
	const FLinearColor ManC(1.f, 0.45f, 0.42f);
	const FLinearColor SpyC(1.f, 0.56f, 0.10f);
	const FLinearColor OffMark(0.92f, 0.94f, 0.97f);
	const FLinearColor DefMark(0.95f, 0.45f, 0.40f);
	const FLinearColor FreeC(1.f, 0.20f, 0.16f);   // a rusher the protection leaves unblocked
	const FLinearColor MikeC(1.f, 1.f, 1.f, 0.85f); // the Mike the user called

	FArtStroke& AddLine(FArtPicture& Out, TArray<tag::V2> Pts, const FLinearColor& C, float Width, EArtEnd End, bool bGlow = false,
		FArtStroke::ERole Role = FArtStroke::Other)
	{
		FArtStroke& S = Out.Strokes.AddDefaulted_GetRef();
		S.Kind = FArtStroke::Line;
		S.Pts = MoveTemp(Pts);
		S.Color = C;
		S.Width = Width;
		S.End = End;
		S.bGlow = bGlow;
		S.Role = Role;
		return S;
	}

	void AddZone(FArtPicture& Out, const tag::V2& Ctr, double RX, double RY, const FLinearColor& C)
	{
		FArtStroke& S = Out.Strokes.AddDefaulted_GetRef();
		S.Kind = FArtStroke::Zone;
		S.Pts = {Ctr};
		S.RX = RX;
		S.RY = RY;
		S.Color = C;
		S.Role = FArtStroke::ZoneDrop;
	}

	bool IsLineRole(const std::string& R) { return R == "LT" || R == "LG" || R == "C" || R == "RG" || R == "RT"; }
}

std::vector<tag::Ent*> ArtLabelOrder(const tag::PlaySim& P)
{
	// Madden's receiver buttons, by where a man lines up (index = button: 0 CROSS / A, 1 CIRCLE / B, 2 SQUARE / X,
	// 3 TRIANGLE / Y, 4 R1 / RB): the tight end on CROSS, the wideout on the offense's right on CIRCLE, the one on its
	// left on SQUARE, the slot on TRIANGLE, the tailback on R1; whoever is left (a second tight end, the fullback, a
	// fourth wideout) takes a free button. Null where nobody has it.
	std::vector<tag::Ent*> Slot(5, nullptr);
	std::vector<tag::Ent*> Eligible;
	for (tag::Ent* E : P.off)
		if (E->eligible && E != P.qb) Eligible.push_back(E);
	auto Y = [](const tag::Ent* E) { return E->shiftTo ? E->shiftTo->y : E->pos.y; };
	auto Take = [&](int32 I, tag::Ent* E)
	{
		if (!E || Slot[I] || std::find(Slot.begin(), Slot.end(), E) != Slot.end()) return false;
		Slot[I] = E;
		return true;
	};
	std::vector<tag::Ent*> Wide, Backs, Ends, Other;
	for (tag::Ent* E : Eligible)
	{
		const std::string& R = E->role;
		if (R == "RB" || R == "HB") Backs.insert(Backs.begin(), E);
		else if (R == "FB") Backs.push_back(E);
		else if (R.rfind("TE", 0) == 0) Ends.push_back(E);
		else if (R == "X" || R == "Z" || R.rfind("SLOT", 0) == 0 || R.rfind("WR", 0) == 0) Wide.push_back(E);
		else Other.push_back(E);
	}
	if (!Backs.empty()) Take(4, Backs.front());
	if (!Ends.empty()) Take(0, Ends.front());
	// the wideouts across the formation: the outermost on each side is the split end / flanker, the rest are slots
	std::sort(Wide.begin(), Wide.end(), [&](const tag::Ent* A, const tag::Ent* B) { return Y(A) > Y(B); }); // offense's left first
	const double Mid = P.by;
	if (!Wide.empty() && Y(Wide.front()) >= Mid) Take(2, Wide.front());
	if (!Wide.empty() && Y(Wide.back()) < Mid) Take(1, Wide.back());
	// the slot: the remaining wideout nearest the ball
	{
		tag::Ent* Best = nullptr;
		for (tag::Ent* E : Wide)
			if (std::find(Slot.begin(), Slot.end(), E) == Slot.end() && (!Best || std::fabs(Y(E) - Mid) < std::fabs(Y(Best) - Mid))) Best = E;
		Take(3, Best);
	}
	// everyone else into the free buttons (TRIANGLE, CROSS, CIRCLE, SQUARE, R1)
	std::vector<tag::Ent*> Rest;
	for (tag::Ent* E : Wide) Rest.push_back(E);
	for (tag::Ent* E : Ends) Rest.push_back(E);
	for (tag::Ent* E : Backs) Rest.push_back(E);
	for (tag::Ent* E : Other) Rest.push_back(E);
	for (tag::Ent* E : Rest)
		for (int32 I : {3, 0, 1, 2, 4})
			if (Take(I, E)) break;
	return Slot;
}

void BuildArtPicture(const tag::PlaySim& P, bool bOffense, const tag::Ent* PreEnt, const tag::Ent* UserEnt,
	TFunctionRef<int32(const tag::Ent*)> LabelOf, FArtPicture& Out, double CardDepthCap)
{
	Out.Strokes.Reset();
	Out.Marks.Reset();
	Out.Los = P.los;
	Out.BallY = P.by;
	const tag::Ent* Q = P.qb;
	// the men at their spots
	for (const tag::Ent* E : P.ents)
	{
		FArtMark& M = Out.Marks.AddDefaulted_GetRef();
		M.Pos = E->shiftTo ? *E->shiftTo : E->pos;
		M.bOffense = E->side == tag::Side::Off;
		M.bCenter = E->role == "C";
		M.bLine = M.bOffense && IsLineRole(E->role);
		M.bQB = E == Q;
		M.bMe = E == UserEnt;
		M.Label = M.bOffense && bOffense ? LabelOf(E) : -1;
		M.Color = M.Label >= 0 ? ButtonColor(M.Label) : M.bOffense ? OffMark : DefMark;
	}
	if (bOffense)
	{
		const tag::OffPlay& Op = *P.cfg.offPlay;
		const std::string First = P.readOrder.empty() ? std::string() : P.readOrder.front();
		// a card: who has a special block on this run, as the play draws it (RunScheme::jobs, "PG" the play-side guard,
		// "BT" the back-side tackle, or an eligible role). (The sim may wave a pull off against the card's stock front - a
		// covered guard blocks the man on him - but the card shows the play as called.)
		TMap<const tag::Ent*, std::string> CardJobs;
		if (CardDepthCap > 0.0 && Op.run && !Op.run->jobs.empty())
		{
			const double JobSide = FMath::Sign(P.runAimDy()) == 0 ? 1.0 : FMath::Sign(P.runAimDy());
			for (const tag::BlockJob& Bj : Op.run->jobs)
			{
				const tag::Ent* Man = nullptr;
				const std::string& W = Bj.who;
				if (W.size() == 2 && (W[0] == 'P' || W[0] == 'B') && (W[1] == 'G' || W[1] == 'T'))
				{
					// the guard (tackle) on the play side or the back side of the center
					const bool bPlay = W[0] == 'P';
					for (const tag::Ent* O : P.off)
					{
						const bool bKind = W[1] == 'G' ? (O->role == "LG" || O->role == "RG") : (O->role == "LT" || O->role == "RT");
						if (bKind && ((O->pos.y - P.by) * JobSide > 0) == bPlay) { Man = O; break; }
					}
				}
				else Man = P.offRole(W);
				if (Man && Man != Q && Man->state == tag::EntState::RunBlock) CardJobs.Add(Man, Bj.job);
			}
		}
		for (const tag::Ent* E : P.off)
		{
			if (E->state == tag::EntState::Route && !E->route.empty())
			{
				// the route: on the field capped at ~24 yards of path (a streak points on up the field); on a card in full,
				// every break, to the card's depth cap past the line (a go or a post is cut there and runs on)
				TArray<tag::V2> Pts;
				Pts.Add(E->pos);
				const tag::V2 Start = E->shiftTo ? *E->shiftTo : E->pos;
				bool bCut = false;
				if (CardDepthCap > 0.0)
				{
					const double CapX = P.los + CardDepthCap;
					tag::V2 Last = Start;
					for (const tag::V2& R : E->route)
					{
						if (R.x > CapX && Last.x <= CapX)
						{
							const double T = FMath::Clamp((CapX - Last.x) / FMath::Max(1e-6, R.x - Last.x), 0.0, 1.0);
							Pts.Add(tag::add(Last, tag::scale(tag::sub(R, Last), T)));
							bCut = true;
							break;
						}
						Pts.Add(R);
						Last = R;
					}
				}
				else
				{
					double Left = 24.0;
					tag::V2 Last = Start;
					for (const tag::V2& R : E->route)
					{
						const double Seg = tag::dist(Last, R);
						if (Seg >= Left)
						{
							Pts.Add(tag::add(Last, tag::scale(tag::norm(tag::sub(R, Last)), Left)));
							break;
						}
						Pts.Add(R);
						Left -= Seg;
						Last = R;
					}
				}
				const bool bPrimary = E->role == First;
				AddLine(Out, MoveTemp(Pts), bPrimary ? PrimaryC : RouteC, bPrimary ? 17.f : 14.f, EArtEnd::Arrow, E == PreEnt, FArtStroke::Route).bRunsOn = bCut;
			}
			else if (E->state == tag::EntState::PassBlock || E->state == tag::EntState::RunBlock)
			{
				const bool bRun = E->state == tag::EntState::RunBlock;
				const tag::V2 From = E->shiftTo ? *E->shiftTo : E->pos;
				// a card: the run's special blocks drawn as Madden draws them - a guard pulling behind the line to kick out
				// the end or wrap up through the hole, a back leading through it, the arc to the back-side end (power,
				// counter and power read read apart from inside zone by them)
				const std::string* Job = bRun ? CardJobs.Find(E) : nullptr;
				if (Job)
				{
					const std::string J = *Job;
					const double AimY = P.by + P.runAimDy();
					const double PlaySide = FMath::Sign(AimY - P.by) == 0 ? 1.0 : FMath::Sign(AimY - P.by);
					TArray<tag::V2> Pull{E->pos};
					if (J == "arc")
					{
						Pull.Add(tag::V2{P.los - 0.6, P.by - PlaySide * 3.0});
						Pull.Add(tag::V2{P.los + 1.2, P.by - PlaySide * 5.0});
					}
					else if (J == "lead")
					{
						Pull.Add(tag::V2{P.los - 0.5, AimY});
						Pull.Add(tag::V2{P.los + 3.5, AimY});
					}
					else
					{
						// a lineman pulls: a step back, down the line behind it, then up (the kick-out outside the hole)
						const double Back = FMath::Min(From.x, P.los) - 1.3;
						const double ToY = J == "kick" ? AimY + PlaySide * 2.2 : AimY;
						Pull.Add(tag::V2{Back, From.y + (ToY - From.y) * 0.12});
						Pull.Add(tag::V2{Back, ToY});
						Pull.Add(tag::V2{J == "trap" ? P.los + 0.4 : J == "kick" ? P.los + 1.2 : P.los + 3.5, ToY + (J == "kick" ? PlaySide * 0.6 : 0.0)});
					}
					AddLine(Out, MoveTemp(Pull), RunBlockC, 13.f, EArtEnd::Block, false, FArtStroke::BlockMark);
					continue;
				}
				const tag::Ent* T = E->blockTarget;
				if (!T && bRun)
				{
					// receivers stalk the nearest man
					double Bd = 12.0;
					for (const tag::Ent* D : P.def)
						if (tag::dist(D->pos, From) < Bd) { Bd = tag::dist(D->pos, From); T = D; }
				}
				tag::V2 To;
				if (T)
				{
					const tag::V2 Tp = T->shiftTo ? *T->shiftTo : T->pos;
					const double D = tag::dist(Tp, From);
					const double Reach = bRun ? FMath::Max(0.6, D - 0.75) : FMath::Min(1.7, FMath::Max(0.5, D - 0.6));
					To = tag::add(From, tag::scale(tag::norm(tag::sub(Tp, From)), Reach));
				}
				else
					To = tag::V2{From.x - 1.3, From.y + (From.y - P.by) * 0.15};  // sets back in his pass set
				AddLine(Out, {E->pos, To}, bRun ? RunBlockC : PassProC, bRun ? 12.f : 11.f, EArtEnd::Block, false, FArtStroke::BlockMark);
			}
		}
		// a card: the play's own motion (a jet sweep, a jet fake) as Madden draws it, a squiggle across the formation from
		// the man's spot to where he is at the snap (the field's art has the man himself moving)
		if (CardDepthCap > 0.0 && Op.motion)
			if (const tag::Ent* Mo = P.offRole(Op.motion->role))
			{
				const tag::V2 From = Mo->pos;
				const tag::V2 To = Mo->shiftTo ? *Mo->shiftTo : tag::V2{Mo->pos.x, Mo->pos.y + (P.cfg.flip ? -Op.motion->dy : Op.motion->dy)};
				const double Len = tag::dist(From, To);
				if (Len > 0.8)
				{
					TArray<tag::V2> Pts;
					const int32 N = FMath::Max(2, static_cast<int32>(Len / 0.9));
					for (int32 i = 0; i <= N; ++i)
					{
						const double T = static_cast<double>(i) / N;
						const double Wig = (i == 0 || i == N) ? 0.0 : (i % 2 ? 0.32 : -0.32);
						Pts.Add(tag::V2{From.x + (To.x - From.x) * T + Wig, From.y + (To.y - From.y) * T});
					}
					AddLine(Out, MoveTemp(Pts), MotionC, 9.f, EArtEnd::None, false, FArtStroke::Motion);
				}
			}
		// the quarterback's drop, the run path
		if (Q && P.passPlay())
		{
			const tag::Formation* F = tag::formationById(Op.formation);
			const double DropX = P.los - (F ? F->qbDepth : 5.0) - Op.dropDepth.value_or(2.0);
			if (Q->pos.x - DropX > 0.6) AddLine(Out, {Q->pos, tag::V2{DropX, P.by}}, QbDrop, 9.f, EArtEnd::None, false, FArtStroke::Drop);
		}
		if (Op.run)
		{
			const tag::RunScheme& Rs = *Op.run;
			if (const tag::Ent* C = P.offRole(Rs.carrier))
			{
				const double AimY = P.by + P.runAimDy();
				const double Side = FMath::Sign(AimY - P.by) == 0 ? 1.0 : FMath::Sign(AimY - P.by);
				TArray<tag::V2> Pts;
				Pts.Add(C->pos);
				if (C != Q && Q)
				{
					// the mesh point beside the quarterback (a draw waits on it; a stretch bends out)
					Pts.Add(tag::V2{Q->pos.x + (Rs.style == tag::RunStyle::Draw ? -0.6 : 0.5), Q->pos.y + Side * 0.9});
				}
				const bool bWide = Rs.style == tag::RunStyle::Stretch;
				Pts.Add(tag::V2{P.los - (bWide ? 1.0 : 0.3), AimY});
				Pts.Add(tag::V2{P.los + 2.5, AimY + (bWide ? Side * 1.5 : 0)});
				Pts.Add(tag::V2{P.los + 6.5, AimY + (bWide ? Side * 1.0 : 0)});
				AddLine(Out, MoveTemp(Pts), RunPath, 18.f, EArtEnd::Arrow, false, FArtStroke::RunPath);
			}
		}
		// the protection's leftovers (the field's art, a pass): a man nobody has is ringed with his lane to the quarterback,
		// and the Mike the user called is ringed (Sim/Trenches.h: PlaySim::prot)
		if (CardDepthCap <= 0.0 && P.passPlay())
		{
			const tag::V2 Qp = Q ? Q->pos : tag::V2{P.los - 5, P.by};
			for (const tag::Ent* D : P.prot.unblocked)
			{
				const tag::V2 From = D->shiftTo ? *D->shiftTo : D->pos;
				AddZone(Out, From, 0.9, 0.9, FreeC);
				AddLine(Out, {From, tag::add(Qp, tag::scale(tag::norm(tag::sub(From, Qp)), 1.8))}, FreeC, 14.f, EArtEnd::Arrow, true, FArtStroke::Rush);
			}
			if (const tag::Ent* M = P.prot.mike) AddZone(Out, M->shiftTo ? *M->shiftTo : M->pos, 1.1, 1.1, MikeC);
		}
	}
	else
	{
		const tag::V2 Qp = Q ? Q->pos : tag::V2{P.los - 5, P.by};
		for (const tag::Ent* E : P.def)
		{
			const tag::V2 From = E->shiftTo ? *E->shiftTo : E->pos;
			const bool bMe = E == UserEnt;
			switch (E->state)
			{
			case tag::EntState::Rush:
			{
				// rush lanes: straight at the quarterback; the edges bend around the tackles
				const double Out1 = FMath::Sign(From.y - P.by) == 0 ? 1.0 : FMath::Sign(From.y - P.by);
				const bool bEdge = E->role == "LE" || E->role == "RE" || (!E->isDL && FMath::Abs(From.y - P.by) > 4);
				TArray<tag::V2> Pts{E->pos};
				if (bEdge) Pts.Add(tag::V2{P.los - 1.6, From.y + Out1 * 0.4});
				const tag::V2 Last = bEdge ? tag::V2{P.los - 1.6, From.y} : From;
				Pts.Add(tag::add(Qp, tag::scale(tag::norm(tag::sub(Last, Qp)), 1.8)));
				AddLine(Out, MoveTemp(Pts), RushC, E->isDL ? 14.f : 18.f, EArtEnd::Arrow, bMe, FArtStroke::Rush);
				break;
			}
			case tag::EntState::Zone:
				if (E->zoneSpot)
				{
					const std::string& Z = E->zone;
					const bool bDeep = tag::PlaySim::deepZone(Z);
					const bool bFlat = Z.rfind("flat", 0) == 0;
					const FLinearColor C = bDeep ? DeepC : bFlat ? FlatC : Z == "hookM" ? MidHookC : HookC;
					double RX = 4.0, RY = 4.5;  // yards: along the field, across it
					if (Z == "deepM") { RX = 7; RY = 10; }
					else if (Z.rfind("third", 0) == 0) { RX = 6.5; RY = 8; }
					else if (Z.rfind("half", 0) == 0) { RX = 7; RY = 11; }
					else if (Z.size() == 2 && Z[0] == 'q') { RX = 6; RY = 6.5; }
					else if (bFlat) { RX = 4; RY = 5; }
					AddZone(Out, *E->zoneSpot, RX, RY, C);
					AddLine(Out, {E->pos, *E->zoneSpot}, C, bMe ? 16.f : 10.f, EArtEnd::None, bMe, FArtStroke::ZoneDrop);
				}
				break;
			case tag::EntState::Man:
				if (E->man)
				{
					const tag::V2 Mp = E->man->shiftTo ? *E->man->shiftTo : E->man->pos;
					const tag::V2 End = tag::add(Mp, tag::scale(tag::norm(tag::sub(From, Mp)), 0.9));
					AddLine(Out, {E->pos, End}, ManC, bMe ? 16.f : 11.f, EArtEnd::Dot, bMe, FArtStroke::ManCover);
				}
				break;
			case tag::EntState::Spy:
			{
				const tag::V2 Spot{FMath::Max(P.los + 4.5, Qp.x + 6), Qp.y};
				AddZone(Out, Spot, 2.5, 3.5, SpyC);
				AddLine(Out, {E->pos, Spot}, SpyC, bMe ? 16.f : 11.f, EArtEnd::None, bMe, FArtStroke::ManCover);
				break;
			}
			default:
				break;
			}
		}
	}
}

void BuildCardPicture(tag::Game& G, const tag::OffPlay* Op, const tag::DefCall* Dc, bool bOffense, double Los, double BallY,
	FArtPicture& Out)
{
	Out.Strokes.Reset();
	Out.Marks.Reset();
	if (!Op)
	{
		Op = tag::playById("ace_curl");
		if (!Op && !tag::OFF_PLAYS().empty()) Op = &tag::OFF_PLAYS()[0];
	}
	if (!Dc)
	{
		Dc = tag::defById("base_c3");
		if (!Dc && !tag::DEF_PLAYS().empty()) Dc = &tag::DEF_PLAYS()[0];
	}
	if (!Op || !Dc || Op->type == tag::PlayType::Kneel || Op->type == tag::PlayType::Spike) return;
	// the same configuration Game::makePlay builds, with a fixed seed so the cards cost the game no randomness
	tag::PlayConfig Cfg;
	Cfg.off = &G.offense();
	Cfg.def = &G.defense();
	Cfg.offPlay = Op;
	Cfg.defCall = Dc;
	Cfg.los = Los;
	Cfg.ballY = BallY;
	Cfg.flip = BallY > tag::FIELD_W / 2 + 0.5;  // strength to the wide side, as the real call will be
	Cfg.weather = G.weather;
	Cfg.worldDir = G.worldDir();
	Cfg.rng = tag::Rng(7u);
	Cfg.down = static_cast<double>(G.down);
	Cfg.toGo = G.toGo;
	const tag::PlaySim Sim(Cfg);
	const std::vector<tag::Ent*> Order = ArtLabelOrder(Sim);
	BuildArtPicture(Sim, bOffense, nullptr, nullptr, [&Order](const tag::Ent* E)
	{
		const auto It = std::find(Order.begin(), Order.end(), E);
		const int32 I = It == Order.end() ? -1 : static_cast<int32>(It - Order.begin());
		return I < 5 ? I : -1;
	}, Out, ArtCardDepthCap);
}
