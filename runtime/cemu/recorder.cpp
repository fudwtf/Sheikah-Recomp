#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.h"

#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h"

#include "core/bridge.h"
#include "os/os.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_map>

void SetThreadName(const char* name);
void sheikah_latency_present(uint64_t id, bool done);

VkFence g_sheikahHoldAfter = VK_NULL_HANDLE;
extern int g_sheikahReflex;
float g_sheikahHoldPart = 0;
bool g_sheikahHeldChain = false;
VkCommandBuffer g_sheikahViewportOf = VK_NULL_HANDLE;
VkViewport g_sheikahViewport{};

namespace {

constexpr uint64_t kSize = 16ull << 20;
constexpr uint64_t kMask = kSize - 1;
constexpr uint64_t kPublish = 1024;

struct Head {
    void (*run)(Head*);
    uint64_t size;
};

struct Producer {
    uint64_t pos = 0;
    uint64_t published = 0;
    uint64_t room = kSize;
    uint64_t present = 0;
    std::unordered_map<VkFence, uint64_t> fences;
    VkFence last = VK_NULL_HANDLE;
};

alignas(64) std::atomic<uint64_t> g_head{0};
alignas(64) std::atomic<uint32_t> g_asleep{0};
alignas(64) std::atomic<uint64_t> g_tail{0};
alignas(64) std::atomic<VkResult> g_submit_result{VK_SUCCESS};
std::atomic<VkResult> g_present_result{VK_SUCCESS};
alignas(64) Producer g_p;
uint8_t* g_ring;

template <auto* Slot>
std::remove_pointer_t<decltype(Slot)> g_real;

const void* low_half(const std::atomic<uint64_t>& a) { return &a; }

void publish() {
    if (g_p.published == g_p.pos) return;
    g_p.published = g_p.pos;
    g_head.store(g_p.pos, std::memory_order_seq_cst);
    if (g_asleep.load(std::memory_order_seq_cst)) os::wake_one(low_half(g_head));
}

void wait_for(uint64_t pos) {
    if (g_tail.load(std::memory_order_acquire) >= pos) return;
    publish();
    for (uint32_t i = 0; g_tail.load(std::memory_order_acquire) < pos; i++) {
        if (i < 4000)
            os::relax();
        else
            os::yield();
    }
}

struct Held {
    VkQueue queue;
    VkSwapchainKHR chain;
    VkSemaphore wait;
    VkFence done;
    uint64_t id;
    uint32_t image;
    float part;
};

constexpr uint32_t kHeld = 8;
std::mutex g_queue_lock, g_chain_lock;
Held g_held_presents[kHeld];
alignas(64) std::atomic<uint32_t> g_held{0};

void wait_held() {
    for (uint32_t v; (v = g_held.load(std::memory_order_acquire)) != 0;) os::wait_while(&g_held, v);
}

void drain() {
    wait_for(g_p.pos);
    wait_held();
}

void skip(Head*) {}

uint8_t* claim(uint64_t size) {
    size = (size + 15) & ~15ull;
    uint64_t at = g_p.pos & kMask;
    uint64_t pad = at + size > kSize ? kSize - at : 0;
    if (g_p.pos + pad + size > g_p.room) {
        uint64_t need = g_p.pos + pad + size - kSize;
        wait_for(need);
        g_p.room = g_tail.load(std::memory_order_acquire) + kSize;
    }
    if (pad) {
        *reinterpret_cast<Head*>(g_ring + at) = {skip, pad};
        g_p.pos += pad;
        at = 0;
    }
    reinterpret_cast<Head*>(g_ring + at)->size = size;
    g_p.pos += size;
    return g_ring + at;
}

void commit() {
    if (g_p.pos - g_p.published >= kPublish) publish();
}

template <class T>
constexpr uint64_t span(uint64_t n) {
    return (n * sizeof(T) + 7) & ~7ull;
}

template <class T>
T* put(uint8_t*& at, const T* src, uint64_t n) {
    if (!src || !n) return nullptr;
    T* dst = reinterpret_cast<T*>(at);
    memcpy((void*)dst, src, n * sizeof(T));
    at += span<T>(n);
    return dst;
}

template <auto* Slot, class F>
struct Direct;

template <auto* Slot, class R, class... A>
struct Direct<Slot, R(VKAPI_PTR*)(A...)> {
    static R VKAPI_CALL call(A... a) {
        drain();
        return g_real<Slot>(a...);
    }
};

template <auto* Slot, class F>
struct Plain;

template <auto* Slot, class R, class... A>
struct Plain<Slot, R(VKAPI_PTR*)(A...)> {
    struct Rec {
        Head h;
        std::tuple<A...> a;
    };
    static void run(Head* h) { std::apply(g_real<Slot>, reinterpret_cast<Rec*>(h)->a); }
    static R VKAPI_CALL call(A... a) {
        auto* r = reinterpret_cast<Rec*>(claim(sizeof(Rec)));
        r->h.run = run;
        new (&r->a) std::tuple<A...>(a...);
        commit();
        if constexpr (!std::is_void_v<R>) return VK_SUCCESS;
    }
};

template <class Rec>
Rec* open(uint64_t extra, void (*run)(Head*), uint8_t*& at) {
    uint8_t* p = claim(sizeof(Rec) + extra);
    auto* r = reinterpret_cast<Rec*>(p);
    r->h.run = run;
    at = p + sizeof(Rec);
    return r;
}

template <auto* Slot, class T>
struct SpanAt {
    struct alignas(8) Rec {
        Head h;
        VkCommandBuffer cb;
        uint32_t first, n;
    };
    static void run(Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<Slot>(r->cb, r->first, r->n, reinterpret_cast<T*>(r + 1));
    }
    static void VKAPI_CALL call(VkCommandBuffer cb, uint32_t first, uint32_t n, const T* v) {
        uint8_t* at;
        auto* r = open<Rec>(span<T>(n), run, at);
        r->cb = cb;
        r->first = first;
        r->n = n;
        put(at, v, n);
        commit();
    }
};

void VKAPI_CALL set_viewport(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport* v) {
    g_sheikahViewportOf = cb;
    g_sheikahViewport = *v;
    SpanAt<&vkCmdSetViewport, VkViewport>::call(cb, first, n, v);
}

void VKAPI_CALL bind_vertex_buffers(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer* b, const VkDeviceSize* o) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        uint32_t first, n;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkBuffer>(n) + span<VkDeviceSize>(n), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        auto* b = reinterpret_cast<VkBuffer*>(r + 1);
        g_real<&vkCmdBindVertexBuffers>(r->cb, r->first, r->n, b, reinterpret_cast<VkDeviceSize*>(b + r->n));
    }, at);
    r->cb = cb;
    r->first = first;
    r->n = n;
    put(at, b, n);
    put(at, o, n);
    commit();
}

