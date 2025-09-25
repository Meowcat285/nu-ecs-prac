#include "renderer/render_backend.h"
#include "renderer/render_types.h"
#include "dx12_render_types.h"
#include "math/skl_math_utils.h"
#include "meta_definitions.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_syswm.h>
#include <SDL3/SDL_loadso.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <iostream>
#include <vector>
#include <unordered_map>
#include <limits>

#if SKL_ENABLED_EDITOR
#include "imgui.h"
#include "backends/imgui_impl_sdl3.h"
#include "backends/imgui_impl_dx12.h"
#endif

#define DX_CHECK(x)                                                  \
    do                                                               \
    {                                                                \
        HRESULT hr = (x);                                            \
        if (FAILED(hr))                                              \
        {                                                            \
            std::cout << "Detected DirectX error: " << hr <<         \
            " at line " <<  __LINE__ << " in file " << __FILE__;     \
            abort();                                                 \
        }                                                            \
    } while (0)

#define NUM_FRAMES 2
#define MAX_OBJECTS 4096
#define MAX_LIGHTS 512
#define NUM_CASCADES 6

// Core DX12 objects
ComPtr<IDXGIFactory4> dxgiFactory;
ComPtr<ID3D12Device> device;
ComPtr<ID3D12CommandQueue> commandQueue;
ComPtr<IDXGISwapChain3> swapChain;
ComPtr<ID3D12Resource> renderTargets[NUM_FRAMES];
ComPtr<ID3D12GraphicsCommandList> commandList;
ComPtr<ID3D12Fence> fence;
HANDLE fenceEvent;
UINT64 fenceValues[NUM_FRAMES];
UINT frameIndex;

ComPtr<ID3D12DescriptorHeap> rtvHeap;
UINT rtvDescriptorSize;

ComPtr<ID3D12RootSignature> rootSignature;
ComPtr<ID3D12PipelineState> colorPSO;
ComPtr<ID3D12PipelineState> shadowPSO;
ComPtr<ID3D12PipelineState> cubemapShadowPSO;
ComPtr<ID3D12Resource> depthStencil;
ComPtr<ID3D12DescriptorHeap> dsvHeap;
ComPtr<ID3D12DescriptorHeap> srvHeap;
UINT srvDescriptorSize;

#if SKL_ENABLED_EDITOR
ComPtr<ID3D12DescriptorHeap> imguiSrvHeap;
#endif

// Frame data
struct FrameData
{
    ComPtr<ID3D12CommandAllocator> commandAllocator;
    ComPtr<ID3D12Resource> objectBuffer;
    ComPtr<ID3D12Resource> cameraBuffer;
    ComPtr<ID3D12Resource> dirLightBuffer;
    ComPtr<ID3D12Resource> spotLightBuffer;
    ComPtr<ID3D12Resource> pointLightBuffer;
    ComPtr<ID3D12Resource> dirCascadeBuffer;
    UINT8* pObjectCbvDataBegin = nullptr;
    UINT8* pCameraCbvDataBegin = nullptr;
    UINT8* pDirLightCbvDataBegin = nullptr;
    UINT8* pSpotLightCbvDataBegin = nullptr;
    UINT8* pPointLightCbvDataBegin = nullptr;
    UINT8* pDirCascadeCbvDataBegin = nullptr;
};
FrameData frames[NUM_FRAMES];

// Mesh and Light data
std::unordered_map<MeshID, Mesh> meshes;
MeshID currentMeshID = 0;
std::unordered_map<LightID, LightEntry> lights;
LightID currentLightID = 0;
UINT currentShadowMapIndex = 0;


static ComPtr<ID3DBlob> ReadShaderFile(const char* FilePath)
{
    size_t dataSize = 0;
    void* data = SDL_LoadFile(FilePath, &dataSize);
    if (!data)
    {
        std::cerr << "Failed to load shader file: " << FilePath << std::endl;
        return nullptr;
    }
    ComPtr<ID3DBlob> blob;
    DX_CHECK(D3DCreateBlob(dataSize, &blob));
    memcpy(blob->GetBufferPointer(), data, dataSize);
    SDL_free(data);
    return blob;
}

