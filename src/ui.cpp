// RmlUi for the port's own screens: an SDL GPU render interface drawing into a fixed-size target with nearest
// sampling, the documents and font embedded in the executable, and keyboard, mouse and gamepad input.
#include "ui.h"
#include "log.h"
#include <RmlUi/Core.h>
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <string_view>

namespace smt {
namespace {
constexpr u8 vertexSpirv[] = {
#embed "ui.vert.spv"
};
constexpr u8 vertexDxil[] = {
#embed "ui.vert.dxil"
};
constexpr u8 fragmentSpirv[] = {
#embed "ui.frag.spv"
};
constexpr u8 fragmentDxil[] = {
#embed "ui.frag.dxil"
};
constexpr u8 terminusFont[] = {
#embed "fonts/TerminusTTF-4.49.3.ttf"
};
constexpr u8 screenStyle[] = {
#embed "ui/screen.rcss"
};
constexpr u8 setupDocument[] = {
#embed "ui/setup.rml"
};
constexpr u8 onlineDocument[] = {
#embed "ui/online.rml"
};
constexpr u8 dialogDocument[] = {
#embed "ui/dialog.rml"
};
constexpr u8 filesDocument[] = {
#embed "ui/files.rml"
};

struct UiFile {
    std::string_view name;
    std::span<const u8> bytes;
};
constexpr std::array<UiFile, 5> uiFiles{{
    {"screen.rcss", screenStyle},
    {"setup.rml", setupDocument},
    {"online.rml", onlineDocument},
    {"dialog.rml", dialogDocument},
    {"files.rml", filesDocument},
}};

constexpr SDL_GPUTextureFormat targetFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
constexpr u64 repeatDelayMilliseconds = 400;
constexpr u64 repeatMilliseconds = 80;

// The embedded documents and style sheets, by file name.
struct EmbeddedFiles final : Rml::FileInterface {
    struct OpenFile {
        std::span<const u8> bytes;
        size_t position = 0;
    };

