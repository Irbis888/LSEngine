#include "ThumbnailManager.h"
#include "TextureThumbnails.h"
#include <D3DRenderAdapter.h>
#include <AssetPaths.h>
#include <SceneSerializer.h>
#include <JobSystem.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <fstream>
#include <sstream>

namespace
{
    using Clock = std::chrono::steady_clock;
    using AssetFiles = std::unordered_map<std::string, std::filesystem::path>;
    constexpr size_t PreviewSize = 128;
    constexpr size_t PreviewBytes = PreviewSize * PreviewSize * 4;

    using ShaderVersions = std::unordered_map<std::wstring, std::string>;

    struct DiskResult
    {
        std::string key;
        std::vector<uint8_t> pixels;
        bool directTexture = false;
        ShaderVersions shaders;
    };

    struct Request
    {
        std::string reference;
        std::string type;
        std::string key;
        Clock::time_point seen{};
        Clock::time_point nextCheck{};
        JobSystem::TaskHandle job;
        std::shared_ptr<DiskResult> disk;
        MeshID mesh = 0;
        bool render = false;
        bool directTexture = false;
    };

    class ThumbnailManager
    {
    public:
        std::filesystem::path root;
        std::unordered_map<std::string, Request> requests;
        std::shared_ptr<AssetFiles> files;
        ShaderVersions shaders;
        ShaderVersions failedShaders;
        Clock::time_point nextIndex{};
        size_t activeJobs = 0;
        std::string rendering;
        MeshID sphere = 0;

        void CheckProject(EditorContext& context)
        {
            if (root != context.engine->GetAssetRoot())
            {
                *this = {};
                root = context.engine->GetAssetRoot();
            }
            if (Clock::now() >= nextIndex)
            {
                files = std::make_shared<AssetFiles>();
                for (const auto& asset : context.resources->GetAssetIndex().Entries())
                {
                    files->emplace("uid:" + asset.uid, asset.file);
                }
                nextIndex = Clock::now() + std::chrono::seconds(2);
            }
        }

        std::filesystem::path CacheFile(const std::string& key) const
        {
            return root / ".lsengine/cache/thumbnails" / (key + ".rgba");
        }
    };

    ThumbnailManager thumbnails;

