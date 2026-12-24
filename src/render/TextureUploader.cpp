/**
 * TextureUploader - extracted from D3D12Renderer (Phase B #13).
 *
 * See header for the contract. This file contains the D3D12 mechanics:
 *  - Texture / upload-buffer resource creation (RGBA or BC-compressed)
 *  - SRV descriptor writes
 *  - Row-pitch-aware memcpy into the upload buffer (block-aware for BC)
 *  - CopyTextureRegion recording (no explicit barriers, see Phase C.11 below)
 *
 * Phase C.11 (async copy queue): textures live in D3D12_RESOURCE_STATE_COMMON
 * between uses. The cmdList passed to upload() lives on a COPY queue; implicit
 * promotion handles COMMON → COPY_DEST, implicit decay returns to COMMON at
 * the copy queue's ExecuteCommandLists boundary. The direct queue's draw call
 * later promotes COMMON → PIXEL_SHADER_RESOURCE implicitly and the read-only
 * state decays back to COMMON at that queue's ExecuteCommandLists boundary.
 * COPY queues cannot transition to PIXEL_SHADER_RESOURCE anyway, so the
 * implicit-state model is the only correct option here.
 *
 * All fence / waitForGpu coordination stays in D3D12Renderer — the caller
 * owns the command queues and their sync story.
 */

#include "entity/render/TextureUploader.hpp"
#include <cstdio>
#include <cstring>
#include <iostream>

