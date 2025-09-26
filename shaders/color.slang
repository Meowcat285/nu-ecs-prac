#include "cluster.slang"

// Represents transformation data for the camera
struct CameraData
{
    float4x4 view;
    float4x4 proj;
    float3 pos;
};

// Represents transformation and material data for the objects in the scene
struct ObjectData
{
    float4x4 model;
    float4 color;
};

struct LightCascade
{
    float4x4 lightSpace;
    float maxDepth;
};

// Represents a single vertex of a mesh
struct Vertex
{
    float3 pos;
    float uvX;
    float3 normal;
    float uvY;
};

struct PushConstants
{
    CameraData *camera;
    ObjectData *objects;
    Vertex *vertices;
    DirLight* dirLights;
    LightCascade* dirCascades;
    uint dirLightCount;
    uint dirCascadeCount;
    float3 ambientLight;
    float zNear;
    float zFar;
};

// Represents a vertex that has been processed by the vertex shader
struct CoarseVertex
{
    float4 color;
    float4 worldPos;
    float3 normal;
    float3 eyeRelPos;
};

// Represents a processed vertex along with its screenspace position
struct VertexOutput
{
    float4 pos : SV_Position;
    CoarseVertex vertData : CoarseVertex;
};


[vk::push_constant]
PushConstants pcs;

[shader("vertex")]
VertexOutput vertexMain(uint vertexID : SV_VertexID,
    uint instanceID : SV_InstanceID, uint baseInstance : SV_StartInstanceLocation)
{
    ObjectData object = pcs.objects[baseInstance + instanceID];

    float4x4 model = object.model;
    Vertex vert = pcs.vertices[vertexID];
    float4 pos = float4(vert.pos, 1.0);
    float4 worldPos = mul(pos, model);

    VertexOutput output;
    float3x3 normMat = float3x3(
                cross(model[1].xyz, model[2].xyz),
                cross(model[2].xyz, model[0].xyz),
                cross(model[0].xyz, model[1].xyz));

    float3 normal = normalize(mul(vert.normal, normMat));

    CoarseVertex vertData;
    vertData.eyeRelPos = worldPos.xyz - pcs.camera->pos;
    vertData.worldPos = worldPos;
    vertData.normal = normal;
    vertData.color = object.color;

    output.pos = mul(mul(worldPos, pcs.camera->view), pcs.camera->proj);
    output.vertData = vertData;

    return output;
};


[[vk::binding(0,0)]]
Sampler2DShadow[] shadowMaps;

[[vk::binding(0,0)]]
Sampler2DArrayShadow[] shadowArrays;

[[vk::binding(0,0)]]
SamplerCubeShadow[] shadowCubemaps;

// New clustered lighting buffers
[[vk::binding(1, 0)]]
StructuredBuffer<LightGrid> lightGrid;
[[vk::binding(1, 1)]]
StructuredBuffer<uint> lightIndexList;
[[vk::binding(1, 2)]]
StructuredBuffer<PointLight> pointLights;
[[vk::binding(1, 3)]]
StructuredBuffer<SpotLight> spotLights;