    std::string DependencyKey(const std::filesystem::path& root, const std::filesystem::path& file,
        const AssetFiles& files, const std::string& builtin, ShaderVersions& shaders)
    {
        uint64_t hash = 14695981039346656037ull;
        const auto mix = [&](std::string_view value)
        {
            for (unsigned char byte : value)
            {
                hash = (hash ^ byte) * 1099511628211ull;
            }
        };
        mix("ls-thumbnail-v5");
        mix(builtin);
        std::unordered_set<std::wstring> visited;
        const auto visit = [&](auto&& self, std::filesystem::path path, int depth) -> void
        {
            std::error_code error;
            path = path.lexically_normal();
            if (depth > 24 || !visited.insert(path.c_str()).second)
            {
                return;
            }
            mix(AssetPaths::MakeProjectRelative(root, AssetPaths::ToUtf8(path)));
            if (!std::filesystem::is_regular_file(path, error))
            {
                return;
            }
            const auto timestamp = std::to_string(std::filesystem::last_write_time(path, error).time_since_epoch().count());
            const auto size = std::to_string(std::filesystem::file_size(path, error));
            mix(timestamp);
            mix(size);
            const auto dependency = [&](const std::string& value, bool local)
            {
                if (value.empty())
                {
                    return;
                }
                if (const auto found = files.find(value); found != files.end())
                {
                    self(self, found->second, depth + 1);
                    return;
                }
                auto candidate = (local ? path.parent_path() : root) / AssetPaths::FromUtf8(value);
                if (!std::filesystem::is_regular_file(candidate, error))
                {
                    candidate = (local ? root : path.parent_path()) / AssetPaths::FromUtf8(value);
                }
                if (!std::filesystem::is_regular_file(candidate, error) && value.starts_with("Shaders/"))
                {
                    candidate = std::filesystem::current_path() / AssetPaths::FromUtf8(value);
                }
                self(self, candidate, depth + 1);
            };
            const auto extension = path.extension().wstring();
            if (extension == L".hlsl" || extension == L".hlsli")
            {
                shaders.emplace(path.c_str(), timestamp + ":" + size);
            }
            std::ifstream stream(path, std::ios::binary);
            if (ProjectAssets::IsResource(path) || extension == L".lsmaterial" || extension == L".gltf")
            {
                const auto document = nlohmann::json::parse(stream, nullptr, false);
                const auto walk = [&](auto&& recurse, const nlohmann::json& value, std::string_view field) -> void
                {
                    if (value.is_string() && (field == "source" || field == "parent" || field == "albedo" ||
                        field == "normal" || field == "orm" || field == "emissive" || field == "shader" ||
                        field == "slots" || field == "uri"))
                    {
                        const auto& name = value.get_ref<const std::string&>();
                        if (!name.starts_with("data:"))
                        {
                            dependency(name, field == "uri");
                        }
                    }
                    else if (value.is_object())
                    {
                        for (const auto& [key, item] : value.items())
                        {
                            recurse(recurse, item, key);
                        }
                    }
                    else if (value.is_array())
                    {
                        for (const auto& item : value)
                        {
                            recurse(recurse, item, field);
                        }
                    }
                };
                walk(walk, document, {});
            }
            else if (extension == L".obj" || extension == L".mtl" || extension == L".dae" ||
                extension == L".hlsl" || extension == L".hlsli")
            {
                std::string line;
                while (std::getline(stream, line))
                {
                    const auto start = line.find_first_not_of(" \t");
                    if (start == std::string::npos)
                    {
                        continue;
                    }
                    const auto end = line.find_last_not_of(" \t\r");
                    const auto view = std::string_view(line).substr(start, end - start + 1);
                    if (view.starts_with("mtllib ") || view.starts_with("map_") || view.starts_with("bump "))
                    {
                        const auto separator = view.find_first_of(" \t");
                        dependency(std::string(view.substr(separator + 1)), true);
                    }
                    else if (const auto opening = view.find("<init_from>"); opening != std::string::npos)
                    {
                        const auto closing = view.find("</init_from>", opening);
                        if (closing != std::string::npos)
                        {
                            dependency(std::string(view.substr(opening + 11, closing - opening - 11)), true);
                        }
                    }
                    else if (view.starts_with("#include"))
                    {
                        const auto first = view.find('"');
                        const auto last = view.rfind('"');
                        if (first != last)
                        {
                            dependency(std::string(view.substr(first + 1, last - first - 1)), true);
                        }
                    }
                }
            }
        };
        if (!file.empty())
        {
            visit(visit, file, 0);
        }
        visit(visit, std::filesystem::current_path() / "Shaders/Default.hlsl", 0);
        std::ostringstream stream;
        stream << std::hex << hash;
        return stream.str();
    }

    void WritePixels(const std::filesystem::path& file, const std::vector<uint8_t>& pixels)
    {
        std::error_code error;
        std::filesystem::create_directories(file.parent_path(), error);
        if (error)
        {
            return;
        }
        auto temporary = file;
        temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (stream.write(reinterpret_cast<const char*>(pixels.data()), pixels.size()))
        {
            stream.close();
            std::filesystem::rename(temporary, file, error);
        }
        std::filesystem::remove(temporary, error);
    }

    std::vector<uint8_t> TexturePixels(const std::filesystem::path& file)
    {
        const auto image = ResourceManager::DecodeImage(file);
        const bool rgba = image.format == DXGI_FORMAT_R8G8B8A8_UNORM || image.format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        const bool bgra = image.format == DXGI_FORMAT_B8G8R8A8_UNORM || image.format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        if ((!rgba && !bgra) || image.subresources.empty() || !image.width || !image.height)
        {
            return {};
        }
        const auto& subresource = image.subresources.front();
        const float scale = float(PreviewSize) / std::max(image.width, image.height);
        const auto width = std::max<size_t>(1, size_t(image.width * scale));
        const auto height = std::max<size_t>(1, size_t(image.height * scale));
        const size_t left = (PreviewSize - width) / 2;
        const size_t top = (PreviewSize - height) / 2;
        std::vector<uint8_t> pixels(PreviewBytes);
        for (size_t row = 0; row < height; ++row)
        {
            const size_t sourceRow = (row * image.height / height) * subresource.rowPitch;
            for (size_t column = 0; column < width; ++column)
            {
                const size_t sourceColumn = (column * image.width / width) * 4;
                const auto* source = image.pixels.data() + subresource.offset + sourceRow + sourceColumn;
                auto* destination = pixels.data() + ((top + row) * PreviewSize + left + column) * 4;
                destination[0] = source[bgra ? 2 : 0];
                destination[1] = source[1];
                destination[2] = source[bgra ? 0 : 2];
                destination[3] = source[3];
            }
        }
        return pixels;
    }