    Rml::FileHandle Open(const Rml::String &path) override {
        const std::string_view name = std::string_view(path).substr(path.find_last_of("/\\") + 1);
        for (const UiFile &file : uiFiles)
            if (file.name == name)
                return reinterpret_cast<Rml::FileHandle>(new OpenFile{file.bytes});
        logError("%s: no file %s", __func__, path.c_str());
        return 0;
    }
    void Close(Rml::FileHandle handle) override { delete reinterpret_cast<OpenFile *>(handle); }
    size_t Read(void *buffer, size_t size, Rml::FileHandle handle) override {
        OpenFile &file = *reinterpret_cast<OpenFile *>(handle);
        size = std::min(size, file.bytes.size() - file.position);
        std::memcpy(buffer, file.bytes.data() + file.position, size);
        file.position += size;
        return size;
    }
    bool Seek(Rml::FileHandle handle, long offset, s32 origin) override {
        OpenFile &file = *reinterpret_cast<OpenFile *>(handle);
        const s64 size = static_cast<s64>(file.bytes.size());
        const s64 at = offset + (origin == SEEK_SET ? 0 : origin == SEEK_CUR ? static_cast<s64>(file.position) : size);
        if (at < 0 || at > size)
            return false;
        file.position = static_cast<size_t>(at);
        return true;
    }
    size_t Tell(Rml::FileHandle handle) override { return reinterpret_cast<OpenFile *>(handle)->position; }
};

struct UiSystem final : Rml::SystemInterface {
    double GetElapsedTime() override { return static_cast<double>(SDL_GetTicksNS()) / 1e9; }
    bool LogMessage(Rml::Log::Type type, const Rml::String &message) override {
        if (type <= Rml::Log::LT_ERROR)
            logError("rmlui: %s", message.c_str());
        else if (type == Rml::Log::LT_WARNING)
            logWarning("rmlui: %s", message.c_str());
        else
            logDebug("rmlui: %s", message.c_str());
        return true;
    }
    void SetClipboardText(const Rml::String &text) override { SDL_SetClipboardText(text.c_str()); }
    void GetClipboardText(Rml::String &text) override {
        char *clipboard = SDL_GetClipboardText();
        text = clipboard ? clipboard : "";
        SDL_free(clipboard);
    }
    void ActivateKeyboard(Rml::Vector2f, float) override {
        if (window)
            SDL_StartTextInput(window);
    }
    void DeactivateKeyboard() override {
        if (window)
            SDL_StopTextInput(window);
    }
    SDL_Window *window = nullptr;
};

struct Geometry {
    std::vector<Rml::Vertex> vertices;
    std::vector<s32> indices;
};

struct Draw {
    const Geometry *geometry;
    Rml::Vector2f translation;
    SDL_GPUTexture *texture;
    SDL_Rect scissor;
};

// Vertex input of ui.vert: the RmlUi vertex with its position in clip space.
static_assert(sizeof(Rml::Vertex) == 20);

SDL_GPUTexture *createImage(SDL_GPUDevice *device, std::span<const u8> rgba, u32 width, u32 height) {
    SDL_GPUTexture *texture = createTexture(device, targetFormat, width, height);
    const u32 bytes = width * height * 4;
    SDL_GPUTransferBuffer *buffer = createTransferBuffer(device, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, bytes);
    void *mapped = SDL_MapGPUTransferBuffer(device, buffer, false);
    if (!mapped)
        failGpu("SDL_MapGPUTransferBuffer");
    std::memcpy(mapped, rgba.data(), bytes);
    SDL_UnmapGPUTransferBuffer(device, buffer);
    SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(device);
    if (!commands)
        failGpu("SDL_AcquireGPUCommandBuffer");
    SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(commands);
    SDL_GPUTextureTransferInfo source{};
    source.transfer_buffer = buffer;
    SDL_GPUTextureRegion destination{};
    destination.texture = texture;
    destination.w = width;
    destination.h = height;
    destination.d = 1;
    SDL_UploadToGPUTexture(pass, &source, &destination, false);
    SDL_EndGPUCopyPass(pass);
    if (!SDL_SubmitGPUCommandBuffer(commands))
        failGpu("SDL_SubmitGPUCommandBuffer");
    SDL_ReleaseGPUTransferBuffer(device, buffer);
    return texture;
}

// Draws RmlUi geometry into `target`: Context::Render records the draws, drawFrame uploads and draws them.
struct GpuRender final : Rml::RenderInterface {
    explicit GpuRender(SDL_GPUDevice *device) : device(device) { createObjects(); }
    ~GpuRender() override {
        releaseUnused();
        releaseObjects();
    }

    void createObjects() {
        target = createTexture(device, targetFormat, uiWidth, uiHeight);
        constexpr std::array<u8, 4> white{0xFF, 0xFF, 0xFF, 0xFF};
        whiteImage = createImage(device, white, 1, 1);
        SDL_GPUSamplerCreateInfo sampler{};
        sampler.min_filter = SDL_GPU_FILTER_NEAREST;
        sampler.mag_filter = SDL_GPU_FILTER_NEAREST;
        sampler.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        sampler.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        nearest = SDL_CreateGPUSampler(device, &sampler);
        if (!nearest)
            failGpu("SDL_CreateGPUSampler");
        createPipeline();
    }

    void releaseObjects() {
        for (SDL_GPUTexture **texture : {&target, &whiteImage}) {
            if (*texture)
                SDL_ReleaseGPUTexture(device, *texture);
            *texture = nullptr;
        }
        if (pipeline)
            SDL_ReleaseGPUGraphicsPipeline(device, pipeline);
        if (nearest)
            SDL_ReleaseGPUSampler(device, nearest);
        if (vertexBuffer) {
            SDL_ReleaseGPUBuffer(device, vertexBuffer);
            SDL_ReleaseGPUBuffer(device, indexBuffer);
            SDL_ReleaseGPUTransferBuffer(device, transferBuffer);
        }
        pipeline = nullptr;
        nearest = nullptr;
        vertexBuffer = indexBuffer = nullptr;
        transferBuffer = nullptr;
        vertexCapacity = indexCapacity = 0;
        draws.clear();
    }

