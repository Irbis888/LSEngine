#include "ResourceManager.h"
#include "JobSystem.h"
#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <assimp/matrix3x3.h>
#include <assimp/GltfMaterial.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <mutex>
#include <chrono>
#include <stdexcept>
#include "ImageIO.h"
#include "AssetPaths.h"
#include "SkeletalImport.h"

//--------------------------------------------------------------
// ID генераторы
//--------------------------------------------------------------

static MeshID gNextMeshID = 1;
static MaterialID gNextMaterialID = 1;
static TextureID gNextTextureID = 1;

namespace
{
    std::string WideToUtf8(const std::wstring& value)
    {
        if (value.empty())
        {
            return {};
        }

        const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
        if (size <= 0)
        {
            return {};
        }

        std::string result(size, '\0');
        WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
        return result;
    }

    // Relative names resolve against the asset root first, then the project's texture
    // search folders. A missing file still resolves (under the root) and fails on load.
    std::wstring ResolveTexturePath(const std::wstring& filename, const ResourceManager::AssetSearch& search)
    {
        namespace fs = std::filesystem;
        fs::path path(filename);
        if (path.is_absolute()) return path.lexically_normal().wstring();
        const fs::path root = search.root.empty() ? fs::current_path() : search.root;
        if (fs::exists(root / path)) return fs::absolute(root / path).lexically_normal().wstring();
        for (const auto& directory : search.textureDirectories)
        {
            const auto candidate = (directory.is_absolute() ? directory : root / directory) / path;
            if (fs::exists(candidate)) return fs::absolute(candidate).lexically_normal().wstring();
        }
        return fs::absolute(root / path).lexically_normal().wstring();
    }
}

namespace
{
    struct DecodedModel
    {
        Mesh mesh;
        std::vector<MaterialDesc> materials;
        std::unordered_map<std::wstring, ImageData> embeddedTextures;
    };

