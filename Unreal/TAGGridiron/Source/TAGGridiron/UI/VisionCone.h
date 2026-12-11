// The quarterback's cone of vision on the turf (Game/MatchVision.h): drawn for the user's quarterback only, while the sim
// has his eyes on (PlaySim::qbEyes). A fan from just in front of his feet out to about 20 yd along his gaze: full
// strength inside the sim's core (Tune::visCore x the half-angle), falling away smoothly to nothing at its soft edge
// (Tune::visSoft x it) - the same edge the sim's costs fall off on - with a faint brighter line at the nominal half-angle.
// Warm white and faint (it lies under the receivers' icons, which are drawn over the picture), fading in and out.
// Material: M_TagPlayArt (unlit translucent, vertex colour and alpha), as the play art.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Sim/Vec.h"
#include "VisionCone.generated.h"

class UProceduralMeshComponent;
class UMaterialInstanceDynamic;

UCLASS()
class TAGGRIDIRON_API ATagVisionCone : public AActor
{
	GENERATED_BODY()

public:
	ATagVisionCone();
	virtual void Tick(float DeltaSeconds) override;

	/** The cone from the sim's quarterback spot (offense frame, yd) along Gaze (radians, offense frame), HalfDeg the sim's
	 *  half-angle, Core / Soft its edge (x the half-angle); Dir the offense's way; Off (cm, world) moves it onto the drawn man. */
	void Draw(const tag::V2& At, float Gaze, float HalfDeg, double Core, double Soft, int Dir, const FVector2D& Off);
	/** Shown or hidden: it fades in and out over a few frames. */
	void SetShown(bool bShow) { bShown = bShow; }

private:
	void Warm();

	UPROPERTY()
	TObjectPtr<UProceduralMeshComponent> Mesh;
	UPROPERTY()
	TObjectPtr<UMaterialInstanceDynamic> Mat;
	TArray<FVector> V;
	TArray<int32> T;
	TArray<FLinearColor> C;
	int32 Built = -1;  // the vertex count the mesh's section was made with (-1: none)
	int8 BuiltFlip = -1;  // and its winding
	bool bShown = false;
	float Fade = 0.f;
};