void VKAPI_CALL set_vertex_input(VkCommandBuffer cb, uint32_t bindings, const VkVertexInputBindingDescription2EXT* b, uint32_t attributes,
                                 const VkVertexInputAttributeDescription2EXT* a) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        uint32_t bindings, attributes;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkVertexInputBindingDescription2EXT>(bindings) + span<VkVertexInputAttributeDescription2EXT>(attributes), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        auto* b = reinterpret_cast<VkVertexInputBindingDescription2EXT*>(r + 1);
        g_real<&vkCmdSetVertexInputEXT>(r->cb, r->bindings, b, r->attributes, reinterpret_cast<VkVertexInputAttributeDescription2EXT*>(b + r->bindings));
    }, at);
    r->cb = cb;
    r->bindings = bindings;
    r->attributes = attributes;
    put(at, b, bindings);
    put(at, a, attributes);
    commit();
}

void VKAPI_CALL bind_descriptor_sets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout, uint32_t first, uint32_t n,
                                     const VkDescriptorSet* sets, uint32_t dn, const uint32_t* dyn) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        VkPipelineLayout layout;
        VkPipelineBindPoint bp;
        uint32_t first, n, dn;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkDescriptorSet>(n) + span<uint32_t>(dn), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        auto* s = reinterpret_cast<VkDescriptorSet*>(r + 1);
        g_real<&vkCmdBindDescriptorSets>(r->cb, r->bp, r->layout, r->first, r->n, s, r->dn, reinterpret_cast<uint32_t*>(s + r->n));
    }, at);
    r->cb = cb;
    r->layout = layout;
    r->bp = bp;
    r->first = first;
    r->n = n;
    r->dn = dn;
    put(at, sets, n);
    put(at, dyn, dn);
    commit();
}