    void createPipeline() {
        SDL_GPUShader *vertex = createShader(device, {vertexSpirv, vertexDxil}, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
        SDL_GPUShader *fragment = createShader(device, {fragmentSpirv, fragmentDxil}, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0);
        SDL_GPUColorTargetDescription color{};
        color.format = targetFormat;
        color.blend_state.enable_blend = true;
        color.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
        color.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
        color.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        color.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        color.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        color.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
        const std::array<SDL_GPUVertexAttribute, 3> attributes{{
            {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(Rml::Vertex, position)},
            {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(Rml::Vertex, colour)},
            {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(Rml::Vertex, tex_coord)},
        }};
        SDL_GPUVertexBufferDescription buffer{};
        buffer.pitch = sizeof(Rml::Vertex);
        buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
        SDL_GPUGraphicsPipelineCreateInfo info{};
        info.vertex_shader = vertex;
        info.fragment_shader = fragment;
        info.vertex_input_state.vertex_buffer_descriptions = &buffer;
        info.vertex_input_state.num_vertex_buffers = 1;
        info.vertex_input_state.vertex_attributes = attributes.data();
        info.vertex_input_state.num_vertex_attributes = attributes.size();
        info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        info.target_info.color_target_descriptions = &color;
        info.target_info.num_color_targets = 1;
        pipeline = SDL_CreateGPUGraphicsPipeline(device, &info);
        if (!pipeline)
            failGpu("SDL_CreateGPUGraphicsPipeline");
        SDL_ReleaseGPUShader(device, vertex);
        SDL_ReleaseGPUShader(device, fragment);
    }

    Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
        Rml::Span<const s32> indices) override {
        return reinterpret_cast<Rml::CompiledGeometryHandle>(
            new Geometry{{vertices.begin(), vertices.end()}, {indices.begin(), indices.end()}});
    }
    void RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
        Rml::TextureHandle texture) override {
        draws.push_back({reinterpret_cast<const Geometry *>(geometry), translation,
            texture ? reinterpret_cast<SDL_GPUTexture *>(texture) : whiteImage, scissorEnabled ? scissor : fullTarget});
    }
    // Released geometry and textures may still be in this frame's draws; they go after it.
    void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override {
        unusedGeometry.push_back(reinterpret_cast<Geometry *>(geometry));
    }
    Rml::TextureHandle LoadTexture(Rml::Vector2i &, const Rml::String &source) override {
        logError("%s: no images: %s", __func__, source.c_str());
        return 0;
    }
    // A lost device gives no texture; Ui::draw replaces the device and RmlUi generates its textures again.
    Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i size) override {
        try {
            return reinterpret_cast<Rml::TextureHandle>(
                createImage(device, {source.data(), source.size()}, static_cast<u32>(size.x), static_cast<u32>(size.y)));
        } catch (const GpuLost &lost) {
            gpu->setLost(lost);
            return 0;
        }
    }
    void ReleaseTexture(Rml::TextureHandle texture) override {
        unusedTextures.push_back(reinterpret_cast<SDL_GPUTexture *>(texture));
    }
    void EnableScissorRegion(bool enable) override { scissorEnabled = enable; }
    void SetScissorRegion(Rml::Rectanglei region) override {
        scissor = {region.Left(), region.Top(), region.Width(), region.Height()};
    }

    void releaseUnused() {
        for (Geometry *geometry : unusedGeometry)
            delete geometry;
        for (SDL_GPUTexture *texture : unusedTextures)
            SDL_ReleaseGPUTexture(device, texture);
        unusedGeometry.clear();
        unusedTextures.clear();
    }

