#pragma once

#include "Components/LineBatchComponent.h"
#include "Engine/World.h"

namespace VrgSceneDraw
{
	// These overlays are submitted each frame. The game viewport clears both transient batches after drawing.
	inline ULineBatchComponent* GetBatch(const UWorld* World, uint8 Depth)
	{
		return World ? World->GetLineBatcher(Depth == SDPG_Foreground ? UWorld::ELineBatcherType::Foreground : UWorld::ELineBatcherType::World) : nullptr;
	}

	inline void Line(const UWorld* World, const FVector& Start, const FVector& End, FColor Color, uint8 Depth, float Thickness)
	{
		if (ULineBatchComponent* Batch = GetBatch(World, Depth))
			Batch->DrawLine(Start, End, Color, Depth, Thickness, Batch->DefaultLifeTime);
	}

	inline void Point(const UWorld* World, const FVector& Position, float Size, FColor Color, uint8 Depth)
	{
		if (ULineBatchComponent* Batch = GetBatch(World, Depth))
			Batch->DrawPoint(Position, Color, Size, Depth, Batch->DefaultLifeTime);
	}

	inline void Box(const UWorld* World, const FVector& Center, const FVector& Extent, const FQuat& Rotation, FColor Color, uint8 Depth, float Thickness)
	{
		if (ULineBatchComponent* Batch = GetBatch(World, Depth))
			Batch->DrawBox(Center, Extent, Rotation, Color, Batch->DefaultLifeTime, Depth, Thickness);
	}

	inline void Box(const UWorld* World, const FVector& Center, const FVector& Extent, FColor Color, uint8 Depth, float Thickness)
	{
		Box(World, Center, Extent, FQuat::Identity, Color, Depth, Thickness);
	}

	inline void Sphere(const UWorld* World, const FVector& Center, float Radius, int32 Segments, FColor Color, uint8 Depth, float Thickness = 0.f)
	{
		if (ULineBatchComponent* Batch = GetBatch(World, Depth))
			Batch->DrawSphere(Center, Radius, Segments, Color, Batch->DefaultLifeTime, Depth, Thickness);
	}

	inline void DirectionalArrow(const UWorld* World, const FVector& Start, const FVector& End, float Size, FColor Color, uint8 Depth, float Thickness)
	{
		if (ULineBatchComponent* Batch = GetBatch(World, Depth))
			Batch->DrawDirectionalArrow(Start, End, Size, Color, Batch->DefaultLifeTime, Depth, Thickness);
	}

	inline void Circle(const UWorld* World, const FVector& Center, double Radius, int32 Segments, FColor Color, uint8 Depth, float Thickness,
		const FVector& AxisU, const FVector& AxisV)
	{
		ULineBatchComponent* Batch = GetBatch(World, Depth);
		if (!Batch || Segments < 3) return;
		TArray<FBatchedLine, TInlineAllocator<48>> Edges;
		Edges.Reserve(Segments);
		const FVector First = Center + Radius * AxisU;
		FVector Start = First;
		for (int32 Segment = 1; Segment < Segments; ++Segment)
		{
			const double Angle = 2.0 * UE_DOUBLE_PI * Segment / Segments;
			const FVector End = Center + Radius * (FMath::Cos(Angle) * AxisU + FMath::Sin(Angle) * AxisV);
			Edges.Emplace(Start, End, FLinearColor(Color), Batch->DefaultLifeTime, Thickness, Depth);
			Start = End;
		}
		Edges.Emplace(Start, First, FLinearColor(Color), Batch->DefaultLifeTime, Thickness, Depth);
		Batch->DrawLines(Edges);
	}
}