[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    CoarseVertex vertData = input.vertData;
    float4 viewPos = mul(vertData.worldPos, pcs.camera->view);

    float3 light = pcs.ambientLight;

    // Directional Lights (existing implementation)
    for (uint i = 0; i < pcs.dirLightCount; i++)
    {
        DirLight dirLight = pcs.dirLights[i];

        uint cascadeCount = pcs.dirCascadeCount;
        uint firstCascade = i * cascadeCount;
        uint lastCascade = ((i + 1) * cascadeCount);

        int cascade = -1;
        for (uint c = firstCascade; c < lastCascade; c++)
        {
            if (viewPos.z < pcs.dirCascades[c].maxDepth)
            {
                cascade = c;
                break;
            }
        }
        if (cascade == -1)
        {
            cascade = lastCascade;
        }

        float4 lightRelPos = mul(vertData.worldPos + float4(vertData.normal * 8, 0.0), pcs.dirCascades[cascade].lightSpace);

        float3 normal = vertData.normal;

        float3 lightPosNorm = (lightRelPos.xyz / lightRelPos.w);
        float3 lightPosScaled = float3(lightPosNorm.xy * 0.5 + 0.5, lightPosNorm.z);

        float unshadowed = 0;

        for (int x = -1; x <= 1; x++)
        {
            for (int y = -1; y <= 1; y++)
            {
                unshadowed += shadowArrays[dirLight.shadowID].SampleCmp(float3(lightPosScaled.xy, cascade),
                                                                                lightPosScaled.z, int2(x, y)) / 9;
            }
        }

        float3 diffuse = max(dot(normal, -dirLight.direction), 0.0) * dirLight.diffuse;
        float3 viewDir = normalize(-vertData.eyeRelPos);
        float3 halfDir = normalize(viewDir - dirLight.direction);
        float3 specular = pow(max(dot(normal, halfDir), 0.0), 32.0) * dirLight.specular;

        light += unshadowed * (diffuse + specular);
    }


    // Clustered Lights
    uint2 screenPos = uint2(input.pos.xy);
    uint clusterX = screenPos.x / (1280 / CLUSTER_SIZE_X); // Assuming 1280 width
    uint clusterY = screenPos.y / (720 / CLUSTER_SIZE_Y); // Assuming 720 height

    float depth = input.pos.z;
    float clusterZ = floor((log(depth) * (CLUSTER_SIZE_Z / log(pcs.zFar / pcs.zNear))) - ((CLUSTER_SIZE_Z * log(pcs.zNear)) / log(pcs.zFar / pcs.zNear)));

    uint clusterIndex = clusterX +
                        clusterY * CLUSTER_SIZE_X +
                        clusterZ * CLUSTER_SIZE_X * CLUSTER_SIZE_Y;

    LightGrid grid = lightGrid[clusterIndex];
    uint lightCount = grid.count;
    uint lightOffset = grid.offset;

    for (uint i = 0; i < lightCount; i++)
    {
        uint lightIndex = lightIndexList[lightOffset + i];

        // This is a bit of a hack, we assume point lights come first
        if (lightIndex < 1024) { // HACK: Assume max 1024 point lights
            PointLight pointLight = pointLights[lightIndex];

            float3 normal = vertData.normal;
            float3 lightVec = vertData.worldPos.xyz - pointLight.position;

            float distance = length(lightVec);
            if(distance > pointLight.radius) continue;

            float3 offsetPos = vertData.worldPos.xyz + (vertData.normal * 8) - pointLight.position;
            float3 offsetLightDir = normalize(offsetPos);

            float sampleDepth = length(offsetPos) / pointLight.maxRange;
            float unshadowed = shadowCubemaps[pointLight.shadowID].SampleCmp(offsetLightDir, sampleDepth);

            float attenuation = 1.0 - smoothstep(0.0, pointLight.radius, distance);

            float3 lightDir = normalize(lightVec);

            float3 diffuse = max(dot(normal, -lightDir), 0.0) * pointLight.color;
            float3 viewDir = normalize(-vertData.eyeRelPos);
            float3 halfDir = normalize(viewDir - lightDir);
            float3 specular = pow(max(dot(normal, halfDir), 0.0), 32.0) * pointLight.color;

            light += unshadowed * attenuation * (diffuse + specular) * pointLight.intensity;
        } else {
             SpotLight spotLight = spotLights[lightIndex - 1024]; // HACK

            float4 lightRelPos = mul(vertData.worldPos + float4(vertData.normal * 8, 0.0), spotLight.lightSpace);

            float3 normal = vertData.normal;

            float3 lightPosNorm = (lightRelPos.xyz / lightRelPos.w);
            float3 lightPosScaled = float3(lightPosNorm.xy * 0.5 + 0.5, lightPosNorm.z);

            float unshadowed = 0;

            for (int x = -1; x <= 1; x++)
            {
                for (int y = -1; y <= 1; y++)
                {
                    unshadowed += shadowMaps[spotLight.shadowID].SampleCmp(lightPosScaled.xy,
                                                                           lightPosScaled.z, int2(x, y)) / 9;
                }
            }

            float3 lightVec = vertData.worldPos.xyz - spotLight.position;
            float distance = length(lightVec);

            if(distance > spotLight.radius) continue;

            float3 lightDir = normalize(lightVec);
            float lightAngle = dot(lightDir, spotLight.direction);

            float fadeSize = spotLight.innerConeAngle - spotLight.outerConeAngle;
            float intensity = clamp((lightAngle - spotLight.outerConeAngle) / fadeSize, 0.0, 1.0);

            float attenuation = 1.0 - smoothstep(0.0, spotLight.radius, distance);

            float3 diffuse = max(dot(normal, -lightDir), 0.0) * spotLight.color;
            float3 viewDir = normalize(-vertData.eyeRelPos);
            float3 halfDir = normalize(viewDir - lightDir);
            float3 specular = pow(max(dot(normal, halfDir), 0.0), 32.0) * spotLight.color;

            light += unshadowed * attenuation * intensity * (diffuse + specular) * spotLight.intensity;
        }
    }

    return vertData.color * float4(light, 1.0);
};