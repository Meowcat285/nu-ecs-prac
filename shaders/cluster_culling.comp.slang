#include "cluster.slang"

// Define a struct for our cluster data
struct Cluster {
    AABB bounds;
};

// Define a struct for our light data
struct Light {
    uint type; // 0 for point, 1 for spot
    uint index;
};

// Buffers
StructuredBuffer<PointLight> pointLights;
StructuredBuffer<SpotLight> spotLights;
RWStructuredBuffer<Cluster> clusters;
RWStructuredBuffer<uint> lightIndexList;
RWStructuredBuffer<LightGrid> lightGrid;

// Uniforms
cbuffer ClusterConstants {
    float4x4 viewMatrix;
    float4x4 projectionMatrix;
    uint pointLightCount;
    uint spotLightCount;
    float zNear;
    float zFar;
};

// Helper function to transform AABB
AABB transformAABB(AABB aabb, float4x4 mat) {
    float3 corners[8];
    corners[0] = float3(aabb.min.x, aabb.min.y, aabb.min.z);
    corners[1] = float3(aabb.max.x, aabb.min.y, aabb.min.z);
    corners[2] = float3(aabb.min.x, aabb.max.y, aabb.min.z);
    corners[3] = float3(aabb.max.x, aabb.max.y, aabb.min.z);
    corners[4] = float3(aabb.min.x, aabb.min.y, aabb.max.z);
    corners[5] = float3(aabb.max.x, aabb.min.y, aabb.max.z);
    corners[6] = float3(aabb.min.x, aabb.max.y, aabb.max.z);
    corners[7] = float3(aabb.max.x, aabb.max.y, aabb.max.z);

    AABB transformedAABB;
    transformedAABB.min = float3(3.402823466e+38F, 3.402823466e+38F, 3.402823466e+38F);
    transformedAABB.max = float3(-3.402823466e+38F, -3.402823466e+38F, -3.402823466e+38F);

    for (int i = 0; i < 8; i++) {
        float4 transformedCorner = mul(mat, float4(corners[i], 1.0));
        transformedAABB.min = min(transformedAABB.min, transformedCorner.xyz / transformedCorner.w);
        transformedAABB.max = max(transformedAABB.max, transformedCorner.xyz / transformedCorner.w);
    }

    return transformedAABB;
}

// Helper function to test for intersection between AABB and sphere
bool intersect(AABB aabb, float3 sphereCenter, float sphereRadius) {
    float3 closestPoint = clamp(sphereCenter, aabb.min, aabb.max);
    float distanceSq = dot(sphereCenter - closestPoint, sphereCenter - closestPoint);
    return distanceSq < (sphereRadius * sphereRadius);
}

[numthreads(CLUSTER_SIZE_X, CLUSTER_SIZE_Y, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID) {
    uint clusterIndex = dispatchThreadId.x +
                        dispatchThreadId.y * CLUSTER_SIZE_X +
                        dispatchThreadId.z * CLUSTER_SIZE_X * CLUSTER_SIZE_Y;

    // Build cluster AABB
    float2 tileMin = float2(dispatchThreadId.x, dispatchThreadId.y) / float2(CLUSTER_SIZE_X, CLUSTER_SIZE_Y);
    float2 tileMax = float2(dispatchThreadId.x + 1, dispatchThreadId.y + 1) / float2(CLUSTER_SIZE_X, CLUSTER_SIZE_Y);

    float4 minPoint = mul(inverse(projectionMatrix), float4(tileMin * 2.0 - 1.0, 1.0, 1.0));
    float4 maxPoint = mul(inverse(projectionMatrix), float4(tileMax * 2.0 - 1.0, 1.0, 1.0));

    // Using exponential depth slicing
    float sliceNear = zNear * pow(zFar / zNear, float(dispatchThreadId.z) / CLUSTER_SIZE_Z);
    float sliceFar = zNear * pow(zFar / zNear, float(dispatchThreadId.z + 1) / CLUSTER_SIZE_Z);

    minPoint /= minPoint.w;
    maxPoint /= maxPoint.w;

    AABB clusterAABB;
    clusterAABB.min = float3(minPoint.x * sliceNear, minPoint.y * sliceNear, -sliceNear);
    clusterAABB.max = float3(maxPoint.x * sliceFar, maxPoint.y * sliceFar, -sliceFar);

    // Transform AABB to view space
    AABB viewSpaceAABB = transformAABB(clusterAABB, viewMatrix);
    clusters[clusterIndex].bounds = viewSpaceAABB;

    // Cull lights
    uint lightIndices[MAX_LIGHTS_PER_CLUSTER];
    uint lightCount = 0;

    // Point lights
    for (uint i = 0; i < pointLightCount; i++) {
        if (lightCount >= MAX_LIGHTS_PER_CLUSTER) break;
        PointLight light = pointLights[i];
        if (intersect(viewSpaceAABB, light.position, light.radius)) {
            lightIndices[lightCount++] = i;
        }
    }

    // Spot lights (simplified as sphere for now)
    for (uint i = 0; i < spotLightCount; i++) {
        if (lightCount >= MAX_LIGHTS_PER_CLUSTER) break;
        SpotLight light = spotLights[i];
        if (intersect(viewSpaceAABB, light.position, light.radius)) {
            lightIndices[lightCount++] = pointLightCount + i;
        }
    }

    // Write to global light list
    uint offset;
    InterlockedAdd(lightGrid[0].offset, lightCount, offset);

    lightGrid[clusterIndex].offset = offset;
    lightGrid[clusterIndex].count = lightCount;

    for (uint i = 0; i < lightCount; i++) {
        lightIndexList[offset + i] = lightIndices[i];
    }
}