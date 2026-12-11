// The no-huddle's quick-call strip (Game/MatchPace.cpp, PaceQuickCall): the offense at the line with no huddle picks from
// a short list - the last play, it flipped, two quick passes and a run from the same formation, the spike, chew clock -
// in a panel low on the left, the field (and the defense setting) left in view. The play clock runs while it is up.
#include "UI/GridironOverlay.h"
#include "UI/TagTheme.h"

#include "Audio/TagAudio.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

void SGridironOverlay::ShowQuickCall(const TArray<FString>& Labels, const TArray<FString>& Subs, std::function<void(int32)> Done)
{
	ATagAudio::Screen(TEXT("QuickCall"));
	TSharedRef<SVerticalBox> V = SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 10)[ TagTheme::Title(TEXT("No huddle"), TEXT("Quick call"), 26) ];
	for (int32 i = 0; i < Labels.Num(); ++i)
		V->AddSlot().AutoHeight()[ MakeButton(Labels[i], Subs.IsValidIndex(i) ? Subs[i] : FString(), [this, Done, i] { ClearModal(); Done(i); }, 400) ];
	ShowModal(SNew(SOverlay)
		+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Bottom).Padding(FMargin(64, 0, 0, 110))
		[ SNew(TagTheme::SPanel).Fill(FLinearColor(0.02f, 0.026f, 0.044f, 0.82f)).AccentTop(TagTheme::Gold).Padding(FMargin(22, 18))[V] ]);
}
