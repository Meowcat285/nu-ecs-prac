#pragma once

#include <wrl.h>
#include <d3d12.h>
#include <glm/glm.hpp>
#include "renderer/render_types.h"

// Use Microsoft's ComPtr for managing DirectX object lifetimes.
template<typename T>
using ComPtr = Microsoft::WRL::ComPtr<T>;

struct Mesh
{
    ComPtr<ID3D12Resource> vertexBuffer;
    D3D12_VERTEX_BUFFER_VIEW vertexBufferView;
    D3D12_GPU_VIRTUAL_ADDRESS vertexBufferAddress;
    ComPtr<ID3D12Resource> indexBuffer;
    D3D12_INDEX_BUFFER_VIEW indexBufferView;
    UINT indexCount;
};

// Data structures for lighting, mirroring the Vulkan backend and shaders
struct DxDirLightData
{
    glm::vec3 direction;
    uint32_t shadowID;
    glm::vec3 diffuse;
    glm::vec3 specular;
};

struct DxSpotLightData
{
    glm::mat4 lightSpace;
    glm::vec3 position;
    glm::vec3 direction;
    uint32_t shadowID;
    glm::vec3 diffuse;
    glm::vec3 specular;
    float innerCutoff;
    float outerCutoff;
    float range;
};

struct DxPointLightData
{
    glm::vec3 position;
    uint32_t shadowID;
    glm::vec3 diffuse;
    glm::vec3 specular;
    float constant;
    float linear;
    float quadratic;
    float maxRange;
};

struct DxLightCascade
{
    glm::mat4 lightSpace;
    float maxDepth;
};

// This struct will be passed as root constants, containing GPU addresses
// to the various data buffers.
struct PushConstants
{
    D3D12_GPU_VIRTUAL_ADDRESS cameraAddress;
    D3D12_GPU_VIRTUAL_ADDRESS objectAddress;
    D3D12_GPU_VIRTUAL_ADDRESS vertexAddress;
    D3D12_GPU_VIRTUAL_ADDRESS dirLightAddress;
    D3D12_GPU_VIRTUAL_ADDRESS dirCascadeAddress;
    D3D12_GPU_VIRTUAL_ADDRESS spotLightAddress;
    D3D12_GPU_VIRTUAL_ADDRESS pointLightAddress;
    uint32_t dirLightCount;
    uint32_t dirCascadeCount;
    uint32_t spotLightCount;
    uint32_t pointLightCount;
    glm::vec3 ambientLight;
    glm::vec3 cubemapLightPos;
    float cubemapFarPlane;
};

struct Texture
{
    ComPtr<ID3D12Resource> resource;
    ComPtr<ID3D12DescriptorHeap> dsvHeap;
    D3D12_VIEWPORT viewport;
    D3D12_RECT scissorRect;
    UINT descriptorIndex = 0;
};

struct LightEntry
{
    Texture shadowMap;
};