void VKAPI_CALL push_constants(VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset, uint32_t size,
                               const void* v) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        VkPipelineLayout layout;
        VkShaderStageFlags stages;
        uint32_t offset, size, pad;
    };
    uint8_t* at;
    auto* r = open<Rec>(size, [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdPushConstants>(r->cb, r->layout, r->stages, r->offset, r->size, r + 1);
    }, at);
    r->cb = cb;
    r->layout = layout;
    r->stages = stages;
    r->offset = offset;
    r->size = size;
    memcpy(at, v, size);
    commit();
}

void VKAPI_CALL set_blend_constants(VkCommandBuffer cb, const float v[4]) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        float v[4];
    };
    uint8_t* at;
    auto* r = open<Rec>(0, [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdSetBlendConstants>(r->cb, r->v);
    }, at);
    r->cb = cb;
    memcpy(r->v, v, 16);
    commit();
}

template <class T>
bool chained(uint32_t n, const T* v) {
    for (uint32_t i = 0; i < n; i++)
        if (v[i].pNext) return true;
    return false;
}

void VKAPI_CALL pipeline_barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags dep, uint32_t mn,
                                 const VkMemoryBarrier* m, uint32_t bn, const VkBufferMemoryBarrier* b, uint32_t in,
                                 const VkImageMemoryBarrier* i) {
    if (chained(mn, m) || chained(bn, b) || chained(in, i)) {
        drain();
        return g_real<&vkCmdPipelineBarrier>(cb, src, dst, dep, mn, m, bn, b, in, i);
    }
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        VkPipelineStageFlags src, dst;
        VkDependencyFlags dep;
        uint32_t mn, bn, in;
        const VkMemoryBarrier* m;
        const VkBufferMemoryBarrier* b;
        const VkImageMemoryBarrier* i;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkMemoryBarrier>(mn) + span<VkBufferMemoryBarrier>(bn) + span<VkImageMemoryBarrier>(in), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdPipelineBarrier>(r->cb, r->src, r->dst, r->dep, r->mn, r->m, r->bn, r->b, r->in, r->i);
    }, at);
    r->cb = cb;
    r->src = src;
    r->dst = dst;
    r->dep = dep;
    r->mn = mn;
    r->bn = bn;
    r->in = in;
    r->m = put(at, m, mn);
    r->b = put(at, b, bn);
    r->i = put(at, i, in);
    commit();
}

void VKAPI_CALL begin_render_pass(VkCommandBuffer cb, const VkRenderPassBeginInfo* info, VkSubpassContents contents) {
    if (info->pNext) {
        drain();
        return g_real<&vkCmdBeginRenderPass>(cb, info, contents);
    }
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        VkRenderPassBeginInfo info;
        VkSubpassContents contents;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkClearValue>(info->clearValueCount), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdBeginRenderPass>(r->cb, &r->info, r->contents);
    }, at);
    r->cb = cb;
    r->info = *info;
    r->info.pClearValues = put(at, info->pClearValues, info->clearValueCount);
    r->contents = contents;
    commit();
}

void VKAPI_CALL begin_rendering(VkCommandBuffer cb, const VkRenderingInfo* info) {
    if (info->pNext || chained(info->colorAttachmentCount, info->pColorAttachments) ||
        (info->pDepthAttachment && info->pDepthAttachment->pNext) || (info->pStencilAttachment && info->pStencilAttachment->pNext)) {
        drain();
        return g_real<&vkCmdBeginRenderingKHR>(cb, info);
    }
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        VkRenderingInfo info;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkRenderingAttachmentInfo>(info->colorAttachmentCount + 2), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdBeginRenderingKHR>(r->cb, &r->info);
    }, at);
    r->cb = cb;
    r->info = *info;
    r->info.pColorAttachments = put(at, info->pColorAttachments, info->colorAttachmentCount);
    r->info.pDepthAttachment = put(at, info->pDepthAttachment, 1);
    r->info.pStencilAttachment = put(at, info->pStencilAttachment, 1);
    commit();
}