static ComPtr<ID3D12Resource> CreateMappedBuffer(UINT64 size, UINT8** pData)
{
    ComPtr<ID3D12Resource> buffer;

    D3D12_HEAP_PROPERTIES uploadHeapProps = {};
    uploadHeapProps.Type = D3D12_HEAP_TYPE_UPLOAD;

    D3D12_RESOURCE_DESC bufferDesc = {};
    bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bufferDesc.Width = size;
    bufferDesc.Height = 1;
    bufferDesc.DepthOrArraySize = 1;
    bufferDesc.MipLevels = 1;
    bufferDesc.SampleDesc.Count = 1;
    bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    DX_CHECK(device->CreateCommittedResource(
        &uploadHeapProps,
        D3D12_HEAP_FLAG_NONE,
        &bufferDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr,
        IID_PPV_ARGS(&buffer)));

    DX_CHECK(buffer->Map(0, nullptr, reinterpret_cast<void**>(pData)));

    return buffer;
}

Texture CreateDepthTexture(UINT width, UINT height, UINT arraySize)
{
    Texture texture;
    texture.descriptorIndex = currentShadowMapIndex++;

    D3D12_HEAP_PROPERTIES heapProps = {};
    heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = arraySize;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

    D3D12_CLEAR_VALUE clearValue = {};
    clearValue.Format = DXGI_FORMAT_D32_FLOAT;
    clearValue.DepthStencil.Depth = 1.0f;

    DX_CHECK(device->CreateCommittedResource(
        &heapProps,
        D3D12_HEAP_FLAG_NONE,
        &desc,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
        &clearValue,
        IID_PPV_ARGS(&texture.resource)
    ));

    D3D12_DESCRIPTOR_HEAP_DESC dsvHeapDesc = {};
    dsvHeapDesc.NumDescriptors = 1;
    dsvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    DX_CHECK(device->CreateDescriptorHeap(&dsvHeapDesc, IID_PPV_ARGS(&texture.dsvHeap)));

    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
    dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
    if (arraySize > 1)
    {
        dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
        dsvDesc.Texture2DArray.ArraySize = arraySize;
    }
    else
    {
        dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    }
    device->CreateDepthStencilView(texture.resource.Get(), &dsvDesc, texture.dsvHeap->GetCPUDescriptorHandleForHeapStart());

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    if (arraySize > 1)
    {
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        srvDesc.Texture2DArray.ArraySize = arraySize;
    }
    else
    {
        srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srvDesc.Texture2D.MipLevels = 1;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE srvHandle(srvHeap->GetCPUDescriptorHandleForHeapStart());
    srvHandle.ptr += texture.descriptorIndex * srvDescriptorSize;
    device->CreateShaderResourceView(texture.resource.Get(), &srvDesc, srvHandle);

    texture.viewport = { 0.0f, 0.0f, (float)width, (float)height, 0.0f, 1.0f };
    texture.scissorRect = { 0, 0, (long)width, (long)height };

    return texture;
}

static std::vector<glm::vec4> GetFrustumCorners(const glm::mat4& proj, const glm::mat4& view)
{
    const glm::mat4 inv = glm::inverse(proj * view);
    std::vector<glm::vec4> corners;
    for (unsigned int x = 0; x < 2; ++x)
    {
        for (unsigned int y = 0; y < 2; ++y)
        {
            for (unsigned int z = 0; z < 2; ++z)
            {
                const glm::vec4 pt = inv * glm::vec4(2.0f * x - 1.0f, 2.0f * y - 1.0f, 2.0f * z - 1.0f, 1.0f);
                corners.push_back(pt / pt.w);
            }
        }
    }
    return corners;
}

static void GetPointViews(Transform3D* transform, glm::mat4* matrices)
{
    matrices[0] = glm::lookAt(transform->position, transform->position + glm::vec3(1.0, 0.0, 0.0), glm::vec3(0.0, -1.0, 0.0));
    matrices[1] = glm::lookAt(transform->position, transform->position + glm::vec3(-1.0, 0.0, 0.0), glm::vec3(0.0, -1.0, 0.0));
    matrices[2] = glm::lookAt(transform->position, transform->position + glm::vec3(0.0, 1.0, 0.0), glm::vec3(0.0, 0.0, 1.0));
    matrices[3] = glm::lookAt(transform->position, transform->position + glm::vec3(0.0, -1.0, 0.0), glm::vec3(0.0, 0.0, -1.0));
    matrices[4] = glm::lookAt(transform->position, transform->position + glm::vec3(0.0, 0.0, 1.0), glm::vec3(0.0, -1.0, 0.0));
    matrices[5] = glm::lookAt(transform->position, transform->position + glm::vec3(0.0, 0.0, -1.0), glm::vec3(0.0, -1.0, 0.0));
}

SDL_WindowFlags GetRenderWindowFlags()
{
    return (SDL_WindowFlags)0;
}

void MoveToNextFrame()
{
    const UINT64 currentFenceValue = fenceValues[frameIndex];
    DX_CHECK(commandQueue->Signal(fence.Get(), currentFenceValue));

    frameIndex = swapChain->GetCurrentBackBufferIndex();

    if (fence->GetCompletedValue() < fenceValues[frameIndex])
    {
        DX_CHECK(fence->SetEventOnCompletion(fenceValues[frameIndex], fenceEvent));
        WaitForSingleObject(fenceEvent, INFINITE);
    }

    fenceValues[frameIndex] = currentFenceValue + 1;
}

void InitRenderer(RenderInitInfo& info)
{
    // Enable debug layer
#if defined(_DEBUG)
    ComPtr<ID3D12Debug> debugController;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController))))
    {
        debugController->EnableDebugLayer();
    }
