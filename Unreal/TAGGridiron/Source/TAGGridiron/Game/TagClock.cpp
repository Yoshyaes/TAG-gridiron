// The game's clock for the test and measuring runs (TagClock.h).
#include "Game/TagClock.h"

#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "UnrealClient.h"
#include "Engine/UserInterfaceSettings.h"
#include "Layout/Geometry.h"
#include "Widgets/SWidget.h"
#include "Containers/Ticker.h"

bool TagClock::bFast = false;
bool TagClock::bNoDraw = false;

namespace
{
	FIntPoint GNoDrawSize(1280, 720);

	/** FViewport's size is protected: set through a member pointer of a class derived from it (never made). */
	struct FTagViewportSize : FViewport
	{
		static void Set(FViewport& V, const FIntPoint& S) { V.*(&FTagViewportSize::SizeX) = static_cast<uint32>(S.X); V.*(&FTagViewportSize::SizeY) = static_cast<uint32>(S.Y); }
	};
}

void TagClock::Init()
{
	bFast = FParse::Param(FCommandLine::Get(), TEXT("TagFast"));
	if (!bFast) return;
	bNoDraw = !FApp::CanEverRender();
	// the engine's own fixed step (UEngine::UpdateTimeAndHandleMaxTickRate: no wait for a frame cap or the wall clock);
	// -UseFixedTimeStep -FPS=<n> given with it keep their step (the measuring games' 1/30; the engine reads -FPS= after this)
	if (!FApp::UseFixedTimeStep())
	{
		FApp::SetUseFixedTimeStep(true);
		FApp::SetFixedDeltaTime(1.0 / 60.0);
	}
	FParse::Value(FCommandLine::Get(), TEXT("ResX="), GNoDrawSize.X);
	FParse::Value(FCommandLine::Get(), TEXT("ResY="), GNoDrawSize.Y);
	GNoDrawSize.X = FMath::Max(GNoDrawSize.X, 64);
	GNoDrawSize.Y = FMath::Max(GNoDrawSize.Y, 64);
}

void TagClock::OnGameStart()
{
	if (!bFast) return;
	// the widgets' tick time on the same step (Slate's own is the wall clock's: a fade or a banner would run slow by the
	// game's speed-up)
	if (IConsoleVariable* V = IConsoleManager::Get().FindConsoleVariable(TEXT("Slate.UseFixedDeltaTime"))) V->Set(true, ECVF_SetByCode);
	FSlateApplication::SetFixedDeltaTime(FApp::GetFixedDeltaTime());
	UE_LOG(LogTemp, Display, TEXT("TAG fast: fixed step %.4f s a frame, no frame cap, %s; the game's timers on the stepped clock"), FApp::GetFixedDeltaTime(),
		bNoDraw ? *FString::Printf(TEXT("nothing drawn (-nullrhi; the view projects as %d x %d)"), GNoDrawSize.X, GNoDrawSize.Y) : TEXT("drawn"));
}

void TagClock::TickWidgetWithoutDraw(const TSharedPtr<SWidget>& Widget)
{
	if (!bNoDraw || !Widget.IsValid()) return;
	// with -nullrhi the engine skips the widgets' paint and with it their Tick (Slate.SkipWidgetDrawingInHeadlessMode; turned
	// off, the null renderer's paint pass draws the viewport into a render target it has not got) - and the overlay's Tick is
	// where the broadcast graphics are pumped and the play call's timer runs. It is ticked here instead, once a frame after
	// the world (where Slate ticks it), on a root geometry the size a drawn -ResX x -ResY window gives it.
	TWeakPtr<SWidget> Weak = Widget;
	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Weak](float Dt)
	{
		const TSharedPtr<SWidget> W = Weak.Pin();
		if (!W.IsValid()) return false;
		const float Scale = GetDefault<UUserInterfaceSettings>()->GetDPIScaleBasedOnSize(GNoDrawSize);
		const FVector2D Local = FVector2D(GNoDrawSize) / FMath::Max(Scale, 0.01f);
		W->Tick(FGeometry::MakeRoot(Local, FSlateLayoutTransform(Scale)), TagClock::Now(), Dt);
		return true;
	}));
}

void TagClock::ViewSize(FVector2D& Out)
{
	Out = FVector2D::ZeroVector;
	if (GEngine && GEngine->GameViewport) GEngine->GameViewport->GetViewportSize(Out);
	if (bNoDraw && (Out.X <= 0.0 || Out.Y <= 0.0)) Out = FVector2D(GNoDrawSize);
}

bool TagClock::Project(const APlayerController* PC, const FVector& World, FVector2D& Out, bool bPlayerViewportRelative)
{
	if (!PC) return false;
	FViewport* V = bNoDraw && GEngine && GEngine->GameViewport ? GEngine->GameViewport->Viewport : nullptr;
	if (!V || V->GetSizeXY().X > 0) return PC->ProjectWorldLocationToScreen(World, Out, bPlayerViewportRelative);
	// -nullrhi: the game viewport never gets a size (FSceneViewport::ResizeFrame needs a renderer), so the engine's projection
	// has no view rectangle. It is given the -ResX/-ResY size for this one call only: with a size held, the engine draws the
	// viewport - into the render target the null renderer has not got.
	FTagViewportSize::Set(*V, GNoDrawSize);
	const bool bOk = PC->ProjectWorldLocationToScreen(World, Out, bPlayerViewportRelative);
	FTagViewportSize::Set(*V, FIntPoint::ZeroValue);
	return bOk;
}