    DecodedModel DecodeModel(const std::string& path, const ResourceManager::AssetSearch& search, bool bakeNodes, const std::vector<std::string>& selectedNodes,
        const std::wstring& importedSurfaceShader)
    {
        ZoneScopedN("Model CPU read and decode");
        Assimp::Importer importer;

        const aiScene* scene = importer.ReadFile(path,
            aiProcess_Triangulate |
            aiProcess_ConvertToLeftHanded |
            aiProcess_FlipUVs |
            aiProcess_GenNormals |
            aiProcess_CalcTangentSpace);

        if (!scene || !scene->mRootNode)
        {
            throw std::runtime_error(importer.GetErrorString());
        }

        DecodedModel result;
        Mesh& mesh = result.mesh;

        // 1. Сначала загрузим все материалы сцены
        result.materials.resize(scene->mNumMaterials);
        const auto modelFile = AssetPaths::FromUtf8(path);
        const auto modelDirectory = modelFile.parent_path();
        const auto extension = modelFile.extension().wstring();
        const bool gltf = _wcsicmp(extension.c_str(), L".gltf") == 0 || _wcsicmp(extension.c_str(), L".glb") == 0;
        const bool skinned = gltf && std::any_of(scene->mMeshes, scene->mMeshes + scene->mNumMeshes,
            [](const aiMesh* part) { return part->HasBones(); });
        auto skeleton = skinned ? std::make_unique<SkeletalImport>(*scene) : nullptr;
        std::error_code stampError;
        const auto stamp = std::filesystem::last_write_time(modelFile, stampError);
        const auto resolveMaterialTexture = [&](const aiString& texturePath)
        {
            if (const auto* embedded = scene->GetEmbeddedTexture(texturePath.C_Str()))
            {
                const auto embeddedIndex = std::find(scene->mTextures, scene->mTextures + scene->mNumTextures, embedded) - scene->mTextures;
                const auto key = L"embedded:" + modelFile.lexically_normal().wstring() + L"#texture-" + std::to_wstring(embeddedIndex) +
                    L"-" + std::to_wstring(stampError ? 0 : stamp.time_since_epoch().count());
                if (!result.embeddedTextures.contains(key))
                {
                    if (embedded->mHeight == 0)
                    {
                        result.embeddedTextures.emplace(key, ImageIO::LoadEncoded(
                            reinterpret_cast<const uint8_t*>(embedded->pcData), embedded->mWidth));
                    }
                    else
                    {
                        const size_t pixelCount = size_t(embedded->mWidth) * embedded->mHeight;
                        std::vector<uint8_t> pixels;
                        pixels.reserve(pixelCount * 4);
                        for (size_t index = 0; index < pixelCount; ++index)
                        {
                            const auto& pixel = embedded->pcData[index];
                            pixels.insert(pixels.end(), {pixel.r, pixel.g, pixel.b, pixel.a});
                        }
                        auto image = ImageIO::FromRgba8(embedded->mWidth, embedded->mHeight, std::move(pixels));
                        ImageIO::GenerateMips(image);
                        result.embeddedTextures.emplace(key, std::move(image));
                    }
                }
                return key;
            }
            const auto relativePath = std::filesystem::path(std::u8string(
                reinterpret_cast<const char8_t*>(texturePath.C_Str()), texturePath.length));
            const auto modelPath = modelDirectory / relativePath;
            if (std::filesystem::exists(modelPath))
            {
                return modelPath.lexically_normal().wstring();
            }
            if (relativePath.is_absolute())
            {
                for (const auto& folder : {modelDirectory, modelDirectory / "Textures", modelDirectory / "textures"})
                {
                    const auto relocated = folder / relativePath.filename();
                    if (std::filesystem::is_regular_file(relocated))
                    {
                        return relocated.wstring();
                    }
                }
            }
            return ResolveTexturePath(relativePath.wstring(), search);
        };

        for (unsigned int i = 0; i < scene->mNumMaterials; ++i)
        {
            aiMaterial* aiMat = scene->mMaterials[i];

            MaterialDesc& mat = result.materials[i];
            mat.name = aiMat->GetName().C_Str();

            aiString texPath;

            if (gltf)
            {
                auto& base = mat.surface.emplace();
                aiColor4D color;
                if (aiMat->Get(AI_MATKEY_BASE_COLOR, color) == AI_SUCCESS)
                {
                    mat.color = {color.r, color.g, color.b};
                    base.defaults.baseColor.a = color.a;
                }
                ai_real roughness = 0.5f;
                aiMat->Get(AI_MATKEY_ROUGHNESS_FACTOR, roughness);
                mat.roughness = roughness;
                ai_real metallic = 0;
                if (aiMat->Get(AI_MATKEY_METALLIC_FACTOR, metallic) == AI_SUCCESS)
                {
                    base.defaults.metallic = metallic;
                }
                aiString mapPath;
                if (aiMat->GetTexture(aiTextureType_METALNESS, 0, &mapPath) == AI_SUCCESS ||
                    aiMat->GetTexture(aiTextureType_DIFFUSE_ROUGHNESS, 0, &mapPath) == AI_SUCCESS)
                {
                    mat.ormTexture = resolveMaterialTexture(mapPath);
                }
                if (aiMat->GetTexture(aiTextureType_EMISSIVE, 0, &mapPath) == AI_SUCCESS)
                {
                    mat.emissiveTexture = resolveMaterialTexture(mapPath);
                }
                aiColor3D emission;
                if (aiMat->Get(AI_MATKEY_COLOR_EMISSIVE, emission) == AI_SUCCESS)
                {
                    base.defaults.emissiveColor = {emission.r, emission.g, emission.b};
                }
                int twoSided = 0;
                aiMat->Get(AI_MATKEY_TWOSIDED, twoSided);
                base.twoSided = twoSided != 0;
                aiString mode;
                if (aiMat->Get(AI_MATKEY_GLTF_ALPHAMODE, mode) == AI_SUCCESS)
                {
                    const std::string_view alphaMode(mode.C_Str());
                    if (alphaMode == "MASK")
                    {
                        base.mode = SurfaceMode::Masked;
                        aiMat->Get(AI_MATKEY_GLTF_ALPHACUTOFF, base.defaults.alphaCutoff);
                    }
                    else if (alphaMode == "BLEND")
                    {
                        base.renderState = MaterialRenderState::AlphaBlend();
                    }
                }
            }

            if ((gltf && aiMat->GetTexture(aiTextureType_BASE_COLOR, 0, &texPath) == AI_SUCCESS) ||
                aiMat->GetTexture(aiTextureType_DIFFUSE, 0, &texPath) == AI_SUCCESS)
            {
                mat.albedoTexture = resolveMaterialTexture(texPath);
            }

            if (mat.surface && !importedSurfaceShader.empty())
            {
                mat.surface->program.file = importedSurfaceShader;
            }

            // --- NORMAL ---
            if (aiMat->GetTexture(aiTextureType_NORMALS, 0, &texPath) == AI_SUCCESS ||
                aiMat->GetTexture(aiTextureType_HEIGHT, 0, &texPath) == AI_SUCCESS ||
                aiMat->GetTexture(aiTextureType_DISPLACEMENT, 0, &texPath) == AI_SUCCESS)
            {
                mat.normalTexture = resolveMaterialTexture(texPath);
            }


        }

        const auto append = [&](const aiMesh* sourceMesh, const aiMatrix4x4& transform, const std::string& nodeName, const aiNode* node)
        {
            const aiMesh* aMesh = sourceMesh;
            const aiMatrix3x3 tangentTransform(transform);
            aiMatrix3x3 normalTransform(tangentTransform);
            normalTransform.Inverse().Transpose();
            const bool reflected = tangentTransform.Determinant() < 0;

            Mesh::Submesh submesh;

            // старт индексов этого submesh в global index buffer
            submesh.indexOffset = static_cast<uint32_t>(mesh.indices.size());
            submesh.name = nodeName.empty() ? aMesh->mName.C_Str() : nodeName;
            submesh.material = aMesh->mMaterialIndex; // Local material index until main-thread publication.

            uint32_t baseVertex = static_cast<uint32_t>(mesh.vertices.size());

            // =========================
            // VERTICES
            // =========================
            for (unsigned int i = 0; i < aMesh->mNumVertices; ++i)
            {
                const aiVector3D transformed = transform * aMesh->mVertices[i];
                const glm::vec3 pos(transformed.x, transformed.y, transformed.z);

                glm::vec3 normal(0.0f);
                if (aMesh->HasNormals())
                {
                    const auto value = (normalTransform * aMesh->mNormals[i]).NormalizeSafe();
                    normal = glm::vec3(value.x, value.y, value.z);
                }

                glm::vec3 tangent(0.0f);
                if (aMesh->HasTangentsAndBitangents())
                {
                    const auto value = (tangentTransform * aMesh->mTangents[i]).NormalizeSafe();
                    tangent = glm::vec3(value.x, value.y, value.z);
                }

                glm::vec2 uv(0.0f);
                if (aMesh->HasTextureCoords(0) && aMesh->mTextureCoords[0])
                {
                    uv = glm::vec2(
                        aMesh->mTextureCoords[0][i].x,
                        aMesh->mTextureCoords[0][i].y
                    );
                }

                mesh.vertices.emplace_back(pos, normal, tangent, uv);
            }

            if (skeleton && node)
            {
                const glm::mat4 meshToScene(
                    transform.a1, transform.b1, transform.c1, transform.d1,
                    transform.a2, transform.b2, transform.c2, transform.d2,
                    transform.a3, transform.b3, transform.c3, transform.d3,
                    transform.a4, transform.b4, transform.c4, transform.d4);
                skeleton->AddInfluences(*node, *aMesh, meshToScene,
                    std::span<Vertex>(mesh.vertices).subspan(baseVertex, aMesh->mNumVertices));
            }

            // =========================
            // INDICES
            // =========================
            uint32_t localIndexCount = 0;

            for (unsigned int i = 0; i < aMesh->mNumFaces; ++i)
            {
                const aiFace& face = aMesh->mFaces[i];

                // Assimp already triangulated
                for (unsigned int j = 0; j < face.mNumIndices; ++j)
                {
                    const unsigned int corner = reflected ? face.mNumIndices - 1 - j : j;
                    mesh.indices.push_back(baseVertex + face.mIndices[corner]);
                    localIndexCount++;
                }
            }

            submesh.indexCount = localIndexCount;
            if (mesh.vertices.size() > baseVertex)
            {
                glm::vec3 minimum = mesh.vertices[baseVertex].Position;
                glm::vec3 maximum = minimum;
                for (size_t index = baseVertex; index < mesh.vertices.size(); ++index)
                {
                    minimum = glm::min(minimum, mesh.vertices[index].Position);
                    maximum = glm::max(maximum, mesh.vertices[index].Position);
                }
                submesh.center = (minimum + maximum) * 0.5f;
            }

            if (submesh.indexCount != 0)
            {
                mesh.submeshes.push_back(std::move(submesh));
            }
        };
        if (skinned || bakeNodes || !selectedNodes.empty())
        {
            std::unordered_set<std::string> foundNodes;
            const auto visit = [&](auto&& self, const aiNode& node, const aiMatrix4x4& parent) -> void
            {
                const std::string name = node.mName.C_Str();
                const bool selected = std::find(selectedNodes.begin(), selectedNodes.end(), name) != selectedNodes.end();
                if (selected)
                {
                    foundNodes.insert(name);
                }
                const auto transform = parent * node.mTransformation;
                if (selected || selectedNodes.empty())
                {
                    for (unsigned int index = 0; index < node.mNumMeshes; ++index)
                    {
                        append(scene->mMeshes[node.mMeshes[index]], transform, name, &node);
                    }
                }
                for (unsigned int index = 0; index < node.mNumChildren; ++index)
                {
                    self(self, *node.mChildren[index], transform);
                }
            };
            visit(visit, *scene->mRootNode, aiMatrix4x4{});
            for (const auto& node : selectedNodes)
            {
                if (!foundNodes.contains(node))
                {
                    throw std::runtime_error(path + ": import node is missing: " + node);
                }
            }
        }
        else
        {
            for (unsigned int index = 0; index < scene->mNumMeshes; ++index)
            {
                append(scene->mMeshes[index], aiMatrix4x4{}, {}, nullptr);
            }
        }

        if (mesh.vertices.empty() || mesh.indices.empty())
        {
            throw std::runtime_error(path + ": no triangles in the model");
        }
        if (skeleton)
        {
            mesh.animation = skeleton->Finish();
        }
        return result;
    }

}