#endif

    // Create DXGI Factory
    DX_CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&dxgiFactory)));

    // Find adapter
    ComPtr<IDXGIAdapter1> hardwareAdapter;
    for (UINT adapterIndex = 0; DXGI_ERROR_NOT_FOUND != dxgiFactory->EnumAdapters1(adapterIndex, &hardwareAdapter); ++adapterIndex)
    {
        DXGI_ADAPTER_DESC1 desc;
        hardwareAdapter->GetDesc1(&desc);

        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
        {
            continue;
        }

        if (SUCCEEDED(D3D12CreateDevice(hardwareAdapter.Get(), D3D_FEATURE_LEVEL_12_0, _uuidof(ID3D12Device), nullptr)))
        {
            break;
        }
    }

    // Create device
    DX_CHECK(D3D12CreateDevice(hardwareAdapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));

    // Create command queue
    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    DX_CHECK(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&commandQueue)));

    // Get HWND
    SDL_SysWMinfo wmInfo;
    SDL_GetWindowWMInfo(info.window, &wmInfo, SDL_SYSWM_CURRENT_VERSION);
    HWND hwnd = (HWND)wmInfo.info.win.window;

    // Create swap chain
    DXGI_SWAP_CHAIN_DESC1 swapChainDesc = {};
    swapChainDesc.BufferCount = NUM_FRAMES;
    swapChainDesc.Width = info.startWidth;
    swapChainDesc.Height = info.startHeight;
    swapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    swapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    swapChainDesc.SampleDesc.Count = 1;

    ComPtr<IDXGISwapChain1> tempSwapChain;
    DX_CHECK(dxgiFactory->CreateSwapChainForHwnd(
        commandQueue.Get(),
        hwnd,
        &swapChainDesc,
        nullptr,
        nullptr,
        &tempSwapChain
    ));
    DX_CHECK(tempSwapChain.As(&swapChain));

    frameIndex = swapChain->GetCurrentBackBufferIndex();

    // Create descriptor heaps
    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc = {};
    rtvHeapDesc.NumDescriptors = NUM_FRAMES;
    rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    DX_CHECK(device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&rtvHeap)));
    rtvDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC srvHeapDesc = {};
    srvHeapDesc.NumDescriptors = MAX_LIGHTS;
    srvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    DX_CHECK(device->CreateDescriptorHeap(&srvHeapDesc, IID_PPV_ARGS(&srvHeap)));
    srvDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    // Create frame resources
    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle(rtvHeap->GetCPUDescriptorHandleForHeapStart());
    for (UINT n = 0; n < NUM_FRAMES; n++)
    {
        DX_CHECK(swapChain->GetBuffer(n, IID_PPV_ARGS(&renderTargets[n])));
        device->CreateRenderTargetView(renderTargets[n].Get(), nullptr, rtvHandle);
        rtvHandle.ptr += rtvDescriptorSize;
    }

    // Create depth stencil buffer and view
    D3D12_HEAP_PROPERTIES depthHeapProps = {};
    depthHeapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC depthDesc = {};
    depthDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    depthDesc.Width = info.startWidth;
    depthDesc.Height = info.startHeight;
    depthDesc.DepthOrArraySize = 1;
    depthDesc.MipLevels = 1;
    depthDesc.Format = DXGI_FORMAT_D32_SFLOAT;
    depthDesc.SampleDesc.Count = 1;
    depthDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

    D3D12_CLEAR_VALUE clearValue = {};
    clearValue.Format = DXGI_FORMAT_D32_SFLOAT;
    clearValue.DepthStencil.Depth = 1.0f;

    DX_CHECK(device->CreateCommittedResource(
        &depthHeapProps,
        D3D12_HEAP_FLAG_NONE,
        &depthDesc,
        D3D12_RESOURCE_STATE_DEPTH_WRITE,
        &clearValue,
        IID_PPV_ARGS(&depthStencil)
    ));

    D3D12_DESCRIPTOR_HEAP_DESC dsvHeapDesc = {};
    dsvHeapDesc.NumDescriptors = 1;
    dsvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsvHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    DX_CHECK(device->CreateDescriptorHeap(&dsvHeapDesc, IID_PPV_ARGS(&dsvHeap)));
    device->CreateDepthStencilView(depthStencil.Get(), nullptr, dsvHeap->GetCPUDescriptorHandleForHeapStart());

    // Create frame data
    for (int i = 0; i < NUM_FRAMES; ++i)
    {
        DX_CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frames[i].commandAllocator)));
        frames[i].cameraBuffer = CreateMappedBuffer(sizeof(CameraData) * (1 + NUM_CASCADES + 6), &frames[i].pCameraCbvDataBegin);
        frames[i].objectBuffer = CreateMappedBuffer(sizeof(ObjectData) * MAX_OBJECTS, &frames[i].pObjectCbvDataBegin);
        frames[i].dirLightBuffer = CreateMappedBuffer(sizeof(DxDirLightData) * 4, &frames[i].pDirLightCbvDataBegin);
        frames[i].spotLightBuffer = CreateMappedBuffer(sizeof(DxSpotLightData) * 256, &frames[i].pSpotLightCbvDataBegin);
        frames[i].pointLightBuffer = CreateMappedBuffer(sizeof(DxPointLightData) * 256, &frames[i].pPointLightCbvDataBegin);
        frames[i].dirCascadeBuffer = CreateMappedBuffer(sizeof(DxLightCascade) * 4 * NUM_CASCADES, &frames[i].pDirCascadeCbvDataBegin);
    }

    // Create command list
    DX_CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frames[frameIndex].commandAllocator.Get(), nullptr, IID_PPV_ARGS(&commandList)));
    DX_CHECK(commandList->Close());

    // Create synchronization objects
    DX_CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    for (int i = 0; i < NUM_FRAMES; ++i) fenceValues[i] = 0;
    fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);

    MoveToNextFrame();
}