    // Makes the vertex, index and upload buffers hold `vertexCount` vertices and `indexCount` indices.
    void reserveBuffers(u32 vertexCount, u32 indexCount) {
        if (vertexCount <= vertexCapacity && indexCount <= indexCapacity)
            return;
        if (vertexBuffer) {
            SDL_ReleaseGPUBuffer(device, vertexBuffer);
            SDL_ReleaseGPUBuffer(device, indexBuffer);
            SDL_ReleaseGPUTransferBuffer(device, transferBuffer);
        }
        vertexCapacity = std::max(vertexCapacity * 2, std::max(vertexCount, 1024u));
        indexCapacity = std::max(indexCapacity * 2, std::max(indexCount, 2048u));
        SDL_GPUBufferCreateInfo info{};
        info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
        info.size = vertexCapacity * sizeof(Rml::Vertex);
        vertexBuffer = SDL_CreateGPUBuffer(device, &info);
        info.usage = SDL_GPU_BUFFERUSAGE_INDEX;
        info.size = indexCapacity * sizeof(s32);
        indexBuffer = SDL_CreateGPUBuffer(device, &info);
        if (!vertexBuffer || !indexBuffer)
            failGpu("SDL_CreateGPUBuffer");
        transferBuffer = createTransferBuffer(device, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
            vertexCapacity * sizeof(Rml::Vertex) + indexCapacity * sizeof(s32));
    }

    // Uploads this frame's draws and draws them into the target over `background`.
    void drawFrame(SDL_GPUCommandBuffer *commands) {
        u32 vertexCount = 0, indexCount = 0;
        for (const Draw &draw : draws) {
            vertexCount += static_cast<u32>(draw.geometry->vertices.size());
            indexCount += static_cast<u32>(draw.geometry->indices.size());
        }
        reserveBuffers(vertexCount, indexCount);
        auto *mapped = static_cast<u8 *>(SDL_MapGPUTransferBuffer(device, transferBuffer, true));
        if (!mapped)
            failGpu("SDL_MapGPUTransferBuffer");
        auto *vertices = reinterpret_cast<Rml::Vertex *>(mapped);
        auto *indices = reinterpret_cast<s32 *>(mapped + vertexCapacity * sizeof(Rml::Vertex));
        for (const Draw &draw : draws) {
            for (Rml::Vertex vertex : draw.geometry->vertices) {
                const Rml::Vector2f at = vertex.position + draw.translation;
                vertex.position = {at.x * 2 / uiWidth - 1, 1 - at.y * 2 / uiHeight};
                *vertices++ = vertex;
            }
            indices = std::ranges::copy(draw.geometry->indices, indices).out;
        }
        SDL_UnmapGPUTransferBuffer(device, transferBuffer);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(commands);
        SDL_GPUTransferBufferLocation from{transferBuffer, 0};
        SDL_GPUBufferRegion to{vertexBuffer, 0, vertexCount * static_cast<u32>(sizeof(Rml::Vertex))};
        if (vertexCount)
            SDL_UploadToGPUBuffer(copy, &from, &to, true);
        from.offset = vertexCapacity * sizeof(Rml::Vertex);
        to = {indexBuffer, 0, indexCount * static_cast<u32>(sizeof(s32))};
        if (indexCount)
            SDL_UploadToGPUBuffer(copy, &from, &to, true);
        SDL_EndGPUCopyPass(copy);

        SDL_GPUColorTargetInfo color{};
        color.texture = target;
        color.load_op = SDL_GPU_LOADOP_CLEAR;
        color.clear_color = {0, 0, 0, 1};
        color.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &color, 1, nullptr);
        SDL_BindGPUGraphicsPipeline(pass, pipeline);
        const SDL_GPUBufferBinding vertexBinding{vertexBuffer, 0};
        const SDL_GPUBufferBinding indexBinding{indexBuffer, 0};
        SDL_BindGPUVertexBuffers(pass, 0, &vertexBinding, 1);
        SDL_BindGPUIndexBuffer(pass, &indexBinding, SDL_GPU_INDEXELEMENTSIZE_32BIT);
        u32 firstVertex = 0, firstIndex = 0;
        for (const Draw &draw : draws) {
            const SDL_GPUTextureSamplerBinding image{draw.texture, nearest};
            SDL_BindGPUFragmentSamplers(pass, 0, &image, 1);
            SDL_SetGPUScissor(pass, &draw.scissor);
            const auto count = static_cast<u32>(draw.geometry->indices.size());
            SDL_DrawGPUIndexedPrimitives(pass, count, 1, firstIndex, static_cast<s32>(firstVertex), 0);
            firstIndex += count;
            firstVertex += static_cast<u32>(draw.geometry->vertices.size());
        }
        SDL_EndGPURenderPass(pass);
        draws.clear();
    }

    static constexpr SDL_Rect fullTarget{0, 0, uiWidth, uiHeight};
    Gpu *gpu = nullptr;
    SDL_GPUDevice *device;
    SDL_GPUTexture *target = nullptr;
    SDL_GPUTexture *whiteImage = nullptr;
    SDL_GPUSampler *nearest = nullptr;
    SDL_GPUGraphicsPipeline *pipeline = nullptr;
    SDL_GPUBuffer *vertexBuffer = nullptr;
    SDL_GPUBuffer *indexBuffer = nullptr;
    SDL_GPUTransferBuffer *transferBuffer = nullptr;
    u32 vertexCapacity = 0, indexCapacity = 0;
    std::vector<Draw> draws;
    std::vector<Geometry *> unusedGeometry;
    std::vector<SDL_GPUTexture *> unusedTextures;
    SDL_Rect scissor = fullTarget;
    bool scissorEnabled = false;
};

