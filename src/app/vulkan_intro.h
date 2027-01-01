#ifndef APP_VULKAN_INTRO_H
#define APP_VULKAN_INTRO_H

#include <cstddef>
#include <memory>

// 無視窗的 Vulkan compute 開場 backend。裝置或 loader 不可用時回傳 nullptr，
// 呼叫端直接使用原本的 CPU rasterizer，不影響遊戲其他部分。
class VulkanIntro {
public:
    static std::unique_ptr<VulkanIntro> create(int width, int height);
    ~VulkanIntro();

    VulkanIntro(const VulkanIntro&) = delete;
    VulkanIntro& operator=(const VulkanIntro&) = delete;

    // pixels() 的有效期到下一次 render()；格式為緊密排列的 RGBA8。
    bool render(float seconds);
    const unsigned char* pixels() const;
    std::size_t byteSize() const;

private:
    struct State;
    explicit VulkanIntro(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

#endif  // APP_VULKAN_INTRO_H
