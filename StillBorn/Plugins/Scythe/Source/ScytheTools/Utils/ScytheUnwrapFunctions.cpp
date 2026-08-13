// Copyright Shambler Studio, LLC. All Rights Reserved.
//
// IMPORTANT THIRD-PARTY NOTICE:
// This file contains substantial code derived and adapted from:
//   1) pixel-uv-tools
//      https://github.com/Capacap/pixel-uv-tools
//      https://github.com/Capacap/pixel-uv-tools/blob/main/pixel_uv_tools/pixel_smart_follow_quads.py
//      (GPL v3)
//   2) UV Squares
//      https://github.com/Radivarig/UvSquares
//      https://github.com/Radivarig/UvSquares/blob/master/uv_squares.py
//      (GPL v3)
//
// The derived logic was substantially modified, translated, and integrated
// into Unreal Engine C++ for Scythe.
//
// This file is distributed under the terms of the GNU General Public License,
// version 3 or any later version.
// See ThirdPartyLicenses/GPL-3.0.txt and ThirdPartyLicenses/THIRD_PARTY_NOTICES.txt.

#include "ScytheUnwrapFunctions.h"

#include "ScytheTools/Utils/ScytheUVFunctions.h"
#include "ScytheTools/Utils/ScytheUVQuadLikeRegion.h"
#include "ScytheTools/Utils/ScytheTexelFunctions.h"
#include "Algo/Reverse.h"
#include "CompGeom/FitOrientedBox2.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "Math/RotationMatrix.h"
#include "Math/UnrealMathUtility.h"
#include "MeshRegionBoundaryLoops.h"
#include "Parameterization/DynamicMeshUVEditor.h"
#include "Selections/MeshConnectedComponents.h"
#include "Selections/QuadGridPatch.h"
#include "Editor.h"
#include "LevelEditorViewport.h"


using namespace UE::Geometry;

namespace Scythe::Unwrap
{
	enum class ESmartFollowQuadsMode : uint8
	{
		Even,
		Length,
		LengthAverage
	};

	struct FSmartFollowQuadsSeedCandidate
	{
		int32 CandidateIndex = INDEX_NONE;
		bool bIsQuadLike = false;
		double SideLengths[4] = {0.0, 0.0, 0.0, 0.0};
	};
}

namespace {
	void CreatePerVertexUVOverlay(FDynamicMeshUVOverlay& Overlay, const float InitElementValue)
	{
		Overlay.ClearElements();

		FDynamicMesh3* ParentMesh = Overlay.GetParentMesh();
		check(ParentMesh);

		const FVector2f InitValue(InitElementValue, InitElementValue);
		TArray<int32> VIDtoEID;
		const bool bIsCompactV = ParentMesh->IsCompactV();
		if (!bIsCompactV)
		{
			VIDtoEID.SetNumUninitialized(ParentMesh->MaxVertexID());
		}

		for (const int32 VertexID : ParentMesh->VertexIndicesItr())
		{
			const int32 ElementID = Overlay.AppendElement(InitValue);
			Overlay.SetParentVertex(ElementID, VertexID);
			if (!bIsCompactV)
			{
				VIDtoEID[VertexID] = ElementID;
			}
			else
			{
				checkSlow(VertexID == ElementID);
			}
		}

		for (const int32 TriangleID : ParentMesh->TriangleIndicesItr())
		{
			const FIndex3i Tri = ParentMesh->GetTriangle(TriangleID);
			const FIndex3i ElemTri(
				bIsCompactV ? Tri.A : VIDtoEID[Tri.A],
				bIsCompactV ? Tri.B : VIDtoEID[Tri.B],
				bIsCompactV ? Tri.C : VIDtoEID[Tri.C]);
			Overlay.SetTriangle(TriangleID, ElemTri, false);
		}
	}

	double ScoreOpposingSides(const double SideA, const double SideB)
	{
		return FMath::Max(SideA, SideB) - FMath::Abs(SideA - SideB);
	}


	double ComputeSmartFollowQuadsSeedScore(const Scythe::Unwrap::FSmartFollowQuadsSeedCandidate& Candidate)
	{
		if (!Candidate.bIsQuadLike)
		{
			return -TNumericLimits<double>::Max();
		}

		const double ScoreA = ScoreOpposingSides(Candidate.SideLengths[0], Candidate.SideLengths[2]);
		const double ScoreB = ScoreOpposingSides(Candidate.SideLengths[1], Candidate.SideLengths[3]);
		return ScoreA + ScoreB;
	}

	int32 ChooseBestSeedCandidate(
		const TArray<Scythe::Unwrap::FSmartFollowQuadsSeedCandidate>& Candidates,
		const int32 PreferredCandidateIndex)
	{
		int32 BestCandidateIndex = INDEX_NONE;
		double BestScore = -TNumericLimits<double>::Max();

		for (const Scythe::Unwrap::FSmartFollowQuadsSeedCandidate& Candidate : Candidates)
		{
			const double Score = ComputeSmartFollowQuadsSeedScore(Candidate);
			if (Score <= -TNumericLimits<double>::Max() * 0.5)
			{
				continue;
			}

			const bool bIsBetterScore = (Score > BestScore + UE_DOUBLE_SMALL_NUMBER);
			const bool bIsTie = !bIsBetterScore && FMath::IsNearlyEqual(Score, BestScore, UE_DOUBLE_SMALL_NUMBER);
			const bool bPreferThisCandidate = (Candidate.CandidateIndex == PreferredCandidateIndex);
			const bool bPreferBestCandidate = (BestCandidateIndex == PreferredCandidateIndex);

			if (BestCandidateIndex == INDEX_NONE
				|| bIsBetterScore
				|| (bIsTie && bPreferThisCandidate && !bPreferBestCandidate)
				|| (bIsTie && bPreferThisCandidate == bPreferBestCandidate && Candidate.CandidateIndex <
					BestCandidateIndex))
			{
				BestCandidateIndex = Candidate.CandidateIndex;
				BestScore = Score;
			}
		}

		return BestCandidateIndex;
	}

	double ComputePropagationMajorSpan(const Scythe::Unwrap::ESmartFollowQuadsMode Mode, const double SourceMajorSpan, const double LengthModeTargetMajorSpan)
	{
		switch (Mode)
		{
		case Scythe::Unwrap::ESmartFollowQuadsMode::Even:
			return SourceMajorSpan;
		case Scythe::Unwrap::ESmartFollowQuadsMode::LengthAverage:
			return 0.5 * (SourceMajorSpan + LengthModeTargetMajorSpan);
		case Scythe::Unwrap::ESmartFollowQuadsMode::Length:
		default:
			return LengthModeTargetMajorSpan;
		}
	}

	bool GetTriangleBounds(const FDynamicMesh3& Mesh, const TArray<int32>& Triangles, FAxisAlignedBox3d& OutBounds)
	{
		OutBounds = FAxisAlignedBox3d::Empty();
		bool bHasAnyPoint = false;

		for (const int32 Tid : Triangles)
		{
			if (!Mesh.IsTriangle(Tid))
			{
				continue;
			}

			const FIndex3i TriVerts = Mesh.GetTriangle(Tid);
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const int32 Vid = TriVerts[Corner];
				if (!Mesh.IsVertex(Vid))
				{
					continue;
				}

				OutBounds.Contain(Mesh.GetVertex(Vid));
				bHasAnyPoint = true;
			}
		}

		return bHasAnyPoint;
	}

#if WITH_EDITOR
	bool GetPreferredLevelEditorViewportClient(FLevelEditorViewportClient*& OutViewportClient)
	{
		OutViewportClient = nullptr;
		if (!GEditor || IsEngineExitRequested())
		{
			return false;
		}

		auto IsValidLevelViewportClient = [](FLevelEditorViewportClient* Candidate) -> bool
		{
			return Candidate && Candidate->Viewport && Candidate->Viewport->GetClient() == Candidate;
		};

		if (IsValidLevelViewportClient(GCurrentLevelEditingViewportClient))
		{
			OutViewportClient = GCurrentLevelEditingViewportClient;
			return true;
		}

		FViewport* ActiveViewport = GEditor->GetActiveViewport();
		for (FLevelEditorViewportClient* LevelVC : GEditor->GetLevelViewportClients())
		{
			if (!IsValidLevelViewportClient(LevelVC))
			{
				continue;
			}

			if (ActiveViewport && LevelVC->Viewport == ActiveViewport)
			{
				OutViewportClient = LevelVC;
				return true;
			}

			if (!OutViewportClient)
			{
				OutViewportClient = LevelVC;
			}
		}

		return OutViewportClient != nullptr;
	}
#endif


}


Scythe::Unwrap::ESmartFollowQuadsMode ToDerivedFollowQuadsMode(const Scythe::Unwrap::EFollowQuadsSpacingMode Mode)
{
	using namespace Scythe::Unwrap;

	switch (Mode)
	{
	case Scythe::Unwrap::EFollowQuadsSpacingMode::Length:
		return ESmartFollowQuadsMode::Length;
	case Scythe::Unwrap::EFollowQuadsSpacingMode::LengthAverage:
		return ESmartFollowQuadsMode::LengthAverage;
	case Scythe::Unwrap::EFollowQuadsSpacingMode::Even:
	default:
		return ESmartFollowQuadsMode::Even;
	}
}


bool Scythe::Unwrap::ApplyPlanarProjection(FDynamicMesh3& Mesh, const int32 UVChannel, const TArray<int32>& Triangles, FTransform MeshLocalToWorld)
{
	if (!Mesh.HasAttributes() || Triangles.Num() == 0)
	{
		return false;
	}
	
	FDynamicMeshUVOverlay* UVOverlay = Mesh.Attributes()->GetUVLayer(UVChannel);
	if (!UVOverlay)
	{
		return false;
	}

	FDynamicMeshUVEditor UVEditor(&Mesh, UVOverlay);
	
	FAxisAlignedBox3d LocalBounds;
	if (!GetTriangleBounds(Mesh, Triangles, LocalBounds))
	{
		return false;
	}

	FLevelEditorViewportClient* ViewportClient = nullptr;
	if (!GetPreferredLevelEditorViewportClient(ViewportClient) || !ViewportClient)
	{
		return false;
	}

	const FRotator ViewRotation = ViewportClient->GetViewRotation();
	const FRotationMatrix ViewRotationMatrix(ViewRotation);

	FVector3d WorldX = FVector3d(ViewRotationMatrix.GetScaledAxis(EAxis::Y));
	FVector3d WorldY = FVector3d(ViewRotationMatrix.GetScaledAxis(EAxis::Z));

	if (!WorldX.Normalize())
	{
		return false;
	}

	WorldY -= FVector3d::DotProduct(WorldY, WorldX) * WorldX;
	if (!WorldY.Normalize())
	{
		return false;
	}

	FVector3d WorldZ = FVector3d::CrossProduct(WorldX, WorldY);
	if (!WorldZ.Normalize())
	{
		return false;
	}
	
	const FTransform WorldToLocal = MeshLocalToWorld.Inverse();

	const FVector3d WorldOrigin = FVector3d(MeshLocalToWorld.TransformPosition((FVector)LocalBounds.Center()));
	const FVector3d LocalOrigin = FVector3d(WorldToLocal.TransformPosition((FVector)WorldOrigin));

	FVector3d LocalX = FVector3d(WorldToLocal.TransformVector((FVector)WorldX));
	FVector3d LocalY = FVector3d(WorldToLocal.TransformVector((FVector)WorldY));

	if (!LocalX.Normalize())
	{
		return false;
	}

	LocalY -= FVector3d::DotProduct(LocalY, LocalX) * LocalX;
	if (!LocalY.Normalize())
	{
		return false;
	}

	FVector3d LocalZ = FVector3d::CrossProduct(LocalX, LocalY);
	if (!LocalZ.Normalize())
	{
		return false;
	}

	FFrame3d ProjectionFrame = FFrame3d(LocalOrigin, LocalX, LocalY, LocalZ);
	UVEditor.SetTriangleUVsFromProjection(Triangles, ProjectionFrame);
	return true;
}

bool Scythe::Unwrap::ApplyConformalProjection(FDynamicMesh3& Mesh, const int32 UVChannel, const TArray<int32>& Triangles)
{
	if (!Mesh.HasAttributes() || Triangles.Num() == 0)
	{
		return false;
	}

	FDynamicMeshUVOverlay* UVOverlay = Mesh.Attributes()->GetUVLayer(UVChannel);
	if (!UVOverlay)
	{
		return false;
	}

	FDynamicMeshUVEditor UVEditor(&Mesh, UVOverlay);
	FMeshConnectedComponents ConnectedComponents(&Mesh);
	ConnectedComponents.FindConnectedTriangles(Triangles);

	if (ConnectedComponents.Num() != 1)
	{
		return false;
	}

	const TArray<int32>& ComponentTris = ConnectedComponents[0].Indices;

	FUVEditResult EditResult;
	for (const int32 Tid : ComponentTris)
	{
		if (UVOverlay->IsSetTriangle(Tid))
		{
			UVOverlay->UnsetTriangle(Tid);
		}
	}

	const bool bComponentSolved = UVEditor.SetTriangleUVsFromFreeBoundaryConformal(ComponentTris, &EditResult);
	if (bComponentSolved)
	{
		Scythe::UV::AlignUVOrientationToWorld(Mesh, *UVOverlay, ComponentTris, EditResult.NewUVElements);
	}

	return bComponentSolved;
}

bool Scythe::Unwrap::ApplySquareProjection(FDynamicMesh3& Mesh, const int32 UVChannel, const TArray<int32>& Triangles)
{
	bool bDistorted = false;
	return ApplySquareProjection(Mesh, UVChannel, Triangles, bDistorted);
}