namespace entity {

namespace {

DXGI_FORMAT dxgiFormatFromTextureFormat(TextureFormat fmt) {
    switch (fmt) {
        case TextureFormat::RGBA8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::BC1_UNORM:   return DXGI_FORMAT_BC1_UNORM;
        case TextureFormat::BC3_BC4_UNORM:  // the colour plane
        case TextureFormat::BC3_UNORM:   return DXGI_FORMAT_BC3_UNORM;
        case TextureFormat::BC4_UNORM:   return DXGI_FORMAT_BC4_UNORM;
        case TextureFormat::BC6H_UF16:   return DXGI_FORMAT_BC6H_UF16;
        case TextureFormat::BC6H_SF16:   return DXGI_FORMAT_BC6H_SF16;
        case TextureFormat::BC7_UNORM:   return DXGI_FORMAT_BC7_UNORM;
    }
    return DXGI_FORMAT_UNKNOWN;
}

} // anonymous namespace

Result TextureUploader::initialize(ID3D12Device* device,
                                    ID3D12DescriptorHeap* srvHeap,
                                    uint32_t srvDescriptorSize) {
    if (!device || !srvHeap || srvDescriptorSize == 0) {
        return Result::InvalidParameter;
    }
    m_device = device;
    m_srvHeap = srvHeap;
    m_srvDescriptorSize = srvDescriptorSize;
    for (uint32_t i = 0; i < MAX_SLOTS; ++i) {
        writeSrv(DescriptorHeapLayout::videoAlphaSlot(i), nullptr, DXGI_FORMAT_BC4_UNORM);
    }
    return Result::Success;
}

void TextureUploader::shutdown() {
    for (auto& slot : m_slots) {
        slot.texture.Reset();
        slot.uploadBuffer.Reset();
        slot.alphaTexture.Reset();
        slot.alphaUploadBuffer.Reset();
        slot.gpuHandle = {};
        slot.width = 0;
        slot.height = 0;
        slot.format = TextureFormat::RGBA8_UNORM;
        slot.ready = false;
        slot.allocated = false;
    }
    m_device = nullptr;
    m_srvHeap = nullptr;
    m_srvDescriptorSize = 0;
}

uint32_t TextureUploader::allocateSlot() {
    std::lock_guard<std::mutex> lk(m_allocMutex);
    for (uint32_t i = 0; i < MAX_SLOTS; ++i) {
        if (!m_slots[i].allocated) {  // freeSlot() left it empty
            m_slots[i].allocated = true;
            return i;
        }
    }
    return INVALID_SLOT;
}

void TextureUploader::freeSlot(uint32_t slot) {
    if (slot >= MAX_SLOTS) return;
    std::lock_guard<std::mutex> alloc(m_allocMutex);
    auto& s = m_slots[slot];
    std::lock_guard<std::mutex> lk(s.mutex);
    s.ready = false;
    s.written = false;
    s.texture.Reset();
    s.uploadBuffer.Reset();
    s.alphaTexture.Reset();
    s.alphaUploadBuffer.Reset();
    s.width = 0;
    s.height = 0;
    s.format = TextureFormat::RGBA8_UNORM;
    // #90: one bump per free→realloc cycle. The mutex orders this store; the
    // relaxed lock-free reader in slotGeneration() then observes the new value
    // and rejects any upload still carrying the pre-free generation. allocate
    // does NOT bump — the first occupant of a fresh index sees gen 0.
    s.generation.fetch_add(1, std::memory_order_relaxed);
    s.allocated = false;
}

bool TextureUploader::isAllocated(uint32_t slot) const {
    if (slot >= MAX_SLOTS) return false;
    return m_slots[slot].allocated;
}

uint32_t TextureUploader::allocatedSlotCount() const {
    uint32_t count = 0;
    for (const auto& s : m_slots) {
        if (s.allocated) count++;
    }
    return count;
}

bool TextureUploader::prepareTexture(uint32_t slot, uint32_t width, uint32_t height,
                                      TextureFormat format) {
    if (slot >= MAX_SLOTS) {
        std::cerr << "TextureUploader::prepareTexture: slot " << slot
                  << " out of bounds (max " << MAX_SLOTS << ")" << std::endl;
        return false;
    }
    Slot& s = m_slots[slot];
    std::lock_guard<std::mutex> lk(s.mutex);
    if (!s.allocated) {
        std::cerr << "TextureUploader::prepareTexture: slot " << slot
                  << " not allocated" << std::endl;
        return false;
    }
    // ensureTexture is idempotent on matching dimensions/format: returns true
    // immediately. On mismatch it releases the old resources and re-creates
    // — which is exactly the same behavior the lazy first-upload path takes
    // when dimensions change mid-session. Caller is responsible for GPU
    // synchronization in that case; at project-load time (the intended call
    // site) the slot is brand-new and there's nothing in flight on the GPU.
    return ensureTexture(s, slot, width, height, format);
}

bool TextureUploader::hasTexture(uint32_t slot) const {
    if (slot >= MAX_SLOTS) return false;
    return m_slots[slot].ready.load(std::memory_order_acquire);
}

bool TextureUploader::hasPicture(uint32_t slot) const {
    return hasTexture(slot) && m_slots[slot].written.load(std::memory_order_acquire);
}

uint32_t TextureUploader::slotGeneration(uint32_t slot) const {
    if (slot >= MAX_SLOTS) return 0;
    // Lock-free relaxed load — the store side (freeSlot) is serialized by
    // the slot's mutex, readers tolerate staleness (see header). No lock here: this
    // runs on the show-thread hot path.
    return m_slots[slot].generation.load(std::memory_order_relaxed);
}

bool TextureUploader::isGenerationStaleLocked(uint32_t slot, uint32_t expectedGeneration) {
    // Caller holds the slot's mutex. UINT32_MAX = "any generation" (skip).
    if (expectedGeneration == kSkipGenerationCheck) return false;
    if (slot >= MAX_SLOTS) return false;  // bounds handled by the caller's own checks
    if (m_slots[slot].generation.load(std::memory_order_relaxed) != expectedGeneration) {
        m_staleGenerationSkips.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

TextureUploader::UploadPlan TextureUploader::planUpload(uint32_t slot,
                                                        uint32_t width, uint32_t height,
                                                        TextureFormat format,
                                                        uint32_t expectedGeneration) {
    UploadPlan plan;
    if (slot >= MAX_SLOTS) return plan;  // caller's upload()/recordDirectCopy() bounds-fails
    std::unique_lock<std::mutex> lk(m_slots[slot].mutex, std::try_to_lock);
    if (!lk || isGenerationStaleLocked(slot, expectedGeneration)) {
        plan.reject = true;
        return plan;
    }
    // Consistent snapshot of the resize decision under the lock — mirrors
    // uploadWouldResize() && hasTexture() but without the lock-free races.
    const Slot& s = m_slots[slot];
    const bool hasTex = s.allocated && s.texture != nullptr;
    const bool wouldResize = s.allocated &&
        (!s.texture || s.width != width || s.height != height || s.format != format);
    plan.needsResizeSync = wouldResize && hasTex;
    return plan;
}

D3D12_GPU_DESCRIPTOR_HANDLE TextureUploader::gpuHandle(uint32_t slot) const {
    if (!hasTexture(slot)) return {};
    return m_slots[slot].gpuHandle;
}

bool TextureUploader::uploadWouldResize(uint32_t slot, uint32_t width, uint32_t height,
                                         TextureFormat format) const {
    if (slot >= MAX_SLOTS) return false;
    const auto& s = m_slots[slot];
    std::lock_guard<std::mutex> lk(s.mutex);
    if (!s.allocated) return false;
    if (!s.texture) return true;  // First upload allocates
    return s.width != width || s.height != height || s.format != format;
}

bool TextureUploader::createPlane(uint32_t slotIndex, uint32_t width, uint32_t height,
                                  DXGI_FORMAT format, ComPtr<ID3D12Resource>& texture,
                                  ComPtr<ID3D12Resource>& uploadBuffer) {
    // Create the GPU texture in COMMON state (Phase C.11). The COPY queue
    // command list does NOT emit an explicit barrier — implicit promotion
    // takes COMMON → COPY_DEST and implicit decay returns to COMMON at
    // ExecuteCommandLists. The direct queue's later draw promotes to
    // PIXEL_SHADER_RESOURCE the same way.
    D3D12_RESOURCE_DESC textureDesc = {};
    textureDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    textureDesc.Width = width;
    textureDesc.Height = height;
    textureDesc.DepthOrArraySize = 1;
    textureDesc.MipLevels = 1;
    textureDesc.Format = format;
    textureDesc.SampleDesc.Count = 1;

    D3D12_HEAP_PROPERTIES heapProps = {};
    heapProps.Type = D3D12_HEAP_TYPE_DEFAULT;

    HRESULT hr = m_device->CreateCommittedResource(
        &heapProps, D3D12_HEAP_FLAG_NONE,
        &textureDesc, D3D12_RESOURCE_STATE_COMMON,
        nullptr, IID_PPV_ARGS(&texture));
    if (FAILED(hr)) {
        std::cerr << "TextureUploader: CreateCommittedResource (texture) failed for slot "
                  << slotIndex << ", HRESULT 0x" << std::hex << hr << std::dec << std::endl;
        return false;
    }
    {
        wchar_t name[32];
        swprintf_s(name, L"VideoTexSlot%u", slotIndex);
        texture->SetName(name);
    }

    // Create per-slot UPLOAD-heap staging buffer sized for the texture footprint.
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
    UINT numRows = 0;
    UINT64 rowSizeInBytes = 0;
    UINT64 totalBytes = 0;
    m_device->GetCopyableFootprints(&textureDesc, 0, 1, 0, &footprint, &numRows, &rowSizeInBytes, &totalBytes);

    D3D12_HEAP_PROPERTIES uploadHeapProps = {};
    uploadHeapProps.Type = D3D12_HEAP_TYPE_UPLOAD;

    D3D12_RESOURCE_DESC uploadBufferDesc = {};
    uploadBufferDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    uploadBufferDesc.Width            = totalBytes;
    uploadBufferDesc.Height           = 1;
    uploadBufferDesc.DepthOrArraySize = 1;
    uploadBufferDesc.MipLevels        = 1;
    uploadBufferDesc.Format           = DXGI_FORMAT_UNKNOWN;
    uploadBufferDesc.SampleDesc.Count = 1;
    uploadBufferDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    hr = m_device->CreateCommittedResource(
        &uploadHeapProps, D3D12_HEAP_FLAG_NONE,
        &uploadBufferDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr, IID_PPV_ARGS(&uploadBuffer));
    if (FAILED(hr)) {
        std::cerr << "TextureUploader: CreateCommittedResource (upload buffer) failed for slot "
                  << slotIndex << ", HRESULT 0x" << std::hex << hr << std::dec << std::endl;
        texture.Reset();
        return false;
    }
    {
        wchar_t name[32];
        swprintf_s(name, L"VideoTexUpload%u", slotIndex);
        uploadBuffer->SetName(name);
    }
    return true;
}

void TextureUploader::writeSrv(uint32_t heapSlot, ID3D12Resource* resource, DXGI_FORMAT format) {
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format                  = format;
    srvDesc.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels     = 1;
    m_device->CreateShaderResourceView(
        resource, &srvDesc, DescriptorHeapLayout::cpuHandle(m_srvHeap, heapSlot, m_srvDescriptorSize));
}

bool TextureUploader::ensureTexture(Slot& slot, uint32_t slotIndex,
                                     uint32_t width, uint32_t height,
                                     TextureFormat format) {
    const DXGI_FORMAT dxgi = dxgiFormatFromTextureFormat(format);
    if (dxgi == DXGI_FORMAT_UNKNOWN) {
        std::cerr << "TextureUploader: unknown TextureFormat for slot " << slotIndex << std::endl;
        return false;
    }

    // Already correct — nothing to do
    if (slot.texture && slot.width == width && slot.height == height && slot.format == format) {
        return true;
    }

    slot.ready.store(false, std::memory_order_release);
    slot.written.store(false, std::memory_order_release);

    // Dimensions or format changed — release old GPU resources. Caller was
    // responsible for GPU synchronization (waitForGpu) before calling us.
    slot.texture.Reset();
    slot.uploadBuffer.Reset();
    slot.alphaTexture.Reset();
    slot.alphaUploadBuffer.Reset();
    slot.width  = 0;
    slot.height = 0;

    if (!createPlane(slotIndex, width, height, dxgi, slot.texture, slot.uploadBuffer)) return false;
    if (format == TextureFormat::BC3_BC4_UNORM &&
        !createPlane(slotIndex, width, height, DXGI_FORMAT_BC4_UNORM, slot.alphaTexture,
                     slot.alphaUploadBuffer)) {
        slot.texture.Reset();
        slot.uploadBuffer.Reset();
        return false;
    }

    const uint32_t descIdx = DescriptorHeapLayout::videoTextureSlot(slotIndex);
    writeSrv(descIdx, slot.texture.Get(), dxgi);
    writeSrv(DescriptorHeapLayout::videoAlphaSlot(slotIndex), slot.alphaTexture.Get(),
             DXGI_FORMAT_BC4_UNORM);

    slot.gpuHandle = DescriptorHeapLayout::gpuHandle(
        m_srvHeap, descIdx, m_srvDescriptorSize);
    slot.width = width;
    slot.height = height;
    slot.format = format;
    slot.ready.store(true, std::memory_order_release);

    std::cout << "TextureUploader: created slot " << slotIndex << " ("
              << width << "x" << height << ", dxgi=" << static_cast<int>(dxgi) << ")" << std::endl;
    return true;
}

bool TextureUploader::copyPixelsAndRecord(ID3D12GraphicsCommandList* cmdList,
                                           Slot& slot,
                                           const uint8_t* data,
                                           uint32_t width,
                                           uint32_t height,
                                           TextureFormat) {
    if (!copyPlane(cmdList, slot.texture.Get(), slot.uploadBuffer.Get(), data)) return false;
    if (!slot.alphaTexture) return true;
    // 16 bytes a block of colour, then the alpha.
    const std::size_t colour = std::size_t{(width + 3) / 4} * ((height + 3) / 4) * 16;
    return copyPlane(cmdList, slot.alphaTexture.Get(), slot.alphaUploadBuffer.Get(), data + colour);
}

bool TextureUploader::copyPlane(ID3D12GraphicsCommandList* cmdList, ID3D12Resource* texture,
                                ID3D12Resource* uploadBuffer, const uint8_t* data) {
    // Query upload buffer footprint (handles row-pitch alignment automatically
    // for BOTH RGBA and BC formats — rowSizeInBytes is the unpadded source
    // stride per row of pixels OR per row of 4x4 blocks).
    D3D12_RESOURCE_DESC textureDesc = texture->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
    UINT numRows = 0;
    UINT64 rowSizeInBytes = 0;
    UINT64 totalBytes = 0;
    m_device->GetCopyableFootprints(&textureDesc, 0, 1, 0, &footprint, &numRows, &rowSizeInBytes, &totalBytes);

    // Map per-slot upload buffer and memcpy source with row-pitch fix-up.
    // Source stride is rowSizeInBytes (unpadded); destination stride is
    // footprint.RowPitch (aligned to D3D12_TEXTURE_DATA_PITCH_ALIGNMENT=256).
    void* mappedData = nullptr;
    D3D12_RANGE readRange = { 0, 0 };
    HRESULT hr = uploadBuffer->Map(0, &readRange, &mappedData);
    if (FAILED(hr)) {
        std::cerr << "TextureUploader: upload buffer Map failed, HRESULT 0x"
                  << std::hex << hr << std::dec << std::endl;
        return false;
    }

    uint8_t* dst = static_cast<uint8_t*>(mappedData) + footprint.Offset;
    const uint8_t* src = data;
    for (UINT row = 0; row < numRows; ++row) {
        std::memcpy(dst + row * footprint.Footprint.RowPitch,
                    src + row * rowSizeInBytes,
                    rowSizeInBytes);
    }
    uploadBuffer->Unmap(0, nullptr);

    // No explicit barriers (Phase C.11). Texture rests in COMMON; implicit
    // promotion handles COMMON → COPY_DEST here, and the direct queue's draw
    // later promotes COMMON → PIXEL_SHADER_RESOURCE. Decay returns to COMMON
    // at each queue's ExecuteCommandLists boundary.
    D3D12_TEXTURE_COPY_LOCATION srcLocation = {};
    srcLocation.pResource      = uploadBuffer;
    srcLocation.Type           = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLocation.PlacedFootprint = footprint;

    D3D12_TEXTURE_COPY_LOCATION dstLocation = {};
    dstLocation.pResource        = texture;
    dstLocation.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLocation.SubresourceIndex = 0;

    cmdList->CopyTextureRegion(&dstLocation, 0, 0, 0, &srcLocation, nullptr);

    return true;
}

bool TextureUploader::upload(ID3D12GraphicsCommandList* cmdList,
                              uint32_t slot,
                              const uint8_t* data,
                              uint32_t width,
                              uint32_t height,
                              TextureFormat format,
                              uint32_t expectedGeneration) {
    if (!m_device || !cmdList || !data || width == 0 || height == 0) {
        return false;
    }
    if (slot >= MAX_SLOTS) {
        std::cerr << "TextureUploader: slot " << slot << " out of bounds (max "
                  << MAX_SLOTS << ")" << std::endl;
        return false;
    }
    // #90: serialize the whole body against freeSlot/prepareTexture so a
    // concurrent editor prepareTexture recreating this slot's ComPtrs can't
    // race the resource reads below (ensureTexture + copyPixelsAndRecord).
    // Never wait for the editor to finish creating it: next tick will do.
    Slot& s = m_slots[slot];
    std::unique_lock<std::mutex> lk(s.mutex, std::try_to_lock);
    if (!lk) return false;
    // Generation check FIRST, before touching any resources: if the caller's
    // captured generation is stale, the index was freed + handed to a
    // different clip since the snapshot was baked — skip the upload (counted).
    if (isGenerationStaleLocked(slot, expectedGeneration)) {
        return false;
    }
    if (!s.allocated) {
        std::cerr << "TextureUploader: slot " << slot << " not allocated" << std::endl;
        return false;
    }
    if (!ensureTexture(s, slot, width, height, format)) {
        return false;
    }
    if (!copyPixelsAndRecord(cmdList, s, data, width, height, format)) return false;
    s.written.store(true, std::memory_order_release);
    return true;
}


bool TextureUploader::recordDirectCopy(ID3D12GraphicsCommandList* cmdList,
                                        uint32_t slot,
                                        ID3D12Resource* uploadResource,
                                        const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint,
                                        uint32_t width,
                                        uint32_t height,
                                        TextureFormat format,
                                        uint32_t expectedGeneration) {
    if (!m_device || !cmdList || !uploadResource || width == 0 || height == 0) {
        return false;
    }
    if (slot >= MAX_SLOTS) {
        std::cerr << "TextureUploader: recordDirectCopy slot " << slot
                  << " out of bounds" << std::endl;
        return false;
    }
    // #90: same whole-body lock + generation-check-first as upload().
    // Never wait for the editor to finish creating it: next tick will do.
    Slot& s = m_slots[slot];
    std::unique_lock<std::mutex> lk(s.mutex, std::try_to_lock);
    if (!lk) return false;
    if (isGenerationStaleLocked(slot, expectedGeneration)) {
        return false;
    }
    if (!s.allocated) {
        std::cerr << "TextureUploader: recordDirectCopy slot " << slot
                  << " not allocated" << std::endl;
        return false;
    }

    // Ensure the GPU texture exists with the correct dimensions + format.
    // On a cold slot this creates the texture (matching prepareTexture).
    // On a dimension change it recreates — caller should have called
    // waitForGpu() before this (same contract as upload()).
    if (!ensureTexture(s, slot, width, height, format)) {
        return false;
    }

    // Source: the UploadHeapBuffer resource with the pre-computed footprint.
    // The footprint was produced by UploadHeapBufferPool::acquireForTexture
    // (stored in UploadHeapBuffer::footprint) and the decoder wrote data with
    // RowPitch stride — so this layout exactly matches the buffer contents.
    D3D12_TEXTURE_COPY_LOCATION srcLocation = {};
    srcLocation.pResource        = uploadResource;
    srcLocation.Type             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLocation.PlacedFootprint  = footprint;

    // Destination: the slot's DEFAULT-heap texture, subresource 0.
    D3D12_TEXTURE_COPY_LOCATION dstLocation = {};
    dstLocation.pResource        = s.texture.Get();
    dstLocation.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLocation.SubresourceIndex = 0;

    // No explicit barriers needed. CopyTextureRegion runs on the DIRECT queue's
    // command list (the show list, not the COPY list). Implicit state promotion:
    // UPLOAD-heap source (COMMON → GENERIC_READ); DEFAULT-heap destination
    // (COMMON → COPY_DEST). Both decay back to COMMON at ExecuteCommandLists.
    cmdList->CopyTextureRegion(&dstLocation, 0, 0, 0, &srcLocation, nullptr);
    s.written.store(true, std::memory_order_release);
    return true;
}

} // namespace entity