template <auto* Slot, class Value>
void VKAPI_CALL clear_image(VkCommandBuffer cb, VkImage image, VkImageLayout layout, const Value* v, uint32_t n,
                            const VkImageSubresourceRange* ranges) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        VkImage image;
        Value v;
        VkImageLayout layout;
        uint32_t n;
        const VkImageSubresourceRange* ranges;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkImageSubresourceRange>(n), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<Slot>(r->cb, r->image, r->layout, &r->v, r->n, r->ranges);
    }, at);
    r->cb = cb;
    r->image = image;
    r->v = *v;
    r->layout = layout;
    r->n = n;
    r->ranges = put(at, ranges, n);
    commit();
}

void VKAPI_CALL clear_attachments(VkCommandBuffer cb, uint32_t n, const VkClearAttachment* a, uint32_t rn, const VkClearRect* rects) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        uint32_t n, rn;
        const VkClearAttachment* a;
        const VkClearRect* rects;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkClearAttachment>(n) + span<VkClearRect>(rn), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdClearAttachments>(r->cb, r->n, r->a, r->rn, r->rects);
    }, at);
    r->cb = cb;
    r->n = n;
    r->rn = rn;
    r->a = put(at, a, n);
    r->rects = put(at, rects, rn);
    commit();
}

void VKAPI_CALL copy_buffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy* v) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        VkBuffer src, dst;
        const VkBufferCopy* v;
        uint64_t n;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkBufferCopy>(n), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdCopyBuffer>(r->cb, r->src, r->dst, (uint32_t)r->n, r->v);
    }, at);
    r->cb = cb;
    r->src = src;
    r->dst = dst;
    r->n = n;
    r->v = put(at, v, n);
    commit();
}

void VKAPI_CALL copy_buffer_to_image(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout layout, uint32_t n,
                                     const VkBufferImageCopy* v) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        VkBuffer src;
        VkImage dst;
        const VkBufferImageCopy* v;
        VkImageLayout layout;
        uint32_t n;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkBufferImageCopy>(n), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdCopyBufferToImage>(r->cb, r->src, r->dst, r->layout, r->n, r->v);
    }, at);
    r->cb = cb;
    r->src = src;
    r->dst = dst;
    r->layout = layout;
    r->n = n;
    r->v = put(at, v, n);
    commit();
}

void VKAPI_CALL copy_image_to_buffer(VkCommandBuffer cb, VkImage src, VkImageLayout layout, VkBuffer dst, uint32_t n,
                                     const VkBufferImageCopy* v) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        VkImage src;
        VkBuffer dst;
        const VkBufferImageCopy* v;
        VkImageLayout layout;
        uint32_t n;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkBufferImageCopy>(n), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdCopyImageToBuffer>(r->cb, r->src, r->layout, r->dst, r->n, r->v);
    }, at);
    r->cb = cb;
    r->src = src;
    r->dst = dst;
    r->layout = layout;
    r->n = n;
    r->v = put(at, v, n);
    commit();
}

template <class Region>
struct ImageRec {
    Head h;
    VkCommandBuffer cb;
    VkImage src, dst;
    VkImageLayout sl, dl;
    const Region* v;
    uint32_t n;
    VkFilter filter;
};

void VKAPI_CALL copy_image(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t n,
                           const VkImageCopy* v) {
    using Rec = ImageRec<VkImageCopy>;
    uint8_t* at;
    auto* r = open<Rec>(span<VkImageCopy>(n), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdCopyImage>(r->cb, r->src, r->sl, r->dst, r->dl, r->n, r->v);
    }, at);
    r->cb = cb;
    r->src = src;
    r->dst = dst;
    r->sl = sl;
    r->dl = dl;
    r->n = n;
    r->v = put(at, v, n);
    commit();
}

void VKAPI_CALL blit_image(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t n,
                           const VkImageBlit* v, VkFilter filter) {
    using Rec = ImageRec<VkImageBlit>;
    uint8_t* at;
    auto* r = open<Rec>(span<VkImageBlit>(n), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        g_real<&vkCmdBlitImage>(r->cb, r->src, r->sl, r->dst, r->dl, r->n, r->v, r->filter);
    }, at);
    r->cb = cb;
    r->src = src;
    r->dst = dst;
    r->sl = sl;
    r->dl = dl;
    r->n = n;
    r->v = put(at, v, n);
    r->filter = filter;
    commit();
}