struct ResourceManager::LoadingState
{
    struct Request
    {
        bool texture;
        uint32_t id;
        std::string modelPath;
        std::wstring texturePath;
        std::shared_ptr<const AssetSearch> search; // Model material textures.
        bool bakeNodes = false;
        std::vector<std::string> nodes;
        std::wstring importedSurfaceShader;
    };
    struct Result
    {
        Request request;
        ImageData image;
        DecodedModel model;
        std::string error;
        size_t bytes = 0;
    };
    JobSystem* jobs = nullptr;
    bool stopped = false; // Main-thread lifecycle flag.
    bool stopping = false; // Protected by mutex, observed by consumers.
    mutable std::mutex mutex;
    std::deque<Request> queued;
    std::deque<Result> completed;
    struct Consumer
    {
        JobSystem::TaskHandle task;
        bool scheduled = false; // Protected by mutex; includes tasks still in the scheduler pipe.
    };
    std::vector<Consumer> consumers;
    std::vector<JobSystem::TaskHandle> retiringConsumers; // Owner-thread task lifetime bookkeeping.
    size_t scheduledConsumers = 0;
    size_t active = 0;
    size_t readyBytes = 0, peakReadyBytes = 0;
    size_t maxReadyBytes = 64 * 1024 * 1024;

    void Consume(size_t slot)
    {
        for (;;)
        {
            Request request;
            {
                std::lock_guard lock(mutex);
                // Yield scheduler workers to other CPU jobs while ready-data memory is full.
                if (stopping || queued.empty() || readyBytes >= maxReadyBytes)
                {
                    // Enqueue uses the same mutex: it either sees a live consumer
                    // that will take its request, or reserves a new consumer here.
                    consumers[slot].scheduled = false;
                    --scheduledConsumers;
                    return;
                }
                request = std::move(queued.front());
                queued.pop_front();
                ++active;
            }
            Result result;
            result.request = std::move(request);
            try
            {
                if (result.request.texture) result.image = ImageIO::Load(result.request.texturePath);
                else
                {
                    result.model = DecodeModel(result.request.modelPath, *result.request.search,
                        result.request.bakeNodes, result.request.nodes, result.request.importedSurfaceShader);
                }
            }
            catch (const std::exception& error)
            {
                result.error = result.request.modelPath.empty() ? error.what() : result.request.modelPath + ": " + error.what();
            }
            catch (...) { result.error = "Unknown CPU resource loading error"; }
            result.bytes = result.image.pixels.capacity() +
                result.image.subresources.capacity() * sizeof(ImageSubresource);
            result.bytes += result.model.mesh.vertices.capacity() * sizeof(Vertex) +
                result.model.mesh.indices.capacity() * sizeof(uint32_t) +
                result.model.mesh.submeshes.capacity() * sizeof(Mesh::Submesh) +
                result.model.materials.capacity() * sizeof(MaterialDesc);
            for (const auto& [name, image] : result.model.embeddedTextures)
            {
                result.bytes += image.pixels.capacity() + image.subresources.capacity() * sizeof(ImageSubresource);
            }
            if (const auto& animation = result.model.mesh.animation)
            {
                result.bytes += animation->nodes.capacity() * sizeof(SkeletonNode) +
                    animation->bindings.capacity() * sizeof(SkinBinding) +
                    animation->bindPalette.capacity() * sizeof(SkinMatrix);
                for (const auto& clip : animation->clips)
                {
                    result.bytes += clip.tracks.capacity() * sizeof(AnimationTrack);
                    for (const auto& track : clip.tracks)
                    {
                        result.bytes += (track.translations.capacity() + track.scales.capacity()) * sizeof(AnimationKey<glm::vec3>) +
                            track.rotations.capacity() * sizeof(AnimationKey<glm::quat>);
                    }
                }
            }
            for (const auto& material : result.model.materials)
                result.bytes += material.name.capacity() +
                    (material.albedoTexture.capacity() + material.normalTexture.capacity()) * sizeof(wchar_t);
            {
                std::lock_guard lock(mutex);
                --active;
                readyBytes += result.bytes;
                peakReadyBytes = std::max(peakReadyBytes, readyBytes);
                completed.push_back(std::move(result));
            }
            // Take the next request here, without returning to the frame pump.
            jobs->RunHighPriorityTasks();
        }
    }

    void StartConsumers() // Owner thread only; at most consumers.size() decoding tasks.
    {
        for (size_t i = 0; i < retiringConsumers.size();)
        {
            if (!retiringConsumers[i].IsComplete()) { ++i; continue; }
            jobs->Wait(retiringConsumers[i]);
            retiringConsumers.erase(retiringConsumers.begin() + i);
        }
        for (size_t slot = 0; slot < consumers.size(); ++slot)
        {
            auto& consumer = consumers[slot];
            {
                std::lock_guard lock(mutex);
                if (stopping || queued.empty() || readyBytes >= maxReadyBytes) break;
                // Do not wake four callbacks for a single request not yet taken by a worker.
                const size_t needed = std::min(consumers.size(), queued.size() + active);
                if (scheduledConsumers >= needed) break;
                if (consumer.scheduled) continue;
                consumer.scheduled = true;
                ++scheduledConsumers;
            }
            // A consumer can release its slot before enkiTS marks its callback complete.
            // Preserve that handle for shutdown, but do not make the new request wait for it.
            if (consumer.task)
            {
                if (consumer.task.IsComplete()) jobs->Wait(consumer.task);
                else retiringConsumers.push_back(consumer.task);
                consumer.task = {};
            }
            try { consumer.task = jobs->Submit([this, slot] { Consume(slot); }, JobSystem::Priority::Low); }
            catch (...)
            {
                std::lock_guard lock(mutex);
                consumer.scheduled = false;
                --scheduledConsumers;
                throw;
            }
        }
    }
    void Enqueue(Request request)
    {
        {
            std::lock_guard lock(mutex);
            queued.push_back(std::move(request));
        }
        StartConsumers();
    }
    void ReleaseBytes(size_t bytes)
    {
        {
            std::lock_guard lock(mutex);
            readyBytes -= bytes;
        }
        // Publication/GPU completion calls this on the owner thread. Resume now,
        // rather than postponing admission to the next frame.
        StartConsumers();
    }
};

ImageData ResourceManager::DecodeImage(const std::filesystem::path& file) { return ImageIO::Load(file); }

void ResourceManager::SaveImage(const std::filesystem::path& file, const ImageData& image) { ImageIO::Save(file, image); }

void ResourceManager::SaveTexture(TextureID id, const std::filesystem::path& file)
{
    const Texture& texture = GetTexture(id);
    if (texture.state == ResourceState::Loading || texture.state == ResourceState::Failed || texture.imageData.pixels.empty())
        throw std::runtime_error("Texture " + texture.name + " has no CPU pixels to save (still loading, failed, or already released)");
    ImageIO::Save(file, texture.imageData);
}

ResourceManager::ResourceManager()
{
    // Available before starting any jobs; no file access or decoder required.
    mPlaceholderTexture = CreateBuiltinTexture("Loading checkerboard", 2, 2,
        { 255, 0, 255, 255, 32, 32, 32, 255,
          32, 32, 32, 255, 255, 0, 255, 255 });
    mWhiteTexture = CreateBuiltinTexture("White", 1, 1, { 255, 255, 255, 255 });
    mFlatNormalTexture = CreateBuiltinTexture("Flat normal", 1, 1, { 128, 128, 255, 255 });
}

