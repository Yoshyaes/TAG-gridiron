#include "UI/VisionCone.h"

#include "ProceduralMeshComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Render/Coords.h"

namespace
{
	// over the turf (cm): under the play art's glows (3.0), over the line markings (~2.3)
	constexpr float ZCone = 2.7f;
	// the fan's rings (yd from his feet): in from nothing to full, full, out to nothing
	constexpr double kRings[] = {1.2, 2.6, 5.0, 9.0, 14.0, 20.0};
	constexpr float kRingW[] = {0.f, 1.f, 1.f, 0.85f, 0.45f, 0.f};
	constexpr int32 kRingN = UE_ARRAY_COUNT(kRings);
	// across: the inner half-angle in 12 steps a side, out to the soft edge in 8 more
	constexpr int32 kIn = 12, kOut = 8, kCols = 2 * (kIn + kOut) + 1;
	// warm white; the core's strength and the rim's (vertex alpha x the fade)
	const FLinearColor kWarm(1.f, 0.93f, 0.78f, 1.f);
	constexpr float kCoreA = 0.16f, kRimA = 0.12f;

	float AlphaScale()
	{
		// -TagConeAlpha=<x>: the cone's strength x (for judging it on screen, day and night)
		static const float S = []
		{
			float V = 1.f;
			FParse::Value(FCommandLine::Get(), TEXT("TagConeAlpha="), V);
			return FMath::Clamp(V, 0.f, 4.f);
		}();
		return S;
	}
}

ATagVisionCone::ATagVisionCone()
{
	PrimaryActorTick.bCanEverTick = true;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Mesh = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("Cone"));
	Mesh->SetupAttachment(RootComponent);
	Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Mesh->SetCastShadow(false);
	Mesh->bReceivesDecals = false;
	Mesh->SetTranslucentSortPriority(8);  // (under the play art's layers, 10-12)
	Mesh->SetVisibility(false);
}

void ATagVisionCone::Warm()
{
	if (Mat) return;
	UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/TAG/Materials/M_TagPlayArt.M_TagPlayArt"));
	if (!Base) return;
	Mat = UMaterialInstanceDynamic::Create(Base, this);
	Mat->SetScalarParameterValue(TEXT("Intensity"), 3.f);
	Mat->SetScalarParameterValue(TEXT("Opacity"), 0.f);
	if (Mesh->GetNumSections() > 0) Mesh->SetMaterial(0, Mat);
}

void ATagVisionCone::Tick(float Dt)
{
	Super::Tick(Dt);
	const float Was = Fade;
	Fade = FMath::FInterpConstantTo(Fade, bShown ? 1.f : 0.f, Dt, bShown ? 5.f : 3.f);
	if (Fade == Was && Mat) return;
	Warm();
	if (!Mat) return;
	Mat->SetScalarParameterValue(TEXT("Opacity"), FMath::SmoothStep(0.f, 1.f, Fade));
	Mesh->SetVisibility(Fade > 0.001f && Built > 0);
}

void ATagVisionCone::Draw(const tag::V2& At, float Gaze, float HalfDeg, double Core, double Soft, int Dir, const FVector2D& Off)
{
	Warm();
	const double Half = FMath::Max(3.0, static_cast<double>(HalfDeg)) * PI / 180.0;
	const double Edge = Half * FMath::Max(1.05, Soft);
	const double CoreA = Half * FMath::Clamp(Core, 0.0, 0.99);
	// the columns' angles off the gaze: exactly +-half among them (the rim's line)
	double Ang[kCols];
	for (int32 i = 0; i < kCols; ++i)
	{
		const int32 k = i - (kIn + kOut);  // -(in+out) .. +(in+out)
		const int32 a = FMath::Abs(k);
		const double Mag = a <= kIn ? Half * a / kIn : Half + (Edge - Half) * (a - kIn) / kOut;
		Ang[i] = k < 0 ? -Mag : Mag;
	}
	auto Weight = [&](double OffA)
	{
		const double A = FMath::Abs(OffA);
		// (the sim's soft edge, vis::fall: full to the core, a smoothstep to nothing at the soft edge)
		const double S = FMath::Clamp((A - CoreA) / FMath::Max(1e-6, Edge - CoreA), 0.0, 1.0);
		const double Body = 1.0 - S * S * (3.0 - 2.0 * S);
		const double Rim = FMath::Abs(A - Half) < 1e-6 ? 1.0 : 0.0;
		return static_cast<float>(kCoreA * Body + kRimA * Rim);
	};
	V.Reset();
	C.Reset();
	const float Scale = AlphaScale();
	for (int32 r = 0; r < kRingN; ++r)
		for (int32 i = 0; i < kCols; ++i)
		{
			const double A = Gaze + Ang[i];
			const FVector W = TagCoords::ToWorld(At.x + FMath::Cos(A) * kRings[r], At.y + FMath::Sin(A) * kRings[r], Dir);
			V.Add(FVector(W.X + Off.X, W.Y + Off.Y, ZCone));
			FLinearColor K(FMath::Pow(kWarm.R, 2.2f), FMath::Pow(kWarm.G, 2.2f), FMath::Pow(kWarm.B, 2.2f), 0.f);
			K.A = FMath::Clamp(Weight(Ang[i]) * kRingW[r] * Scale, 0.f, 1.f);
			C.Add(K);
		}
	// the triangles facing up as the play art's do (counter-clockwise in world x-y): the field's frame is mirrored either way
	// round, so one check decides the lot
	const FVector A0 = V[0], A1 = V[1], B0 = V[kCols];
	const bool bFlip = FVector::CrossProduct(A1 - A0, B0 - A0).Z < 0.0;
	T.Reset();
	for (int32 r = 0; r + 1 < kRingN; ++r)
		for (int32 i = 0; i + 1 < kCols; ++i)
		{
			const int32 P = r * kCols + i, Q = P + 1, R = P + kCols, S = R + 1;
			if (bFlip) T.Append({P, R, Q, Q, R, S});
			else T.Append({P, Q, R, Q, S, R});
		}
	static TArray<FVector> Nrm;
	static TArray<FVector2D> UV;
	if (Nrm.Num() != V.Num())
	{
		Nrm.Init(FVector::UpVector, V.Num());
		UV.Init(FVector2D::ZeroVector, V.Num());
	}
	// the same grid every frame: the section made once (again if its winding flips), its vertices moved after
	if (Built != V.Num() || BuiltFlip != static_cast<int8>(bFlip))
	{
		Mesh->CreateMeshSection_LinearColor(0, V, T, Nrm, UV, C, TArray<FProcMeshTangent>(), false);
		if (Mat) Mesh->SetMaterial(0, Mat);
		Built = V.Num();
		BuiltFlip = static_cast<int8>(bFlip);
	}
	else
		Mesh->UpdateMeshSection_LinearColor(0, V, Nrm, UV, C, TArray<FProcMeshTangent>());
	Mesh->SetVisibility(Fade > 0.001f);
}