void note_error(VkResult v) {
    if (v == VK_SUCCESS) return;
    VkResult ok = VK_SUCCESS;
    g_submit_result.compare_exchange_strong(ok, v);
}

VkResult VKAPI_CALL begin_command_buffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo* info) {
    g_sheikahViewportOf = VK_NULL_HANDLE;
    if (info->pNext || info->pInheritanceInfo) {
        drain();
        return g_real<&vkBeginCommandBuffer>(cb, info);
    }
    struct Rec {
        Head h;
        VkCommandBuffer cb;
        VkCommandBufferBeginInfo info;
    };
    uint8_t* at;
    auto* r = open<Rec>(0, [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        note_error(g_real<&vkBeginCommandBuffer>(r->cb, &r->info));
    }, at);
    r->cb = cb;
    r->info = *info;
    commit();
    return VK_SUCCESS;
}

VkResult VKAPI_CALL end_command_buffer(VkCommandBuffer cb) {
    struct Rec {
        Head h;
        VkCommandBuffer cb;
    };
    uint8_t* at;
    auto* r = open<Rec>(0, [](Head* h) { note_error(g_real<&vkEndCommandBuffer>(reinterpret_cast<Rec*>(h)->cb)); }, at);
    r->cb = cb;
    commit();
    return VK_SUCCESS;
}

VkResult VKAPI_CALL queue_submit(VkQueue queue, uint32_t n, const VkSubmitInfo* info, VkFence fence) {
    if (n != 1 || info->pNext) {
        drain();
        return g_real<&vkQueueSubmit>(queue, n, info, fence);
    }
    struct Rec {
        Head h;
        VkQueue queue;
        VkFence fence;
        VkSubmitInfo info;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkCommandBuffer>(info->commandBufferCount) + span<VkSemaphore>(info->waitSemaphoreCount) +
                            span<VkSemaphore>(info->signalSemaphoreCount) + span<VkPipelineStageFlags>(info->waitSemaphoreCount),
                        [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        std::lock_guard lock(g_queue_lock);
        note_error(g_real<&vkQueueSubmit>(r->queue, 1, &r->info, r->fence));
    }, at);
    r->queue = queue;
    r->fence = fence;
    r->info = *info;
    r->info.pCommandBuffers = put(at, info->pCommandBuffers, info->commandBufferCount);
    r->info.pWaitSemaphores = put(at, info->pWaitSemaphores, info->waitSemaphoreCount);
    r->info.pSignalSemaphores = put(at, info->pSignalSemaphores, info->signalSemaphoreCount);
    r->info.pWaitDstStageMask = put(at, info->pWaitDstStageMask, info->waitSemaphoreCount);
    g_p.last = fence;
    if (fence) g_p.fences[fence] = g_p.pos;
    publish();
    return g_submit_result.load(std::memory_order_relaxed);
}

int64_t now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void sleep_until(int64_t when) {
    const int64_t left = when - now_us();
    if (left > 900) os::precise_sleep((uint64_t)(std::min<int64_t>(left, 100000) - 600) * 1000);
    while (now_us() < when) os::relax();
}