Rml::Input::KeyIdentifier getKey(SDL_Keycode key) {
    switch (key) {
    case SDLK_UP: return Rml::Input::KI_UP;
    case SDLK_DOWN: return Rml::Input::KI_DOWN;
    case SDLK_LEFT: return Rml::Input::KI_LEFT;
    case SDLK_RIGHT: return Rml::Input::KI_RIGHT;
    case SDLK_TAB: return Rml::Input::KI_TAB;
    case SDLK_RETURN: return Rml::Input::KI_RETURN;
    case SDLK_KP_ENTER: return Rml::Input::KI_NUMPADENTER;
    case SDLK_SPACE: return Rml::Input::KI_SPACE;
    case SDLK_ESCAPE: return Rml::Input::KI_ESCAPE;
    case SDLK_DELETE: return Rml::Input::KI_DELETE;
    case SDLK_BACKSPACE: return Rml::Input::KI_BACK;
    case SDLK_HOME: return Rml::Input::KI_HOME;
    case SDLK_END: return Rml::Input::KI_END;
    case SDLK_PAGEUP: return Rml::Input::KI_PRIOR;
    case SDLK_PAGEDOWN: return Rml::Input::KI_NEXT;
    default:
        if (key >= SDLK_A && key <= SDLK_Z)
            return static_cast<Rml::Input::KeyIdentifier>(Rml::Input::KI_A + (key - SDLK_A));
        return Rml::Input::KI_UNKNOWN;
    }
}

Rml::Input::KeyIdentifier getGamepadKey(SDL_GamepadButton button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return Rml::Input::KI_UP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return Rml::Input::KI_DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return Rml::Input::KI_LEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return Rml::Input::KI_RIGHT;
    case SDL_GAMEPAD_BUTTON_SOUTH: return Rml::Input::KI_RETURN;
    case SDL_GAMEPAD_BUTTON_WEST: return Rml::Input::KI_DELETE;
    default: return Rml::Input::KI_UNKNOWN;
    }
}