void InitPipelines(RenderPipelineInitInfo& info)
{
    // Create root signature
    D3D12_DESCRIPTOR_RANGE range;
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = MAX_LIGHTS;
    range.BaseShaderRegister = 0;
    range.RegisterSpace = 0;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

    D3D12_ROOT_PARAMETER rootParameters[2];
    rootParameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rootParameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rootParameters[0].Constants.ShaderRegister = 0;
    rootParameters[0].Constants.RegisterSpace = 0;
    rootParameters[0].Constants.Num32BitValues = sizeof(PushConstants) / 4;

    rootParameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    rootParameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    rootParameters[1].DescriptorTable.NumDescriptorRanges = 1;
    rootParameters[1].DescriptorTable.pDescriptorRanges = &range;


    D3D12_ROOT_SIGNATURE_DESC rootSignatureDesc = {};
    rootSignatureDesc.NumParameters = _countof(rootParameters);
    rootSignatureDesc.pParameters = rootParameters;
    rootSignatureDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    ComPtr<ID3DBlob> signature;
    ComPtr<ID3DBlob> error;
    DX_CHECK(D3D12SerializeRootSignature(&rootSignatureDesc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &error));
    DX_CHECK(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(&rootSignature)));

    // Load shaders
    ComPtr<ID3DBlob> colorVS = ReadShaderFile("shaders/color.vs.dxil");
    ComPtr<ID3DBlob> colorPS = ReadShaderFile("shaders/color.ps.dxil");
    ComPtr<ID3DBlob> depthVS = ReadShaderFile("shaders/depth.vs.dxil");
    ComPtr<ID3DBlob> cubemapVS = ReadShaderFile("shaders/cubemap.vs.dxil");
    ComPtr<ID3DBlob> cubemapPS = ReadShaderFile("shaders/cubemap.ps.dxil");

    // Define the vertex input layout.
    D3D12_INPUT_ELEMENT_DESC inputElementDescs[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0, 28, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
    };

    // Create Color PSO
    D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
    psoDesc.InputLayout = { inputElementDescs, _countof(inputElementDescs) };
    psoDesc.pRootSignature = rootSignature.Get();
    psoDesc.VS = { colorVS->GetBufferPointer(), colorVS->GetBufferSize() };
    psoDesc.PS = { colorPS->GetBufferPointer(), colorPS->GetBufferSize() };

    D3D12_RASTERIZER_DESC rasterizerDesc = {};
    rasterizerDesc.FillMode = D3D12_FILL_MODE_SOLID;
    rasterizerDesc.CullMode = D3D12_CULL_MODE_BACK;
    rasterizerDesc.FrontCounterClockwise = TRUE;
    psoDesc.RasterizerState = rasterizerDesc;

    D3D12_BLEND_DESC blendDesc = {};
    blendDesc.RenderTarget[0].BlendEnable = FALSE;
    blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    psoDesc.BlendState = blendDesc;

    D3D12_DEPTH_STENCIL_DESC depthStencilDesc = {};
    depthStencilDesc.DepthEnable = TRUE;
    depthStencilDesc.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    depthStencilDesc.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    psoDesc.DepthStencilState = depthStencilDesc;

    psoDesc.SampleMask = UINT_MAX;
    psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    psoDesc.NumRenderTargets = 1;
    psoDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    psoDesc.DSVFormat = DXGI_FORMAT_D32_SFLOAT;
    psoDesc.SampleDesc.Count = 1;

    DX_CHECK(device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&colorPSO)));

    // Create Shadow PSO
    D3D12_GRAPHICS_PIPELINE_STATE_DESC shadowPsoDesc = psoDesc;
    shadowPsoDesc.VS = { depthVS->GetBufferPointer(), depthVS->GetBufferSize() };
    shadowPsoDesc.PS = {};
    shadowPsoDesc.RasterizerState.DepthBias = 100;
    shadowPsoDesc.RasterizerState.DepthBiasClamp = 0.0f;
    shadowPsoDesc.RasterizerState.SlopeScaledDepthBias = 1.0f;
    shadowPsoDesc.NumRenderTargets = 0;
    shadowPsoDesc.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;

    DX_CHECK(device->CreateGraphicsPipelineState(&shadowPsoDesc, IID_PPV_ARGS(&shadowPSO)));

    // Create Cubemap Shadow PSO
    D3D12_GRAPHICS_PIPELINE_STATE_DESC cubemapPsoDesc = shadowPsoDesc;
    cubemapPsoDesc.VS = { cubemapVS->GetBufferPointer(), cubemapVS->GetBufferSize() };
    cubemapPsoDesc.PS = { cubemapPS->GetBufferPointer(), cubemapPS->GetBufferSize() };
    cubemapPsoDesc.ViewInstancing.NumViews = 6;
    cubemapPsoDesc.ViewInstancing.Flags = D3D12_VIEW_INSTANCING_FLAG_NONE;

    DX_CHECK(device->CreateGraphicsPipelineState(&cubemapPsoDesc, IID_PPV_ARGS(&cubemapShadowPSO)));