ResourceManager::~ResourceManager()
{
    ShutdownLoading();
}

TextureID ResourceManager::CreateBuiltinTexture(const std::string& name,
    uint32_t width, uint32_t height, std::vector<uint8_t> pixels)
{
    Texture texture;
    texture.name = name;
    texture.imageData.width = width;
    texture.imageData.height = height;
    texture.imageData.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.imageData.pixels = std::move(pixels);
    texture.imageData.subresources.push_back({ 0, size_t(width) * 4, size_t(width) * height * 4 });
    const TextureID id = gNextTextureID++;
    mTextures.emplace(id, std::move(texture));
    // Renderer uploads these three textures before pumping regular resources.
    return id;
}

void ResourceManager::InitLoading(JobSystem& jobs, uint32_t maxConcurrentLoads)
{
    if (mLoading) throw std::logic_error("Resource loading is already initialized");
    if (!jobs.IsInitialized()) throw std::logic_error("JobSystem must be initialized first");
    mLoading = std::make_unique<LoadingState>();
    mLoading->jobs = &jobs;
    // Keep a worker available for latency-sensitive CPU work. With a single
    // worker, the owner can still run physics through its high-priority Wait.
    const uint32_t workers = jobs.GetWorkerThreadCount();
    const uint32_t loadWorkers = workers > 1 ? workers - 1 : 1;
    mLoading->consumers.resize(std::clamp<uint32_t>(maxConcurrentLoads, 1,
        std::min<uint32_t>(loadWorkers, 8)));
}

void ResourceManager::PumpLoading(double maxMilliseconds)
{
    if (!std::isfinite(maxMilliseconds) || maxMilliseconds <= 0)
        throw std::invalid_argument("CPU publication budget must be positive");
    if (!mLoading || mLoading->stopped) return;
    ZoneScopedN("Publish CPU resources");
    auto& loading = *mLoading;
    const auto start = std::chrono::steady_clock::now();
    for (;;)
    {
        LoadingState::Result result;
        {
            std::lock_guard lock(loading.mutex);
            if (loading.completed.empty()) break;
            result = std::move(loading.completed.front());
            loading.completed.pop_front();
        }
        const uint32_t id = result.request.id;
        if (result.request.texture)
        {
            auto& texture = GetTexture(id);
            texture.error = std::move(result.error);
            texture.state = texture.error.empty() ? ResourceState::CpuReady : ResourceState::Failed;
            if (texture.error.empty())
            {
                texture.imageData = std::move(result.image);
                mTextureUploads.push_back(id);
                mPendingTextureBytes.emplace(id, result.bytes);
            }
            else { loading.ReleaseBytes(result.bytes); std::cerr << texture.error << '\n'; }
        }
        else
        {
            auto& mesh = GetMesh(id);
            if (!result.error.empty())
            {
                mesh.state = ResourceState::Failed;
                mesh.error = std::move(result.error);
                loading.ReleaseBytes(result.bytes);
                std::cerr << mesh.error << '\n';
            }
            else
            {
                size_t embeddedBytes = 0;
                for (auto& [name, image] : result.model.embeddedTextures)
                {
                    embeddedBytes += PublishEmbeddedTexture(name, std::move(image));
                }
                std::vector<MaterialID> materials;
                for (const auto& desc : result.model.materials)
                    materials.push_back(CreateTexturedMaterial(desc));
                for (size_t submeshIndex = 0; submeshIndex < result.model.mesh.submeshes.size(); ++submeshIndex)
                {
                    auto& submesh = result.model.mesh.submeshes[submeshIndex];
                    submesh.material = materials.at(submesh.material);
                    submesh.importedMaterial = submesh.material;
                    if (auto override = mMeshMaterialOverrides.find(id); override != mMeshMaterialOverrides.end())
                        submesh.material = override->second;
                    if (auto overrides = mSubmeshMaterialOverrides.find(id); overrides != mSubmeshMaterialOverrides.end())
                    {
                        if (auto override = overrides->second.find(uint32_t(submeshIndex)); override != overrides->second.end())
                        {
                            submesh.material = override->second ? override->second : submesh.importedMaterial;
                        }
                    }
                }
                mesh = std::move(result.model.mesh);
                // Material descriptions are released here; only pending mesh data stays charged.
                const size_t meshBytes = mesh.vertices.capacity() * sizeof(Vertex) +
                    mesh.indices.capacity() * sizeof(uint32_t) + mesh.submeshes.capacity() * sizeof(Mesh::Submesh);
                mPendingMeshBytes.emplace(id, meshBytes);
                loading.ReleaseBytes(result.bytes - meshBytes - embeddedBytes);
            }
            mMeshMaterialOverrides.erase(id);
            mSubmeshMaterialOverrides.erase(id);
        }
        if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() >= maxMilliseconds)
            break;
    }
    // Restart consumers that yielded because the request queue was empty or memory was full.
    // A busy consumer chains requests itself, including while frames are stalled.
    loading.StartConsumers();
    const auto stats = GetLoadingStats();
    TracyPlot("Resource jobs active", int64_t(stats.activeLoads));
    TracyPlot("Resource requests queued", int64_t(GetQueuedLoadCount()));
    TracyPlot("CPU data awaiting GPU bytes", int64_t(stats.readyBytes));
}

void ResourceManager::ShutdownLoading()
{
    if (!mLoading || mLoading->stopped) return;
    auto& loading = *mLoading;
    loading.stopped = true;
    std::deque<LoadingState::Request> cancelled;
    {
        std::lock_guard lock(loading.mutex);
        loading.stopping = true;
        cancelled.swap(loading.queued);
    }
    for (const auto& consumer : loading.consumers) loading.jobs->Wait(consumer.task);
    for (const auto& task : loading.retiringConsumers) loading.jobs->Wait(task);
    for (const auto& result : loading.completed) cancelled.push_back(result.request);
    for (const auto& request : cancelled)
    {
        if (request.texture)
        {
            auto& texture = GetTexture(request.id);
            texture.state = ResourceState::Failed;
            texture.error = "Loading cancelled during shutdown";
        }
        else
        {
            auto& mesh = GetMesh(request.id);
            mesh.state = ResourceState::Failed;
            mesh.error = "Loading cancelled during shutdown";
        }
    }
    loading.completed.clear();
    loading.consumers.clear();
    loading.retiringConsumers.clear();
    loading.readyBytes = 0;
    mPendingTextureBytes.clear();
    mPendingMeshBytes.clear();
}