    void CheckDisk(EditorContext& context, Request& request, const std::filesystem::path& path)
    {
        if (request.job || thumbnails.activeJobs >= 6 || Clock::now() < request.nextCheck)
        {
            return;
        }
        request.nextCheck = Clock::now() + std::chrono::seconds(2);
        request.disk = std::make_shared<DiskResult>();
        request.job = context.engine->GetJobs().Submit([result = request.disk, root = thumbnails.root,
            files = thumbnails.files, path, reference = request.reference, oldKey = request.key, type = request.type]
        {
            try
            {
                result->key = DependencyKey(root, path, *files, path.empty() ? reference : std::string(), result->shaders);
                if (result->key == oldKey)
                {
                    return;
                }
                const auto cache = root / ".lsengine/cache/thumbnails" / (result->key + ".rgba");
                std::ifstream stream(cache, std::ios::binary);
                if (stream)
                {
                    result->pixels.resize(PreviewBytes);
                    if (!stream.read(reinterpret_cast<char*>(result->pixels.data()), PreviewBytes))
                    {
                        result->pixels.clear();
                    }
                }
                if (type == "Texture" && result->pixels.empty())
                {
                    result->pixels = TexturePixels(path);
                    result->directTexture = result->pixels.empty();
                    if (!result->directTexture)
                    {
                        WritePixels(cache, result->pixels);
                    }
                }
            }
            catch (const std::exception&)
            {
                result->directTexture = type == "Texture";
                if (!result->directTexture)
                {
                    result->key.clear();
                }
            }
        }, JobSystem::Priority::Low);
        ++thumbnails.activeJobs;
    }

    bool ReadyMaps(ResourceManager& resources, MaterialID material)
    {
        const auto& parameters = resources.GetMaterial(material).parameters;
        for (TextureID id : {parameters.albedo, parameters.normal, parameters.orm, parameters.emissive})
        {
            if (id)
            {
                resources.RefreshTextureIfChanged(id);
                if (resources.GetTexture(id).state != ResourceState::Ready)
                {
                    return false;
                }
            }
        }
        return true;
    }
}

void Editor_DrawAssetThumbnail(EditorContext& context, const std::string& reference, std::string_view type, float size)
{
    thumbnails.CheckProject(context);
    const bool builtin = reference.starts_with("builtin:");
    try
    {
        auto path = builtin ? std::filesystem::path() : context.resources->ResolveProjectAsset(reference, type);
        if (type == "Texture" && ProjectAssets::IsResource(path))
        {
            path = context.resources->ResolveTextureAsset(reference);
        }
        auto [iterator, added] = thumbnails.requests.try_emplace(reference);
        auto& request = iterator->second;
        if (added)
        {
            request.reference = reference;
            request.type = type;
        }
        request.seen = Clock::now();
        auto& renderer = static_cast<D3DRenderAdapter&>(context.engine->GetRenderer());
        if (!request.key.empty())
        {
            if (request.directTexture)
            {
                CheckDisk(context, request, path);
                Editor_DrawTextureThumbnail(context, AssetPaths::FromUtf8(reference).wstring(), 0, size);
                return;
            }
            if (const auto descriptor = renderer.FindThumbnail(request.key))
            {
                CheckDisk(context, request, path);
                ImGui::Image(ImTextureID(descriptor), ImVec2(size, size));
                if (ImGui::IsItemHovered())
                {
                    ImGui::BeginTooltip();
                    ImGui::Image(ImTextureID(descriptor), ImVec2(200, 200));
                    ImGui::EndTooltip();
                }
                return;
            }
            if (!request.render && !request.job && request.key != thumbnails.rendering && Clock::now() >= request.nextCheck)
            {
                request.key.clear();
                request.nextCheck = {};
            }
        }
        CheckDisk(context, request, path);
    }
    catch (const std::exception& error)
    {
        ImGui::Dummy(ImVec2(size, size));
        ImGui::SetItemTooltip("%s", error.what());
        return;
    }
    ImGui::Dummy(ImVec2(size, size));
}

