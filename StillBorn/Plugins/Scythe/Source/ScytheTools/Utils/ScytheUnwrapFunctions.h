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

#pragma once

#include "CoreMinimal.h"
#include "DynamicMesh/DynamicMesh3.h"

namespace Scythe::Unwrap
{
	enum class EFollowQuadsSpacingMode : uint8
	{
		Even,
		Length,
		LengthAverage
	};

	struct FFollowQuadsProjectionOptions
	{
		FVector2D TextureSize = FVector2D(1024.0, 1024.0);
		double TargetTexelDensity = 0.0;
		// Used for world-size measurements; generated UVs are still written back to the source mesh.
		FTransform MeshLocalToWorld = FTransform::Identity;
		EFollowQuadsSpacingMode SpacingMode = EFollowQuadsSpacingMode::Even;
	};

	struct FFollowQuadsTrackReference
	{
		bool bValid = false;
		FVector2d SizeOverDensity = FVector2d::ZeroVector;

		void Reset()
		{
			bValid = false;
			SizeOverDensity = FVector2d::ZeroVector;
		}
	};
	

	// SCYTHETOOLS_API bool ApplyPlanarProjection(UE::Geometry::FDynamicMesh3& Mesh,int32 UVChannel, const TArray<int32>& Triangles);
	SCYTHETOOLS_API bool ApplyPlanarProjection(
		UE::Geometry::FDynamicMesh3& Mesh,
		int32 UVChannel,
		const TArray<int32>& Triangles,
		FTransform MeshLocalToWorld
		);

	SCYTHETOOLS_API bool ApplyConformalProjection(UE::Geometry::FDynamicMesh3& Mesh, int32 UVChannel, const TArray<int32>& Triangles);

	SCYTHETOOLS_API bool ApplySquareProjection(
		UE::Geometry::FDynamicMesh3& Mesh,
		int32 UVChannel,
		const TArray<int32>& Triangles,
		bool& bOutDistorted);

	SCYTHETOOLS_API bool ApplySquareProjection(UE::Geometry::FDynamicMesh3& Mesh, int32 UVChannel, const TArray<int32>& Triangles);

	SCYTHETOOLS_API bool ApplyFollowQuadsProjection(
		UE::Geometry::FDynamicMesh3& Mesh,
		int32 UVChannel,
		const TArray<int32>& Triangles,
		const FFollowQuadsProjectionOptions& Options,
		FFollowQuadsTrackReference* OutTrackReference = nullptr);
}