void present_held() {
    SetThreadName("LattePresent");
    static const bool log = getenv("SHEIKAH_FPS_LOG") != nullptr;
    int64_t shown = 0, put_at = 0;
    double step = 16667, sum[2]{}, squares[2]{};
    int counted = 0;
    for (uint32_t next = 0;; next = (next + 1) % kHeld) {
        for (uint32_t v; (v = g_held.load(std::memory_order_acquire)) == 0;) os::wait_while(&g_held, v);
        const Held h = g_held_presents[next];
        if (h.done) g_real<&vkWaitForFences>(VulkanRenderer::GetInstance()->GetLogicalDevice(), 1, &h.done, VK_TRUE, 100000000);
        if (h.part > 0) sleep_until(shown + (int64_t)(step * h.part));
        else {
            const int64_t now = now_us();
            const double gap = (double)(now - shown);
            if (gap < 60000) step += (gap - step) * (gap > step * 1.8 || gap < step * 0.55 ? 0.03 : 0.12);
            shown = now;
        }
        const int64_t before = std::exchange(put_at, now_us());
        if (log && put_at - before < 60000) {
            const double ms = (double)(put_at - before) / 1000;
            sum[h.part > 0] += ms, squares[h.part > 0] += ms * ms;
            if (++counted == 600) {
                const double n = sum[1] > 0 ? 300 : 600;
                const auto spread = [&](int i) { return std::sqrt(std::max(0.0, squares[i] / n - sum[i] / n * (sum[i] / n))); };
                logf("frame gen: spacing %.2f and %.2f ms, spread %.2f and %.2f ms", sum[0] / n, sum[1] / n, spread(0), spread(1));
                sum[0] = sum[1] = squares[0] = squares[1] = 0;
                counted = 0;
            }
        }
        VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &h.wait;
        info.swapchainCount = 1;
        info.pSwapchains = &h.chain;
        info.pImageIndices = &h.image;
        VkPresentIdKHR id{VK_STRUCTURE_TYPE_PRESENT_ID_KHR, nullptr, 1, &h.id};
        if (h.id) {
            info.pNext = &id;
            sheikah_latency_present(h.id, false);
        }
        {
            std::scoped_lock lock(g_queue_lock, g_chain_lock);
            g_present_result.store(g_real<&vkQueuePresentKHR>(h.queue, &info), std::memory_order_release);
        }
        if (h.id) sheikah_latency_present(h.id, true);
        g_held.fetch_sub(1, std::memory_order_release);
        os::wake_all(&g_held);
    }
}

VkResult VKAPI_CALL queue_present(VkQueue queue, const VkPresentInfoKHR* info) {
    const auto* asked = static_cast<const VkPresentIdKHR*>(info->pNext);
    if (info->swapchainCount == 1 && info->waitSemaphoreCount == 1 && !info->pResults && (!asked || (g_sheikahReflex && asked->sType == VK_STRUCTURE_TYPE_PRESENT_ID_KHR && !asked->pNext))) {
        static bool started = false;
        if (!std::exchange(started, true)) std::thread(present_held).detach();
        struct Rec {
            Head h;
            Held held;
        };
        uint8_t* at;
        auto* r = open<Rec>(0, [](Head* h) {
            static uint32_t next = 0;
            for (uint32_t v; (v = g_held.load(std::memory_order_acquire)) == kHeld;) os::wait_while(&g_held, v);
            g_held_presents[std::exchange(next, (next + 1) % kHeld)] = reinterpret_cast<Rec*>(h)->held;
            g_held.fetch_add(1, std::memory_order_release);
            os::wake_all(&g_held);
        }, at);
        r->held = {queue, *info->pSwapchains, *info->pWaitSemaphores, g_p.last, asked ? *asked->pPresentIds : 0, *info->pImageIndices, std::exchange(g_sheikahHoldPart, 0.0f)};
        g_p.present = g_p.pos;
        publish();
        return g_present_result.exchange(VK_SUCCESS, std::memory_order_acquire);
    }
    auto* id = static_cast<const VkPresentIdKHR*>(info->pNext);
    if (info->swapchainCount != 1 || info->pResults || (id && (id->sType != VK_STRUCTURE_TYPE_PRESENT_ID_KHR || id->pNext))) {
        drain();
        return g_real<&vkQueuePresentKHR>(queue, info);
    }
    struct Rec {
        Head h;
        VkQueue queue;
        VkPresentInfoKHR info;
        VkPresentIdKHR id;
        VkSwapchainKHR chain;
        uint64_t value;
        uint32_t image;
    };
    uint8_t* at;
    auto* r = open<Rec>(span<VkSemaphore>(info->waitSemaphoreCount), [](Head* h) {
        auto* r = reinterpret_cast<Rec*>(h);
        if (r->value) sheikah_latency_present(r->value, false);
        {
            std::lock_guard lock(g_queue_lock);
            g_present_result.store(g_real<&vkQueuePresentKHR>(r->queue, &r->info), std::memory_order_release);
        }
        if (r->value) sheikah_latency_present(r->value, true);
    }, at);
    r->queue = queue;
    r->info = *info;
    r->chain = *info->pSwapchains;
    r->image = *info->pImageIndices;
    r->value = 0;
    r->info.pSwapchains = &r->chain;
    r->info.pImageIndices = &r->image;
    r->info.pWaitSemaphores = put(at, info->pWaitSemaphores, info->waitSemaphoreCount);
    if (id) {
        r->id = *id;
        r->value = *id->pPresentIds;
        r->id.pPresentIds = &r->value;
        r->info.pNext = &r->id;
    }
    g_p.present = g_p.pos;
    publish();
    return g_present_result.exchange(VK_SUCCESS, std::memory_order_acquire);
}