bool ResourceManager::HasPendingLoads() const
{
    if (!mLoading) return false;
    std::lock_guard lock(mLoading->mutex);
    return !mLoading->queued.empty() || mLoading->active || !mLoading->completed.empty();
}
size_t ResourceManager::GetActiveLoadCount() const { return GetLoadingStats().activeLoads; }
size_t ResourceManager::GetQueuedLoadCount() const
{
    if (!mLoading) return 0;
    std::lock_guard lock(mLoading->mutex);
    return mLoading->queued.size();
}
ResourceManager::LoadingStats ResourceManager::GetLoadingStats() const
{
    if (!mLoading) return {};
    std::lock_guard lock(mLoading->mutex);
    return { mLoading->readyBytes, mLoading->peakReadyBytes, mLoading->maxReadyBytes,
        mLoading->completed.size(), mLoading->active };
}
void ResourceManager::SetLoadingMemoryBudget(size_t maxReadyBytes)
{
    if (!maxReadyBytes) throw std::invalid_argument("Loading memory budget must be positive");
    if (!mLoading || mLoading->stopped) throw std::logic_error("Resource loading is not running");
    {
        std::lock_guard lock(mLoading->mutex);
        mLoading->maxReadyBytes = maxReadyBytes;
    }
    mLoading->StartConsumers();
}
void ResourceManager::FinishMeshUpload(MeshID id)
{
    GetMesh(id).state = ResourceState::Ready;
    if (auto it = mPendingMeshBytes.find(id); it != mPendingMeshBytes.end())
    {
        mLoading->ReleaseBytes(it->second);
        mPendingMeshBytes.erase(it);
    }
}
ResourceManager::TextureProgress ResourceManager::GetTextureProgress() const
{
    TextureProgress progress;
    for (const auto& [id, texture] : mTextures)
    {
        if (texture.filename.empty()) continue;
        ++progress.total;
        if (texture.state == ResourceState::Ready) ++progress.ready;
        if (texture.state == ResourceState::Failed) ++progress.failed;
    }
    return progress;
}

TextureID ResourceManager::PeekTextureUpload()
{
    while (!mTextureUploads.empty() && GetTexture(mTextureUploads.front()).state != ResourceState::CpuReady)
        mTextureUploads.pop_front();
    return mTextureUploads.empty() ? 0 : mTextureUploads.front();
}

void ResourceManager::FinishTextureUpload(TextureID id, const std::string& error)
{
    auto& texture = GetTexture(id);
    texture.state = error.empty() ? ResourceState::Ready : ResourceState::Failed;
    texture.error = error;
    if (auto it = mPendingTextureBytes.find(id); it != mPendingTextureBytes.end())
    {
        mLoading->ReleaseBytes(it->second);
        mPendingTextureBytes.erase(it);
    }
    if (!error.empty()) std::cerr << texture.name << ": " << error << '\n';
}

//--------------------------------------------------------------
// Mesh
//--------------------------------------------------------------

MeshID ResourceManager::CreateMesh(Mesh mesh)
{
    MeshID id = gNextMeshID++;
    mMeshes[id] = std::move(mesh);
    return id;
}

void ResourceManager::SetAssetRoot(const std::filesystem::path& root, const std::vector<std::filesystem::path>& textureDirectories)
{
    auto search = std::make_shared<AssetSearch>();
    search->root = root.empty() ? std::filesystem::path() : std::filesystem::weakly_canonical(root);
    for (const auto& directory : textureDirectories)
        search->textureDirectories.push_back(directory.is_absolute() || search->root.empty() ?
            directory : (search->root / directory).lexically_normal());
    mSearch = std::move(search);
    mMeshAssets.clear();
    RefreshAssetIndex();
}

std::filesystem::path ResourceManager::ResolveAssetPath(const std::string& path) const
{
    const auto value = AssetPaths::FromUtf8(path);
    if (value.is_absolute()) return value.lexically_normal();
    const auto root = mSearch->root.empty() ? std::filesystem::current_path() : mSearch->root;
    return std::filesystem::absolute(root / value).lexically_normal();
}

std::wstring ResourceManager::ResolveTexture(const std::wstring& filename) const
{
    return ResolveTexturePath(filename, *mSearch);
}

MeshID ResourceManager::LoadMesh(const std::string& path, bool shared, bool bakeNodes, const std::string& variant,
    const std::vector<std::string>& nodes, const std::wstring& importedSurfaceShader)
{
    const std::string resolved = AssetPaths::ToUtf8(ResolveAssetPath(path));
    std::error_code stampError;
    const auto timestamp = std::filesystem::last_write_time(AssetPaths::FromUtf8(resolved), stampError);
    const std::string key = resolved + (bakeNodes ? "|baked|" : "|legacy|") + variant +
        "|" + AssetPaths::ToUtf8(std::filesystem::path(importedSurfaceShader)) +
        "|" + std::to_string(stampError ? 0 : timestamp.time_since_epoch().count());
    if (shared)
    {
        const auto cached = mMeshAssets.find(key);
        if (cached != mMeshAssets.end() && GetMesh(cached->second).state != ResourceState::Failed)
        {
            return cached->second;
        }
    }
    const auto publish = [&](MeshID id)
    {
        if (shared)
        {
            mMeshAssets.insert_or_assign(key, id);
        }
        return id;
    };
    if (mLoading)
    {
        if (mLoading->stopped) throw std::logic_error("Resource loading has stopped");
        Mesh mesh;
        mesh.state = ResourceState::Loading;
        const MeshID id = CreateMesh(std::move(mesh));
        mLoading->Enqueue({ false, id, resolved, {}, mSearch, bakeNodes, nodes, importedSurfaceShader });
        return publish(id);
    }
    auto decoded = DecodeModel(resolved, *mSearch, bakeNodes, nodes, importedSurfaceShader);
    for (auto& [name, image] : decoded.embeddedTextures)
    {
        PublishEmbeddedTexture(name, std::move(image));
    }
    std::vector<MaterialID> materials;
    for (const auto& desc : decoded.materials) materials.push_back(CreateTexturedMaterial(desc));
    for (auto& submesh : decoded.mesh.submeshes)
    {
        submesh.material = materials.at(submesh.material);
        submesh.importedMaterial = submesh.material;
    }
    return publish(CreateMesh(std::move(decoded.mesh)));
}

MeshID ResourceManager::LoadBuiltinMesh(const std::string& primitive, uint32_t slices, uint32_t stacks)
{
    const std::string key = "builtin:" + primitive + ":" + std::to_string(slices) + ":" + std::to_string(stacks);
    if (const auto cached = mMeshAssets.find(key); cached != mMeshAssets.end())
    {
        return cached->second;
    }
    const MaterialID material = CreateMaterial(Material{});
    const MeshID mesh = primitive == "sphere" ? CreateSphere(material, slices, stacks) :
        (primitive == "plane" ? CreatePlane(material) : CreateCube(material));
    mMeshAssets.emplace(key, mesh);
    return mesh;
}

MeshID ResourceManager::CreatePrimitive(std::shared_ptr<const MeshGeometry> geometry, MaterialID material)
{
    Mesh mesh;
    mesh.isPrimitive = true;
    mesh.sharedGeometry = std::move(geometry);
    mesh.submeshes.push_back({ 0, static_cast<uint32_t>(mesh.GetIndices().size()), material });
    return CreateMesh(std::move(mesh));
}

MeshID ResourceManager::LoadRuntimeScenePrimitive(const std::string& key, const std::string& primitive,
    const MaterialDesc& desc, uint32_t slices, uint32_t stacks)
{
    const auto cacheKey = "runtime-scene:" + key;
    if (const auto cached = mMeshAssets.find(cacheKey); cached != mMeshAssets.end())
    {
        return cached->second;
    }
    const auto material = LoadRuntimeSceneMaterial(key, desc);
    const auto mesh = primitive == "sphere" ? CreateSphere(material, slices, stacks) :
        (primitive == "plane" ? CreatePlane(material) : CreateCube(material));
    mMeshAssets.emplace(cacheKey, mesh);
    return mesh;
}