bool Scythe::Unwrap::ApplySquareProjection(
	FDynamicMesh3& Mesh,
	const int32 UVChannel,
	const TArray<int32>& Triangles,
	bool& bOutDistorted)
{
	bOutDistorted = false;

	if (!Mesh.HasAttributes() || Triangles.Num() == 0)
	{
		UE_LOG(LogTemp, Warning, TEXT("[SquareUnwrap] Early out: missing attributes or empty triangle set."));
		return false;
	}

	FDynamicMeshUVOverlay* UVOverlay = Mesh.Attributes()->GetUVLayer(UVChannel);
	if (!UVOverlay)
	{
		UE_LOG(LogTemp, Warning, TEXT("[SquareUnwrap] Early out: UV channel %d is invalid."), UVChannel);
		return false;
	}

	UE_LOG(LogTemp, Verbose, TEXT("[SquareUnwrap] ApplySquareProjection start: Triangles=%d UVChannel=%d"),
	       Triangles.Num(), UVChannel);

	FMeshConnectedComponents ConnectedComponents(&Mesh);
	ConnectedComponents.FindConnectedTriangles(Triangles);
	UE_LOG(LogTemp, Verbose, TEXT("[SquareUnwrap] Connected components=%d"), ConnectedComponents.Num());

	int32 NumSquareSolved = 0;
	int32 NumFallbackSolved = 0;
	int32 NumFailed = 0;

	struct FSquareSnapshot
	{
		TMap<int32, FIndex3i> TriangleUVs;
		TMap<int32, FVector2f> ElementUVs;
		TMap<int32, int32> ElementParents;
	};

	for (int32 CompIdx = 0; CompIdx < ConnectedComponents.Num(); ++CompIdx)
	{
		const TArray<int32>& ComponentTris = ConnectedComponents[CompIdx].Indices;
		UE_LOG(LogTemp, Verbose, TEXT("[SquareUnwrap] Component %d begin: Tris=%d"), CompIdx, ComponentTris.Num());

		if (ComponentTris.Num() == 0)
		{
			++NumFailed;
			UE_LOG(LogTemp, Warning, TEXT("[SquareUnwrap] Component %d failed: empty component triangle list."),
			       CompIdx);
			continue;
		}

		FDynamicMesh3 Submesh(EMeshComponents::None);
		Submesh.EnableTriangleGroups();
		Submesh.EnableAttributes();
		Submesh.Attributes()->SetNumUVLayers(1);

		TMap<int32, int32> BaseToSolveV;
		TArray<int32> SolveToBaseV;
		TArray<int32> SolveToBaseT;
		TArray<int32> SolveComponentTris;
		bool bBuildFailed = false;

		for (const int32 BaseTriID : ComponentTris)
		{
			if (!Mesh.IsTriangle(BaseTriID))
			{
				continue;
			}

			const FIndex3i BaseTri = Mesh.GetTriangle(BaseTriID);
			FIndex3i SolveTri = FIndex3i::Invalid();
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				int32* ExistingSolveVid = BaseToSolveV.Find(BaseTri[Corner]);
				if (!ExistingSolveVid)
				{
					const int32 NewSolveVid = Submesh.AppendVertex(Mesh.GetVertex(BaseTri[Corner]));
					check(NewSolveVid == SolveToBaseV.Num());
					SolveToBaseV.Add(BaseTri[Corner]);
					BaseToSolveV.Add(BaseTri[Corner], NewSolveVid);
					ExistingSolveVid = BaseToSolveV.Find(BaseTri[Corner]);
				}

				SolveTri[Corner] = *ExistingSolveVid;
			}

			const int32 NewSolveTriID = Submesh.AppendTriangle(SolveTri, Mesh.GetTriangleGroup(BaseTriID));
			if (NewSolveTriID < 0)
			{
				bBuildFailed = true;
				break;
			}

			check(NewSolveTriID == SolveToBaseT.Num());
			SolveToBaseT.Add(BaseTriID);
			SolveComponentTris.Add(NewSolveTriID);
		}

		if (bBuildFailed || SolveComponentTris.Num() == 0)
		{
			++NumFailed;
			UE_LOG(LogTemp, Warning,
			       TEXT("[SquareUnwrap] Component %d failed: solve mesh build failed or yielded zero triangles."),
			       CompIdx);
			continue;
		}

		UE_LOG(
			LogTemp,
			Verbose,
			TEXT("[SquareUnwrap] Component %d solve mesh: Verts=%d Tris=%d"),
			CompIdx,
			Submesh.VertexCount(),
			SolveComponentTris.Num());

		FDynamicMeshUVOverlay* SolveUV = Submesh.Attributes()->PrimaryUV();
		if (!SolveUV)
		{
			++NumFailed;
			UE_LOG(LogTemp, Warning, TEXT("[SquareUnwrap] Component %d failed: missing solve UV overlay."), CompIdx);
			continue;
		}

		// SolveUV->CreatePerVertex(0.f); // THIS IS FOR 5.7 ONLY SO WE'RE MAKING OUR OWN FUNCTION INSTEAD BELOW
		CreatePerVertexUVOverlay(*SolveUV, 0.f);
		
		FDynamicMeshUVEditor SolveUVEditor(&Submesh, SolveUV);

		auto CopyCurrentSolveUVsToBase = [&]()
		{
			TMap<int32, int32> SolveElemToBaseElem;
			for (const int32 SolveTriID : SolveComponentTris)
			{
				if (!SolveUV->IsSetTriangle(SolveTriID) || !SolveToBaseT.IsValidIndex(SolveTriID))
				{
					continue;
				}

				const FIndex3i SolveUVTri = SolveUV->GetTriangle(SolveTriID);
				FIndex3i BaseUVTri = FIndex3i::Invalid();
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					const int32 SolveElemID = SolveUVTri[Corner];
					int32* ExistingBaseElem = SolveElemToBaseElem.Find(SolveElemID);
					if (!ExistingBaseElem)
					{
						const int32 BaseElemID = UVOverlay->AppendElement(SolveUV->GetElement(SolveElemID));
						const int32 SolveParentV = SolveUV->GetParentVertex(SolveElemID);
						if (SolveToBaseV.IsValidIndex(SolveParentV))
						{
							UVOverlay->SetParentVertex(BaseElemID, SolveToBaseV[SolveParentV]);
						}
						SolveElemToBaseElem.Add(SolveElemID, BaseElemID);
						ExistingBaseElem = SolveElemToBaseElem.Find(SolveElemID);
					}

					BaseUVTri[Corner] = *ExistingBaseElem;
				}

				if (BaseUVTri.A != IndexConstants::InvalidID
					&& BaseUVTri.B != IndexConstants::InvalidID
					&& BaseUVTri.C != IndexConstants::InvalidID)
				{
					UVOverlay->SetTriangle(SolveToBaseT[SolveTriID], BaseUVTri);
				}
			}
		};

		auto CaptureCurrentSnapshot = [&]() -> FSquareSnapshot
		{
			FSquareSnapshot Snapshot;
			for (const int32 SolveTriID : SolveComponentTris)
			{
				if (!SolveUV->IsSetTriangle(SolveTriID))
				{
					continue;
				}

				const FIndex3i UVTri = SolveUV->GetTriangle(SolveTriID);
				Snapshot.TriangleUVs.Add(SolveTriID, UVTri);
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					const int32 ElemID = UVTri[Corner];
					if (!Snapshot.ElementUVs.Contains(ElemID))
					{
						Snapshot.ElementUVs.Add(ElemID, SolveUV->GetElement(ElemID));
						Snapshot.ElementParents.Add(ElemID, SolveUV->GetParentVertex(ElemID));
					}
				}
			}

			return Snapshot;
		};

		auto CopySnapshotToBase = [&](const FSquareSnapshot& Snapshot)
		{
			TMap<int32, int32> SolveElemToBaseElem;
			for (const int32 SolveTriID : SolveComponentTris)
			{
				const FIndex3i* SolveUVTri = Snapshot.TriangleUVs.Find(SolveTriID);
				if (!SolveUVTri || !SolveToBaseT.IsValidIndex(SolveTriID))
				{
					continue;
				}

				FIndex3i BaseUVTri = FIndex3i::Invalid();
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					const int32 SolveElemID = (*SolveUVTri)[Corner];
					int32* ExistingBaseElem = SolveElemToBaseElem.Find(SolveElemID);
					if (!ExistingBaseElem)
					{
						const FVector2f* ElemUV = Snapshot.ElementUVs.Find(SolveElemID);
						const int32* SolveParentV = Snapshot.ElementParents.Find(SolveElemID);
						if (!ElemUV || !SolveParentV || !SolveToBaseV.IsValidIndex(*SolveParentV))
						{
							continue;
						}

						const int32 BaseElemID = UVOverlay->AppendElement(*ElemUV);
						UVOverlay->SetParentVertex(BaseElemID, SolveToBaseV[*SolveParentV]);
						SolveElemToBaseElem.Add(SolveElemID, BaseElemID);
						ExistingBaseElem = SolveElemToBaseElem.Find(SolveElemID);
					}

					BaseUVTri[Corner] = *ExistingBaseElem;
				}

				if (BaseUVTri.A != IndexConstants::InvalidID
					&& BaseUVTri.B != IndexConstants::InvalidID
					&& BaseUVTri.C != IndexConstants::InvalidID)
				{
					UVOverlay->SetTriangle(SolveToBaseT[SolveTriID], BaseUVTri);
				}
			}
		};

		FUVEditResult InitialConformalResult;
		const bool bInitialConformalSolved = SolveUVEditor.SetTriangleUVsFromFreeBoundaryConformal(
			SolveComponentTris, &InitialConformalResult);
		if (!bInitialConformalSolved)
		{
			++NumFailed;
			UE_LOG(LogTemp, Warning, TEXT("[SquareUnwrap] Component %d failed: initial conformal solve failed."),
			       CompIdx);
			continue;
		}

		Scythe::UV::AlignUVOrientationToWorld(Submesh, *SolveUV, SolveComponentTris,
		                                               InitialConformalResult.NewUVElements);
		FSquareSnapshot InitialSnapshot = CaptureCurrentSnapshot();

		auto ApplyFallbackConformal = [&](const FString& Reason) -> void
		{
			if (InitialSnapshot.TriangleUVs.Num() > 0)
			{
				CopySnapshotToBase(InitialSnapshot);
				++NumFallbackSolved;
				UE_LOG(
					LogTemp,
					Verbose,
					TEXT("[SquareUnwrap] Component %d fallback to initial conformal: %s"),
					CompIdx,
					*Reason);
			}
			else
			{
				++NumFailed;
				UE_LOG(
					LogTemp,
					Warning,
					TEXT("[SquareUnwrap] Component %d failed with no fallback snapshot: %s"),
					CompIdx,
					*Reason);
			}
		};

		FMeshRegionBoundaryLoops Loops(&Submesh, SolveComponentTris, true);
		if (Loops.bFailed || Loops.Num() == 0)
		{
			ApplyFallbackConformal(TEXT("Boundary loop extraction failed."));
			continue;
		}

		int32 OuterLoopIdx = IndexConstants::InvalidID;
		int32 BestLoopVerts = -1;
		double BestLoopPerimeter = -1.0;
		for (int32 LoopIdx = 0; LoopIdx < Loops.Num(); ++LoopIdx)
		{
			const auto& Loop = Loops.Loops[LoopIdx];
			const int32 NumVerts = Loop.Vertices.Num();
			if (NumVerts < 4)
			{
				continue;
			}

			double Perimeter = 0.0;
			for (int32 i = 0; i < NumVerts; ++i)
			{
				const int32 A = Loop.Vertices[i];
				const int32 B = Loop.Vertices[(i + 1) % NumVerts];
				Perimeter += (Submesh.GetVertex(A) - Submesh.GetVertex(B)).Length();
			}

			if (NumVerts > BestLoopVerts || (NumVerts == BestLoopVerts && Perimeter > BestLoopPerimeter))
			{
				BestLoopVerts = NumVerts;
				BestLoopPerimeter = Perimeter;
				OuterLoopIdx = LoopIdx;
			}
		}

		if (!Loops.Loops.IsValidIndex(OuterLoopIdx))
		{
			ApplyFallbackConformal(TEXT("Failed to choose an outer boundary loop."));
			continue;
		}

		TArray<int32> BoundaryVerts = Loops.Loops[OuterLoopIdx].Vertices;
		if (BoundaryVerts.Num() > 1 && BoundaryVerts[0] == BoundaryVerts.Last())
		{
			BoundaryVerts.Pop();
		}

		if (BoundaryVerts.Num() < 4)
		{
			ApplyFallbackConformal(TEXT("Outer boundary loop has fewer than 4 vertices."));
			continue;
		}

		UE_LOG(
			LogTemp,
			Verbose,
			TEXT("[SquareUnwrap] Component %d boundary: loops=%d usingOuterLoop=%d verts=%d perimeter=%.6f"),
			CompIdx,
			Loops.Num(),
			OuterLoopIdx,
			BoundaryVerts.Num(),
			BestLoopPerimeter);

		auto FindBoundaryElementForVertex = [&](const int32 Vid, int32& OutElemID, FVector2d& OutUV) -> bool
		{
			for (const int32 TID : SolveComponentTris)
			{
				if (!Submesh.IsTriangle(TID) || !SolveUV->IsSetTriangle(TID))
				{
					continue;
				}

				const FIndex3i TV = Submesh.GetTriangle(TID);
				const FIndex3i UVT = SolveUV->GetTriangle(TID);
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					if (TV[Corner] != Vid)
					{
						continue;
					}

					const int32 ElemID = UVT[Corner];
					if (!SolveUV->IsElement(ElemID))
					{
						continue;
					}

					OutElemID = ElemID;
					OutUV = FVector2d(SolveUV->GetElement(ElemID));
					return true;
				}
			}

			return false;
		};

		TArray<int32> BoundaryElements;
		TArray<FVector2d> BoundaryUVs;
		BoundaryElements.SetNum(BoundaryVerts.Num());
		BoundaryUVs.SetNum(BoundaryVerts.Num());
		bool bBoundarySampleFailed = false;

		for (int32 i = 0; i < BoundaryVerts.Num(); ++i)
		{
			int32 ElemID = IndexConstants::InvalidID;
			FVector2d ElemUV = FVector2d::Zero();
			if (!FindBoundaryElementForVertex(BoundaryVerts[i], ElemID, ElemUV))
			{
				bBoundarySampleFailed = true;
				break;
			}

			BoundaryElements[i] = ElemID;
			BoundaryUVs[i] = ElemUV;
		}

		if (bBoundarySampleFailed)
		{
			ApplyFallbackConformal(TEXT("Failed to sample boundary UV elements."));
			continue;
		}

		double SignedArea2 = 0.0;
		for (int32 i = 0; i < BoundaryUVs.Num(); ++i)
		{
			const FVector2d A = BoundaryUVs[i];
			const FVector2d B = BoundaryUVs[(i + 1) % BoundaryUVs.Num()];
			SignedArea2 += (A.X * B.Y - B.X * A.Y);
		}

		// DreamUV-style signed-angle logic used below expects CW boundary ordering.
		// If the loop is CCW (positive signed area), flip it to CW before computing corner angles.
		if (SignedArea2 > 0.0)
		{
			Algo::Reverse(BoundaryVerts);
			Algo::Reverse(BoundaryElements);
			Algo::Reverse(BoundaryUVs);
			UE_LOG(
				LogTemp,
				Verbose,
				TEXT(
					"[SquareUnwrap] Component %d boundary orientation was CCW (SignedArea2=%.6f); reversed to CW for angle analysis."
				),
				CompIdx,
				SignedArea2);
		}
		else
		{
			UE_LOG(
				LogTemp,
				Verbose,
				TEXT("[SquareUnwrap] Component %d boundary orientation already CW (SignedArea2=%.6f)."),
				CompIdx,
				SignedArea2);
		}

		TArray<double> BoundaryAnglesDeg;
		BoundaryAnglesDeg.SetNum(BoundaryUVs.Num());
		bool bAngleDegenerate = false;
		bool bConcaveHardFail = false;
		int32 AcuteCount = 0;
		const FFrame3d WorldProjectionFrame = Scythe::UV::ComputePlanarProjectionFrameFromTriangles(
			Submesh, SolveComponentTris);

		for (int32 i = 0; i < BoundaryUVs.Num(); ++i)
		{
			const int32 Prev = (i - 1 + BoundaryUVs.Num()) % BoundaryUVs.Num();
			const int32 Next = (i + 1) % BoundaryUVs.Num();

			const FVector2d V1(
				BoundaryUVs[Prev].Y - BoundaryUVs[i].Y,
				BoundaryUVs[Prev].X - BoundaryUVs[i].X);
			const FVector2d V2(
				BoundaryUVs[Next].Y - BoundaryUVs[i].Y,
				BoundaryUVs[Next].X - BoundaryUVs[i].X);

			if (V1.SquaredLength() <= UE_DOUBLE_SMALL_NUMBER || V2.SquaredLength() <= UE_DOUBLE_SMALL_NUMBER)
			{
				bAngleDegenerate = true;
				break;
			}

			const double Cross = (V1.X * V2.Y) - (V1.Y * V2.X);
			const double Dot = V1.Dot(V2);
			double Angle = -FMath::RadiansToDegrees(FMath::Atan2(Cross, Dot));
			if (Angle < 0.0)
			{
				Angle += 360.0;
			}

			BoundaryAnglesDeg[i] = Angle;
			if (Angle > 230.0)
			{
				bConcaveHardFail = true;
			}
			if (Angle < 100.0)
			{
				++AcuteCount;
			}
		}

		if (bAngleDegenerate)
		{
			ApplyFallbackConformal(TEXT("Degenerate boundary angle vectors."));
			continue;
		}

		if (bConcaveHardFail)
		{
			ApplyFallbackConformal(TEXT("Boundary concavity exceeded hard threshold (>230 degrees)."));
			continue;
		}

		struct FAngleCandidate
		{
			int32 Index = IndexConstants::InvalidID;
			double Angle = 360.0;
		};

		TArray<FAngleCandidate> AngleCandidates;
		AngleCandidates.Reserve(BoundaryAnglesDeg.Num());
		for (int32 i = 0; i < BoundaryAnglesDeg.Num(); ++i)
		{
			FAngleCandidate Candidate;
			Candidate.Index = i;
			Candidate.Angle = BoundaryAnglesDeg[i];
			AngleCandidates.Add(Candidate);
		}
		AngleCandidates.Sort([](const FAngleCandidate& A, const FAngleCandidate& B)
		{
			if (A.Angle == B.Angle)
			{
				return A.Index < B.Index;
			}
			return A.Angle < B.Angle;
		});

		if (AngleCandidates.Num() < 4)
		{
			ApplyFallbackConformal(TEXT("Not enough corner candidates."));
			continue;
		}

		TArray<bool> BoundaryIsCorner;
		BoundaryIsCorner.Init(false, BoundaryVerts.Num());
		for (int32 CornerIdx = 0; CornerIdx < 4; ++CornerIdx)
		{
			BoundaryIsCorner[AngleCandidates[CornerIdx].Index] = true;
		}

		bOutDistorted = (AcuteCount > 4) || (AngleCandidates[3].Angle > 125.0);

		int32 RotateOffset = 0;
		double BestCornerProjY = TNumericLimits<double>::Max();
		double BestCornerProjX = TNumericLimits<double>::Max();
		for (int32 i = 0; i < BoundaryVerts.Num(); ++i)
		{
			if (!BoundaryIsCorner[i])
			{
				continue;
			}

			const FVector2d Proj = WorldProjectionFrame.ToPlaneUV(Submesh.GetVertex(BoundaryVerts[i]), 2);
			const bool bBetterY = Proj.Y < (BestCornerProjY - UE_DOUBLE_SMALL_NUMBER);
			const bool bTieY = FMath::Abs(Proj.Y - BestCornerProjY) <= UE_DOUBLE_SMALL_NUMBER;
			const bool bBetterX = Proj.X < BestCornerProjX;
			if (bBetterY || (bTieY && bBetterX))
			{
				BestCornerProjY = Proj.Y;
				BestCornerProjX = Proj.X;
				RotateOffset = i;
			}
		}
		UE_LOG(
			LogTemp,
			Verbose,
			TEXT("[SquareUnwrap] Component %d world anchor corner: BoundaryIdx=%d Proj=(%.6f, %.6f)"),
			CompIdx,
			RotateOffset,
			BestCornerProjX,
			BestCornerProjY);

		if (RotateOffset > 0)
		{
			TArray<int32> RotatedVerts;
			TArray<int32> RotatedElements;
			TArray<FVector2d> RotatedUVs;
			TArray<bool> RotatedCorners;
			RotatedVerts.Reserve(BoundaryVerts.Num());
			RotatedElements.Reserve(BoundaryElements.Num());
			RotatedUVs.Reserve(BoundaryUVs.Num());
			RotatedCorners.Reserve(BoundaryIsCorner.Num());

			for (int32 i = 0; i < BoundaryVerts.Num(); ++i)
			{
				const int32 Src = (i + RotateOffset) % BoundaryVerts.Num();
				RotatedVerts.Add(BoundaryVerts[Src]);
				RotatedElements.Add(BoundaryElements[Src]);
				RotatedUVs.Add(BoundaryUVs[Src]);
				RotatedCorners.Add(BoundaryIsCorner[Src]);
			}

			BoundaryVerts = MoveTemp(RotatedVerts);
			BoundaryElements = MoveTemp(RotatedElements);
			BoundaryUVs = MoveTemp(RotatedUVs);
			BoundaryIsCorner = MoveTemp(RotatedCorners);
		}

		TArray<int32> OrderedCornerIndices;
		OrderedCornerIndices.Reserve(4);
		for (int32 i = 0; i < BoundaryIsCorner.Num(); ++i)
		{
			if (BoundaryIsCorner[i])
			{
				OrderedCornerIndices.Add(i);
			}
		}

		if (OrderedCornerIndices.Num() != 4)
		{
			ApplyFallbackConformal(TEXT("Corner extraction failed to produce exactly four ordered corners."));
			continue;
		}

		auto RebuildOrderedCornerIndices = [&]() -> bool
		{
			OrderedCornerIndices.Reset();
			OrderedCornerIndices.Reserve(4);
			for (int32 i = 0; i < BoundaryIsCorner.Num(); ++i)
			{
				if (BoundaryIsCorner[i])
				{
					OrderedCornerIndices.Add(i);
				}
			}
			return OrderedCornerIndices.Num() == 4;
		};

		auto ReverseBoundaryOrderKeepingStart = [&]()
		{
			TArray<int32> ReversedVerts;
			TArray<int32> ReversedElements;
			TArray<FVector2d> ReversedUVs;
			TArray<bool> ReversedCorners;
			ReversedVerts.SetNum(BoundaryVerts.Num());
			ReversedElements.SetNum(BoundaryElements.Num());
			ReversedUVs.SetNum(BoundaryUVs.Num());
			ReversedCorners.SetNum(BoundaryIsCorner.Num());

			ReversedVerts[0] = BoundaryVerts[0];
			ReversedElements[0] = BoundaryElements[0];
			ReversedUVs[0] = BoundaryUVs[0];
			ReversedCorners[0] = BoundaryIsCorner[0];
			for (int32 i = 1; i < BoundaryVerts.Num(); ++i)
			{
				const int32 Src = BoundaryVerts.Num() - i;
				ReversedVerts[i] = BoundaryVerts[Src];
				ReversedElements[i] = BoundaryElements[Src];
				ReversedUVs[i] = BoundaryUVs[Src];
				ReversedCorners[i] = BoundaryIsCorner[Src];
			}

			BoundaryVerts = MoveTemp(ReversedVerts);
			BoundaryElements = MoveTemp(ReversedElements);
			BoundaryUVs = MoveTemp(ReversedUVs);
			BoundaryIsCorner = MoveTemp(ReversedCorners);
		};

		{
			const int32 Corner0 = OrderedCornerIndices[0];
			const int32 CornerFwd = OrderedCornerIndices[1];
			const int32 CornerRev = OrderedCornerIndices[3];
			const FVector2d P0 = WorldProjectionFrame.ToPlaneUV(Submesh.GetVertex(BoundaryVerts[Corner0]), 2);
			const FVector2d PFwd = WorldProjectionFrame.ToPlaneUV(Submesh.GetVertex(BoundaryVerts[CornerFwd]), 2);
			const FVector2d PRev = WorldProjectionFrame.ToPlaneUV(Submesh.GetVertex(BoundaryVerts[CornerRev]), 2);
			const double ForwardDeltaX = PFwd.X - P0.X;
			const double ReverseDeltaX = PRev.X - P0.X;
			if (ForwardDeltaX < ReverseDeltaX)
			{
				ReverseBoundaryOrderKeepingStart();
				if (!RebuildOrderedCornerIndices())
				{
					ApplyFallbackConformal(TEXT("Corner extraction failed after boundary direction correction."));
					continue;
				}
				UE_LOG(
					LogTemp,
					Verbose,
					TEXT(
						"[SquareUnwrap] Component %d corrected boundary direction for world +U (ForwardDX=%.6f ReverseDX=%.6f)."
					),
					CompIdx,
					ForwardDeltaX,
					ReverseDeltaX);
			}
			else
			{
				UE_LOG(
					LogTemp,
					Verbose,
					TEXT(
						"[SquareUnwrap] Component %d kept boundary direction for world +U (ForwardDX=%.6f ReverseDX=%.6f)."
					),
					CompIdx,
					ForwardDeltaX,
					ReverseDeltaX);
			}
		}

		// Pick the start corner order that best matches the world projection frame:
		// side 0 should run mostly toward +X (horizontal), side 1 mostly vertical.
		{
			auto EvaluateCornerShift = [&](const int32 Shift, double& OutScore, FVector2d& OutSide0, FVector2d& OutSide1) -> bool
			{
				if (OrderedCornerIndices.Num() != 4)
				{
					return false;
				}

				const int32 Corner0 = OrderedCornerIndices[(0 + Shift) % 4];
				const int32 Corner1 = OrderedCornerIndices[(1 + Shift) % 4];
				const int32 Corner2 = OrderedCornerIndices[(2 + Shift) % 4];
				if (!BoundaryVerts.IsValidIndex(Corner0)
					|| !BoundaryVerts.IsValidIndex(Corner1)
					|| !BoundaryVerts.IsValidIndex(Corner2))
				{
					return false;
				}

				const FVector2d P0 = WorldProjectionFrame.ToPlaneUV(Submesh.GetVertex(BoundaryVerts[Corner0]), 2);
				const FVector2d P1 = WorldProjectionFrame.ToPlaneUV(Submesh.GetVertex(BoundaryVerts[Corner1]), 2);
				const FVector2d P2 = WorldProjectionFrame.ToPlaneUV(Submesh.GetVertex(BoundaryVerts[Corner2]), 2);
				OutSide0 = P1 - P0;
				OutSide1 = P2 - P1;

				const double Side0HorizontalPosX = OutSide0.X - FMath::Abs(OutSide0.Y);
				const double Side1Vertical = FMath::Abs(OutSide1.Y) - FMath::Abs(OutSide1.X);
				const double StabilityBonus = 0.01 * (FMath::Abs(OutSide0.X) + FMath::Abs(OutSide1.Y));
				OutScore = Side0HorizontalPosX + Side1Vertical + StabilityBonus;
				return true;
			};

			int32 BestShift = 0;
			double BestScore = -TNumericLimits<double>::Max();
			FVector2d BestSide0 = FVector2d::Zero();
			FVector2d BestSide1 = FVector2d::Zero();
			for (int32 Shift = 0; Shift < 4; ++Shift)
			{
				double Score = 0.0;
				FVector2d Side0 = FVector2d::Zero();
				FVector2d Side1 = FVector2d::Zero();
				if (!EvaluateCornerShift(Shift, Score, Side0, Side1))
				{
					continue;
				}
				if (Score > BestScore)
				{
					BestScore = Score;
					BestShift = Shift;
					BestSide0 = Side0;
					BestSide1 = Side1;
				}
			}

			if (BestShift != 0)
			{
				TArray<int32> ShiftedCorners;
				ShiftedCorners.Reserve(4);
				for (int32 i = 0; i < 4; ++i)
				{
					ShiftedCorners.Add(OrderedCornerIndices[(i + BestShift) % 4]);
				}
				OrderedCornerIndices = MoveTemp(ShiftedCorners);
			}

			UE_LOG(
				LogTemp,
				Verbose,
				TEXT(
					"[SquareUnwrap] Component %d corner order shift=%d score=%.6f side0=(%.6f, %.6f) side1=(%.6f, %.6f)"
				),
				CompIdx,
				BestShift,
				BestScore,
				BestSide0.X,
				BestSide0.Y,
				BestSide1.X,
				BestSide1.Y);
		}

		UE_LOG(
			LogTemp,
			Verbose,
			TEXT(
				"[SquareUnwrap] Component %d corner metrics: AcuteCount=%d FourthAngle=%.3f Distorted=%d Corners=[%d %d %d %d]"
			),
			CompIdx,
			AcuteCount,
			AngleCandidates[3].Angle,
			bOutDistorted ? 1 : 0,
			OrderedCornerIndices[0],
			OrderedCornerIndices[1],
			OrderedCornerIndices[2],
			OrderedCornerIndices[3]);

		TSet<int32> PinnedElementIDs;
		double SideLengths[4] = {0.0, 0.0, 0.0, 0.0};
		bool bSideSetupFailed = false;

		for (int32 Side = 0; Side < 4; ++Side)
		{
			const int32 Start = OrderedCornerIndices[Side];
			const int32 End = OrderedCornerIndices[(Side + 1) % 4];

			TArray<int32> SideBoundaryIndices;
			SideBoundaryIndices.Add(Start);
			int32 Walk = Start;
			while (Walk != End)
			{
				Walk = (Walk + 1) % BoundaryVerts.Num();
				SideBoundaryIndices.Add(Walk);
			}

			if (SideBoundaryIndices.Num() < 2)
			{
				ApplyFallbackConformal(FString::Printf(TEXT("Side %d had fewer than 2 boundary points."), Side));
				bSideSetupFailed = true;
				break;
			}

			TArray<double> SideCumDist;
			SideCumDist.SetNum(SideBoundaryIndices.Num());
			SideCumDist[0] = 0.0;
			double TotalLength = 0.0;
			for (int32 i = 1; i < SideBoundaryIndices.Num(); ++i)
			{
				const int32 PrevIdx = SideBoundaryIndices[i - 1];
				const int32 CurrIdx = SideBoundaryIndices[i];
				const FVector3d A = Submesh.GetVertex(BoundaryVerts[PrevIdx]);
				const FVector3d B = Submesh.GetVertex(BoundaryVerts[CurrIdx]);
				TotalLength += (B - A).Length();
				SideCumDist[i] = TotalLength;
			}

			SideLengths[Side] = TotalLength;

			for (int32 i = 0; i < SideBoundaryIndices.Num(); ++i)
			{
				const int32 BoundaryIdx = SideBoundaryIndices[i];
				const int32 ElemID = BoundaryElements[BoundaryIdx];
				const double T = (TotalLength > 1e-12) ? (SideCumDist[i] / TotalLength) : 0.0;

				FVector2d TargetUV = FVector2d::Zero();
				switch (Side)
				{
				case 0:
					TargetUV = FVector2d(T, 0.0);
					break;
				case 1:
					TargetUV = FVector2d(1.0, T);
					break;
				case 2:
					TargetUV = FVector2d(1.0 - T, 1.0);
					break;
				case 3:
				default:
					TargetUV = FVector2d(0.0, 1.0 - T);
					break;
				}

				SolveUV->SetElement(ElemID, FVector2f(TargetUV));
				PinnedElementIDs.Add(ElemID);
			}
		}
		if (bSideSetupFailed)
		{
			continue;
		}

		UE_LOG(
			LogTemp,
			Verbose,
			TEXT("[SquareUnwrap] Component %d side lengths: [%.6f %.6f %.6f %.6f], pinnedElements=%d"),
			CompIdx,
			SideLengths[0],
			SideLengths[1],
			SideLengths[2],
			SideLengths[3],
			PinnedElementIDs.Num());

		if (PinnedElementIDs.Num() < 4)
		{
			ApplyFallbackConformal(TEXT("Pinned boundary element count was too low."));
			continue;
		}

		{
			FUVEditResult PinnedConformalResult;
			const bool bPinnedConformalSolved = SolveUVEditor.SetTriangleUVsFromFreeBoundaryConformal(
				SolveComponentTris,
				PinnedElementIDs,
				&PinnedConformalResult);
			if (!bPinnedConformalSolved)
			{
				ApplyFallbackConformal(TEXT("Pinned conformal solve failed."));
				continue;
			}
		}

		{
			const double BaseWidth = 0.5 * (SideLengths[0] + SideLengths[2]);
			const double BaseHeight = 0.5 * (SideLengths[1] + SideLengths[3]);
			if (BaseWidth <= 1e-12 || BaseHeight <= 1e-12)
			{
				ApplyFallbackConformal(TEXT("Aspect scaling failed due to degenerate side lengths."));
				continue;
			}

			TSet<int32> ComponentElemSet;
			for (const int32 TID : SolveComponentTris)
			{
				if (!SolveUV->IsSetTriangle(TID))
				{
					continue;
				}

				const FIndex3i UVTri = SolveUV->GetTriangle(TID);
				ComponentElemSet.Add(UVTri.A);
				ComponentElemSet.Add(UVTri.B);
				ComponentElemSet.Add(UVTri.C);
			}

			if (ComponentElemSet.Num() == 0)
			{
				ApplyFallbackConformal(TEXT("No solve UV elements were available for aspect scaling."));
				continue;
			}

			FVector2d UVMin(TNumericLimits<double>::Max(), TNumericLimits<double>::Max());
			FVector2d UVMax(-TNumericLimits<double>::Max(), -TNumericLimits<double>::Max());
			for (const int32 ElemID : ComponentElemSet)
			{
				if (!SolveUV->IsElement(ElemID))
				{
					continue;
				}

				const FVector2d UV = FVector2d(SolveUV->GetElement(ElemID));
				UVMin.X = FMath::Min(UVMin.X, UV.X);
				UVMin.Y = FMath::Min(UVMin.Y, UV.Y);
				UVMax.X = FMath::Max(UVMax.X, UV.X);
				UVMax.Y = FMath::Max(UVMax.Y, UV.Y);
			}

			const double BoundsWidth = UVMax.X - UVMin.X;
			const double BoundsHeight = UVMax.Y - UVMin.Y;
			if (BoundsWidth <= 1e-12 || BoundsHeight <= 1e-12)
			{
				ApplyFallbackConformal(TEXT("UV bounds were degenerate after pinned solve."));
				continue;
			}

			// Keep square side-to-axis mapping stable:
			// side 0/2 length drives U scale, side 1/3 length drives V scale.
			// Do not force the larger side onto U; that causes 90-degree-looking
			// scale/orientation mismatches on tall regions (eg. arch undersides).
			const double ScaleX = BaseWidth;
			const double ScaleY = BaseHeight;

			for (const int32 ElemID : ComponentElemSet)
			{
				if (!SolveUV->IsElement(ElemID))
				{
					continue;
				}

				FVector2d UV = FVector2d(SolveUV->GetElement(ElemID));
				UV.X = (UV.X - UVMin.X) / BoundsWidth;
				UV.Y = (UV.Y - UVMin.Y) / BoundsHeight;
				UV.X *= ScaleX;
				UV.Y *= ScaleY;
				SolveUV->SetElement(ElemID, FVector2f(UV));
			}

			UE_LOG(
				LogTemp,
				Verbose,
				TEXT(
					"[SquareUnwrap] Component %d aspect scale applied: Base=(%.6f, %.6f) Scale=(%.6f, %.6f) Bounds=(%.6f, %.6f)"
				),
				CompIdx,
				BaseWidth,
				BaseHeight,
				ScaleX,
				ScaleY,
				BoundsWidth,
				BoundsHeight);
		}

		CopyCurrentSolveUVsToBase();
		++NumSquareSolved;
		UE_LOG(LogTemp, Verbose, TEXT("[SquareUnwrap] Component %d square solve applied successfully."), CompIdx);
		continue;
	}

	const int32 NumSucceeded = NumSquareSolved + NumFallbackSolved;
	UE_LOG(
		LogTemp,
		Verbose,
		TEXT("[SquareUnwrap] ApplySquareProjection finished: squareSolved=%d fallbackSolved=%d failed=%d"),
		NumSquareSolved,
		NumFallbackSolved,
		NumFailed);

	return NumSucceeded > 0;
}

