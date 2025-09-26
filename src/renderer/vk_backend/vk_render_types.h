#include "renderer/render_types.h"

// From shaders/cluster.slang
#define MAX_LIGHTS_PER_CLUSTER 64
#define CLUSTER_SIZE_X 16
#define CLUSTER_SIZE_Y 9
#define CLUSTER_SIZE_Z 24
#define NUM_CLUSTERS (CLUSTER_SIZE_X * CLUSTER_SIZE_Y * CLUSTER_SIZE_Z)
#define MAX_LIGHTS 1024

// Represents a data buffer stored on the GPU
struct AllocatedBuffer
{
    VkBuffer buffer;
    VmaAllocation allocation;
    VmaAllocationInfo info;
    VkDeviceAddress address;
};

// Represents an image stored on the GPU
struct AllocatedImage
{
    VkImage image;
    VmaAllocation allocation;
};


// Represents a mesh stored on the GPU
struct Mesh
{
    AllocatedBuffer indexBuffer;
    AllocatedBuffer vertBuffer;

    u32 indexCount;
};

// Represents a texture stored on the GPU
struct Texture
{
    AllocatedImage texture;
    VkImageView imageView;
    VkSampler sampler;
    VkExtent2D extent;
    u32 descriptorIndex;
};

// Represents the GPU memory locations of the camera, object, and vertex buffers (CPU->GPU)
struct VertPushConstants
{
    VkDeviceAddress objectAddress;
    VkDeviceAddress vertexAddress;
};

struct VkDirLightData
{
    glm::vec3 direction;
    u32 shadowIndex;

    glm::vec3 diffuse;
    glm::vec3 specular;
};


// NEW STRUCTS FOR CLUSTERED RENDERING

struct ClusterAABB {
    glm::vec4 min;
    glm::vec4 max;
};

struct PointLight
{
    glm::vec3 position;
    float radius;
    glm::vec3 color;
    float intensity;
    uint32_t shadowID;
    float maxRange;
};

struct SpotLight
{
    glm::mat4 lightSpace;
    glm::vec3 position;
    float radius;
    glm::vec3 color;
    float intensity;
    glm::vec3 direction;
    float innerConeAngle;
    float outerConeAngle;
    uint32_t shadowID;
};

struct LightGrid
{
    uint32_t offset;
    uint32_t count;
};

// Push constants for the color pass
struct ColorPushConstants
{
    VkDeviceAddress cameraAddress;
    VkDeviceAddress objectAddress;
    VkDeviceAddress vertexAddress;
    VkDeviceAddress dirLightAddress;
    VkDeviceAddress dirCascadeAddress;
    uint32_t dirLightCount;
    uint32_t dirCascadeCount;
    glm::vec3 ambientLight;
    float zNear;
    float zFar;
};

// Push constants for the cluster culling compute shader
struct ClusterPushConstants
{
    glm::mat4 viewMatrix;
    glm::mat4 projectionMatrix;
    uint32_t pointLightCount;
    uint32_t spotLightCount;
    float zNear;
    float zFar;
};


struct CubemapPushConstants
{
    glm::vec3 lightPos;
    float farPlane;
};

// Represents the data for a single frame in flight of rendering
struct FrameData
{
    VkCommandPool commandPool;
    VkCommandBuffer commandBuffer;

    VkSemaphore acquireSemaphore;
    VkFence renderFence;

    std::vector<AllocatedBuffer> cameraBuffers;
    AllocatedBuffer objectBuffer;
    AllocatedBuffer dirLightBuffer;
    AllocatedBuffer dirCascadeBuffer;

    // New cluster buffers
    AllocatedBuffer clusterAABBs;
    AllocatedBuffer lightGrid;
    AllocatedBuffer lightIndexList;
    AllocatedBuffer pointLightBuffer;
    AllocatedBuffer spotLightBuffer;
    VkDescriptorSet clusterDescriptorSet;
};

struct LightEntry
{
    u32 cameraIndex;
    Texture shadowMap;
};

// Represents one cascade of a cascaded directional light (CPU->GPU)
struct LightCascade
{
    glm::mat4 lightSpace;
    f32 maxDepth;
};