#if SKL_ENABLED_EDITOR
    D3D12_DESCRIPTOR_HEAP_DESC imguiHeapDesc = {};
    imguiHeapDesc.NumDescriptors = 1;
    imguiHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    imguiHeapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    DX_CHECK(device->CreateDescriptorHeap(&imguiHeapDesc, IID_PPV_ARGS(&imguiSrvHeap)));

    ImGui_ImplDX12_Init(device.Get(), NUM_FRAMES, DXGI_FORMAT_R8G8B8A8_UNORM, imguiSrvHeap.Get(),
        imguiSrvHeap->GetCPUDescriptorHandleForHeapStart(),
        imguiSrvHeap->GetGPUDescriptorHandleForHeapStart());
#endif
}

ComPtr<ID3D12Resource> CreateDefaultBuffer(const void* initData, UINT64 byteSize, ComPtr<ID3D12Resource>& uploadBuffer)
{
    ComPtr<ID3D12Resource> defaultBuffer;

    D3D12_HEAP_PROPERTIES defaultHeapProps = {};
    defaultHeapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC bufferDesc = {};
    bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bufferDesc.Width = byteSize;
    bufferDesc.Height = 1;
    bufferDesc.DepthOrArraySize = 1;
    bufferDesc.MipLevels = 1;
    bufferDesc.SampleDesc.Count = 1;
    bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    DX_CHECK(device->CreateCommittedResource(
        &defaultHeapProps,
        D3D12_HEAP_FLAG_NONE,
        &bufferDesc,
        D3D12_RESOURCE_STATE_COMMON,
        nullptr,
        IID_PPV_ARGS(&defaultBuffer)));

    D3D12_HEAP_PROPERTIES uploadHeapProps = {};
    uploadHeapProps.Type = D3D12_HEAP_TYPE_UPLOAD;

    DX_CHECK(device->CreateCommittedResource(
        &uploadHeapProps,
        D3D12_HEAP_FLAG_NONE,
        &bufferDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr,
        IID_PPV_ARGS(&uploadBuffer)));

    D3D12_SUBRESOURCE_DATA subResourceData = {};
    subResourceData.pData = initData;
    subResourceData.RowPitch = byteSize;
    subResourceData.SlicePitch = subResourceData.RowPitch;

    DX_CHECK(frames[frameIndex].commandAllocator->Reset());
    DX_CHECK(commandList->Reset(frames[frameIndex].commandAllocator.Get(), nullptr));

    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = defaultBuffer.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    commandList->ResourceBarrier(1, &barrier);

    void* pMappedData;
    DX_CHECK(uploadBuffer->Map(0, nullptr, &pMappedData));
    memcpy(pMappedData, initData, byteSize);
    uploadBuffer->Unmap(0, nullptr);

    commandList->CopyBufferRegion(defaultBuffer.Get(), 0, uploadBuffer.Get(), 0, byteSize);

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_GENERIC_READ;
    commandList->ResourceBarrier(1, &barrier);

    DX_CHECK(commandList->Close());
    ID3D12CommandList* ppCommandLists[] = { commandList.Get() };
    commandQueue->ExecuteCommandLists(_countof(ppCommandLists), ppCommandLists);

    MoveToNextFrame();

    return defaultBuffer;
}