s32 getKeyModifiers(SDL_Keymod mod) {
    return (mod & SDL_KMOD_SHIFT ? Rml::Input::KM_SHIFT : 0) | (mod & SDL_KMOD_CTRL ? Rml::Input::KM_CTRL : 0) |
        (mod & SDL_KMOD_ALT ? Rml::Input::KM_ALT : 0);
}

// The target's rectangle in a window of `width` x `height` pixels: the largest whole scale that fits, else fitted.
struct FunctionListener final : Rml::EventListener {
    explicit FunctionListener(UiListener function) : function(std::move(function)) {}
    void ProcessEvent(Rml::Event &event) override { function(event); }
    UiListener function;
};

SDL_Rect getPictureRect(s32 width, s32 height) {
    const s32 scale = std::min(width / uiWidth, height / uiHeight);
    s32 w = uiWidth * scale, h = uiHeight * scale;
    if (scale < 1) {
        w = std::min(width, height * uiWidth / uiHeight);
        h = w * uiHeight / uiWidth;
    }
    return {(width - w) / 2, (height - h) / 2, w, h};
}
}

struct UiInterfaces {
    UiInterfaces(Gpu &gpu, SDL_Window *window) : render(gpu.device) {
        render.gpu = &gpu;
        system.window = window;
    }
    EmbeddedFiles files;
    UiSystem system;
    GpuRender render;
    SDL_Rect picture{0, 0, uiWidth, uiHeight};  ///< where the last present put the target in the window, in pixels
};

Ui::Ui(Gpu &gpu, SDL_Window *window) : gpu(gpu), window(window), interfaces(std::make_unique<UiInterfaces>(gpu, window)) {
    gpu.addUser({[](void *self) { static_cast<Ui *>(self)->releaseDevice(); },
        [](void *self) { static_cast<Ui *>(self)->restoreDevice(); }, this});
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        failSdl("SDL_InitSubSystem");
    Rml::SetFileInterface(&interfaces->files);
    Rml::SetSystemInterface(&interfaces->system);
    Rml::SetRenderInterface(&interfaces->render);
    const bool started = Rml::Initialise() &&
        Rml::LoadFontFace({reinterpret_cast<const Rml::byte *>(terminusFont), sizeof terminusFont}, "terminus",
            Rml::Style::FontStyle::Normal);
    context = started ? Rml::CreateContext("ui", {uiWidth, uiHeight}) : nullptr;
    if (!context) {
        logError("%s: RmlUi does not start", __func__);
        std::abort();
    }
}