void Editor_RenderThumbnails(EditorContext& context, D3DRenderAdapter& renderer)
{
    if (!context.engine || !context.resources || thumbnails.root.empty())
    {
        return;
    }
    std::string key;
    std::vector<uint8_t> pixels;
    if (renderer.PollThumbnail(key, pixels))
    {
        thumbnails.rendering.clear();
        renderer.QueueThumbnailPixels(key, pixels);
        const auto file = thumbnails.CacheFile(key);
        context.engine->GetJobs().Submit([file, pixels = std::move(pixels)]
        {
            WritePixels(file, pixels);
        }, JobSystem::Priority::Low);
    }

    const auto now = Clock::now();
    std::optional<bool> shadersReloaded;
    for (auto iterator = thumbnails.requests.begin(); iterator != thumbnails.requests.end();)
    {
        auto& request = iterator->second;
        if (request.job && request.job.IsComplete())
        {
            request.job = {};
            --thumbnails.activeJobs;
            bool hasChangedShader = false;
            bool hasFailedShader = false;
            for (const auto& [path, version] : request.disk->shaders)
            {
                const auto [shader, added] = thumbnails.shaders.try_emplace(path, version);
                if (!added && shader->second != version)
                {
                    hasChangedShader = true;
                    const auto failure = thumbnails.failedShaders.find(path);
                    hasFailedShader |= failure != thumbnails.failedShaders.end() && failure->second == version;
                }
            }
            if (hasChangedShader && !hasFailedShader && !shadersReloaded)
            {
                shadersReloaded = renderer.ReloadShaders();
            }
            if (hasChangedShader && !hasFailedShader && shadersReloaded.value_or(false))
            {
                for (const auto& [path, version] : request.disk->shaders)
                {
                    thumbnails.shaders.insert_or_assign(path, version);
                    thumbnails.failedShaders.erase(path);
                }
            }
            else if (hasChangedShader)
            {
                for (const auto& [path, version] : request.disk->shaders)
                {
                    if (thumbnails.shaders.at(path) != version)
                    {
                        thumbnails.failedShaders.insert_or_assign(path, version);
                    }
                }
                request.disk->key.clear();
            }
            if (!request.disk->key.empty() && request.disk->key != request.key)
            {
                request.mesh = 0;
                request.key = request.disk->key;
                request.directTexture = request.disk->directTexture;
                request.render = request.type != "Texture" && request.disk->pixels.empty();
                if (!request.disk->pixels.empty())
                {
                    renderer.QueueThumbnailPixels(request.key, std::move(request.disk->pixels));
                }
            }
            request.disk.reset();
        }
        if (!request.job && now - request.seen > std::chrono::seconds(10))
        {
            iterator = thumbnails.requests.erase(iterator);
        }
        else
        {
            ++iterator;
        }
    }
    if (!thumbnails.rendering.empty())
    {
        return;
    }

    auto& resources = *context.resources;
    size_t examined = 0;
    for (auto& [reference, request] : thumbnails.requests)
    {
        if (!request.render || now - request.seen > std::chrono::milliseconds(200) || examined++ >= 4)
        {
            continue;
        }
        try
        {
            MeshPreview preview;
            preview.yaw = -0.45f;
            const bool sphere = request.type == "Material";
            if (sphere)
            {
                if (!thumbnails.sphere)
                {
                    thumbnails.sphere = resources.CreateSphere(resources.CreateMaterial(Material{}));
                }
                const MaterialID material = resources.LoadMaterialAsset(reference);
                if (!ReadyMaps(resources, material))
                {
                    continue;
                }
                preview.mesh = thumbnails.sphere;
                preview.materials.push_back(material);
            }
            else
            {
                if (!request.mesh)
                {
                    if (reference.starts_with("builtin:"))
                    {
                        SceneSerializer::MeshDescription description;
                        description.source = "primitive";
                        description.primitive = reference.substr(8);
                        request.mesh = SceneSerializer::RequestMesh(resources, description);
                    }
                    else
                    {
                        request.mesh = resources.LoadStaticMesh(reference);
                    }
                }
                const auto& mesh = resources.GetMesh(request.mesh);
                if (mesh.state == ResourceState::Failed)
                {
                    request.render = false;
                    continue;
                }
                if (mesh.state == ResourceState::CpuReady && !mesh.isPrimitive)
                {
                    renderer.QueueMeshUpload(request.mesh);
                    continue;
                }
                if (mesh.state == ResourceState::Loading || std::any_of(mesh.submeshes.begin(), mesh.submeshes.end(),
                    [&](const Mesh::Submesh& submesh) { return !ReadyMaps(resources, submesh.material); }))
                {
                    continue;
                }
                preview.mesh = request.mesh;
            }
            renderer.GenerateThumbnail(preview, sphere, request.key);
            thumbnails.rendering = request.key;
            request.render = false;
            request.nextCheck = now + std::chrono::seconds(2);
            break;
        }
        catch (const std::exception&)
        {
            request.render = false;
        }
    }
}