MeshID UploadMesh(RenderUploadMeshInfo& info)
{
    currentMeshID++;
    auto iter = meshes.emplace(currentMeshID, Mesh());
    Mesh& mesh = iter.first->second;

    const UINT vertexBufferSize = info.vertSize * sizeof(Vertex);
    const UINT indexBufferSize = info.idxSize * sizeof(u32);

    ComPtr<ID3D12Resource> vertexUploadBuffer;
    ComPtr<ID3D12Resource> indexUploadBuffer;

    mesh.vertexBuffer = CreateDefaultBuffer(info.vertData, vertexBufferSize, vertexUploadBuffer);
    mesh.indexBuffer = CreateDefaultBuffer(info.idxData, indexBufferSize, indexUploadBuffer);

    mesh.vertexBufferView.BufferLocation = mesh.vertexBuffer->GetGPUVirtualAddress();
    mesh.vertexBufferView.StrideInBytes = sizeof(Vertex);
    mesh.vertexBufferView.SizeInBytes = vertexBufferSize;
    mesh.vertexBufferAddress = mesh.vertexBuffer->GetGPUVirtualAddress();

    mesh.indexBufferView.BufferLocation = mesh.indexBuffer->GetGPUVirtualAddress();
    mesh.indexBufferView.Format = DXGI_FORMAT_R32_UINT;
    mesh.indexBufferView.SizeInBytes = indexBufferSize;

    mesh.indexCount = info.idxSize;

    return currentMeshID;
}

LightID AddDirLight()
{
    currentLightID++;
    auto iter = lights.emplace(currentLightID, LightEntry());
    LightEntry& light = iter.first->second;
    light.shadowMap = CreateDepthTexture(2048, 2048, NUM_CASCADES);
    return currentLightID;
}