MeshID ResourceManager::CreatePlane(MaterialID material)
{
    if (mPlaneGeometry) return CreatePrimitive(mPlaneGeometry, material);
    MeshGeometry mesh;

    mesh.vertices =
    {
        Vertex(glm::vec3(-0.5f, 0.0f, -0.5f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec2(0.0f, 1.0f)),
        Vertex(glm::vec3(-0.5f, 0.0f,  0.5f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec2(0.0f, 0.0f)),
        Vertex(glm::vec3( 0.5f, 0.0f,  0.5f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec2(1.0f, 0.0f)),
        Vertex(glm::vec3( 0.5f, 0.0f, -0.5f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), glm::vec2(1.0f, 1.0f))
    };

    mesh.indices = { 0, 1, 2, 0, 2, 3 };
    mPlaneGeometry = std::make_shared<MeshGeometry>(std::move(mesh));
    return CreatePrimitive(mPlaneGeometry, material);
}

MeshID ResourceManager::CreateCube(MaterialID material)
{
    if (mCubeGeometry) return CreatePrimitive(mCubeGeometry, material);
    MeshGeometry mesh;

    const glm::vec3 positions[8] =
    {
        {-0.5f, -0.5f, -0.5f},
        {-0.5f,  0.5f, -0.5f},
        { 0.5f,  0.5f, -0.5f},
        { 0.5f, -0.5f, -0.5f},
        {-0.5f, -0.5f,  0.5f},
        {-0.5f,  0.5f,  0.5f},
        { 0.5f,  0.5f,  0.5f},
        { 0.5f, -0.5f,  0.5f}
    };

    const struct Face
    {
        uint32_t a;
        uint32_t b;
        uint32_t c;
        uint32_t d;
        glm::vec3 normal;
        glm::vec3 tangent;
    } faces[6] =
    {
        {4, 5, 6, 7, glm::vec3( 0.0f,  0.0f,  1.0f), glm::vec3(1.0f, 0.0f,  0.0f)},
        {3, 2, 1, 0, glm::vec3( 0.0f,  0.0f, -1.0f), glm::vec3(-1.0f, 0.0f, 0.0f)},
        {1, 5, 4, 0, glm::vec3(-1.0f,  0.0f,  0.0f), glm::vec3(0.0f, 0.0f,  1.0f)},
        {6, 2, 3, 7, glm::vec3( 1.0f,  0.0f,  0.0f), glm::vec3(0.0f, 0.0f, -1.0f)},
        {1, 2, 6, 5, glm::vec3( 0.0f,  1.0f,  0.0f), glm::vec3(1.0f, 0.0f,  0.0f)},
        {4, 7, 3, 0, glm::vec3( 0.0f, -1.0f,  0.0f), glm::vec3(1.0f, 0.0f,  0.0f)}
    };

    for (const Face& face : faces)
    {
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());

        // U increases to the right when viewing the face from outside.
        const glm::vec3 tangent = glm::normalize(positions[face.a] - positions[face.d]);
        mesh.vertices.emplace_back(positions[face.a], face.normal, tangent, glm::vec2(1.0f, 1.0f));
        mesh.vertices.emplace_back(positions[face.b], face.normal, tangent, glm::vec2(1.0f, 0.0f));
        mesh.vertices.emplace_back(positions[face.c], face.normal, tangent, glm::vec2(0.0f, 0.0f));
        mesh.vertices.emplace_back(positions[face.d], face.normal, tangent, glm::vec2(0.0f, 1.0f));

        mesh.indices.insert(mesh.indices.end(), { base, base + 2, base + 1, base, base + 3, base + 2 });
    }

    mCubeGeometry = std::make_shared<MeshGeometry>(std::move(mesh));
    return CreatePrimitive(mCubeGeometry, material);
}

MeshID ResourceManager::CreateSphere(MaterialID material, uint32_t slices, uint32_t stacks)
{
    slices = std::max<uint32_t>(slices, 3);
    stacks = std::max<uint32_t>(stacks, 2);
    const uint64_t key = (uint64_t(slices) << 32) | stacks;
    if (auto it = mSphereGeometries.find(key); it != mSphereGeometries.end())
        return CreatePrimitive(it->second, material);
    MeshGeometry mesh;

    constexpr float pi = 3.14159265358979323846f;

    for (uint32_t stack = 0; stack <= stacks; ++stack)
    {
        const float v = static_cast<float>(stack) / static_cast<float>(stacks);
        const float phi = v * pi;
        const float y = 0.5f * std::cos(phi);
        const float ringRadius = 0.5f * std::sin(phi);

        for (uint32_t slice = 0; slice <= slices; ++slice)
        {
            const float u = static_cast<float>(slice) / static_cast<float>(slices);
            const float theta = u * 2.0f * pi;

            glm::vec3 position(
                ringRadius * std::sin(theta),
                y,
                ringRadius * std::cos(theta));

            glm::vec3 normal = glm::normalize(position);
            glm::vec3 tangent(-std::cos(theta), 0.0f, std::sin(theta));

            mesh.vertices.emplace_back(position, normal, tangent, glm::vec2(1.0f - u, v));
        }
    }

    const uint32_t ringVertexCount = slices + 1;

    for (uint32_t stack = 0; stack < stacks; ++stack)
    {
        for (uint32_t slice = 0; slice < slices; ++slice)
        {
            const uint32_t a = stack * ringVertexCount + slice;
            const uint32_t b = (stack + 1) * ringVertexCount + slice;
            const uint32_t c = (stack + 1) * ringVertexCount + slice + 1;
            const uint32_t d = stack * ringVertexCount + slice + 1;

            mesh.indices.insert(mesh.indices.end(), { a, b, c, a, c, d });
        }
    }

    mSphereGeometries[key] = std::make_shared<MeshGeometry>(std::move(mesh));
    return CreatePrimitive(mSphereGeometries[key], material);
}


Mesh& ResourceManager::GetMesh(MeshID id)
{
    auto it = mMeshes.find(id);
    assert(it != mMeshes.end() && "Mesh not found!");
    return it->second;
}

//--------------------------------------------------------------
// Material
//--------------------------------------------------------------

MaterialID ResourceManager::CreateMaterial(const Material& mat)
{
    MaterialID id = gNextMaterialID++;
    mMaterials[id] = mat;
    return id;
}

MaterialID ResourceManager::CreateSolidMaterial(
    const std::string& name,
    const glm::vec3& color,
    float roughness)
{
    Material mat;
    mat.name = name;
    mat.parameters.baseColor = glm::vec4(color, 1);
    mat.parameters.roughness = roughness;

    return CreateMaterial(mat);
}

TextureID ResourceManager::LoadMaterialMap(const std::wstring& filename, TextureID fallback)
{
    if (filename.empty())
    {
        return fallback;
    }
    try
    {
        return LoadTexture(filename);
    }
    catch (const std::exception& error)
    {
        Texture failed;
        failed.filename = filename;
        failed.name = WideToUtf8(filename);
        failed.state = ResourceState::Failed;
        failed.error = error.what();
        const TextureID id = gNextTextureID++;
        mTextures.emplace(id, std::move(failed));
        return id;
    }
}

Material ResourceManager::BuildMaterialInstance(const Material& parent, const MaterialDesc& description)
{
    // Sharing the parent's immutable base keeps the PSO key identical: instances never add pipelines.
    Material material(parent.base);
    material.name = description.name;
    material.parameters = parent.parameters;
    const MaterialOverrides& overrides = description.overrides;
    auto& parameters = material.parameters;
    if (overrides.color)
    {
        parameters.baseColor = glm::vec4(*overrides.color, parameters.baseColor.a);
    }
    if (overrides.alpha)
    {
        parameters.baseColor.a = *overrides.alpha;
    }
    if (overrides.roughness)
    {
        parameters.roughness = *overrides.roughness;
    }
    if (overrides.metallic)
    {
        parameters.metallic = *overrides.metallic;
    }
    if (overrides.normalStrength)
    {
        parameters.normalStrength = *overrides.normalStrength;
    }
    if (overrides.aoStrength)
    {
        parameters.aoStrength = *overrides.aoStrength;
    }
    if (overrides.alphaCutoff)
    {
        parameters.alphaCutoff = *overrides.alphaCutoff;
    }
    if (overrides.emissiveColor)
    {
        parameters.emissiveColor = *overrides.emissiveColor;
    }
    if (overrides.emissiveIntensity)
    {
        parameters.emissiveIntensity = *overrides.emissiveIntensity;
    }
    if (overrides.emissiveLightRange)
    {
        parameters.emissiveLightRange = *overrides.emissiveLightRange;
    }
    if (overrides.uvScale)
    {
        parameters.uvScale = *overrides.uvScale;
    }
    if (overrides.uvOffset)
    {
        parameters.uvOffset = *overrides.uvOffset;
    }
    // An empty override path clears the inherited map back to the neutral default (TextureID 0).
    if (overrides.albedoTexture)
    {
        parameters.albedo = LoadMaterialMap(*overrides.albedoTexture, 0);
    }
    if (overrides.normalTexture)
    {
        parameters.normal = LoadMaterialMap(*overrides.normalTexture, 0);
    }
    if (overrides.ormTexture)
    {
        parameters.orm = LoadMaterialMap(*overrides.ormTexture, 0);
    }
    if (overrides.emissiveTexture)
    {
        parameters.emissive = LoadMaterialMap(*overrides.emissiveTexture, 0);
    }
    return material;
}

ResourceManager::BuiltMaterial ResourceManager::BuildTexturedMaterial(const MaterialDesc& desc)
{
    BuiltMaterial built;
    if (desc.IsInstance())
    {
        try
        {
            built.parent = LoadMaterialAsset(desc.parent);
        }
        catch (const std::exception& error)
        {
            throw std::runtime_error("parent '" + desc.parent + "': " + error.what());
        }
        built.material = BuildMaterialInstance(GetMaterial(built.parent), desc);
        return built;
    }

    if (desc.surface)
    {
        desc.surface->renderState.Validate();
    }
    Material material(desc.surface ? std::make_shared<const MaterialBase>(*desc.surface) : nullptr);
    material.name = desc.name;
    material.parameters.baseColor = glm::vec4(desc.color, material.parameters.baseColor.a);
    material.parameters.roughness = desc.roughness;
    auto& parameters = material.parameters;
    parameters.albedo = LoadMaterialMap(desc.albedoTexture, parameters.albedo);
    parameters.normal = LoadMaterialMap(desc.normalTexture, parameters.normal);
    parameters.orm = LoadMaterialMap(desc.ormTexture, parameters.orm);
    parameters.emissive = LoadMaterialMap(desc.emissiveTexture, parameters.emissive);
    built.material = std::move(material);
    return built;
}

bool ResourceManager::IsMaterialAncestor(MaterialID ancestor, MaterialID material) const
{
    auto link = mMaterialInstances.find(material);
    while (link != mMaterialInstances.end())
    {
        if (link->second.parent == ancestor)
        {
            return true;
        }
        link = mMaterialInstances.find(link->second.parent);
    }
    return false;
}

MaterialID ResourceManager::GetMaterialParent(MaterialID id) const
{
    const auto link = mMaterialInstances.find(id);
    return link == mMaterialInstances.end() ? 0 : link->second.parent;
}

void ResourceManager::StoreMaterial(MaterialID id, BuiltMaterial built, const MaterialDesc& description)
{
    if (built.parent != 0 && (built.parent == id || IsMaterialAncestor(id, built.parent)))
    {
        throw std::runtime_error("Material inheritance cycle: '" + description.parent +
            "' already inherits from '" + GetMaterial(id).name + "'");
    }
    GetMaterial(id) = std::move(built.material);
    if (built.parent != 0)
    {
        mMaterialInstances[id] = MaterialInstanceSource{built.parent, description};
    }
    else
    {
        mMaterialInstances.erase(id);
    }
    RefreshMaterialInstances(id);
}

void ResourceManager::RefreshMaterialInstances(MaterialID parent)
{
    std::vector<MaterialID> children;
    for (const auto& [child, source] : mMaterialInstances)
    {
        if (source.parent == parent)
        {
            children.push_back(child);
        }
    }
    for (const MaterialID child : children)
    {
        GetMaterial(child) = BuildMaterialInstance(GetMaterial(parent), mMaterialInstances.at(child).description);
        RefreshMaterialInstances(child);
    }
}

MaterialID ResourceManager::CreateTexturedMaterial(const MaterialDesc& desc)
{
    BuiltMaterial built = BuildTexturedMaterial(desc);
    const MaterialID id = CreateMaterial(built.material);
    if (built.parent != 0)
    {
        mMaterialInstances[id] = MaterialInstanceSource{built.parent, desc};
    }
    return id;
}

MaterialID ResourceManager::LoadRuntimeSceneMaterial(const std::string& key, const MaterialDesc& desc)
{
    if (const auto cached = mRuntimeSceneMaterials.find(key); cached != mRuntimeSceneMaterials.end())
    {
        return cached->second;
    }
    const auto material = CreateTexturedMaterial(desc);
    mRuntimeSceneMaterials.emplace(key, material);
    return material;
}

void ResourceManager::UpdateTexturedMaterial(MaterialID id, const MaterialDesc& desc)
{
    StoreMaterial(id, BuildTexturedMaterial(desc), desc);
}

void ResourceManager::SetMaterialRenderState(MaterialID id, const MaterialRenderState& state)
{
    state.Validate();
    auto& material = GetMaterial(id);
    if (mMaterialInstances.contains(id))
    {
        throw std::invalid_argument(material.name + " is a material instance; render state belongs to its base material");
    }
    MaterialBase base = material.base ? *material.base : MaterialBase{};
    base.renderState = state;
    material.base = std::make_shared<const MaterialBase>(std::move(base));
    RefreshMaterialInstances(id);
}

MaterialID ResourceManager::CreateTexturedMaterial(
    const std::string& name,
    const std::wstring& albedoTexture,
    const std::wstring& normalTexture,
    const glm::vec3& color,
    float roughness)
{
    MaterialDesc desc;
    desc.name = name;
    desc.albedoTexture = albedoTexture;
    desc.normalTexture = normalTexture;
    desc.color = color;
    desc.roughness = roughness;

    return CreateTexturedMaterial(desc);
}

void ResourceManager::SetMeshMaterial(MeshID meshId, MaterialID materialId)
{
    GetMaterial(materialId);

    Mesh& mesh = GetMesh(meshId);
    if (mesh.state == ResourceState::Loading)
    {
        mMeshMaterialOverrides[meshId] = materialId;
        mSubmeshMaterialOverrides.erase(meshId);
    }
    for (Mesh::Submesh& submesh : mesh.submeshes)
    {
        submesh.material = materialId;
    }

    ++mesh.materialVersion;
}

void ResourceManager::SetSubmeshMaterial(MeshID meshId, uint32_t submeshIndex, MaterialID materialId)
{
    if (materialId)
    {
        GetMaterial(materialId);
    }

    Mesh& mesh = GetMesh(meshId);
    if (mesh.state == ResourceState::Loading)
    {
        mSubmeshMaterialOverrides[meshId][submeshIndex] = materialId;
        return;
    }
    if (submeshIndex >= mesh.submeshes.size())
    {
        throw std::out_of_range("Submesh index out of range");
    }

    const auto selected = materialId ? materialId : mesh.submeshes[submeshIndex].importedMaterial;
    if (mesh.submeshes[submeshIndex].material == selected)
    {
        return;
    }
    mesh.submeshes[submeshIndex].material = selected;
    ++mesh.materialVersion;
}

Material& ResourceManager::GetMaterial(MaterialID id)
{
    auto it = mMaterials.find(id);
    assert(it != mMaterials.end() && "Material not found!");
    return it->second;
}

//--------------------------------------------------------------
// Texture
//--------------------------------------------------------------

size_t ResourceManager::PublishEmbeddedTexture(const std::wstring& name, ImageData image)
{
    if (mTextureIDsByFilename.contains(name))
    {
        return 0;
    }
    const size_t bytes = image.pixels.capacity() + image.subresources.capacity() * sizeof(ImageSubresource);
    const TextureID id = gNextTextureID++;
    Texture texture;
    texture.filename = name;
    texture.name = WideToUtf8(name);
    texture.imageData = std::move(image);
    mTextures.emplace(id, std::move(texture));
    mTextureIDsByFilename.emplace(name, id);
    mTextureUploads.push_back(id);
    if (mLoading)
    {
        mPendingTextureBytes.emplace(id, bytes);
    }
    return bytes;
}

TextureID ResourceManager::LoadTexture(const std::wstring& filename)
{
    if (filename.empty())
        throw std::invalid_argument("Texture filename is empty");
    if (filename.starts_with(L"embedded:"))
    {
        const auto texture = mTextureIDsByFilename.find(filename);
        if (texture == mTextureIDsByFilename.end())
        {
            throw std::runtime_error("Embedded texture is not available: " + WideToUtf8(filename));
        }
        return texture->second;
    }
    const std::wstring resolvedFilename = filename.starts_with(L"uid:") || ProjectAssets::IsResource(filename)
        ? ResolveTextureAsset(WideToUtf8(filename)).wstring() : ResolveTexturePath(filename, *mSearch);
    auto cached = mTextureIDsByFilename.find(resolvedFilename);
    if (cached != mTextureIDsByFilename.end())
    {
        return cached->second;
    }

    Texture tex;

    tex.filename = filename;
    tex.resolvedFilename = resolvedFilename;
    std::error_code stampError;
    tex.fileTime = std::filesystem::last_write_time(resolvedFilename, stampError);
    tex.fileSize = std::filesystem::file_size(resolvedFilename, stampError);
    if (mLoading)
    {
        if (mLoading->stopped) throw std::logic_error("Resource loading has stopped");
        tex.state = ResourceState::Loading;
    }
    else tex.imageData = ImageIO::Load(resolvedFilename);

    // имя можно вытащить из пути (пока просто копия)
    tex.name = WideToUtf8(filename);

    TextureID id = gNextTextureID++;
    mTextures[id] = std::move(tex);
    mTextureIDsByFilename[resolvedFilename] = id;
    if (mLoading) mLoading->Enqueue({ true, id, {}, resolvedFilename, {} });
    else mTextureUploads.push_back(id);

    return id;
}

void ResourceManager::RefreshTextureIfChanged(TextureID id)
{
    if (!mLoading || mLoading->stopped)
    {
        return;
    }
    auto& texture = GetTexture(id);
    if (texture.resolvedFilename.empty() || texture.state == ResourceState::Loading || texture.state == ResourceState::CpuReady)
    {
        return;
    }
    std::error_code error;
    const auto time = std::filesystem::last_write_time(texture.resolvedFilename, error);
    if (error)
    {
        return;
    }
    const auto size = std::filesystem::file_size(texture.resolvedFilename, error);
    if (error || (texture.fileTime == time && texture.fileSize == size))
    {
        return;
    }
    texture.fileTime = time;
    texture.fileSize = size;
    texture.state = ResourceState::Loading;
    mLoading->Enqueue({true, id, {}, texture.resolvedFilename, {}});
}

Texture& ResourceManager::GetTexture(TextureID id)
{
    auto it = mTextures.find(id);
    assert(it != mTextures.end() && "Texture not found!");
    return it->second;
}



void ResourceManager::PrintAllMeshes() const
{
    std::cout << "==== MESHES ====\n";

    for (const auto& [id, mesh] : mMeshes)
    {
        std::cout << "MeshID: " << id << "\n";
        std::cout << "Vertices: " << mesh.GetVertices().size() << "\n";
        std::cout << "Indices: " << mesh.GetIndices().size() << "\n";
        std::cout << "Submeshes: " << mesh.submeshes.size() << "\n";

        for (size_t i = 0; i < mesh.submeshes.size(); ++i)
        {
            const auto& sub = mesh.submeshes[i];

            std::cout << "  Submesh " << i << ":\n";
            std::cout << "    IndexOffset: " << sub.indexOffset << "\n";
            std::cout << "    IndexCount: " << sub.indexCount << "\n";
            std::cout << "    MaterialID: " << sub.material << "\n";
        }

        std::cout << "------------------------\n";
    }
}

void ResourceManager::PrintAllMaterials() const
{
    std::cout << "==== MATERIALS ====\n";

    for (const auto& [id, mat] : mMaterials)
    {
        std::cout << "MaterialID: " << id << "\n";
        std::cout << "Name: " << mat.name << "\n";

        std::cout << "Albedo: " << mat.parameters.albedo << "\n";
        std::cout << "Normal: " << mat.parameters.normal << "\n";

        std::cout << "Color: ("
            << mat.parameters.baseColor.x << ", "
            << mat.parameters.baseColor.y << ", "
            << mat.parameters.baseColor.z << ")\n";

        std::cout << "Roughness: " << mat.parameters.roughness << "\n";

        std::cout << "------------------------\n";
    }
}

void ResourceManager::PrintAllTextures() const
{
    std::cout << "==== TEXTURES ====\n";

    for (const auto& [id, tex] : mTextures)
    {
        std::wcout << L"TextureID: " << id << L"\n";
        std::wcout << L"Name: " << tex.name.c_str() << L"\n";
        std::wcout << L"File: " << tex.filename << L"\n";
        std::wcout << L"------------------------\n";
    }
}