uint64_t fence_pos(uint32_t n, const VkFence* f) {
    uint64_t pos = 0;
    for (uint32_t i = 0; i < n; i++) {
        auto it = g_p.fences.find(f[i]);
        if (it != g_p.fences.end() && it->second > pos) pos = it->second;
    }
    return pos;
}

VkResult VKAPI_CALL get_fence_status(VkDevice dev, VkFence fence) {
    if (g_tail.load(std::memory_order_acquire) < fence_pos(1, &fence)) return VK_NOT_READY;
    return g_real<&vkGetFenceStatus>(dev, fence);
}

VkResult VKAPI_CALL wait_for_fences(VkDevice dev, uint32_t n, const VkFence* f, VkBool32 all, uint64_t timeout) {
    wait_for(fence_pos(n, f));
    return g_real<&vkWaitForFences>(dev, n, f, all, timeout);
}

VkResult VKAPI_CALL reset_fences(VkDevice dev, uint32_t n, const VkFence* f) {
    wait_for(fence_pos(n, f));
    return g_real<&vkResetFences>(dev, n, f);
}

VkResult VKAPI_CALL acquire_next_image(VkDevice dev, VkSwapchainKHR chain, uint64_t timeout, VkSemaphore sem, VkFence fence, uint32_t* index) {
    wait_for(g_p.present);
    for (int i = 0; g_sheikahHeldChain && i < 100000 && g_held.load(std::memory_order_acquire); i++) {
        {
            std::lock_guard lock(g_chain_lock);
            const VkResult r = g_real<&vkAcquireNextImageKHR>(dev, chain, 0, sem, fence, index);
            if (r != VK_NOT_READY && r != VK_TIMEOUT) return r;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    wait_held();
    return g_real<&vkAcquireNextImageKHR>(dev, chain, timeout, sem, fence, index);
}

void replay() {
    SetThreadName("LatteRecorder");
    uint64_t pos = 0;
    for (;;) {
        uint64_t head = g_head.load(std::memory_order_acquire);
        for (uint32_t i = 0; head == pos && i < 1500; i++) {
            os::relax();
            head = g_head.load(std::memory_order_acquire);
        }
        while (head == pos) {
            g_asleep.store(1, std::memory_order_seq_cst);
            if (g_head.load(std::memory_order_seq_cst) == pos) os::wait_while(low_half(g_head), (uint32_t)pos);
            g_asleep.store(0, std::memory_order_relaxed);
            head = g_head.load(std::memory_order_acquire);
        }
        while (pos != head) {
            auto* h = reinterpret_cast<Head*>(g_ring + (pos & kMask));
            uint64_t size = h->size;
            h->run(h);
            pos += size;
            g_tail.store(pos, std::memory_order_release);
        }
    }
}

template <auto* Slot, class F>
void swap_in(F f) {
    g_real<Slot> = *Slot;
    if (*Slot) *Slot = f;
}

}

void sheikah_recorder_run(void (*fn)(void*), const void* data, uint32_t size, bool wait) {
    struct alignas(16) Task {
        Head head;
        void (*fn)(void*);
    };
    if (!g_ring) {
        fn(const_cast<void*>(data));
        return;
    }
    Task* t = reinterpret_cast<Task*>(claim(sizeof(Task) + size));
    t->head.run = [](Head* h) {
        Task* t = reinterpret_cast<Task*>(h);
        t->fn(t + 1);
    };
    t->fn = fn;
    memcpy((void*)(t + 1), data, size);
    commit();
    if (wait) wait_for(g_p.pos);
}

void sheikah_recorder_install() {
    const char* v = getenv("SHEIKAH_RECORDER");
    if (g_ring || (v && *v == '0')) return;
#if defined(_WIN32)
    g_ring = static_cast<uint8_t*>(VirtualAlloc(nullptr, kSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
#else
    g_ring = static_cast<uint8_t*>(aligned_alloc(16384, kSize));
#endif
    if (!g_ring) return;

#define PLAIN(f) swap_in<&f>(Plain<&f, decltype(f)>::call)
#define DIRECT(f) swap_in<&f>(Direct<&f, decltype(f)>::call)
#define WITH(f, w) swap_in<&f>(w)
    PLAIN(vkCmdEndRenderPass);
    PLAIN(vkCmdEndRenderingKHR);
    PLAIN(vkCmdBindPipeline);
    PLAIN(vkCmdDraw);
    PLAIN(vkCmdDrawIndexed);
    PLAIN(vkCmdBindIndexBuffer);
    PLAIN(vkCmdSetDepthBias);
    PLAIN(vkCmdSetAttachmentFeedbackLoopEnableEXT);
    PLAIN(vkCmdResetQueryPool);
    PLAIN(vkCmdBeginQuery);
    PLAIN(vkCmdEndQuery);
    PLAIN(vkCmdCopyQueryPoolResults);
    PLAIN(vkCmdSetEvent);
    PLAIN(vkResetCommandBuffer);

    WITH(vkCmdSetViewport, set_viewport);
    WITH(vkCmdSetScissor, (SpanAt<&vkCmdSetScissor, VkRect2D>::call));
    WITH(vkCmdBindVertexBuffers, bind_vertex_buffers);
    WITH(vkCmdSetVertexInputEXT, set_vertex_input);
    WITH(vkCmdBindDescriptorSets, bind_descriptor_sets);
    WITH(vkCmdPushConstants, push_constants);
    WITH(vkCmdSetBlendConstants, set_blend_constants);
    WITH(vkCmdPipelineBarrier, pipeline_barrier);
    WITH(vkCmdBeginRenderPass, begin_render_pass);
    WITH(vkCmdBeginRenderingKHR, begin_rendering);
    WITH(vkCmdClearColorImage, (clear_image<&vkCmdClearColorImage, VkClearColorValue>));
    WITH(vkCmdClearDepthStencilImage, (clear_image<&vkCmdClearDepthStencilImage, VkClearDepthStencilValue>));
    WITH(vkCmdClearAttachments, clear_attachments);
    WITH(vkCmdCopyBuffer, copy_buffer);
    WITH(vkCmdCopyBufferToImage, copy_buffer_to_image);
    WITH(vkCmdCopyImageToBuffer, copy_image_to_buffer);
    WITH(vkCmdCopyImage, copy_image);
    WITH(vkCmdBlitImage, blit_image);
    WITH(vkBeginCommandBuffer, begin_command_buffer);
    WITH(vkEndCommandBuffer, end_command_buffer);
    WITH(vkQueueSubmit, queue_submit);
    WITH(vkQueuePresentKHR, queue_present);
    WITH(vkGetFenceStatus, get_fence_status);
    WITH(vkWaitForFences, wait_for_fences);
    WITH(vkResetFences, reset_fences);
    WITH(vkAcquireNextImageKHR, acquire_next_image);

    DIRECT(vkCmdPipelineBarrier2KHR);
    DIRECT(vkCmdWaitEvents);
    DIRECT(vkWaitForPresentKHR);
    DIRECT(vkDeviceWaitIdle);
    DIRECT(vkDestroyDevice);
    DIRECT(vkAllocateCommandBuffers);
    DIRECT(vkFreeCommandBuffers);
    DIRECT(vkCreateCommandPool);
    DIRECT(vkDestroyCommandPool);
    DIRECT(vkCreateSwapchainKHR);
    DIRECT(vkDestroySwapchainKHR);
    DIRECT(vkDestroyFence);
    DIRECT(vkDestroyEvent);
    DIRECT(vkDestroyQueryPool);
#undef PLAIN
#undef DIRECT
#undef WITH
    std::thread(replay).detach();
}