Ui::~Ui() {
    gpu.removeUser(this);
    lastFocus.reset();
    Rml::Shutdown();
    interfaces->render.releaseUnused();
    for (SDL_Gamepad *gamepad : gamepads)
        SDL_CloseGamepad(gamepad);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

Rml::ElementDocument *Ui::loadDocument(const char *name) {
    Rml::ElementDocument *document = context->LoadDocument(name);
    if (!document) {
        logError("%s: %s does not load", __func__, name);
        std::abort();
    }
    document->Show();
    return document;
}

void Ui::listen(Rml::Element *element, const char *type, UiListener function, bool capture) {
    listeners.push_back(std::make_unique<FunctionListener>(std::move(function)));
    element->AddEventListener(type, listeners.back().get(), capture);
}

void Ui::sendKey(s32 key) {
    context->ProcessKeyDown(static_cast<Rml::Input::KeyIdentifier>(key), 0);
    context->ProcessKeyUp(static_cast<Rml::Input::KeyIdentifier>(key), 0);
}

void Ui::handleEvent(const SDL_Event &event) {
    const SDL_Rect &picture = interfaces->picture;
    const float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    auto toUi = [&](float x, float y) {
        return SDL_Point{static_cast<s32>((x * density - picture.x) * uiWidth / picture.w),
            static_cast<s32>((y * density - picture.y) * uiHeight / picture.h)};
    };
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
        if (event.key.key == SDLK_TAB)
            moveTabFocus((event.key.mod & SDL_KMOD_SHIFT) != 0);
        else
            context->ProcessKeyDown(getKey(event.key.key), getKeyModifiers(event.key.mod));
        break;
    case SDL_EVENT_KEY_UP:
        context->ProcessKeyUp(getKey(event.key.key), getKeyModifiers(event.key.mod));
        break;
    case SDL_EVENT_MOUSE_MOTION: {
        const SDL_Point at = toUi(event.motion.x, event.motion.y);
        context->ProcessMouseMove(at.x, at.y, 0);
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        const SDL_Point at = toUi(event.button.x, event.button.y);
        context->ProcessMouseMove(at.x, at.y, 0);
        const s32 button = event.button.button == SDL_BUTTON_LEFT ? 0 : event.button.button == SDL_BUTTON_RIGHT ? 1 : 2;
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
            context->ProcessMouseButtonDown(button, 0);
        else
            context->ProcessMouseButtonUp(button, 0);
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL: {
        const SDL_Point at = toUi(event.wheel.mouse_x, event.wheel.mouse_y);
        context->ProcessMouseMove(at.x, at.y, 0);
        context->ProcessMouseWheel(Rml::Vector2f{event.wheel.x, -event.wheel.y}, 0);
        break;
    }
    case SDL_EVENT_TEXT_INPUT:
        if (event.text.text)
            context->ProcessTextInput(event.text.text);
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: context->ProcessMouseLeave(); break;
    case SDL_EVENT_DROP_COMPLETE:
        if (window)
            SDL_RaiseWindow(window);
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        if (SDL_Gamepad *gamepad = SDL_OpenGamepad(event.gdevice.which))
            gamepads.push_back(gamepad);
        else
            logWarning("%s: SDL_OpenGamepad: %s", __func__, SDL_GetError());
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        std::erase_if(gamepads, [&](SDL_Gamepad *gamepad) {
            if (SDL_GetGamepadID(gamepad) != event.gdevice.which)
                return false;
            SDL_CloseGamepad(gamepad);
            return true;
        });
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
        const auto button = static_cast<SDL_GamepadButton>(event.gbutton.button);
        const Rml::Input::KeyIdentifier key = getGamepadKey(button);
        if (key == Rml::Input::KI_UNKNOWN)
            break;
        sendKey(key);
        if (button >= SDL_GAMEPAD_BUTTON_DPAD_UP && button <= SDL_GAMEPAD_BUTTON_DPAD_RIGHT) {
            heldButton = button;
            nextRepeat = SDL_GetTicks() + repeatDelayMilliseconds;
        }
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
        if (event.gbutton.button == heldButton)
            heldButton = -1;
        break;
    default: break;
    }
    keepFocus();
}

void Ui::moveTabFocus(bool back) {
    Rml::Element *focus = context->GetFocusElement();
    Rml::ElementDocument *document = focus ? focus->GetOwnerDocument() : nullptr;
    if (!document)
        return;
    std::vector<Rml::Element *> elements;
    const auto collect = [&](this const auto &self, Rml::Element *parent) -> void {
        for (s32 i = 0; i < parent->GetNumChildren(); ++i) {
            Rml::Element *child = parent->GetChild(i);
            if (!child->IsVisible())
                continue;
            if (child->GetComputedValues().tab_index() == Rml::Style::TabIndex::Auto)
                elements.push_back(child);
            self(child);
        }
    };
    collect(document);
    if (elements.empty())
        return;
    const auto at = std::ranges::find(elements, focus);
    const s32 count = static_cast<s32>(elements.size());
    s32 next = back ? count - 1 : 0;
    if (at != elements.end())
        next = (static_cast<s32>(at - elements.begin()) + (back ? count - 1 : 1)) % count;
    elements[static_cast<size_t>(next)]->Focus(true);
}

void Ui::keepFocus() {
    Rml::Element *focus = context->GetFocusElement();
    if (focus && focus != focus->GetOwnerDocument()) {
        lastFocus = focus->GetObserverPtr();
        return;
    }
    if (lastFocus && lastFocus->IsVisible(true) && (!focus || lastFocus->GetOwnerDocument() == focus->GetOwnerDocument()))
        lastFocus->Focus();
}

void Ui::draw() {
    if (heldButton >= 0 && SDL_GetTicks() >= nextRepeat) {
        sendKey(getGamepadKey(static_cast<SDL_GamepadButton>(heldButton)));
        nextRepeat = SDL_GetTicks() + repeatMilliseconds;
    }
    context->Update();
    context->Render();
    try {
        present();
    } catch (const GpuLost &lost) {
        gpu.setLost(lost);
    }
    if (gpu.lost)
        gpu.recreate();
}

void Ui::releaseDevice() {
    GpuRender &render = interfaces->render;
    Rml::ReleaseTextures(&render);
    render.releaseUnused();
    render.releaseObjects();
}

void Ui::restoreDevice() {
    GpuRender &render = interfaces->render;
    render.device = gpu.device;
    render.createObjects();
}

void Ui::present() {
    GpuRender &render = interfaces->render;
    SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(gpu.device);
    if (!commands)
        failGpu("SDL_AcquireGPUCommandBuffer");
    render.drawFrame(commands);
    SDL_GPUTexture *swapchain = nullptr;
    u32 width = 0, height = 0;
    if (window && !SDL_WaitAndAcquireGPUSwapchainTexture(commands, window, &swapchain, &width, &height))
        failGpu("SDL_WaitAndAcquireGPUSwapchainTexture");
    if (swapchain) {
        const SDL_Rect picture = getPictureRect(static_cast<s32>(width), static_cast<s32>(height));
        interfaces->picture = picture;
        SDL_GPUBlitInfo blit{};
        blit.source = {render.target, 0, 0, 0, 0, uiWidth, uiHeight};
        blit.destination = {swapchain, 0, 0, static_cast<u32>(picture.x), static_cast<u32>(picture.y),
            static_cast<u32>(picture.w), static_cast<u32>(picture.h)};
        blit.load_op = SDL_GPU_LOADOP_CLEAR;
        blit.clear_color = {0, 0, 0, 1};
        blit.filter = SDL_GPU_FILTER_NEAREST;
        SDL_BlitGPUTexture(commands, &blit);
    }
    if (!SDL_SubmitGPUCommandBuffer(commands))
        failGpu("SDL_SubmitGPUCommandBuffer");
    render.releaseUnused();
}

std::vector<u32> Ui::readPixels() { return readTexture(gpu.device, interfaces->render.target, uiWidth, uiHeight); }

namespace {
bool hiddenUiWindows = false;
}

void setHiddenUiWindows(bool hidden) { hiddenUiWindows = hidden; }

SDL_Window *openUiWindow(Gpu &gpu, const char *title) {
    SDL_Rect bounds{};
    const bool roomy = SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &bounds) && bounds.w >= 2 * uiWidth &&
        bounds.h >= 2 * uiHeight + 64;
    const s32 scale = roomy ? 2 : 1;
    SDL_Window *window = SDL_CreateWindow(title, uiWidth * scale, uiHeight * scale,
        SDL_WINDOW_RESIZABLE | (hiddenUiWindows ? SDL_WINDOW_HIDDEN : 0));
    if (!window)
        failSdl("SDL_CreateWindow");
    gpu.claimWindow(window);
    return window;
}

void closeUiWindow(Gpu &gpu, SDL_Window *window) {
    SDL_WaitForGPUIdle(gpu.device);
    gpu.releaseWindow(window);
    SDL_DestroyWindow(window);
}
}