LightID AddSpotLight()
{
    currentLightID++;
    auto iter = lights.emplace(currentLightID, LightEntry());
    LightEntry& light = iter.first->second;
    light.shadowMap = CreateDepthTexture(1024, 1024, 1);
    return currentLightID;
}

LightID AddPointLight()
{
    currentLightID++;
    auto iter = lights.emplace(currentLightID, LightEntry());
    LightEntry& light = iter.first->second;
    light.shadowMap = CreateDepthTexture(512, 512, 6);
    return currentLightID;
}

void DestroyDirLight(LightID lightID)
{
    lights.erase(lightID);
}

void DestroySpotLight(LightID lightID)
{
    lights.erase(lightID);
}

void DestroyPointLight(LightID lightID)
{
    lights.erase(lightID);
}

void DestroyMesh(RenderDestroyMeshInfo& info)
{
    meshes.erase(info.meshID);
}

void RenderUpdate(RenderFrameInfo& info)
{
    FrameData& currentFrame = frames[frameIndex];
    DX_CHECK(currentFrame.commandAllocator->Reset());
    DX_CHECK(commandList->Reset(currentFrame.commandAllocator.Get(), colorPSO.Get()));

    commandList->SetGraphicsRootSignature(rootSignature.Get());
    ID3D12DescriptorHeap* pHeaps[] = { srvHeap.Get() };
    commandList->SetDescriptorHeaps(_countof(pHeaps), pHeaps);
    commandList->SetGraphicsRootDescriptorTable(1, srvHeap->GetGPUDescriptorHandleForHeapStart());


    // Update object data
    std::vector<ObjectData> objectData(info.meshes.size());
    for(size_t i = 0; i < info.meshes.size(); ++i)
    {
        objectData[i].model = info.meshes[i].matrix;
        objectData[i].color = glm::vec4(info.meshes[i].rgbColor, 1.0f);
    }
    memcpy(currentFrame.pObjectCbvDataBegin, objectData.data(), objectData.size() * sizeof(ObjectData));

    // Shadow pass
    commandList->SetPipelineState(shadowPSO.Get());
    std::vector<DxDirLightData> dirLightData;
    std::vector<DxSpotLightData> spotLightData;
    std::vector<DxPointLightData> pointLightData;
    std::vector<DxLightCascade> cascadeData;

    DXGI_SWAP_CHAIN_DESC1 swapChainDesc;
    swapChain->GetDesc1(&swapChainDesc);
    float aspect = (float)swapChainDesc.Width / (float)swapChainDesc.Height;
    glm::mat4 mainView = GetViewMatrix(&info.cameraTransform);

    for (const auto& dirLightInfo : info.dirLights)
    {
        // ... Shadow pass logic for directional lights ...
    }

    for (const auto& spotLightInfo : info.spotLights)
    {
        LightEntry& light = lights[spotLightInfo.lightID];

        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = light.shadowMap.resource.Get();
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_DEPTH_WRITE;
        commandList->ResourceBarrier(1, &barrier);

        commandList->RSSetViewports(1, &light.shadowMap.viewport);
        commandList->RSSetScissorRects(1, &light.shadowMap.scissorRect);

        D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle = light.shadowMap.dsvHeap->GetCPUDescriptorHandleForHeapStart();
        commandList->OMSetRenderTargets(0, nullptr, FALSE, &dsvHandle);
        commandList->ClearDepthStencilView(dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

        CameraData lightCameraData;
        lightCameraData.view = GetViewMatrix(&spotLightInfo.transform);
        lightCameraData.proj = glm::perspective(glm::radians(spotLightInfo.outerCone * 2.0f), 1.0f, 0.01f, spotLightInfo.range);
        memcpy(currentFrame.pCameraCbvDataBegin, &lightCameraData, sizeof(CameraData));

        int objIndex = 0;
        for (const auto& meshInfo : info.meshes)
        {
            const Mesh& mesh = meshes[meshInfo.mesh];
            commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            commandList->IASetVertexBuffers(0, 1, &mesh.vertexBufferView);
            commandList->IASetIndexBuffer(&mesh.indexBufferView);
            PushConstants constants = {};
            constants.cameraAddress = currentFrame.cameraBuffer->GetGPUVirtualAddress();
            constants.objectAddress = currentFrame.objectBuffer->GetGPUVirtualAddress();
            constants.vertexAddress = mesh.vertexBufferAddress;
            commandList->SetGraphicsRoot32BitConstants(0, sizeof(PushConstants) / 4, &constants, 0);
            commandList->DrawIndexedInstanced(mesh.indexCount, 1, objIndex++, 0, 0);
        }

        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_DEPTH_WRITE;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        commandList->ResourceBarrier(1, &barrier);

        DxSpotLightData dxSpotLight;
        dxSpotLight.lightSpace = lightCameraData.proj * lightCameraData.view;
        dxSpotLight.position = spotLightInfo.transform.position;
        dxSpotLight.direction = GetForwardVector(&spotLightInfo.transform);
        dxSpotLight.shadowID = light.shadowMap.descriptorIndex;
        dxSpotLight.diffuse = spotLightInfo.diffuse;
        dxSpotLight.specular = spotLightInfo.specular;
        dxSpotLight.innerCutoff = cosf(glm::radians(spotLightInfo.innerCone));
        dxSpotLight.outerCutoff = cosf(glm::radians(spotLightInfo.outerCone));
        dxSpotLight.range = spotLightInfo.range;
        spotLightData.push_back(dxSpotLight);
    }

    for (const auto& pointLightInfo : info.pointLights)
    {
        // ... Shadow pass logic for point lights ...
    }

    // Color pass
    commandList->SetPipelineState(colorPSO.Get());
    D3D12_VIEWPORT viewport = { 0.0f, 0.0f, (float)swapChainDesc.Width, (float)swapChainDesc.Height, 0.0f, 1.0f };
    D3D12_RECT scissorRect = { 0, 0, (long)swapChainDesc.Width, (long)swapChainDesc.Height };
    commandList->RSSetViewports(1, &viewport);
    commandList->RSSetScissorRects(1, &scissorRect);

    // Update camera
    CameraData cameraData;
    cameraData.view = mainView;
    cameraData.proj = glm::perspective(glm::radians(info.cameraFov), aspect, info.cameraNear, info.cameraFar);
    cameraData.pos = info.cameraTransform.position;
    memcpy(currentFrame.pCameraCbvDataBegin, &cameraData, sizeof(CameraData));


    // Transition render target to render target state
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = renderTargets[frameIndex].Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    commandList->ResourceBarrier(1, &barrier);

    // Clear the render target and depth stencil
    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle(rtvHeap->GetCPUDescriptorHandleForHeapStart());
    rtvHandle.ptr += frameIndex * rtvDescriptorSize;
    D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle(dsvHeap->GetCPUDescriptorHandleForHeapStart());
    commandList->OMSetRenderTargets(1, &rtvHandle, FALSE, &dsvHandle);

    const float clearColor[] = { 0.0f, 0.2f, 0.4f, 1.0f };
    commandList->ClearRenderTargetView(rtvHandle, clearColor, 0, nullptr);
    commandList->ClearDepthStencilView(dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

    // Draw meshes
    int objectIndex = 0;
    for (const auto& meshInfo : info.meshes)
    {
        const Mesh& mesh = meshes[meshInfo.mesh];
        commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commandList->IASetVertexBuffers(0, 1, &mesh.vertexBufferView);
        commandList->IASetIndexBuffer(&mesh.indexBufferView);

        PushConstants constants = {};
        constants.cameraAddress = currentFrame.cameraBuffer->GetGPUVirtualAddress();
        constants.objectAddress = currentFrame.objectBuffer->GetGPUVirtualAddress();
        constants.vertexAddress = mesh.vertexBufferAddress;

        commandList->SetGraphicsRoot32BitConstants(0, sizeof(PushConstants) / 4, &constants, 0);

        commandList->DrawIndexedInstanced(mesh.indexCount, 1, objectIndex++, 0, 0);
    }

#if SKL_ENABLED_EDITOR
    ImGui::Render();
    commandList->SetDescriptorHeaps(1, &imguiSrvHeap);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), commandList.Get());
#endif

    // Transition render target to present state
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    commandList->ResourceBarrier(1, &barrier);

    DX_CHECK(commandList->Close());

    // Execute the command list
    ID3D12CommandList* ppCommandLists[] = { commandList.Get() };
    commandQueue->ExecuteCommandLists(_countof(ppCommandLists), ppCommandLists);

    // Present the frame
    DX_CHECK(swapChain->Present(1, 0));

    MoveToNextFrame();
}