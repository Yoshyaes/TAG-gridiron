// The game's clock for the test and measuring runs (-TagFast) - infrastructure, no game behaviour.
//
//   -TagFast     the engine steps a fixed 1/60 s a frame (or the -FPS= given with -UseFixedTimeStep) with no frame-rate cap:
//                a frame is as long as its work takes, so a test or a measured game runs as fast as the machine draws it.
//                Add -nullrhi for the runs that need no pixels (nothing is drawn; the bodies still pose every frame - they
//                tick AlwaysTickPoseAndRefreshBones - the widgets still tick, and the view projects as a -ResX x -ResY
//                one: TagClock::Project / ViewSize).
//
// What the game times on its own clock reads TagClock::Now(): the wall clock (FPlatformTime::Seconds) as always, the
// engine's stepped clock (FApp::GetCurrentTime, the fixed step's sum) under -TagFast - so a 0.3 s skip lock, a hit-stop,
// a soak's ten minutes or a test's "wait 1.2 s" are the same number of game frames at any speed. Timing that is about the
// process itself stays on the wall clock: load waits and budgets, profiling, the -TagTimeout watchdog, the booth's service.
#pragma once

#include "CoreMinimal.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"

class APlayerController;

namespace TagClock
{
	/** -TagFast is on (set once at the module's start, TagClock::Init). */
	extern bool bFast;
	/** -nullrhi with -TagFast: nothing is drawn (set at Init). */
	extern bool bNoDraw;

	inline bool Fast() { return bFast; }
	inline bool NoDraw() { return bNoDraw; }

	/** Seconds on the game's clock: the wall clock normally, the engine's stepped clock under -TagFast. */
	inline double Now() { return bFast ? FApp::GetCurrentTime() : FPlatformTime::Seconds(); }

	/** Reads -TagFast and turns the fixed step on (the module's StartupModule). */
	void Init();
	/** The step the engine settled on (after its own -FPS=) given to Slate's widgets, and logged (the director's BeginPlay). */
	void OnGameStart();

	/** -nullrhi: the widget (the overlay) ticked once a frame as Slate ticks a drawn one (Slate skips it with nothing drawn). */
	void TickWidgetWithoutDraw(const TSharedPtr<class SWidget>& Widget);
	/** The game viewport's size (UGameViewportClient::GetViewportSize); with -nullrhi, which never sizes it, -ResX x -ResY. */
	void ViewSize(FVector2D& Out);
	/** APlayerController::ProjectWorldLocationToScreen; with -nullrhi projected into the -ResX x -ResY view a drawn game has. */
	bool Project(const APlayerController* PC, const FVector& World, FVector2D& Out, bool bPlayerViewportRelative = false);
}
