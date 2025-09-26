// shared data structures for clustered rendering
#define MAX_LIGHTS_PER_CLUSTER 64
#define CLUSTER_SIZE_X 16
#define CLUSTER_SIZE_Y 9
#define CLUSTER_SIZE_Z 24

struct PointLight {
    float3 position;
    float radius;
    float3 color;
    float intensity;
    uint shadowID;
    float maxRange;
};

struct SpotLight {
    float4x4 lightSpace;
    float3 position;
    float radius;
    float3 color;
    float intensity;
    float3 direction;
    float innerConeAngle;
    float outerConeAngle;
    uint shadowID;
};

struct DirLight {
    float3 direction;
    uint shadowID;
    float3 diffuse;
    float3 specular;
};

struct AABB {
    float3 min;
    float3 max;
};

struct LightGrid {
    uint offset;
    uint count;
};