bool Scythe::Unwrap::ApplyFollowQuadsProjection(
	FDynamicMesh3& Mesh,
	const int32 UVChannel,
	const TArray<int32>& Triangles,
	const FFollowQuadsProjectionOptions& Options,
	FFollowQuadsTrackReference* OutTrackReference)
{
	if (OutTrackReference)
	{
		OutTrackReference->Reset();
	}

	if (!Mesh.HasAttributes() || Triangles.Num() == 0)
	{
		return false;
	}

	FDynamicMeshUVOverlay* UVOverlay = Mesh.Attributes()->GetUVLayer(UVChannel);
	if (!UVOverlay)
	{
		return false;
	}

	UE_LOG(LogTemp, Warning, TEXT("[FollowQuads] ApplyFollowQuadsProjection: Triangles=%d"), Triangles.Num());

	FMeshConnectedComponents ConnectedComponents(&Mesh);
	ConnectedComponents.FindConnectedTriangles(Triangles);
	UE_LOG(LogTemp, Warning, TEXT("[FollowQuads] Connected components=%d"), ConnectedComponents.Num());

	const bool bCanCaptureFollowQuadsTrackReference = (ConnectedComponents.Num() == 1);
	FFollowQuadsTrackReference CapturedFollowQuadsTrackReference;

	auto LocalAxisFromSide = [](const int32 Side) -> int32
	{
		return Side & 1;
	};

	auto ColumnPairKey = [](const int32 A, const int32 B) -> uint64
	{
		const uint32 MinC = (uint32)FMath::Min(A, B);
		const uint32 MaxC = (uint32)FMath::Max(A, B);
		return (uint64(MinC) << 32) | uint64(MaxC);
	};

	for (int32 CompIdx = 0; CompIdx < ConnectedComponents.Num(); ++CompIdx)
	{
		const TArray<int32>& ComponentTris = ConnectedComponents[CompIdx].Indices;

		struct FRegionCell
		{
			int32 GroupID = IndexConstants::InvalidID;
			Scythe::UV::FQuadLikeRegion Region;
			int32 Neighbors[4] = {
				IndexConstants::InvalidID, IndexConstants::InvalidID, IndexConstants::InvalidID,
				IndexConstants::InvalidID
			};
			int8 NeighborSides[4] = {-1, -1, -1, -1};
			int32 NeighborLinkIndices[4] = {
				IndexConstants::InvalidID, IndexConstants::InvalidID, IndexConstants::InvalidID,
				IndexConstants::InvalidID
			};
		};

		struct FAdjacencyLink
		{
			int32 CellA = IndexConstants::InvalidID;
			int8 SideA = -1;
			int32 CellB = IndexConstants::InvalidID;
			int8 SideB = -1;
			TArray<int32> SharedEdges;
			double SharedEdgeLength3D = 0.0;
		};

		enum class EWrapKind : uint8
		{
			Open,
			PeriodicOneAxis,
			PeriodicTwoAxis,
			Invalid
		};

		struct FWrapInfo
		{
			EWrapKind Kind = EWrapKind::Open;
			int32 WrapAxis = IndexConstants::InvalidID;
			int32 OpenAxis = IndexConstants::InvalidID;
			int32 BoundarySidesByAxis[2] = {0, 0};
			TArray<int8> CellAxisSwapState;
			TArray<int32> LinkGlobalAxis;
			FString Why;
		};

		struct FSeamPlan
		{
			bool bEnabled = false;
			int32 WrapAxis = IndexConstants::InvalidID;
			int32 OpenAxis = IndexConstants::InvalidID;
			TArray<int32> BlockedLinkIndices;
			TArray<int8> DetachEndpointByLink;
			FString Why;
		};

		struct FDisjointSet
		{
			TArray<int32> Parent;
			TArray<uint8> Rank;

			explicit FDisjointSet(const int32 Count)
			{
				Parent.SetNum(Count);
				Rank.Init(0, Count);
				for (int32 i = 0; i < Count; ++i)
				{
					Parent[i] = i;
				}
			}

			int32 Find(const int32 X)
			{
				int32 P = Parent[X];
				if (P != X)
				{
					Parent[X] = Find(P);
					return Parent[X];
				}
				return P;
			}

			void Union(const int32 A, const int32 B)
			{
				int32 RA = Find(A);
				int32 RB = Find(B);
				if (RA == RB)
				{
					return;
				}

				if (Rank[RA] < Rank[RB])
				{
					Parent[RA] = RB;
				}
				else if (Rank[RA] > Rank[RB])
				{
					Parent[RB] = RA;
				}
				else
				{
					Parent[RB] = RA;
					Rank[RA] = uint8(Rank[RA] + 1);
				}
			}
		};

		struct FSeamCandidate
		{
			int32 ColumnA = IndexConstants::InvalidID;
			int32 ColumnB = IndexConstants::InvalidID;
			TArray<int32> LinkIndices;
			double TotalLength = 0.0;
			int32 OpenBoundaryHits = 0;
			uint64 PairKey = 0;
		};

		UE_LOG(LogTemp, Warning, TEXT("[FollowQuads] Component %d: tris=%d"), CompIdx, ComponentTris.Num());

		FDynamicMesh3 SolveMesh(EMeshComponents::None);
		SolveMesh.EnableTriangleGroups();
		SolveMesh.EnableAttributes();
		SolveMesh.Attributes()->SetNumUVLayers(1);

		TMap<int32, int32> BaseToSolveV;
		TArray<int32> SolveToBaseV;
		TArray<int32> SolveToBaseT;
		TArray<int32> SolveComponentTris;
		bool bBuildFailed = false;

		for (const int32 BaseTriID : ComponentTris)
		{
			if (!Mesh.IsTriangle(BaseTriID))
			{
				continue;
			}

			const FIndex3i BaseTri = Mesh.GetTriangle(BaseTriID);
			FIndex3i SolveTri = FIndex3i::Invalid();
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				int32* ExistingSolveVid = BaseToSolveV.Find(BaseTri[Corner]);
				if (!ExistingSolveVid)
				{
					const FVector3d LocalVertex = Mesh.GetVertex(BaseTri[Corner]);
					const FVector3d WorldVertex = FVector3d(Options.MeshLocalToWorld.TransformPosition((FVector)LocalVertex));
					const int32 NewSolveVid = SolveMesh.AppendVertex(WorldVertex);
					check(NewSolveVid == SolveToBaseV.Num());
					SolveToBaseV.Add(BaseTri[Corner]);
					BaseToSolveV.Add(BaseTri[Corner], NewSolveVid);
					ExistingSolveVid = BaseToSolveV.Find(BaseTri[Corner]);
				}

				SolveTri[Corner] = *ExistingSolveVid;
			}

			const int32 NewSolveTriID = SolveMesh.AppendTriangle(SolveTri, Mesh.GetTriangleGroup(BaseTriID));
			if (NewSolveTriID < 0)
			{
				bBuildFailed = true;
				break;
			}

			check(NewSolveTriID == SolveToBaseT.Num());
			SolveToBaseT.Add(BaseTriID);
			SolveComponentTris.Add(NewSolveTriID);
		}

		if (bBuildFailed || SolveComponentTris.Num() == 0)
		{
			continue;
		}

		FDynamicMeshUVOverlay* SolveUV = SolveMesh.Attributes()->PrimaryUV();
		if (!SolveUV)
		{
			continue;
		}
		
		
		// SolveUV->CreatePerVertex(0.f); // THIS IS FOR 5.7 ONLY SO WE'RE MAKING OUR OWN FUNCTION INSTEAD BELOW
		CreatePerVertexUVOverlay(*SolveUV, 0.f);
		
		FDynamicMeshUVEditor SolveUVEditor(&SolveMesh, SolveUV);

		auto Dist3 = [&](const int32 A, const int32 B) -> double
		{
			return (SolveMesh.GetVertex(A) - SolveMesh.GetVertex(B)).Length();
		};

		auto EdgeLength3D = [&](const int32 EdgeID) -> double
		{
			if (!SolveMesh.IsEdge(EdgeID))
			{
				return 0.0;
			}

			const FIndex2i EV = SolveMesh.GetEdgeV(EdgeID);
			return (SolveMesh.GetVertex(EV.A) - SolveMesh.GetVertex(EV.B)).Length();
		};

		auto SampleVertexUVInRegion = [&](const Scythe::UV::FQuadLikeRegion& Region, const int32 Vid,
		                                  FVector2d& OutUV) -> bool
		{
			for (const int32 TID : Region.RegionTris)
			{
				if (!SolveMesh.IsTriangle(TID) || !SolveUV->IsSetTriangle(TID))
				{
					continue;
				}

				const FIndex3i TV = SolveMesh.GetTriangle(TID);
				int32 Corner = -1;
				if (TV.A == Vid) { Corner = 0; }
				else if (TV.B == Vid) { Corner = 1; }
				else if (TV.C == Vid) { Corner = 2; }
				if (Corner < 0)
				{
					continue;
				}

				const FIndex3i UVT = SolveUV->GetTriangle(TID);
				const int32 ElemID = UVT[Corner];
				if (ElemID == IndexConstants::InvalidID)
				{
					continue;
				}

				OutUV = FVector2d(SolveUV->GetElement(ElemID));
				return true;
			}

			return false;
		};

		auto BuildSeedMappingFromRectifiedCorners = [&](const Scythe::UV::FQuadLikeRegion& Region,
		                                                const TArray<FVector2d>& RectifiedCornerUVs,
		                                                Scythe::UV::FFlowMapping& OutMap,
		                                                FString& OutWhy) -> bool
		{
			OutWhy.Reset();
			OutMap = Scythe::UV::FFlowMapping();
			OutMap.TargetCornerUVs = RectifiedCornerUVs;

			if (RectifiedCornerUVs.Num() != 4 || Region.CornerVerts.Num() != 4)
			{
				OutWhy = TEXT("Seed mapping requires 4 corners");
				return false;
			}

			int32 BestSide = 0;
			bool bFoundHorizontal = false;
			double BestScore = TNumericLimits<double>::Max();

			for (int32 Side = 0; Side < 4; ++Side)
			{
				const FVector2d A = RectifiedCornerUVs[Side];
				const FVector2d B = RectifiedCornerUVs[(Side + 1) % 4];
				const FVector2d D = B - A;
				const double AvgY = 0.5 * (A.Y + B.Y);
				const bool bHorizontal = FMath::Abs(D.Y) <= FMath::Abs(D.X);
				const double Score = bHorizontal ? AvgY : (AvgY + 1e6);

				if (!bFoundHorizontal)
				{
					if (bHorizontal)
					{
						bFoundHorizontal = true;
						BestScore = Score;
						BestSide = Side;
					}
					else if (Score < BestScore)
					{
						BestScore = Score;
						BestSide = Side;
					}
				}
				else if (bHorizontal && Score < BestScore)
				{
					BestScore = Score;
					BestSide = Side;
				}
			}

			OutMap.TgtNearSide = BestSide;
			OutMap.SrcNearSide = BestSide;

			const int32 NearSide = BestSide;
			const int32 FarSide = (NearSide + 2) % 4;
			const FVector2d UV5 = RectifiedCornerUVs[NearSide];
			const FVector2d UV6 = RectifiedCornerUVs[(NearSide + 1) % 4];
			const FVector2d UV7 = RectifiedCornerUVs[FarSide];
			const FVector2d UV8 = RectifiedCornerUVs[(FarSide + 1) % 4];

			OutMap.UVNearCenter = (UV5 + UV6) * 0.5;
			OutMap.UVFarCenter = (UV7 + UV8) * 0.5;
			OutMap.UV3 = UV5;
			OutMap.UV4 = UV6;
			OutMap.UV7 = UV7;
			OutMap.UV8 = UV8;

			const FVector2d Delta = OutMap.UVFarCenter - OutMap.UVNearCenter;
			if (FMath::Abs(Delta.X) >= FMath::Abs(Delta.Y))
			{
				OutMap.MajorAxis = FVector2d(1, 0);
				OutMap.MaskAxis = FVector2d(0, 1);
			}
			else
			{
				OutMap.MajorAxis = FVector2d(0, 1);
				OutMap.MaskAxis = FVector2d(1, 0);
			}

			double AxisSign = FMath::Sign(OutMap.MajorAxis.Dot(Delta));
			if (AxisSign == 0.0)
			{
				AxisSign = 1.0;
			}
			OutMap.AxisSign = AxisSign;

			const FVector3d NearCenter3D =
			(SolveMesh.GetVertex(Region.CornerVerts[NearSide]) + SolveMesh.GetVertex(
				Region.CornerVerts[(NearSide + 1) % 4])) * 0.5;
			const FVector3d FarCenter3D =
			(SolveMesh.GetVertex(Region.CornerVerts[FarSide]) + SolveMesh.GetVertex(
				Region.CornerVerts[(FarSide + 1) % 4])) * 0.5;

			const double FlowLen = (FarCenter3D - NearCenter3D).Length();
			const double MajorSpan = FMath::Abs(
				OutMap.MajorAxis.Dot(OutMap.UVFarCenter) - OutMap.MajorAxis.Dot(OutMap.UVNearCenter));
			if (FlowLen < 1e-12 || MajorSpan < 1e-12)
			{
				OutWhy = TEXT("Seed mapping degenerate (FlowLen or MajorSpan ~ 0)");
				return false;
			}

			OutMap.UVScale = MajorSpan / FlowLen;
			return true;
		};

		struct FConformalSnapshot
		{
			TMap<int32, FIndex3i> TriangleUVs;
			TMap<int32, FVector2f> ElementUVs;
			TMap<int32, int32> ElementParents;
		};

		auto CopyCurrentSolveUVsToBase = [&]()
		{
			TMap<int32, int32> SolveElemToBaseElem;
			for (const int32 SolveTriID : SolveComponentTris)
			{
				if (!SolveUV->IsSetTriangle(SolveTriID) || !SolveToBaseT.IsValidIndex(SolveTriID))
				{
					continue;
				}

				const FIndex3i SolveUVTri = SolveUV->GetTriangle(SolveTriID);
				FIndex3i BaseUVTri = FIndex3i::Invalid();
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					const int32 SolveElemID = SolveUVTri[Corner];
					int32* ExistingBaseElem = SolveElemToBaseElem.Find(SolveElemID);
					if (!ExistingBaseElem)
					{
						const int32 BaseElemID = UVOverlay->AppendElement(SolveUV->GetElement(SolveElemID));
						const int32 SolveParentV = SolveUV->GetParentVertex(SolveElemID);
						if (SolveToBaseV.IsValidIndex(SolveParentV))
						{
							UVOverlay->SetParentVertex(BaseElemID, SolveToBaseV[SolveParentV]);
						}
						SolveElemToBaseElem.Add(SolveElemID, BaseElemID);
						ExistingBaseElem = SolveElemToBaseElem.Find(SolveElemID);
					}

					BaseUVTri[Corner] = *ExistingBaseElem;
				}

				UVOverlay->SetTriangle(SolveToBaseT[SolveTriID], BaseUVTri);
			}
		};

		auto CopySnapshotToBase = [&](const FConformalSnapshot& Snapshot)
		{
			TMap<int32, int32> SolveElemToBaseElem;
			for (const int32 SolveTriID : SolveComponentTris)
			{
				const FIndex3i* SolveUVTri = Snapshot.TriangleUVs.Find(SolveTriID);
				if (!SolveUVTri || !SolveToBaseT.IsValidIndex(SolveTriID))
				{
					continue;
				}

				FIndex3i BaseUVTri = FIndex3i::Invalid();
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					const int32 SolveElemID = (*SolveUVTri)[Corner];
					int32* ExistingBaseElem = SolveElemToBaseElem.Find(SolveElemID);
					if (!ExistingBaseElem)
					{
						const FVector2f* ElemUV = Snapshot.ElementUVs.Find(SolveElemID);
						const int32* SolveParentV = Snapshot.ElementParents.Find(SolveElemID);
						if (!ElemUV || !SolveParentV || !SolveToBaseV.IsValidIndex(*SolveParentV))
						{
							continue;
						}

						const int32 BaseElemID = UVOverlay->AppendElement(*ElemUV);
						UVOverlay->SetParentVertex(BaseElemID, SolveToBaseV[*SolveParentV]);
						SolveElemToBaseElem.Add(SolveElemID, BaseElemID);
						ExistingBaseElem = SolveElemToBaseElem.Find(SolveElemID);
					}

					BaseUVTri[Corner] = *ExistingBaseElem;
				}

				if (BaseUVTri.A != IndexConstants::InvalidID
					&& BaseUVTri.B != IndexConstants::InvalidID
					&& BaseUVTri.C != IndexConstants::InvalidID)
				{
					UVOverlay->SetTriangle(SolveToBaseT[SolveTriID], BaseUVTri);
				}
			}
		};

		TMap<int32, TArray<int32>> GroupToTris;
		for (const int32 TriID : SolveComponentTris)
		{
			GroupToTris.FindOrAdd(SolveMesh.GetTriangleGroup(TriID)).Add(TriID);
		}

		TArray<FRegionCell> Cells;
		TMap<int32, int32> GroupToCellIndex;
		for (const TPair<int32, TArray<int32>>& It : GroupToTris)
		{
			Scythe::UV::FQuadLikeRegion Region;
			FString Why;
			if (!Scythe::UV::BuildQuadLikeRegion(SolveMesh, It.Value, Region, Why)
				|| !Scythe::UV::PickCorners(Region, Why)
				|| !Scythe::UV::BuildSidesFromCorners(Region, Why))
			{
				continue;
			}

			FRegionCell Cell;
			Cell.GroupID = It.Key;
			Cell.Region = MoveTemp(Region);
			const int32 NewIdx = Cells.Add(MoveTemp(Cell));
			GroupToCellIndex.Add(It.Key, NewIdx);
		}

		FUVEditResult EditResult;
		if (Cells.Num() == 0)
		{
			const bool bSolvedConformal = SolveUVEditor.SetTriangleUVsFromFreeBoundaryConformal(
				SolveComponentTris, true, &EditResult);
			if (!bSolvedConformal)
			{
				continue;
			}

			Scythe::UV::AlignUVOrientationToWorld(SolveMesh, *SolveUV, SolveComponentTris,
			                                               EditResult.NewUVElements);
			CopyCurrentSolveUVsToBase();
			continue;
		}

		TSet<int32> QuadLikeTriangles;
		for (const FRegionCell& Cell : Cells)
		{
			for (const int32 TID : Cell.Region.RegionTris)
			{
				QuadLikeTriangles.Add(TID);
			}
		}

		TSet<int32> NonQuadTriangles;
		for (const int32 TriID : SolveComponentTris)
		{
			if (!QuadLikeTriangles.Contains(TriID))
			{
				NonQuadTriangles.Add(TriID);
			}
		}

		struct FEdgeOwner
		{
			int32 CellIdx = IndexConstants::InvalidID;
			int8 Side = -1;
		};

		TMap<int32, FEdgeOwner> EdgeOwners;
		TArray<FAdjacencyLink> AdjacencyLinks;
		bool bAdjacencyConflict = false;

		for (int32 CellIdx = 0; CellIdx < Cells.Num(); ++CellIdx)
		{
			FRegionCell& Cell = Cells[CellIdx];
			for (int32 Side = 0; Side < 4; ++Side)
			{
				for (const int32 EdgeID : Cell.Region.SideEdges[Side])
				{
					FEdgeOwner* Existing = EdgeOwners.Find(EdgeID);
					if (!Existing)
					{
						FEdgeOwner Owner;
						Owner.CellIdx = CellIdx;
						Owner.Side = (int8)Side;
						EdgeOwners.Add(EdgeID, Owner);
						continue;
					}

					if (Existing->CellIdx == CellIdx)
					{
						continue;
					}

					const int32 OtherIdx = Existing->CellIdx;
					const int32 OtherSide = (int32)Existing->Side;
					int32 LinkIdx = Cell.NeighborLinkIndices[Side];
					if (LinkIdx == IndexConstants::InvalidID)
					{
						const int32 OtherLinkIdx = Cells[OtherIdx].NeighborLinkIndices[OtherSide];
						if (OtherLinkIdx != IndexConstants::InvalidID)
						{
							LinkIdx = OtherLinkIdx;
						}
					}

					if (LinkIdx == IndexConstants::InvalidID)
					{
						FAdjacencyLink Link;
						Link.CellA = CellIdx;
						Link.SideA = (int8)Side;
						Link.CellB = OtherIdx;
						Link.SideB = (int8)OtherSide;
						LinkIdx = AdjacencyLinks.Add(MoveTemp(Link));

						Cell.Neighbors[Side] = OtherIdx;
						Cell.NeighborSides[Side] = (int8)OtherSide;
						Cell.NeighborLinkIndices[Side] = LinkIdx;
						Cells[OtherIdx].Neighbors[OtherSide] = CellIdx;
						Cells[OtherIdx].NeighborSides[OtherSide] = (int8)Side;
						Cells[OtherIdx].NeighborLinkIndices[OtherSide] = LinkIdx;
					}
					else
					{
						const FAdjacencyLink& ExistingLink = AdjacencyLinks[LinkIdx];
						const bool bMatchAB = ExistingLink.CellA == CellIdx && ExistingLink.SideA == Side
							&& ExistingLink.CellB == OtherIdx && ExistingLink.SideB == OtherSide;
						const bool bMatchBA = ExistingLink.CellA == OtherIdx && ExistingLink.SideA == OtherSide
							&& ExistingLink.CellB == CellIdx && ExistingLink.SideB == Side;
						if (!bMatchAB && !bMatchBA)
						{
							bAdjacencyConflict = true;
							continue;
						}
					}

					FAdjacencyLink& Link = AdjacencyLinks[LinkIdx];
					if (!Link.SharedEdges.Contains(EdgeID))
					{
						Link.SharedEdges.Add(EdgeID);
						Link.SharedEdgeLength3D += EdgeLength3D(EdgeID);
					}
				}
			}
		}

		int32 FirstSelectedSeedGroupID = IndexConstants::InvalidID;
		TSet<int32> ComponentTriSet;
		for (const int32 TID : ComponentTris)
		{
			ComponentTriSet.Add(TID);
		}

		for (const int32 SelTriID : Triangles)
		{
			if (!ComponentTriSet.Contains(SelTriID))
			{
				continue;
			}

			const int32 GroupID = Mesh.GetTriangleGroup(SelTriID);
			if (GroupToCellIndex.Contains(GroupID))
			{
				FirstSelectedSeedGroupID = GroupID;
				break;
			}
		}

		if (FirstSelectedSeedGroupID == IndexConstants::InvalidID)
		{
			const int32 FallbackGroup = Mesh.GetTriangleGroup(ComponentTris[0]);
			FirstSelectedSeedGroupID = GroupToCellIndex.Contains(FallbackGroup) ? FallbackGroup : Cells[0].GroupID;
		}

		const int32 FirstSelectedSeedCellIdx = GroupToCellIndex.Contains(FirstSelectedSeedGroupID)
			                                       ? GroupToCellIndex[FirstSelectedSeedGroupID]
			                                       : 0;

		TArray<Scythe::Unwrap::FSmartFollowQuadsSeedCandidate> SeedCandidates;
		for (int32 CellIdx = 0; CellIdx < Cells.Num(); ++CellIdx)
		{
			Scythe::Unwrap::FSmartFollowQuadsSeedCandidate Candidate;
			Candidate.CandidateIndex = CellIdx;
			Candidate.bIsQuadLike = (Cells[CellIdx].Region.CornerVerts.Num() == 4);
			if (Candidate.bIsQuadLike)
			{
				for (int32 Side = 0; Side < 4; ++Side)
				{
					const int32 A = Cells[CellIdx].Region.CornerVerts[Side];
					const int32 B = Cells[CellIdx].Region.CornerVerts[(Side + 1) % 4];
					Candidate.SideLengths[Side] = Dist3(A, B);
				}
			}
			SeedCandidates.Add(Candidate);
		}

		int32 SmartSeedCellIdx = ChooseBestSeedCandidate(SeedCandidates, FirstSelectedSeedCellIdx);
		if (!Cells.IsValidIndex(SmartSeedCellIdx))
		{
			SmartSeedCellIdx = FirstSelectedSeedCellIdx;
		}

		auto RectifyAndAssignSeed = [&](FRegionCell& SeedCell) -> bool
		{
			FVector2d CornerUV[4];
			for (int32 i = 0; i < 4; ++i)
			{
				if (!SampleVertexUVInRegion(SeedCell.Region, SeedCell.Region.CornerVerts[i], CornerUV[i]))
				{
					CornerUV[i] = FVector2d::ZeroVector;
				}
			}

			double MinX = CornerUV[0].X, MaxX = CornerUV[0].X;
			double MinY = CornerUV[0].Y, MaxY = CornerUV[0].Y;
			for (int32 i = 1; i < 4; ++i)
			{
				MinX = FMath::Min(MinX, CornerUV[i].X);
				MaxX = FMath::Max(MaxX, CornerUV[i].X);
				MinY = FMath::Min(MinY, CornerUV[i].Y);
				MaxY = FMath::Max(MaxY, CornerUV[i].Y);
			}

			auto ClosestTo = [&](const double Tx, const double Ty) -> int32
			{
				int32 Best = 0;
				double BestD2 = FVector2d(CornerUV[0].X - Tx, CornerUV[0].Y - Ty).SquaredLength();
				for (int32 i = 1; i < 4; ++i)
				{
					const double D2 = FVector2d(CornerUV[i].X - Tx, CornerUV[i].Y - Ty).SquaredLength();
					if (D2 < BestD2)
					{
						BestD2 = D2;
						Best = i;
					}
				}
				return Best;
			};

			int32 idxBL = ClosestTo(MinX, MinY);
			int32 idxBR = ClosestTo(MaxX, MinY);
			int32 idxTL = ClosestTo(MinX, MaxY);
			int32 idxTR = ClosestTo(MaxX, MaxY);

			if (idxBL == idxBR || idxBL == idxTL || idxBL == idxTR || idxBR == idxTL || idxBR == idxTR || idxTL ==
				idxTR)
			{
				idxBL = 0;
				idxBR = 1;
				idxTR = 2;
				idxTL = 3;
			}

			double W = MaxX - MinX;
			double H = MaxY - MinY;
			if (Options.TargetTexelDensity > 0.0)
			{
				const double WorldW = 0.5 * (Dist3(SeedCell.Region.CornerVerts[idxBL],
				                                   SeedCell.Region.CornerVerts[idxBR])
					+ Dist3(SeedCell.Region.CornerVerts[idxTL], SeedCell.Region.CornerVerts[idxTR]));
				const double WorldH = 0.5 * (Dist3(SeedCell.Region.CornerVerts[idxBL],
				                                   SeedCell.Region.CornerVerts[idxTL])
					+ Dist3(SeedCell.Region.CornerVerts[idxBR], SeedCell.Region.CornerVerts[idxTR]));
				const FVector2d TargetUVSize = Scythe::Texel::GetUVSizeFromWorldSize(
					FVector2d(WorldW, WorldH),
					Options.TargetTexelDensity,
					Options.TextureSize);
				W = FMath::Max(W, TargetUVSize.X);
				H = FMath::Max(H, TargetUVSize.Y);
			}

			TArray<FVector2d> Rectified;
			Rectified.SetNum(4);
			for (int32 i = 0; i < 4; ++i)
			{
				Rectified[i] = CornerUV[i];
			}

			const double MidX = 0.5 * (MinX + MaxX);
			const double MidY = 0.5 * (MinY + MaxY);
			Rectified[idxBL] = FVector2d(MidX - 0.5 * W, MidY - 0.5 * H);
			Rectified[idxBR] = FVector2d(MidX + 0.5 * W, MidY - 0.5 * H);
			Rectified[idxTL] = FVector2d(MidX - 0.5 * W, MidY + 0.5 * H);
			Rectified[idxTR] = FVector2d(MidX + 0.5 * W, MidY + 0.5 * H);

			Scythe::UV::FFlowMapping SeedMap;
			FString Why;
			if (!BuildSeedMappingFromRectifiedCorners(SeedCell.Region, Rectified, SeedMap, Why))
			{
				return false;
			}

			int32 UsedPinned = 0;
			return Scythe::UV::AssignUVs_FlowBasis_WithBoundaryPinning(SolveMesh, SolveUV, SeedCell.Region, SeedMap,
			                                                           UsedPinned, Why);
		};

		auto DetectWrapTopology = [&](const TArray<FRegionCell>& InCells,
		                              const TArray<FAdjacencyLink>& InLinks) -> FWrapInfo
		{
			FWrapInfo Info;
			Info.CellAxisSwapState.Init(-1, InCells.Num());
			Info.LinkGlobalAxis.Init(-1, InLinks.Num());

			TArray<int32> Queue;
			int32 VisitedCount = 0;
			for (int32 StartCell = 0; StartCell < InCells.Num(); ++StartCell)
			{
				if (Info.CellAxisSwapState[StartCell] != -1)
				{
					continue;
				}

				Info.CellAxisSwapState[StartCell] = 0;
				Queue.Reset();
				Queue.Add(StartCell);

				for (int32 Head = 0; Head < Queue.Num(); ++Head)
				{
					const int32 CellIdx = Queue[Head];
					++VisitedCount;
					const int8 CellSwap = Info.CellAxisSwapState[CellIdx];
					const FRegionCell& Cell = InCells[CellIdx];

					for (int32 Side = 0; Side < 4; ++Side)
					{
						const int32 NbrIdx = Cell.Neighbors[Side];
						if (NbrIdx == IndexConstants::InvalidID)
						{
							continue;
						}

						const int32 AxisCell = LocalAxisFromSide(Side);
						const int32 AxisNbr = LocalAxisFromSide(Cell.NeighborSides[Side]);
						const int8 RequiredNbrSwap = int8(CellSwap ^ AxisCell ^ AxisNbr);
						int8& NbrSwap = Info.CellAxisSwapState[NbrIdx];
						if (NbrSwap == -1)
						{
							NbrSwap = RequiredNbrSwap;
							Queue.Add(NbrIdx);
						}
						else if (NbrSwap != RequiredNbrSwap)
						{
							Info.Kind = EWrapKind::Invalid;
							Info.Why = TEXT("Axis assignment contradiction");
							return Info;
						}
					}
				}
			}

			if (VisitedCount != InCells.Num())
			{
				Info.Kind = EWrapKind::Invalid;
				Info.Why = TEXT("Cell graph disconnected");
				return Info;
			}

			for (int32 LinkIdx = 0; LinkIdx < InLinks.Num(); ++LinkIdx)
			{
				const FAdjacencyLink& Link = InLinks[LinkIdx];
				Info.LinkGlobalAxis[LinkIdx] = LocalAxisFromSide((int32)Link.SideA) ^ Info.CellAxisSwapState[Link.
					CellA];
			}

			for (int32 CellIdx = 0; CellIdx < InCells.Num(); ++CellIdx)
			{
				const FRegionCell& Cell = InCells[CellIdx];
				const int8 Swap = Info.CellAxisSwapState[CellIdx];
				for (int32 Side = 0; Side < 4; ++Side)
				{
					if (Cell.Neighbors[Side] == IndexConstants::InvalidID)
					{
						++Info.BoundarySidesByAxis[LocalAxisFromSide(Side) ^ Swap];
					}
				}
			}

			const bool bAxis0Open = Info.BoundarySidesByAxis[0] > 0;
			const bool bAxis1Open = Info.BoundarySidesByAxis[1] > 0;
			if (bAxis0Open && bAxis1Open)
			{
				Info.Kind = EWrapKind::Open;
			}
			else if (!bAxis0Open && !bAxis1Open)
			{
				Info.Kind = EWrapKind::PeriodicTwoAxis;
			}
			else
			{
				Info.Kind = EWrapKind::PeriodicOneAxis;
				Info.WrapAxis = bAxis0Open ? 1 : 0;
				Info.OpenAxis = bAxis0Open ? 0 : 1;
			}

			return Info;
		};

		auto TryBuildFollowQuadsTrackReference = [&](const TArray<FRegionCell>& InCells,
		                                             const TArray<FAdjacencyLink>& InLinks, const FWrapInfo& InWrapInfo,
		                                             FFollowQuadsTrackReference& OutReference) -> bool
		{
			OutReference.Reset();

			if (InCells.Num() == 0
				|| InWrapInfo.Kind == EWrapKind::Invalid
				|| InWrapInfo.CellAxisSwapState.Num() != InCells.Num())
			{
				return false;
			}

			struct FCellAxisMeasurement
			{
				double GlobalExtent[2] = {0.0, 0.0};
			};

			auto ComputeSideCenterWorld = [&](const FRegionCell& Cell, const int32 Side, FVector3d& OutCenter) -> bool
			{
				if (!Cell.Region.SideVerts.IsValidIndex(Side) || Cell.Region.SideVerts[Side].Num() == 0)
				{
					return false;
				}

				OutCenter = FVector3d::Zero();
				int32 Count = 0;
				for (const int32 Vid : Cell.Region.SideVerts[Side])
				{
					if (!SolveMesh.IsVertex(Vid))
					{
						continue;
					}

					OutCenter += SolveMesh.GetVertex(Vid);
					++Count;
				}

				if (Count == 0)
				{
					return false;
				}

				OutCenter /= (double)Count;
				return true;
			};

			auto ComputeSideCenterUV = [&](const FRegionCell& Cell, const int32 Side, FVector2d& OutCenter) -> bool
			{
				if (!Cell.Region.SideVerts.IsValidIndex(Side) || Cell.Region.SideVerts[Side].Num() == 0)
				{
					return false;
				}

				OutCenter = FVector2d::ZeroVector;
				int32 Count = 0;
				for (const int32 Vid : Cell.Region.SideVerts[Side])
				{
					FVector2d UV;
					if (!SampleVertexUVInRegion(Cell.Region, Vid, UV))
					{
						continue;
					}

					OutCenter += UV;
					++Count;
				}

				if (Count == 0)
				{
					return false;
				}

				OutCenter /= (double)Count;
				return true;
			};

			TArray<FCellAxisMeasurement> CellMeasurements;
			CellMeasurements.SetNum(InCells.Num());
			FVector2d GlobalAxisDirectionAccum[2] =
			{
				FVector2d::ZeroVector,
				FVector2d::ZeroVector
			};

			for (int32 CellIdx = 0; CellIdx < InCells.Num(); ++CellIdx)
			{
				const FRegionCell& Cell = InCells[CellIdx];
				const int8 Swap = InWrapInfo.CellAxisSwapState[CellIdx];
				if (Swap != 0 && Swap != 1)
				{
					return false;
				}

				for (int32 LocalAxis = 0; LocalAxis < 2; ++LocalAxis)
				{
					const int32 SideA = LocalAxis;
					const int32 SideB = LocalAxis + 2;
					FVector3d WorldA, WorldB;
					FVector2d UVA, UVB;
					if (!ComputeSideCenterWorld(Cell, SideA, WorldA)
						|| !ComputeSideCenterWorld(Cell, SideB, WorldB)
						|| !ComputeSideCenterUV(Cell, SideA, UVA)
						|| !ComputeSideCenterUV(Cell, SideB, UVB))
					{
						return false;
					}

					const double Extent = (WorldB - WorldA).Length();
					if (!FMath::IsFinite(Extent) || Extent <= KINDA_SMALL_NUMBER)
					{
						return false;
					}

					const int32 GlobalAxis = LocalAxis ^ Swap;
					CellMeasurements[CellIdx].GlobalExtent[GlobalAxis] = Extent;
					const FVector2d UVDelta = UVB - UVA;
					GlobalAxisDirectionAccum[GlobalAxis] += FVector2d(FMath::Abs(UVDelta.X), FMath::Abs(UVDelta.Y));
				}
			}

			auto SumTrackSizesForAxis = [&](const int32 Axis, double& OutTrackSizeSum) -> bool
			{
				OutTrackSizeSum = 0.0;
				FDisjointSet DSU(InCells.Num());
				const int32 OtherAxis = Axis ^ 1;
				for (int32 LinkIdx = 0; LinkIdx < InLinks.Num(); ++LinkIdx)
				{
					if (!InWrapInfo.LinkGlobalAxis.IsValidIndex(LinkIdx) || InWrapInfo.LinkGlobalAxis[LinkIdx] !=
						OtherAxis)
					{
						continue;
					}

					DSU.Union(InLinks[LinkIdx].CellA, InLinks[LinkIdx].CellB);
				}

				TMap<int32, TPair<double, int32>> TrackSums;
				for (int32 CellIdx = 0; CellIdx < InCells.Num(); ++CellIdx)
				{
					const int32 Root = DSU.Find(CellIdx);
					TPair<double, int32>& Track = TrackSums.FindOrAdd(Root);
					Track.Key += CellMeasurements[CellIdx].GlobalExtent[Axis];
					Track.Value += 1;
				}

				if (TrackSums.Num() == 0)
				{
					return false;
				}

				for (const TPair<int32, TPair<double, int32>>& Pair : TrackSums)
				{
					const double TrackAverage = Pair.Value.Value > 0
						                            ? (Pair.Value.Key / (double)Pair.Value.Value)
						                            : 0.0;
					if (!FMath::IsFinite(TrackAverage) || TrackAverage <= KINDA_SMALL_NUMBER)
					{
						return false;
					}

					OutTrackSizeSum += TrackAverage;
				}

				return FMath::IsFinite(OutTrackSizeSum) && OutTrackSizeSum > KINDA_SMALL_NUMBER;
			};

			double AxisTrackSums[2] = {0.0, 0.0};
			if (!SumTrackSizesForAxis(0, AxisTrackSums[0]) || !SumTrackSizesForAxis(1, AxisTrackSums[1]))
			{
				return false;
			}

			const double Axis0AsWidthScore = GlobalAxisDirectionAccum[0].X + GlobalAxisDirectionAccum[1].Y;
			const double Axis1AsWidthScore = GlobalAxisDirectionAccum[1].X + GlobalAxisDirectionAccum[0].Y;
			const int32 WidthAxis = (Axis0AsWidthScore >= Axis1AsWidthScore) ? 0 : 1;
			const int32 HeightAxis = WidthAxis ^ 1;

			const FVector2d SizeOverDensity = Scythe::Texel::GetUVSizeOverDensityFromWorldSize(
				FVector2d(AxisTrackSums[WidthAxis], AxisTrackSums[HeightAxis]),
				Options.TextureSize);

			if (!FMath::IsFinite(SizeOverDensity.X) || !FMath::IsFinite(SizeOverDensity.Y)
				|| SizeOverDensity.X <= KINDA_SMALL_NUMBER || SizeOverDensity.Y <= KINDA_SMALL_NUMBER)
			{
				return false;
			}

			OutReference.bValid = true;
			OutReference.SizeOverDensity = SizeOverDensity;
			return true;
		};

		auto TryBuildAutoSeam = [&](const FWrapInfo& WrapInfo, const int32 SeedCellIdx, FSeamPlan& OutPlan) -> bool
		{
			OutPlan = FSeamPlan();
			OutPlan.WrapAxis = WrapInfo.WrapAxis;
			OutPlan.OpenAxis = WrapInfo.OpenAxis;
			OutPlan.DetachEndpointByLink.Init(-1, AdjacencyLinks.Num());

			if (WrapInfo.Kind != EWrapKind::PeriodicOneAxis)
			{
				OutPlan.Why = TEXT("Not periodic in exactly one axis");
				return false;
			}

			TArray<bool> bHasOpenBoundarySide;
			bHasOpenBoundarySide.Init(false, Cells.Num());
			for (int32 CellIdx = 0; CellIdx < Cells.Num(); ++CellIdx)
			{
				const int8 Swap = WrapInfo.CellAxisSwapState[CellIdx];
				for (int32 Side = 0; Side < 4; ++Side)
				{
					if (Cells[CellIdx].Neighbors[Side] == IndexConstants::InvalidID
						&& (LocalAxisFromSide(Side) ^ Swap) == WrapInfo.OpenAxis)
					{
						bHasOpenBoundarySide[CellIdx] = true;
						break;
					}
				}
			}

			FDisjointSet DSU(Cells.Num());
			for (int32 LinkIdx = 0; LinkIdx < AdjacencyLinks.Num(); ++LinkIdx)
			{
				if (WrapInfo.LinkGlobalAxis[LinkIdx] == WrapInfo.OpenAxis)
				{
					DSU.Union(AdjacencyLinks[LinkIdx].CellA, AdjacencyLinks[LinkIdx].CellB);
				}
			}

			TMap<int32, int32> RootToColumn;
			TArray<int32> CellToColumn;
			CellToColumn.SetNum(Cells.Num());
			for (int32 CellIdx = 0; CellIdx < Cells.Num(); ++CellIdx)
			{
				const int32 Root = DSU.Find(CellIdx);
				int32* ExistingColumn = RootToColumn.Find(Root);
				if (!ExistingColumn)
				{
					RootToColumn.Add(Root, RootToColumn.Num());
					ExistingColumn = RootToColumn.Find(Root);
				}
				CellToColumn[CellIdx] = *ExistingColumn;
			}

			TMap<uint64, FSeamCandidate> CandidateByPair;
			for (int32 LinkIdx = 0; LinkIdx < AdjacencyLinks.Num(); ++LinkIdx)
			{
				if (WrapInfo.LinkGlobalAxis[LinkIdx] != WrapInfo.WrapAxis)
				{
					continue;
				}

				const int32 ColA = CellToColumn[AdjacencyLinks[LinkIdx].CellA];
				const int32 ColB = CellToColumn[AdjacencyLinks[LinkIdx].CellB];
				if (ColA == ColB)
				{
					continue;
				}

				const uint64 Key = ColumnPairKey(ColA, ColB);
				FSeamCandidate& Candidate = CandidateByPair.FindOrAdd(Key);
				Candidate.ColumnA = FMath::Min(ColA, ColB);
				Candidate.ColumnB = FMath::Max(ColA, ColB);
				Candidate.PairKey = Key;
				Candidate.LinkIndices.Add(LinkIdx);
				Candidate.TotalLength += AdjacencyLinks[LinkIdx].SharedEdgeLength3D;
				if (bHasOpenBoundarySide[AdjacencyLinks[LinkIdx].CellA]) { ++Candidate.OpenBoundaryHits; }
				if (bHasOpenBoundarySide[AdjacencyLinks[LinkIdx].CellB]) { ++Candidate.OpenBoundaryHits; }
			}

			if (CandidateByPair.Num() == 0)
			{
				OutPlan.Why = TEXT("No seam candidates");
				return false;
			}

			const int32 SeedColumn = CellToColumn[Cells.IsValidIndex(SeedCellIdx) ? SeedCellIdx : 0];
			bool bFound = false;
			FSeamCandidate Best;
			int32 BestSeedPref = 2;
			int32 BestOpenHits = TNumericLimits<int32>::Lowest();
			double BestCost = TNumericLimits<double>::Max();
			for (const TPair<uint64, FSeamCandidate>& Pair : CandidateByPair)
			{
				const FSeamCandidate& Candidate = Pair.Value;
				const int32 SeedPref = (Candidate.ColumnA == SeedColumn || Candidate.ColumnB == SeedColumn) ? 0 : 1;
				if (!bFound
					|| SeedPref < BestSeedPref
					|| (SeedPref == BestSeedPref && Candidate.OpenBoundaryHits > BestOpenHits)
					|| (SeedPref == BestSeedPref && Candidate.OpenBoundaryHits == BestOpenHits && Candidate.TotalLength
						< BestCost))
				{
					bFound = true;
					Best = Candidate;
					BestSeedPref = SeedPref;
					BestOpenHits = Candidate.OpenBoundaryHits;
					BestCost = Candidate.TotalLength;
				}
			}

			if (!bFound)
			{
				OutPlan.Why = TEXT("No candidate crossed both open boundaries");
				return false;
			}

			OutPlan.bEnabled = true;
			OutPlan.BlockedLinkIndices = Best.LinkIndices;
			OutPlan.Why = FString::Printf(
				TEXT("Auto seam selected: Pair=(%d,%d) Links=%d"), Best.ColumnA, Best.ColumnB, Best.LinkIndices.Num());
			return true;
		};

		auto ApplySpacingModeToMapping = [&](const FRegionCell& SourceCell, const FRegionCell& TargetCell,
		                                     Scythe::UV::FFlowMapping& InOutMap)
		{
			FVector2d SrcNearA, SrcNearB, SrcFarA, SrcFarB;
			const int32 SrcNear = InOutMap.SrcNearSide;
			const int32 SrcFar = (SrcNear + 2) % 4;
			if (!SampleVertexUVInRegion(SourceCell.Region, SourceCell.Region.CornerVerts[SrcNear], SrcNearA)
				|| !SampleVertexUVInRegion(SourceCell.Region, SourceCell.Region.CornerVerts[(SrcNear + 1) % 4],
				                           SrcNearB)
				|| !SampleVertexUVInRegion(SourceCell.Region, SourceCell.Region.CornerVerts[SrcFar], SrcFarA)
				|| !SampleVertexUVInRegion(SourceCell.Region, SourceCell.Region.CornerVerts[(SrcFar + 1) % 4], SrcFarB))
			{
				return;
			}

			const double SourceMajorSpan = FMath::Abs(
				InOutMap.MajorAxis.Dot(((SrcFarA + SrcFarB) * 0.5) - ((SrcNearA + SrcNearB) * 0.5)));
			const double LengthModeTargetSpan = FMath::Abs(
				InOutMap.MajorAxis.Dot(InOutMap.UVFarCenter - InOutMap.UVNearCenter));
			const int32 TgtNear = InOutMap.TgtNearSide;
			const int32 TgtFar = (TgtNear + 2) % 4;
			const FVector3d NearCenter3D =
			(SolveMesh.GetVertex(TargetCell.Region.CornerVerts[TgtNear]) + SolveMesh.GetVertex(
				TargetCell.Region.CornerVerts[(TgtNear + 1) % 4])) * 0.5;
			const FVector3d FarCenter3D =
			(SolveMesh.GetVertex(TargetCell.Region.CornerVerts[TgtFar]) + SolveMesh.GetVertex(
				TargetCell.Region.CornerVerts[(TgtFar + 1) % 4])) * 0.5;
			const double TargetFlowDistance = (FarCenter3D - NearCenter3D).Length();
			if (SourceMajorSpan < 1e-12 || LengthModeTargetSpan < 1e-12 || TargetFlowDistance < 1e-12)
			{
				return;
			}

			const double DesiredSpan = ComputePropagationMajorSpan(
				ToDerivedFollowQuadsMode(Options.SpacingMode),
				SourceMajorSpan,
				LengthModeTargetSpan);
			const FVector2d DeltaMajor = DesiredSpan * (InOutMap.MajorAxis * InOutMap.AxisSign);
			const FVector2d UVNearA = InOutMap.UV4;
			const FVector2d UVNearB = InOutMap.UV3;
			InOutMap.UV7 = UVNearB + DeltaMajor;
			InOutMap.UV8 = UVNearA + DeltaMajor;
			InOutMap.UVFarCenter = InOutMap.UVNearCenter + DeltaMajor;
			InOutMap.UVScale = DesiredSpan / TargetFlowDistance;
			InOutMap.TargetCornerUVs.SetNum(4);
			for (int32 i = 0; i < 4; ++i)
			{
				InOutMap.TargetCornerUVs[i] = FVector2d::ZeroVector;
			}
			InOutMap.TargetCornerUVs[TgtNear] = UVNearA;
			InOutMap.TargetCornerUVs[(TgtNear + 1) % 4] = UVNearB;
			InOutMap.TargetCornerUVs[TgtFar] = InOutMap.UV7;
			InOutMap.TargetCornerUVs[(TgtFar + 1) % 4] = InOutMap.UV8;
		};

		auto SnapSolvedBoundaryCornersToBounds = [&]()
		{
			if (Options.SpacingMode == EFollowQuadsSpacingMode::Even)
			{
				return;
			}

			FAxisAlignedBox2f UVBounds;
			FDynamicMeshUVEditor::DetermineAreaFromUVs(*SolveUV, SolveComponentTris, &UVBounds);
			if (UVBounds.IsEmpty())
			{
				return;
			}

			TSet<int32> BoundaryElements;
			for (const int32 EdgeID : SolveMesh.EdgeIndicesItr())
			{
				if (!SolveMesh.IsEdge(EdgeID))
				{
					continue;
				}

				const FIndex2i EdgeTris = SolveMesh.GetEdgeT(EdgeID);
				if (EdgeTris.B != IndexConstants::InvalidID)
				{
					continue;
				}

				const int32 TriID = EdgeTris.A;
				if (!SolveUV->IsSetTriangle(TriID))
				{
					continue;
				}

				const FIndex2i EdgeVerts = SolveMesh.GetEdgeV(EdgeID);
				const FIndex3i TriVerts = SolveMesh.GetTriangle(TriID);
				const FIndex3i TriUV = SolveUV->GetTriangle(TriID);
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					if (TriVerts[Corner] == EdgeVerts.A || TriVerts[Corner] == EdgeVerts.B)
					{
						BoundaryElements.Add(TriUV[Corner]);
					}
				}
			}

			if (BoundaryElements.Num() < 4)
			{
				return;
			}

			const FVector2d BoundsMin(UVBounds.Min);
			const FVector2d BoundsMax(UVBounds.Max);
			const FVector2d BoundsCorners[4] =
			{
				FVector2d(BoundsMin.X, BoundsMin.Y),
				FVector2d(BoundsMin.X, BoundsMax.Y),
				FVector2d(BoundsMax.X, BoundsMin.Y),
				FVector2d(BoundsMax.X, BoundsMax.Y)
			};

			TSet<int32> UsedElements;
			for (const FVector2d& CornerPos : BoundsCorners)
			{
				int32 BestElem = IndexConstants::InvalidID;
				double BestDist2 = TNumericLimits<double>::Max();
				for (const int32 ElemID : BoundaryElements)
				{
					if (UsedElements.Contains(ElemID))
					{
						continue;
					}

					const FVector2d ElemUV(SolveUV->GetElement(ElemID));
					const double Dist2 = (ElemUV - CornerPos).SquaredLength();
					if (Dist2 < BestDist2)
					{
						BestDist2 = Dist2;
						BestElem = ElemID;
					}
				}

				if (BestElem != IndexConstants::InvalidID)
				{
					SolveUV->SetElement(BestElem, FVector2f(CornerPos));
					UsedElements.Add(BestElem);
				}
			}
		};

		TArray<int32> SeedOrder;
		if (Cells.IsValidIndex(SmartSeedCellIdx))
		{
			SeedOrder.Add(SmartSeedCellIdx);
		}
		for (int32 i = 0; i < Cells.Num(); ++i)
		{
			if (i != SmartSeedCellIdx)
			{
				SeedOrder.Add(i);
			}
		}

		const FWrapInfo WrapInfo = DetectWrapTopology(Cells, AdjacencyLinks);
		FSeamPlan SeamPlan;
		bool bSeamApplied = false;
		if (!bAdjacencyConflict && WrapInfo.Kind == EWrapKind::PeriodicOneAxis && TryBuildAutoSeam(
			WrapInfo, SmartSeedCellIdx, SeamPlan) && SeamPlan.bEnabled)
		{
			TSet<int32> SeamEdgesToCreate;
			for (const int32 LinkIdx : SeamPlan.BlockedLinkIndices)
			{
				if (!AdjacencyLinks.IsValidIndex(LinkIdx))
				{
					continue;
				}

				for (const int32 EdgeID : AdjacencyLinks[LinkIdx].SharedEdges)
				{
					SeamEdgesToCreate.Add(EdgeID);
				}
			}

			if (SeamEdgesToCreate.Num() > 0)
			{
				FUVEditResult SeamResult;
				bSeamApplied = SolveUVEditor.CreateSeamsAtEdges(SeamEdgesToCreate, &SeamResult);
			}
		}

		const bool bSolvedConformal = SolveUVEditor.SetTriangleUVsFromFreeBoundaryConformal(
			SolveComponentTris, true, &EditResult);
		if (!bSolvedConformal)
		{
			continue;
		}

		Scythe::UV::AlignUVOrientationToWorld(SolveMesh, *SolveUV, SolveComponentTris,
		                                               EditResult.NewUVElements);

		FConformalSnapshot ConformalSnapshot;
		for (const int32 SolveTriID : SolveComponentTris)
		{
			if (!SolveUV->IsSetTriangle(SolveTriID))
			{
				continue;
			}

			const FIndex3i SolveUVTri = SolveUV->GetTriangle(SolveTriID);
			ConformalSnapshot.TriangleUVs.Add(SolveTriID, SolveUVTri);
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const int32 ElemID = SolveUVTri[Corner];
				if (!ConformalSnapshot.ElementUVs.Contains(ElemID))
				{
					ConformalSnapshot.ElementUVs.Add(ElemID, SolveUV->GetElement(ElemID));
					ConformalSnapshot.ElementParents.Add(ElemID, SolveUV->GetParentVertex(ElemID));
				}
			}
		}

		if (NonQuadTriangles.Num() > 0)
		{
			TSet<int32> BoundaryVerts;
			for (const int32 TriID : NonQuadTriangles)
			{
				const FIndex3i TriV = SolveMesh.GetTriangle(TriID);
				const int32 V[3] = {TriV.A, TriV.B, TriV.C};
				const FIndex3i NbrTris = SolveMesh.GetTriNeighbourTris(TriID);
				const int32 N[3] = {NbrTris.A, NbrTris.B, NbrTris.C};

				for (int32 j = 0; j < 3; ++j)
				{
					if (N[j] != IndexConstants::InvalidID && QuadLikeTriangles.Contains(N[j]))
					{
						BoundaryVerts.Add(V[(j + 1) % 3]);
						BoundaryVerts.Add(V[(j + 2) % 3]);
					}
				}
			}

			TMap<int32, int32> OldToNewElem;
			for (const int32 TriID : NonQuadTriangles)
			{
				if (!SolveUV->IsSetTriangle(TriID))
				{
					continue;
				}

				const FIndex3i TriV = SolveMesh.GetTriangle(TriID);
				const FIndex3i UVT = SolveUV->GetTriangle(TriID);
				const int32 V[3] = {TriV.A, TriV.B, TriV.C};
				int32 E[3] = {UVT.A, UVT.B, UVT.C};
				bool bChanged = false;

				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					if (!BoundaryVerts.Contains(V[Corner]))
					{
						continue;
					}

					const int32 OldElem = E[Corner];
					int32* FoundNew = OldToNewElem.Find(OldElem);
					if (!FoundNew)
					{
						const int32 NewElem = SolveUV->AppendElement(SolveUV->GetElement(OldElem));
						SolveUV->SetParentVertex(NewElem, SolveUV->GetParentVertex(OldElem));
						OldToNewElem.Add(OldElem, NewElem);
						FoundNew = OldToNewElem.Find(OldElem);
					}

					E[Corner] = *FoundNew;
					bChanged = true;
				}

				if (bChanged)
				{
					SolveUV->SetTriangle(TriID, FIndex3i(E[0], E[1], E[2]));
				}
			}
		}

		TSet<int32> BlockedLinks;
		if (bSeamApplied)
		{
			for (const int32 LinkIdx : SeamPlan.BlockedLinkIndices)
			{
				BlockedLinks.Add(LinkIdx);
			}
		}

		TArray<bool> bVisited;
		bVisited.Init(false, Cells.Num());
		bool bFlowSucceeded = true;
		int32 VisitedCellCount = 0;
		for (const int32 SeedCellIdx : SeedOrder)
		{
			if (!Cells.IsValidIndex(SeedCellIdx) || bVisited[SeedCellIdx])
			{
				continue;
			}

			if (!RectifyAndAssignSeed(Cells[SeedCellIdx]))
			{
				bFlowSucceeded = false;
				break;
			}

			bVisited[SeedCellIdx] = true;
			++VisitedCellCount;
			TArray<int32> Queue;
			Queue.Add(SeedCellIdx);
			for (int32 Head = 0; Head < Queue.Num(); ++Head)
			{
				const int32 CurIdx = Queue[Head];
				const FRegionCell& CurCell = Cells[CurIdx];

				for (int32 Side = 0; Side < 4; ++Side)
				{
					const int32 NbrIdx = CurCell.Neighbors[Side];
					if (NbrIdx == IndexConstants::InvalidID || !Cells.IsValidIndex(NbrIdx) || bVisited[NbrIdx])
					{
						continue;
					}

					const int32 LinkIdx = CurCell.NeighborLinkIndices[Side];
					if (LinkIdx != IndexConstants::InvalidID && BlockedLinks.Contains(LinkIdx))
					{
						continue;
					}

					FRegionCell& NbrCell = Cells[NbrIdx];
					Scythe::UV::FFlowMapping Map;
					FString Why;
					if (!Scythe::UV::ComputeFlowMapping(SolveMesh, SolveUV, CurCell.Region, NbrCell.Region, Map, Why))
					{
						bFlowSucceeded = false;
						break;
					}

					ApplySpacingModeToMapping(CurCell, NbrCell, Map);

					int32 UsedPinned = 0;
					if (!Scythe::UV::AssignUVs_FlowBasis_WithBoundaryPinning(
						SolveMesh, SolveUV, NbrCell.Region, Map, UsedPinned, Why))
					{
						bFlowSucceeded = false;
						break;
					}

					bVisited[NbrIdx] = true;
					++VisitedCellCount;
					Queue.Add(NbrIdx);
				}

				if (!bFlowSucceeded)
				{
					break;
				}
			}

			if (!bFlowSucceeded)
			{
				break;
			}
		}

		if (!bFlowSucceeded || VisitedCellCount != Cells.Num())
		{
			CopySnapshotToBase(ConformalSnapshot);
			continue;
		}

		SnapSolvedBoundaryCornersToBounds();
		if (bCanCaptureFollowQuadsTrackReference)
		{
			FFollowQuadsTrackReference ComponentTrackReference;
			if (TryBuildFollowQuadsTrackReference(Cells, AdjacencyLinks, WrapInfo, ComponentTrackReference))
			{
				CapturedFollowQuadsTrackReference = ComponentTrackReference;
			}
		}
		CopyCurrentSolveUVsToBase();
	}

	if (bCanCaptureFollowQuadsTrackReference && CapturedFollowQuadsTrackReference.bValid && OutTrackReference)
	{
		*OutTrackReference = CapturedFollowQuadsTrackReference;
	}

	UE_LOG(LogTemp, Warning, TEXT("[FollowQuads] ApplyFollowQuadsProjection finished."));
	return true;
}
