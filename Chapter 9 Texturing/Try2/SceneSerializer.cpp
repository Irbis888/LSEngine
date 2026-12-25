#include "SceneSerializer.h"
#include "AnimationGraphJson.h"
#include "AssetPaths.h"
#include <cmath>
#include <objbase.h>
#include <span>

#include <fstream>
#include <filesystem>
#include <algorithm>
#include <array>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "Commons.h"
#include "ResourceManager.h"


using nlohmann::json;

namespace
{
    json Vec3ToJson(const glm::vec3& value)
    {
        return json::array({ value.x, value.y, value.z });
    }

    glm::vec3 JsonToVec3(const json& value, const glm::vec3& fallback = glm::vec3(0.0f))
    {
        if (!value.is_array() || value.size() != 3)
            return fallback;

        return glm::vec3(
            value.at(0).get<float>(),
            value.at(1).get<float>(),
            value.at(2).get<float>());
    }

    glm::vec3 SafeNormalize(const glm::vec3& value, const glm::vec3& fallback)
    {
        const float length = glm::length(value);
        if (length <= 0.0001f)
            return fallback;

        return value / length;
    }

    std::wstring StringToWide(const std::string& value)
    {
        return std::filesystem::path(std::u8string(
            reinterpret_cast<const char8_t*>(value.data()), value.size())).wstring();
    }

    MaterialRenderState ReadRenderState(const json& value)
    {
        MaterialRenderState state;
        const auto read = [&](const char* field, auto& destination, const auto& names)
        {
            if (!value.contains(field))
            {
                return;
            }
            const std::string path = std::string("surface.renderState.") + field;
            if (!value.at(field).is_string())
            {
                throw std::runtime_error(path + ": expected an enum name");
            }
            const auto name = value.at(field).get<std::string>();
            const auto found = std::find(names.begin(), names.end(), name);
            if (found == names.end())
            {
                throw std::runtime_error(path + ": unknown value '" + name + "'");
            }
            destination = static_cast<std::remove_reference_t<decltype(destination)>>(found - names.begin());
        };
        if (!value.is_object())
        {
            throw std::runtime_error("surface.renderState: expected an object");
        }
        const std::array fields = {"depthTest", "depthWrite", "depthCompare", "blendEnabled",
            "sourceColor", "destinationColor", "colorOperation", "sourceAlpha", "destinationAlpha", "alphaOperation"};
        for (auto iterator = value.begin(); iterator != value.end(); ++iterator)
        {
            if (std::find(fields.begin(), fields.end(), iterator.key()) == fields.end())
            {
                throw std::runtime_error("surface.renderState." + iterator.key() + ": unknown field");
            }
        }
        const auto readBool = [&](const char* field, bool& destination)
        {
            if (value.contains(field))
            {
                if (!value.at(field).is_boolean())
                {
                    throw std::runtime_error(std::string("surface.renderState.") + field + ": expected a boolean");
                }
                destination = value.at(field).get<bool>();
            }
        };
        readBool("depthTest", state.depthTest);
        readBool("depthWrite", state.depthWrite);
        readBool("blendEnabled", state.blendEnabled);
        read("depthCompare", state.depthCompare, DepthComparisonNames);
        read("sourceColor", state.sourceColor, BlendFactorNames);
        read("destinationColor", state.destinationColor, BlendFactorNames);
        read("colorOperation", state.colorOperation, BlendOperationNames);
        read("sourceAlpha", state.sourceAlpha, BlendFactorNames);
        read("destinationAlpha", state.destinationAlpha, BlendFactorNames);
        read("alphaOperation", state.alphaOperation, BlendOperationNames);
        state.Validate();
        return state;
    }

    json RenderStateToJson(const MaterialRenderState& state)
    {
        state.Validate();
        return {
            {"depthTest", state.depthTest},
            {"depthWrite", state.depthWrite},
            {"depthCompare", DepthComparisonNames[static_cast<size_t>(state.depthCompare)]},
            {"blendEnabled", state.blendEnabled},
            {"sourceColor", BlendFactorNames[static_cast<size_t>(state.sourceColor)]},
            {"destinationColor", BlendFactorNames[static_cast<size_t>(state.destinationColor)]},
            {"colorOperation", BlendOperationNames[static_cast<size_t>(state.colorOperation)]},
            {"sourceAlpha", BlendFactorNames[static_cast<size_t>(state.sourceAlpha)]},
            {"destinationAlpha", BlendFactorNames[static_cast<size_t>(state.destinationAlpha)]},
            {"alphaOperation", BlendOperationNames[static_cast<size_t>(state.alphaOperation)]}
        };
    }

    constexpr std::array MaterialBaseOnlyFields = {"shader", "vertexEntry", "pixelEntry", "editorVariant",
        "maskedVariant", "mode", "twoSided", "renderState"};

    float ReadOverrideNumber(const json& value, const std::string& field)
    {
        if (!value.is_number())
        {
            throw std::runtime_error("overrides." + field + ": expected a number");
        }
        const float number = value.get<float>();
        if (!std::isfinite(number))
        {
            throw std::runtime_error("overrides." + field + ": expected a finite number");
        }
        return number;
    }

    template <size_t ComponentCount>
    glm::vec<ComponentCount, float> ReadOverrideVector(const json& value, const std::string& field)
    {
        if (!value.is_array() || value.size() != ComponentCount)
        {
            throw std::runtime_error("overrides." + field + ": expected an array of " +
                std::to_string(ComponentCount) + " numbers");
        }
        glm::vec<ComponentCount, float> result(0.0f);
        for (size_t component = 0; component < ComponentCount; ++component)
        {
            result[static_cast<glm::length_t>(component)] = ReadOverrideNumber(value.at(component), field);
        }
        return result;
    }

    template <typename Value>
    struct OverrideField
    {
        const char* name;
        std::optional<Value> MaterialOverrides::* member;
    };

    constexpr std::array ScalarOverrideFields = {
        OverrideField<float>{"alpha", &MaterialOverrides::alpha},
        OverrideField<float>{"roughness", &MaterialOverrides::roughness},
        OverrideField<float>{"metallic", &MaterialOverrides::metallic},
        OverrideField<float>{"normalStrength", &MaterialOverrides::normalStrength},
        OverrideField<float>{"aoStrength", &MaterialOverrides::aoStrength},
        OverrideField<float>{"alphaCutoff", &MaterialOverrides::alphaCutoff},
        OverrideField<float>{"emissiveIntensity", &MaterialOverrides::emissiveIntensity},
        OverrideField<float>{"emissiveLightRange", &MaterialOverrides::emissiveLightRange}};
    constexpr std::array ColorOverrideFields = {
        OverrideField<glm::vec3>{"color", &MaterialOverrides::color},
        OverrideField<glm::vec3>{"emissiveColor", &MaterialOverrides::emissiveColor}};
    constexpr std::array UVOverrideFields = {
        OverrideField<glm::vec2>{"uvScale", &MaterialOverrides::uvScale},
        OverrideField<glm::vec2>{"uvOffset", &MaterialOverrides::uvOffset}};
    constexpr std::array MapOverrideFields = {
        OverrideField<std::wstring>{"albedo", &MaterialOverrides::albedoTexture},
        OverrideField<std::wstring>{"normal", &MaterialOverrides::normalTexture},
        OverrideField<std::wstring>{"orm", &MaterialOverrides::ormTexture},
        OverrideField<std::wstring>{"emissive", &MaterialOverrides::emissiveTexture}};

    template <typename Field, size_t FieldCount, typename Reader>
    bool ReadOverrideField(const std::array<Field, FieldCount>& fields, const std::string& name,
        MaterialOverrides& overrides, Reader&& read)
    {
        for (const auto& field : fields)
        {
            if (name == field.name)
            {
                overrides.*(field.member) = read();
                return true;
            }
        }
        return false;
    }

    MaterialOverrides ReadMaterialOverrides(const json& value)
    {
        if (!value.is_object())
        {
            throw std::runtime_error("overrides: expected an object");
        }
        MaterialOverrides overrides;
        for (auto iterator = value.begin(); iterator != value.end(); ++iterator)
        {
            const std::string& field = iterator.key();
            const json& entry = iterator.value();
            const auto readNumber = [&]()
            {
                return ReadOverrideNumber(entry, field);
            };
            const auto readColor = [&]()
            {
                return ReadOverrideVector<3>(entry, field);
            };
            const auto readUV = [&]()
            {
                return ReadOverrideVector<2>(entry, field);
            };
            const auto readMap = [&]()
            {
                if (!entry.is_string())
                {
                    throw std::runtime_error("overrides." + field + ": expected a texture path or \"\" to clear it");
                }
                return StringToWide(entry.get<std::string>());
            };
            const bool known = ReadOverrideField(ScalarOverrideFields, field, overrides, readNumber) ||
                ReadOverrideField(ColorOverrideFields, field, overrides, readColor) ||
                ReadOverrideField(UVOverrideFields, field, overrides, readUV) ||
                ReadOverrideField(MapOverrideFields, field, overrides, readMap);
            if (known)
            {
                continue;
            }
            if (std::find(MaterialBaseOnlyFields.begin(), MaterialBaseOnlyFields.end(), field) != MaterialBaseOnlyFields.end())
            {
                throw std::runtime_error("overrides." + field +
                    ": belongs to the base material (shader, mode and render state are shared by all instances)");
            }
            throw std::runtime_error("overrides." + field + ": unknown parameter");
        }
        return overrides;
    }

    MaterialDesc ReadMaterialInstance(const json& value, const std::string& fallbackName)
    {
        for (auto iterator = value.begin(); iterator != value.end(); ++iterator)
        {
            const std::string& field = iterator.key();
            if (field != "name" && field != "parent" && field != "overrides")
            {
                throw std::runtime_error(field + ": a material instance only sets 'name', 'parent' and 'overrides'");
            }
        }
        if (!value.at("parent").is_string() || value.at("parent").get<std::string>().empty())
        {
            throw std::runtime_error("parent: expected a .lsmaterial path relative to the project");
        }
        MaterialDesc material;
        material.name = value.value("name", fallbackName);
        material.parent = value.at("parent").get<std::string>();
        if (value.contains("overrides"))
        {
            material.overrides = ReadMaterialOverrides(value.at("overrides"));
        }
        return material;
    }

    json MaterialOverridesToJson(const MaterialOverrides& overrides, const std::filesystem::path& root)
    {
        json value = json::object();
        for (const auto& field : ScalarOverrideFields)
        {
            if (const auto& number = overrides.*(field.member))
            {
                value[field.name] = *number;
            }
        }
        for (const auto& field : ColorOverrideFields)
        {
            if (const auto& color = overrides.*(field.member))
            {
                value[field.name] = Vec3ToJson(*color);
            }
        }
        for (const auto& field : UVOverrideFields)
        {
            if (const auto& uv = overrides.*(field.member))
            {
                value[field.name] = {uv->x, uv->y};
            }
        }
        for (const auto& field : MapOverrideFields)
        {
            if (const auto& path = overrides.*(field.member))
            {
                value[field.name] = path->empty() ? std::string() :
                    AssetPaths::MakeProjectRelative(root, AssetPaths::ToUtf8(*path));
            }
        }
        return value;
    }

    MaterialDesc ReadMaterial(const json& value, const std::string& fallbackName)
    {
        if (value.is_object() && value.contains("parent"))
        {
            return ReadMaterialInstance(value, fallbackName);
        }
        if (value.is_object() && value.contains("overrides"))
        {
            throw std::runtime_error("overrides: only a material instance with a 'parent' can override parameters");
        }
        MaterialDesc material;
        material.name = value.value("name", fallbackName);
        material.color = JsonToVec3(value.value("color", json::array()), glm::vec3(1.0f));
        material.roughness = value.value("roughness", 0.5f);
        if (value.contains("albedo")) material.albedoTexture = StringToWide(value.at("albedo").get<std::string>());
        if (value.contains("normal")) material.normalTexture = StringToWide(value.at("normal").get<std::string>());
        if (value.contains("surface"))
        {
            const auto& description = value.at("surface");
            MaterialBase& base = material.surface.emplace();
            auto& parameters = base.defaults;
            const std::string mode = description.value("mode", "opaque");
            if (mode == "masked")
            {
                base.mode = SurfaceMode::Masked;
            }
            else if (mode != "opaque")
            {
                throw std::runtime_error("Unsupported surface mode: " + mode);
            }
            base.twoSided = description.value("twoSided", false);
            if (description.contains("renderState"))
            {
                base.renderState = ReadRenderState(description.at("renderState"));
            }
            if (description.contains("shader"))
            {
                base.program.file = StringToWide(description.at("shader").get<std::string>());
            }
            base.program.vertexEntry = description.value("vertexEntry", base.program.vertexEntry);
            base.program.pixelEntry = description.value("pixelEntry", base.program.pixelEntry);
            base.program.editorVariant = description.value("editorVariant", true);
            base.program.maskedVariant = description.value("maskedVariant", true);
            parameters.baseColor = glm::vec4(material.color, description.value("alpha", 1.0f));
            parameters.roughness = material.roughness;
            parameters.normalStrength = description.value("normalStrength", 1.0f);
            parameters.aoStrength = description.value("aoStrength", 1.0f);
            parameters.alphaCutoff = description.value("alphaCutoff", 0.5f);
            parameters.emissiveColor = JsonToVec3(description.value("emissiveColor", json::array()));
            parameters.emissiveIntensity = description.value("emissiveIntensity", 1.0f);
            parameters.emissiveLightRange = description.value("emissiveLightRange", 5.0f);
            if (description.contains("metallic"))
            {
                parameters.metallic = description.at("metallic").get<float>();
            }
            const auto readUV = [&](const char* name, glm::vec2 fallback)
            {
                if (!description.contains(name))
                {
                    return fallback;
                }
                const auto& array = description.at(name);
                return glm::vec2(array.at(0).get<float>(), array.at(1).get<float>());
            };
            parameters.uvScale = readUV("uvScale", glm::vec2(1));
            parameters.uvOffset = readUV("uvOffset", glm::vec2(0));
            parameters.shaderParameters = readUV("shaderParameters", glm::vec2(0));
            material.ormTexture = StringToWide(description.value("orm", ""));
            material.emissiveTexture = StringToWide(description.value("emissive", ""));
        }
        return material;
    }

    SceneSerializer::MeshDescription ReadMesh(const json& value, const std::string& entityName)
    {
        SceneSerializer::MeshDescription mesh;
        // A Play snapshot stores both: the session id for reuse and the source for later saves.
        if (value.contains("id")) mesh.existing = value.at("id").get<MeshID>();
        if (mesh.existing && !value.contains("source")) return mesh;
        mesh.source = value.value("source", "primitive");
        if (mesh.source == "model" || mesh.source == "asset")
        {
            mesh.path = value.at("path").get<std::string>();
            if (value.contains("material")) mesh.material = ReadMaterial(value.at("material"), entityName + "Material");
        }
        else if (mesh.source == "primitive")
        {
            mesh.primitive = value.value("primitive", "cube");
            mesh.slices = value.value("slices", 32u);
            mesh.stacks = value.value("stacks", 16u);
            if (mesh.slices < 3 || mesh.slices > 256 || mesh.stacks < 2 || mesh.stacks > 256)
            {
                throw std::runtime_error("Sphere detail is outside supported bounds");
            }
            if (mesh.primitive != "plane" && mesh.primitive != "cube" && mesh.primitive != "sphere")
                throw std::runtime_error("Unknown primitive type: " + mesh.primitive);
            if (value.contains("material"))
            {
                mesh.material = ReadMaterial(value.at("material"), entityName + "Material");
            }
        }
        else if (mesh.source != "none")
        {
            throw std::runtime_error("Unknown mesh source: " + mesh.source);
        }
        return mesh;
    }

    // Files inside the project are written relative to it, so the project folder can move.
    std::string ProjectPath(const std::filesystem::path& root, const std::string& path)
    {
        return path.starts_with("uid:") ? path : AssetPaths::MakeProjectRelative(root, path);
    }

    json MaterialToJson(const MaterialDesc& material, const std::filesystem::path& root)
    {
        if (material.IsInstance())
        {
            return json{
                {"name", material.name},
                {"parent", ProjectPath(root, material.parent)},
                {"overrides", MaterialOverridesToJson(material.overrides, root)}
            };
        }
        json value{ { "name", material.name }, { "color", Vec3ToJson(material.color) }, { "roughness", material.roughness } };
        if (!material.albedoTexture.empty()) value["albedo"] = ProjectPath(root, AssetPaths::ToUtf8(material.albedoTexture));
        if (!material.normalTexture.empty()) value["normal"] = ProjectPath(root, AssetPaths::ToUtf8(material.normalTexture));
        if (material.surface)
        {
            const auto& base = *material.surface;
            const auto& parameters = base.defaults;
            auto& description = value["surface"];
            description = {
                {"shader", AssetPaths::ToUtf8(base.program.file)},
                {"vertexEntry", base.program.vertexEntry},
                {"pixelEntry", base.program.pixelEntry},
                {"editorVariant", base.program.editorVariant},
                {"maskedVariant", base.program.maskedVariant},
                {"mode", base.mode == SurfaceMode::Masked ? "masked" : "opaque"},
                {"twoSided", base.twoSided},
                {"renderState", RenderStateToJson(base.renderState)},
                {"alpha", parameters.baseColor.a},
                {"normalStrength", parameters.normalStrength},
                {"aoStrength", parameters.aoStrength},
                {"alphaCutoff", parameters.alphaCutoff},
                {"emissiveColor", Vec3ToJson(parameters.emissiveColor)},
                {"emissiveIntensity", parameters.emissiveIntensity},
                {"emissiveLightRange", parameters.emissiveLightRange},
                {"uvScale", {parameters.uvScale.x, parameters.uvScale.y}},
                {"uvOffset", {parameters.uvOffset.x, parameters.uvOffset.y}}
            };
            if (parameters.shaderParameters != glm::vec2(0.0f))
            {
                description["shaderParameters"] = {parameters.shaderParameters.x, parameters.shaderParameters.y};
            }
            if (parameters.metallic)
            {
                description["metallic"] = *parameters.metallic;
            }
            if (!material.ormTexture.empty())
            {
                description["orm"] = ProjectPath(root, AssetPaths::ToUtf8(material.ormTexture));
            }
            if (!material.emissiveTexture.empty())
            {
                description["emissive"] = ProjectPath(root, AssetPaths::ToUtf8(material.emissiveTexture));
            }
        }
        return value;
    }

    json MeshToJson(const SceneSerializer::MeshDescription& mesh, const std::filesystem::path& root)
    {
        json value{ { "source", mesh.source } };
        if (mesh.source == "model" || mesh.source == "asset")
        {
            value["path"] = ProjectPath(root, mesh.path);
        }
        else if (mesh.source == "primitive")
        {
            value["primitive"] = mesh.primitive;
            if (mesh.primitive == "sphere")
            {
                value["slices"] = mesh.slices;
                value["stacks"] = mesh.stacks;
            }
        }
        if (mesh.material) value["material"] = MaterialToJson(*mesh.material, root);
        return value;
    }

    json TerrainToJson(const TerrainComponent& terrain, const std::filesystem::path& root)
    {
        json value = Terrain::ToJson(terrain);
        for (const char* key : { "heightmap", "weightmap" })
            if (value.contains(key) && value[key].is_string()) value[key] = ProjectPath(root, value[key].get<std::string>());
        if (value.contains("layers"))
            for (auto& layer : value["layers"])
                for (const char* key : { "albedo", "normal" })
                    if (layer.contains(key) && layer[key].is_string()) layer[key] = ProjectPath(root, layer[key].get<std::string>());
        return value;
    }

    MeshID CreateMesh(ResourceManager& resources, const SceneSerializer::MeshDescription& mesh)
    {
        if (mesh.existing)
        {
            return *mesh.existing;
        }
        if (mesh.source == "none")
        {
            return 0;
        }
        if (mesh.source == "asset")
        {
            return resources.LoadStaticMesh(mesh.path);
        }
        if (mesh.source == "model")
        {
            return resources.LoadMesh(mesh.path, true);
        }
        if (!mesh.material)
        {
            return resources.LoadBuiltinMesh(mesh.primitive, mesh.slices, mesh.stacks);
        }
        const MaterialID material = resources.CreateTexturedMaterial(*mesh.material);
        if (mesh.primitive == "plane") return resources.CreatePlane(material);
        if (mesh.primitive == "sphere") return resources.CreateSphere(material, mesh.slices, mesh.stacks);
        return resources.CreateCube(material);
    }

    const char* RigidbodyTypeToString(RigidbodyType type)
    {
        switch (type)
        {
        case RigidbodyType::Static:
            return "static";
        case RigidbodyType::Dynamic:
            return "dynamic";
        case RigidbodyType::Kinematic:
            return "kinematic";
        default:
            return "dynamic";
        }
    }

    RigidbodyType JsonToRigidbodyType(const json& value)
    {
        const std::string type = value.get<std::string>();
        if (type == "static") return RigidbodyType::Static;
        if (type == "kinematic") return RigidbodyType::Kinematic;
        return RigidbodyType::Dynamic;
    }

    const char* ColliderTypeToString(ColliderType type)
    {
        switch (type)
        {
        case ColliderType::AABB:
            return "aabb";
        case ColliderType::Sphere:
            return "sphere";
        default:
            return "aabb";
        }
    }

    ColliderType JsonToColliderType(const json& value)
    {
        const std::string type = value.get<std::string>();
        if (type == "sphere") return ColliderType::Sphere;
        return ColliderType::AABB;
    }

    json TransformToJson(const TransformComponent& transform)
    {
        return json{
            { "position", Vec3ToJson(transform.position) },
            { "rotation", Vec3ToJson(transform.rotation) },
            { "scale", Vec3ToJson(transform.scale) }
        };
    }

    TransformComponent JsonToTransform(const json& value)
    {
        TransformComponent transform;
        transform.position = JsonToVec3(value.value("position", json::array()), glm::vec3(0.0f));
        transform.rotation = JsonToVec3(value.value("rotation", json::array()), glm::vec3(0.0f));
        transform.scale = JsonToVec3(value.value("scale", json::array()), glm::vec3(1.0f));
        return transform;
    }

    json CameraToJson(const CameraComponent& camera)
    {
        return json{
            { "fov", camera.fov },
            { "nearZ", camera.nearZ },
            { "farZ", camera.farZ },
            { "aspectRatio", camera.aspectRatio }
        };
    }

    CameraComponent JsonToCamera(const json& value)
    {
        CameraComponent camera;
        camera.fov = value.value("fov", 1.8f);
        camera.nearZ = value.value("nearZ", 0.1f);
        camera.farZ = value.value("farZ", 1500.0f);
        camera.aspectRatio = value.value("aspectRatio", 4.0f / 3.0f);
        return camera;
    }

    json AmbientLightToJson(const AmbientLightComponent& light)
    {
        return {{"color", Vec3ToJson(light.color)}, {"intensity", light.intensity}, {"enabled", light.enabled}};
    }

    AmbientLightComponent AmbientLightFromJson(const json& value)
    {
        AmbientLightComponent light;
        light.color = JsonToVec3(value.value("color", json::array()), light.color);
        light.intensity = value.value("intensity", light.intensity);
        light.enabled = value.value("enabled", light.enabled);
        if (!std::isfinite(light.intensity) || light.intensity < 0.0f ||
            !std::isfinite(light.color.x) || !std::isfinite(light.color.y) || !std::isfinite(light.color.z))
        {
            throw std::runtime_error("Ambient light requires a finite color and nonnegative intensity");
        }
        return light;
    }

    json DirectionalLightToJson(const DirectionalLightComponent& light)
    {
        return json{
            { "color", Vec3ToJson(light.color) },
            { "intensity", light.intensity },
            { "enabled", light.enabled }
        };
    }

    DirectionalLightComponent JsonToDirectionalLight(const json& value)
    {
        DirectionalLightComponent light;
        light.color = JsonToVec3(value.value("color", json::array()), glm::vec3(1.0f));
        light.intensity = value.value("intensity", 1.0f);
        light.enabled = value.value("enabled", true);
        return light;
    }

    json PointLightToJson(const PointLightComponent& light)
    {
        return json{
            { "color", Vec3ToJson(light.color) },
            { "intensity", light.intensity },
            { "falloffStart", light.falloffStart },
            { "falloffEnd", light.falloffEnd },
            { "enabled", light.enabled }
        };
    }

    PointLightComponent JsonToPointLight(const json& value)
    {
        PointLightComponent light;
        light.color = JsonToVec3(value.value("color", json::array()), glm::vec3(1.0f));
        light.intensity = value.value("intensity", 1.0f);
        light.falloffStart = value.value("falloffStart", 1.0f);
        light.falloffEnd = value.value("falloffEnd", 25.0f);
        light.enabled = value.value("enabled", true);
        return light;
    }

    json SpotLightToJson(const SpotLightComponent& light)
    {
        return json{
            { "color", Vec3ToJson(light.color) },
            { "intensity", light.intensity },
            { "falloffStart", light.falloffStart },
            { "falloffEnd", light.falloffEnd },
            { "spotPower", light.spotPower },
            { "enabled", light.enabled }
        };
    }

    SpotLightComponent JsonToSpotLight(const json& value)
    {
        SpotLightComponent light;
        light.color = JsonToVec3(value.value("color", json::array()), glm::vec3(1.0f));
        light.intensity = value.value("intensity", 1.0f);
        light.falloffStart = value.value("falloffStart", 1.0f);
        light.falloffEnd = value.value("falloffEnd", 35.0f);
        light.spotPower = value.value("spotPower", 32.0f);
        light.enabled = value.value("enabled", true);
        return light;
    }

    json RigidbodyToJson(const RigidbodyComponent& body)
    {
        return json{
            { "type", RigidbodyTypeToString(body.type) },
            { "velocity", Vec3ToJson(body.velocity) },
            { "acceleration", Vec3ToJson(body.acceleration) },
            { "mass", body.mass },
            { "useGravity", body.useGravity }
        };
    }

    RigidbodyComponent JsonToRigidbody(const json& value)
    {
        RigidbodyComponent body;
        body.type = JsonToRigidbodyType(value.value("type", json("dynamic")));
        body.velocity = JsonToVec3(value.value("velocity", json::array()), glm::vec3(0.0f));
        body.acceleration = JsonToVec3(value.value("acceleration", json::array()), glm::vec3(0.0f));
        body.mass = value.value("mass", 1.0f);
        body.useGravity = value.value("useGravity", true);
        return body;
    }

    json ColliderToJson(const ColliderComponent& collider)
    {
        return json{
            { "type", ColliderTypeToString(collider.type) },
            { "offset", Vec3ToJson(collider.offset) },
            { "halfExtents", Vec3ToJson(collider.halfExtents) },
            { "radius", collider.radius },
            { "isTrigger", collider.isTrigger },
            { "restitution", collider.restitution },
            { "friction", collider.friction }
        };
    }

    ColliderComponent JsonToCollider(const json& value)
    {
        ColliderComponent collider;
        collider.type = JsonToColliderType(value.value("type", json("aabb")));
        collider.offset = JsonToVec3(value.value("offset", json::array()), glm::vec3(0.0f));
        collider.halfExtents = JsonToVec3(value.value("halfExtents", json::array()), glm::vec3(0.5f));
        collider.radius = value.value("radius", 0.5f);
        collider.isTrigger = value.value("isTrigger", false);
        collider.restitution = value.value("restitution", 0.0f);
        collider.friction = value.value("friction", 0.5f);
        return collider;
    }

#if defined(LSENGINE_WITH_NAVIGATION)
    json NavigationCostsToJson(const Navigation::AreaCosts& costs)
    {
        json value = json::array();
        for (const float cost : costs)
        {
            value.push_back(cost);
        }
        return value;
    }

    Navigation::AreaCosts NavigationCostsFromJson(const json& value, const char* field)
    {
        Navigation::AreaCosts costs = Navigation::DefaultAreaCosts();
        if (!value.contains(field))
        {
            return costs;
        }
        const auto& serialized = value.at(field);
        if (!serialized.is_array() || serialized.size() != Navigation::AreaCount)
        {
            throw std::runtime_error(std::string(field) + " must contain 16 area costs");
        }
        for (size_t index = 0; index < costs.size(); ++index)
        {
            costs[index] = serialized.at(index).get<float>();
        }
        return costs;
    }

    json NavigationRegionToJson(const Navigation::NavMeshRegionComponent& region)
    {
        return json{
            { "boundsMin", Vec3ToJson(region.boundsMin) }, { "boundsMax", Vec3ToJson(region.boundsMax) },
            { "cellSize", region.cellSize }, { "cellHeight", region.cellHeight }, { "tileSize", region.tileSize },
            { "agentRadius", region.agentRadius }, { "agentHeight", region.agentHeight },
            { "agentMaxClimb", region.agentMaxClimb }, { "agentMaxSlope", region.agentMaxSlope },
            { "regionMinSize", region.regionMinSize }, { "regionMergeSize", region.regionMergeSize },
            { "edgeMaxLength", region.edgeMaxLength }, { "edgeMaxError", region.edgeMaxError },
            { "verticesPerPolygon", region.verticesPerPolygon },
            { "detailSampleDistance", region.detailSampleDistance },
            { "detailSampleMaxError", region.detailSampleMaxError },
            { "queryNodePoolSize", region.queryNodePoolSize }, { "assetPath", region.assetPath },
            { "areaCosts", NavigationCostsToJson(region.areaCosts) }, { "revision", region.revision }
        };
    }

    Navigation::NavMeshRegionComponent NavigationRegionFromJson(const json& value)
    {
        Navigation::NavMeshRegionComponent region;
        region.boundsMin = JsonToVec3(value.value("boundsMin", json::array()), region.boundsMin);
        region.boundsMax = JsonToVec3(value.value("boundsMax", json::array()), region.boundsMax);
        region.cellSize = value.value("cellSize", region.cellSize);
        region.cellHeight = value.value("cellHeight", region.cellHeight);
        region.tileSize = value.value("tileSize", region.tileSize);
        region.agentRadius = value.value("agentRadius", region.agentRadius);
        region.agentHeight = value.value("agentHeight", region.agentHeight);
        region.agentMaxClimb = value.value("agentMaxClimb", region.agentMaxClimb);
        region.agentMaxSlope = value.value("agentMaxSlope", region.agentMaxSlope);
        region.regionMinSize = value.value("regionMinSize", region.regionMinSize);
        region.regionMergeSize = value.value("regionMergeSize", region.regionMergeSize);
        region.edgeMaxLength = value.value("edgeMaxLength", region.edgeMaxLength);
        region.edgeMaxError = value.value("edgeMaxError", region.edgeMaxError);
        region.verticesPerPolygon = value.value("verticesPerPolygon", region.verticesPerPolygon);
        region.detailSampleDistance = value.value("detailSampleDistance", region.detailSampleDistance);
        region.detailSampleMaxError = value.value("detailSampleMaxError", region.detailSampleMaxError);
        region.queryNodePoolSize = value.value("queryNodePoolSize", region.queryNodePoolSize);
        region.assetPath = value.value("assetPath", region.assetPath);
        region.areaCosts = NavigationCostsFromJson(value, "areaCosts");
        region.revision = value.value("revision", region.revision);
        std::string error;
        if (!Navigation::Validate(region, error))
        {
            throw std::runtime_error(error);
        }
        return region;
    }

    json NavigationSourceToJson(const Navigation::NavMeshSourceComponent& source)
    {
        json result{{ "included", source.included }, { "area", static_cast<uint8_t>(source.area) },
            { "obstacleColumn", source.obstacleColumn }, { "obstacleColumnHeight", source.obstacleColumnHeight }};
        if (source.maxWadingDepth)
        {
            result["maxWadingDepth"] = *source.maxWadingDepth;
        }
        return result;
    }

    Navigation::NavMeshSourceComponent NavigationSourceFromJson(const json& value)
    {
        Navigation::NavMeshSourceComponent source;
        source.included = value.value("included", true);
        const uint32_t area = value.value("area", static_cast<uint32_t>(Navigation::Area::Walkable));
        if (area == 0 || area >= Navigation::AreaCount)
        {
            throw std::runtime_error("Navigation source area must be in [1, 15]");
        }
        source.area = static_cast<Navigation::Area>(area);
        source.obstacleColumn = value.value("obstacleColumn", false);
        source.obstacleColumnHeight = value.value("obstacleColumnHeight", source.obstacleColumnHeight);
        if (value.contains("maxWadingDepth"))
        {
            const float depth = value.at("maxWadingDepth").get<float>();
            if (!std::isfinite(depth) || depth < 0.0f)
            {
                throw std::runtime_error("Navigation source maxWadingDepth must be finite and non-negative");
            }
            source.maxWadingDepth = depth;
        }
        return source;
    }

    json NavigationAgentToJson(const Navigation::NavAgentComponent& agent)
    {
        return json{
            { "radius", agent.radius }, { "height", agent.height }, { "destination", Vec3ToJson(agent.destination) },
            { "hasDestination", agent.hasDestination }, { "allowedAreas", agent.allowedAreas },
            { "areaCosts", NavigationCostsToJson(agent.areaCosts) }, { "searchExtents", Vec3ToJson(agent.searchExtents) },
            { "maxPathPolygons", agent.maxPathPolygons }, { "maxStraightPathPoints", agent.maxStraightPathPoints }
        };
    }

    Navigation::NavAgentComponent NavigationAgentFromJson(const json& value)
    {
        Navigation::NavAgentComponent agent;
        agent.radius = value.value("radius", agent.radius);
        agent.height = value.value("height", agent.height);
        agent.destination = JsonToVec3(value.value("destination", json::array()), agent.destination);
        agent.hasDestination = value.value("hasDestination", false);
        agent.allowedAreas = value.value("allowedAreas", agent.allowedAreas);
        agent.areaCosts = NavigationCostsFromJson(value, "areaCosts");
        agent.searchExtents = JsonToVec3(value.value("searchExtents", json::array()), agent.searchExtents);
        agent.maxPathPolygons = value.value("maxPathPolygons", agent.maxPathPolygons);
        agent.maxStraightPathPoints = value.value("maxStraightPathPoints", agent.maxStraightPathPoints);
        std::string error;
        if (!Navigation::Validate(agent, error))
        {
            throw std::runtime_error(error);
        }
        return agent;
    }

    json NavigationFollowerToJson(const Navigation::NavMeshFollowerComponent& follower)
    {
        return json{
            { "enabled", follower.enabled }, { "groundOffset", follower.groundOffset },
            { "speed", follower.speed }, { "acceleration", follower.acceleration },
            { "stoppingDistance", follower.stoppingDistance }, { "waypointTolerance", follower.waypointTolerance },
            { "turnSpeed", follower.turnSpeed }, { "turnTolerance", follower.turnTolerance },
            { "facingYawOffset", follower.facingYawOffset }, { "avoidAgents", follower.avoidAgents }
        };
    }

    Navigation::NavMeshFollowerComponent NavigationFollowerFromJson(const json& value)
    {
        Navigation::NavMeshFollowerComponent follower;
        follower.enabled = value.value("enabled", true);
        follower.groundOffset = value.value("groundOffset", follower.groundOffset);
        follower.speed = value.value("speed", follower.speed);
        follower.acceleration = value.value("acceleration", follower.acceleration);
        follower.stoppingDistance = value.value("stoppingDistance", follower.stoppingDistance);
        follower.waypointTolerance = value.value("waypointTolerance", follower.waypointTolerance);
        follower.turnSpeed = value.value("turnSpeed", follower.turnSpeed);
        follower.turnTolerance = value.value("turnTolerance", follower.turnTolerance);
        follower.facingYawOffset = value.value("facingYawOffset", follower.facingYawOffset);
        follower.avoidAgents = value.value("avoidAgents", follower.avoidAgents);
        std::string error;
        if (!Navigation::Validate(follower, error))
        {
            throw std::runtime_error(error);
        }
        return follower;
    }
#endif
}

namespace
{
    json AnimationToJson(const AnimationSettings& animation)
    {
        return {
            {"clip", animation.clip},
            {"playOnStart", animation.playOnStart},
            {"loop", animation.loop},
            {"speed", animation.speed},
            {"graph", animation.graph},
            {"demoController", animation.demoController}
        };
    }

    AnimationSettings AnimationFromJson(const json& value)
    {
        if (!value.is_object())
        {
            throw std::runtime_error("Animation must be an object");
        }
        AnimationSettings settings;
        settings.clip = value.value("clip", std::string());
        settings.playOnStart = value.value("playOnStart", true);
        settings.loop = value.value("loop", true);
        settings.speed = value.value("speed", 1.0f);
        settings.graph = value.value("graph", std::string());
        settings.demoController = value.value("demoController", false);
        if (!std::isfinite(settings.speed) || settings.speed < 0.0f)
        {
            throw std::runtime_error("Animation speed must be finite and nonnegative");
        }
        return settings;
    }

    json ScriptToJson(const ScriptComponent& script, const std::filesystem::path& root)
    {
        json parameters = json::object();
        for (const auto& [name, value] : script.parameters)
        {
            json item;
            item["type"] = ScriptValueType(value);
            std::visit([&](const auto& v)
            {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, glm::vec3>) item["value"] = Vec3ToJson(v);
                else item["value"] = v;
            }, value);
            parameters[name] = std::move(item);
        }
        return { { "path", AssetPaths::ScriptPath(root, script.path) },
            { "enabled", script.enabled }, { "parameters", std::move(parameters) } };
    }
    ScriptComponent ScriptFromJson(const json& value)
    {
        if (!value.is_object()) throw std::runtime_error("Script must be an object");
        ScriptComponent result;
        result.path = AssetPaths::NormalizeScriptPath(value.at("path").get<std::string>());
        result.enabled = value.value("enabled", true);
        const auto parameters = value.value("parameters", json::object());
        if (!parameters.is_object() || parameters.size() > 64) throw std::runtime_error("Script parameters must contain at most 64 named values");
        for (auto it = parameters.begin(); it != parameters.end(); ++it)
        {
            if (it.key().empty() || it.key().size() > 128 || it.key().find('\0') != std::string::npos)
                throw std::runtime_error("Invalid script parameter name");
            const auto type = it.value().at("type").get<std::string>();
            const auto& data = it.value().at("value");
            ScriptValue parameter;
            if (type == "bool" && data.is_boolean()) parameter = data.get<bool>();
            else if (type == "number" && data.is_number() && std::isfinite(data.get<double>())) parameter = data.get<double>();
            else if (type == "string" && data.is_string() && data.get_ref<const std::string&>().size() <= 4096) parameter = data.get<std::string>();
            else if (type == "Vec3" && data.is_array() && data.size() == 3)
            {
                glm::vec3 vector;
                for (int axis = 0; axis < 3; ++axis)
                {
                    if (!data[axis].is_number() || !std::isfinite(data[axis].get<float>()))
                        throw std::runtime_error("Script Vec3 must contain finite numbers");
                    vector[axis] = data[axis].get<float>();
                }
                parameter = vector;
            }
            else throw std::runtime_error("Unsupported or incompatible script parameter: " + it.key());
            result.parameters.emplace(it.key(), std::move(parameter));
        }
        return result;
    }
    template<glm::length_t Count>
    glm::vec<Count, float> ReadUIVector(const json& object, const char* name, glm::vec<Count, float> fallback)
    {
        if (!object.contains(name))
        {
            return fallback;
        }
        const auto& array = object.at(name);
        if (!array.is_array() || array.size() != Count)
        {
            throw std::runtime_error(std::string("Invalid UI vector: ") + name);
        }
        for (glm::length_t index = 0; index < Count; ++index)
        {
            fallback[index] = array.at(index).get<float>();
            if (!std::isfinite(fallback[index]))
            {
                throw std::runtime_error(std::string("Non-finite UI vector: ") + name);
            }
        }
        return fallback;
    }

    template<glm::length_t Count>
    json WriteUIVector(const glm::vec<Count, float>& value)
    {
        json result = json::array();
        for (glm::length_t index = 0; index < Count; ++index)
        {
            result.push_back(value[index]);
        }
        return result;
    }

    constexpr std::array UIStateNames{"normal", "hover", "pressed", "disabled"};

    UIVisual ReadUIVisual(const json& value, UIVisual fallback)
    {
        fallback.texture = value.value("texture", fallback.texture);
        fallback.color = ReadUIVector(value, "color", fallback.color);
        return fallback;
    }

    json WriteUIVisual(const UIVisual& visual, const std::filesystem::path& root)
    {
        const auto texture = visual.texture.starts_with("uid:") || visual.texture.empty() ? visual.texture :
            AssetPaths::MakeProjectRelative(root, visual.texture);
        return {{"texture", texture}, {"color", WriteUIVector(visual.color)}};
    }

    void ReadUI(const json& value, SceneSerializer::EntityDescription& entity)
    {
        if (value.contains("canvas"))
        {
            auto& canvas = entity.canvas.emplace();
            canvas.referenceSize = ReadUIVector(value.at("canvas"), "referenceSize", canvas.referenceSize);
            if (canvas.referenceSize.x <= 0 || canvas.referenceSize.y <= 0)
            {
                throw std::runtime_error("Canvas reference resolution must be positive");
            }
        }
        if (value.contains("rectTransform"))
        {
            const auto& source = value.at("rectTransform");
            auto& rect = entity.rectTransform.emplace();
            rect.id = source.value("id", std::string());
            rect.parent = source.value("parent", std::string());
            rect.position = ReadUIVector(source, "position", rect.position);
            rect.size = ReadUIVector(source, "size", rect.size);
            rect.scale = ReadUIVector(source, "scale", rect.scale);
            rect.pivot = ReadUIVector(source, "pivot", rect.pivot);
            rect.anchorMin = ReadUIVector(source, "anchorMin", rect.anchorMin);
            rect.anchorMax = ReadUIVector(source, "anchorMax", rect.anchorMax);
            rect.rotation = source.value("rotation", 0.0f);
            rect.order = source.value("order", 0);
            rect.visible = source.value("visible", true);
            rect.blocksRaycast = source.value("blocksRaycast", false);
            rect.pauseMenu = source.value("pauseMenu", false);
            if (!std::isfinite(rect.rotation))
            {
                throw std::runtime_error("Non-finite UI rotation");
            }
        }
        if (value.contains("uiImage"))
        {
            const auto& source = value.at("uiImage");
            auto& image = entity.uiImage.emplace();
            image.visual = ReadUIVisual(source, image.visual);
            image.uvMin = ReadUIVector(source, "uvMin", image.uvMin);
            image.uvMax = ReadUIVector(source, "uvMax", image.uvMax);
        }
        if (value.contains("uiText"))
        {
            const auto& source = value.at("uiText");
            auto& text = entity.uiText.emplace();
            text.text = source.value("text", text.text);
            text.font = source.value("font", text.font);
            text.fontSize = source.value("fontSize", text.fontSize);
            text.color = ReadUIVector(source, "color", text.color);
            text.alignment = ReadUIVector(source, "alignment", text.alignment);
            if (!std::isfinite(text.fontSize) || text.fontSize <= 0)
            {
                throw std::runtime_error("UI font size must be positive and finite");
            }
        }
        if (value.contains("uiButton"))
        {
            const auto& source = value.at("uiButton");
            auto& button = entity.uiButton.emplace();
            button.interactable = source.value("interactable", true);
            for (size_t index = 0; index < UIStateNames.size(); ++index)
            {
                if (source.contains(UIStateNames[index]))
                {
                    button.states[index] = ReadUIVisual(source.at(UIStateNames[index]), button.states[index]);
                }
            }
        }
        if (!entity.rectTransform && (entity.canvas || entity.uiImage || entity.uiButton || entity.uiText))
        {
            entity.rectTransform.emplace();
        }
    }

    void WriteUI(json& result, const entt::registry& registry, entt::entity entity, const std::filesystem::path& root)
    {
        if (const auto* canvas = registry.try_get<CanvasComponent>(entity))
        {
            result["canvas"] = {{"referenceSize", WriteUIVector(canvas->referenceSize)}};
        }
        if (const auto* rect = registry.try_get<RectTransformComponent>(entity))
        {
            result["rectTransform"] = {{"id", rect->id}, {"parent", rect->parent},
                {"position", WriteUIVector(rect->position)}, {"size", WriteUIVector(rect->size)},
                {"scale", WriteUIVector(rect->scale)}, {"pivot", WriteUIVector(rect->pivot)},
                {"anchorMin", WriteUIVector(rect->anchorMin)}, {"anchorMax", WriteUIVector(rect->anchorMax)},
                {"rotation", rect->rotation}, {"order", rect->order}, {"visible", rect->visible},
                {"blocksRaycast", rect->blocksRaycast}};
            if (rect->pauseMenu)
            {
                result["rectTransform"]["pauseMenu"] = true;
            }
        }
        if (const auto* image = registry.try_get<UIImageComponent>(entity))
        {
            auto value = WriteUIVisual(image->visual, root);
            value["uvMin"] = WriteUIVector(image->uvMin);
            value["uvMax"] = WriteUIVector(image->uvMax);
            result["uiImage"] = std::move(value);
        }
        if (const auto* text = registry.try_get<UITextComponent>(entity))
        {
            result["uiText"] = {{"text", text->text}, {"font", text->font}, {"fontSize", text->fontSize},
                {"color", WriteUIVector(text->color)}, {"alignment", WriteUIVector(text->alignment)}};
        }
        if (const auto* button = registry.try_get<UIButtonComponent>(entity))
        {
            auto& value = result["uiButton"];
            value["interactable"] = button->interactable;
            for (size_t index = 0; index < UIStateNames.size(); ++index)
            {
                value[UIStateNames[index]] = WriteUIVisual(button->states[index], root);
            }
        }
    }

    SceneSerializer::EntityDescription ReadEntity(const json& value, const std::string& defaultTag)
    {
        if (!value.is_object()) throw std::runtime_error("Entity must be an object");
#if !defined(LSENGINE_WITH_NAVIGATION)
        for (const char* field : { "navMeshRegion", "navMeshSource", "navAgent", "navMeshFollower" })
        {
            if (value.contains(field))
            {
                throw std::runtime_error("Scene requires LSEnableNavigation=true");
            }
        }
#endif
        SceneSerializer::EntityDescription entity;
        entity.tag = value.value("tag", defaultTag);
        entity.transform = JsonToTransform(value.value("transform", json::object()));
        ReadUI(value, entity);
        if (value.contains("renderOrder"))
        {
            entity.renderOrder = RenderOrderComponent{value.at("renderOrder").get<int>()};
        }
        if (value.contains("materialComponent"))
        {
            entity.hasMaterialComponent = true;
            entity.materialAsset = value.at("materialComponent").at("asset").get<std::string>();
        }
        if (value.contains("mesh")) entity.mesh = ReadMesh(value.at("mesh"), entity.tag);
        if (value.contains("camera")) entity.camera = JsonToCamera(value.at("camera"));
        if (value.contains("ambientLight"))
        {
            entity.ambientLight = AmbientLightFromJson(value.at("ambientLight"));
        }
        if (value.contains("directionalLight")) entity.directionalLight = JsonToDirectionalLight(value.at("directionalLight"));
        // Migrate legacy scenes once; explicit rotation always takes precedence.
        if (entity.directionalLight && value.at("directionalLight").contains("direction") &&
            (!value.contains("transform") || !value.at("transform").contains("rotation")))
        {
            const glm::vec3 direction = SafeNormalize(
                JsonToVec3(value.at("directionalLight").at("direction"), glm::vec3(0, 0, 1)), glm::vec3(0, 0, 1));
            entity.transform.rotation = glm::vec3(std::asin(glm::clamp(-direction.y, -1.0f, 1.0f)),
                std::atan2(direction.x, direction.z), 0);
        }
        if (value.contains("pointLight")) entity.pointLight = JsonToPointLight(value.at("pointLight"));
        if (value.contains("spotLight")) entity.spotLight = JsonToSpotLight(value.at("spotLight"));
        if (entity.spotLight && value.at("spotLight").contains("direction") &&
            (!value.contains("transform") || !value.at("transform").contains("rotation")))
        {
            const glm::vec3 direction = SafeNormalize(
                JsonToVec3(value.at("spotLight").at("direction"), glm::vec3(0, -1, 0)), glm::vec3(0, -1, 0));
            entity.transform.rotation = glm::vec3(std::asin(glm::clamp(-direction.y, -1.0f, 1.0f)),
                std::atan2(direction.x, direction.z), 0);
        }
        if (value.contains("rigidbody")) entity.rigidbody = JsonToRigidbody(value.at("rigidbody"));
        if (value.contains("collider")) entity.collider = JsonToCollider(value.at("collider"));
        if (value.contains("animation"))
        {
            entity.animation = AnimationFromJson(value.at("animation"));
        }
        if (value.contains("script")) entity.script = ScriptFromJson(value.at("script"));
        if (value.contains("particleEmitter"))
        {
            const auto& data = value.at("particleEmitter");
            auto& emitter = entity.particleEmitter.emplace();
            emitter.effect = data.value("effect", "");
            emitter.enabled = data.value("enabled", true);
            emitter.autoplay = data.value("autoplay", true);
            emitter.offset = JsonToVec3(data.value("offset", json::array()));
            emitter.scale = data.value("scale", 1.0f);
        }
        if (value.contains("terrain"))
        {
            entity.terrain=Terrain::FromJson(value.at("terrain"));
            if(!Terrain::ValidTransform(entity.transform))throw std::runtime_error("Terrain requires translation and positive scale; rotation is unsupported");
        }
#if defined(LSENGINE_WITH_NAVIGATION)
        if (value.contains("navMeshRegion"))
        {
            entity.navigationRegion = NavigationRegionFromJson(value.at("navMeshRegion"));
        }
        if (value.contains("navMeshSource"))
        {
            entity.navigationSource = NavigationSourceFromJson(value.at("navMeshSource"));
        }
        if (value.contains("navAgent"))
        {
            entity.navigationAgent = NavigationAgentFromJson(value.at("navAgent"));
        }
        if (value.contains("navMeshFollower"))
        {
            entity.navigationFollower = NavigationFollowerFromJson(value.at("navMeshFollower"));
        }
#endif
        return entity;
    }
}
 
namespace
{
    json SerializeEntity(const entt::registry& registry, entt::entity entity, const std::filesystem::path& root,
        bool keepRuntimeMeshIds, bool portableOnly, size_t& runtimeOnlyMeshes)
    {
        const auto& tag = registry.get<TagComponent>(entity);
        const auto& transform = registry.get<TransformComponent>(entity);

        json serializedEntity;
        serializedEntity["tag"] = tag.tag;
        serializedEntity["transform"] = TransformToJson(transform);
        WriteUI(serializedEntity, registry, entity, root);
        if (const auto* order = registry.try_get<RenderOrderComponent>(entity))
        {
            serializedEntity["renderOrder"] = order->layer;
        }

        if (const auto* mesh = registry.try_get<MeshComponent>(entity))
        {
            const auto* source = registry.try_get<MeshSourceComponent>(entity);
            if (mesh->meshID && !source)
            {
                ++runtimeOnlyMeshes;
            }
            // Session ids mean nothing in another process: portable files omit such meshes.
            if (source || !mesh->meshID || !portableOnly)
            {
                json value = source ? MeshToJson(source->mesh, root) : json::object();
                if (!source && !mesh->meshID)
                {
                    value["source"] = "none";
                }
                else if (mesh->meshID && (!source || keepRuntimeMeshIds))
                {
                    value["id"] = mesh->meshID;
                }
                serializedEntity["mesh"] = std::move(value);
            }
        }

        if (const auto* material = registry.try_get<MaterialComponent>(entity))
        {
            serializedEntity["materialComponent"] = {{"asset", material->assetPath.empty() ? std::string() : ProjectPath(root, material->assetPath)}};
        }

        if (const auto* camera = registry.try_get<CameraComponent>(entity))
        {
            serializedEntity["camera"] = CameraToJson(*camera);
        }

        if (const auto* light = registry.try_get<AmbientLightComponent>(entity))
        {
            serializedEntity["ambientLight"] = AmbientLightToJson(*light);
        }

        if (const auto* light = registry.try_get<DirectionalLightComponent>(entity))
        {
            serializedEntity["directionalLight"] = DirectionalLightToJson(*light);
        }

        if (const auto* light = registry.try_get<PointLightComponent>(entity))
        {
            serializedEntity["pointLight"] = PointLightToJson(*light);
        }

        if (const auto* light = registry.try_get<SpotLightComponent>(entity))
        {
            serializedEntity["spotLight"] = SpotLightToJson(*light);
        }

        if (const auto* body = registry.try_get<RigidbodyComponent>(entity))
        {
            serializedEntity["rigidbody"] = RigidbodyToJson(*body);
        }

        if (const auto* collider = registry.try_get<ColliderComponent>(entity))
        {
            serializedEntity["collider"] = ColliderToJson(*collider);
        }
        if (const auto* animation = registry.try_get<AnimationComponent>(entity))
        {
            serializedEntity["animation"] = AnimationToJson(animation->settings);
        }
        if (const auto* emitter = registry.try_get<ParticleEmitterComponent>(entity))
        {
            serializedEntity["particleEmitter"] = {
                {"effect", ProjectPath(root, emitter->effect)}, {"enabled", emitter->enabled},
                {"autoplay", emitter->autoplay}, {"offset", Vec3ToJson(emitter->offset)}, {"scale", emitter->scale}
            };
        }
        if (const auto* script = registry.try_get<ScriptComponent>(entity))
        {
            serializedEntity["script"] = ScriptToJson(*script, root);
        }
        if (const auto* terrain = registry.try_get<TerrainComponent>(entity))
        {
            serializedEntity["terrain"] = TerrainToJson(*terrain, root);
        }
#if defined(LSENGINE_WITH_NAVIGATION)
        if (const auto* region = registry.try_get<Navigation::NavMeshRegionComponent>(entity))
        {
            serializedEntity["navMeshRegion"] = NavigationRegionToJson(*region);
        }
        if (const auto* source = registry.try_get<Navigation::NavMeshSourceComponent>(entity))
        {
            serializedEntity["navMeshSource"] = NavigationSourceToJson(*source);
        }
        if (const auto* agent = registry.try_get<Navigation::NavAgentComponent>(entity))
        {
            serializedEntity["navAgent"] = NavigationAgentToJson(*agent);
        }
        if (const auto* follower = registry.try_get<Navigation::NavMeshFollowerComponent>(entity))
        {
            serializedEntity["navMeshFollower"] = NavigationFollowerToJson(*follower);
        }
#endif

        return serializedEntity;
    }
}

void SceneSerializer::SavePrefab(const entt::registry& registry, entt::entity entity,
    const std::filesystem::path& file, const std::filesystem::path& assetRoot)
{
    size_t runtimeOnlyMeshes = 0;
    const auto value = SerializeEntity(registry, entity, assetRoot, false, true, runtimeOnlyMeshes);
    if (runtimeOnlyMeshes)
    {
        throw std::runtime_error("Assign a mesh asset before saving this entity as a prefab");
    }
    std::ofstream output(file);
    output << value.dump(2) << '\n';
    output.close();
    if (!output)
    {
        throw std::runtime_error("Failed to save prefab: " + AssetPaths::ToUtf8(file));
    }
}

size_t SceneSerializer::Save(const World& world, const std::string& path, const std::filesystem::path& assetRoot,
    bool keepRuntimeMeshIds, bool portableOnly)
{
    const auto root = assetRoot.empty() ? AssetPaths::FindRoot() : assetRoot;
    json scene;
    scene["version"] = 1;
    scene["name"] = AssetPaths::ToUtf8(AssetPaths::FromUtf8(path).stem());
    scene["entities"] = json::array();
    size_t runtimeOnlyMeshes = 0;

    auto view = world.registry.view<TagComponent, TransformComponent>();
    // EnTT iterates newest first; write entities in creation order so load/save keeps the file order.
    std::vector<entt::entity> entities(view.begin(), view.end());
    std::reverse(entities.begin(), entities.end());
    for (entt::entity entity : entities)
    {
        scene["entities"].push_back(SerializeEntity(world.registry, entity, root, keepRuntimeMeshIds,
            portableOnly, runtimeOnlyMeshes));
    }

    std::ofstream out(AssetPaths::FromUtf8(path));
    if (!out)
        throw std::runtime_error("Failed to open scene file for writing: " + path);

    out << scene.dump(2) << '\n';
    return runtimeOnlyMeshes;
}

void SceneSerializer::Load(World& world, const std::string& path)
{
    ResourceManager resources;
    Load(world, resources, path);
}

SceneSerializer::SceneData SceneSerializer::Read(const std::string& path, bool cacheRuntimeResources)
try
{
    ZoneScopedN("Scene CPU read parse and validate");
    std::ifstream in(std::filesystem::path(StringToWide(path)));
    if (!in) throw std::runtime_error("Failed to open scene file for reading: " + path);
    json scene;
    in >> scene;
    SceneData data;
    // Use a reference: value("entities", ...) copied the entire JSON tree.
    if (!scene.is_object() || !scene.contains("entities"))
    {
        throw std::runtime_error("Scene must contain an entities array");
    }
    const auto& entities = scene.at("entities");
    if (!entities.is_array()) throw std::runtime_error("Scene entities must be an array");
    data.entities.reserve(entities.size());
    for (const auto& value : entities)
    {
        auto entity = ReadEntity(value, "Entity");
        if (cacheRuntimeResources && entity.mesh && entity.mesh->material && !entity.mesh->existing)
        {
            entity.runtimeResourceKey = path + ":" + std::to_string(data.entities.size()) + ":" + value.at("mesh").dump();
        }
        data.entities.push_back(std::move(entity));
    }
    // A scene can put its camera last. Publish camera and lights before mesh
    // batches, so progressive rendering has a valid view from the first batch.
    const auto priority = [](const EntityDescription& entity)
    {
        if (entity.camera)
        {
            return 0;
        }
        return entity.ambientLight || entity.directionalLight || entity.pointLight || entity.spotLight ? 1 : 2;
    };
    std::stable_sort(data.entities.begin(), data.entities.end(), [&](const auto& a, const auto& b)
        { return priority(a) < priority(b); });
    return data; // The large JSON tree is destroyed on the reading worker.
}
catch (const std::exception& error)
{
    throw std::runtime_error(path + ": " + error.what());
}

SceneSerializer::EntityDescription SceneSerializer::ReadPrefab(const std::filesystem::path& file, const std::string& defaultTag)
try
{
    std::ifstream in(file);
    if (!in) throw std::runtime_error("Failed to open prefab: " + AssetPaths::ToUtf8(file));
    if (std::filesystem::file_size(file) > 1024 * 1024) throw std::runtime_error("Prefab exceeds 1 MiB");
    json value;
    try { in >> value; }
    catch (const json::exception& error) { throw std::runtime_error("Prefab JSON error: " + std::string(error.what())); }
    // Mesh IDs are runtime handles of one session; a template must describe its mesh.
    if (value.is_object() && value.contains("mesh") && value.at("mesh").contains("id"))
        throw std::runtime_error("Prefab mesh must use source/primitive or a model path, not a runtime id");
    if (value.is_object() && value.contains("camera")) throw std::runtime_error("Prefabs cannot contain a camera");
    return ReadEntity(value, defaultTag);
}
catch (const std::exception& error)
{
    throw std::runtime_error(AssetPaths::ToUtf8(file) + ": " + error.what());
}

void SceneSerializer::Instantiate(entt::registry& registry, entt::entity entity, ResourceManager& resources,
    const EntityDescription& description)
{
    registry.emplace<TagComponent>(entity, TagComponent{ description.tag });
    registry.emplace<TransformComponent>(entity, description.transform);
    if (description.canvas)
    {
        registry.emplace<CanvasComponent>(entity, *description.canvas);
    }
    if (description.rectTransform)
    {
        auto rect = *description.rectTransform;
        for (const auto other : registry.view<RectTransformComponent>())
        {
            if (!rect.id.empty() && registry.get<RectTransformComponent>(other).id == rect.id)
            {
                rect.id = ProjectAssets::NewUID();
                break;
            }
        }
        registry.emplace<RectTransformComponent>(entity, std::move(rect));
    }
    if (description.uiImage)
    {
        registry.emplace<UIImageComponent>(entity, *description.uiImage);
    }
    if (description.uiText)
    {
        registry.emplace<UITextComponent>(entity, *description.uiText);
    }
    if (description.uiButton)
    {
        registry.emplace<UIButtonComponent>(entity, *description.uiButton);
    }
    if (description.renderOrder)
    {
        registry.emplace<RenderOrderComponent>(entity, *description.renderOrder);
    }
    if (description.mesh)
    {
        MeshComponent component{};
        try
        {
            const auto& mesh = *description.mesh;
            const auto& resourceKey = description.runtimeResourceKey;
            if (!resourceKey.empty() && mesh.source == "primitive")
            {
                component.meshID = resources.LoadRuntimeScenePrimitive(resourceKey, mesh.primitive, *mesh.material,
                    mesh.slices, mesh.stacks);
            }
            else
            {
                component.meshID = CreateMesh(resources, mesh);
            }
            if (description.mesh->source != "primitive" && description.mesh->material)
            {
                component.inlineMaterial = resourceKey.empty() ? resources.CreateTexturedMaterial(*mesh.material) :
                    resources.LoadRuntimeSceneMaterial(resourceKey, *mesh.material);
            }
        }
        catch (const std::exception& error)
        {
            component.error = error.what();
        }
        registry.emplace<MeshComponent>(entity, std::move(component));
        if (!description.mesh->source.empty())
        {
            auto source = *description.mesh;
            source.existing.reset();
            registry.emplace<MeshSourceComponent>(entity, MeshSourceComponent{ std::move(source) });
        }
    }
    if (description.hasMaterialComponent || !description.materialAsset.empty())
    {
        MaterialComponent component;
        component.assetPath = description.materialAsset;
        try
        {
            if (!component.assetPath.empty())
            {
                component.material = resources.LoadMaterialAsset(component.assetPath);
            }
        }
        catch (const std::exception& error)
        {
            component.error = error.what();
            std::cerr << component.error << '\n';
        }
        registry.emplace<MaterialComponent>(entity, std::move(component));
    }
    if (description.camera) registry.emplace<CameraComponent>(entity, *description.camera);
    if (description.ambientLight)
    {
        registry.emplace<AmbientLightComponent>(entity, *description.ambientLight);
    }
    if (description.directionalLight) registry.emplace<DirectionalLightComponent>(entity, *description.directionalLight);
    if (description.pointLight) registry.emplace<PointLightComponent>(entity, *description.pointLight);
    if (description.spotLight) registry.emplace<SpotLightComponent>(entity, *description.spotLight);
    if (description.rigidbody) registry.emplace<RigidbodyComponent>(entity, *description.rigidbody);
    if (description.collider) registry.emplace<ColliderComponent>(entity, *description.collider);
    if (description.animation)
    {
        registry.emplace<AnimationComponent>(entity).settings = *description.animation;
    }
    if (description.script) registry.emplace<ScriptComponent>(entity, *description.script);
    if (description.particleEmitter)
    {
        registry.emplace<ParticleEmitterComponent>(entity, *description.particleEmitter);
    }
    if (description.terrain) registry.emplace<TerrainComponent>(entity, *description.terrain);
#if defined(LSENGINE_WITH_NAVIGATION)
    if (description.navigationRegion)
    {
        registry.emplace<Navigation::NavMeshRegionComponent>(entity, *description.navigationRegion);
    }
    if (description.navigationSource)
    {
        registry.emplace<Navigation::NavMeshSourceComponent>(entity, *description.navigationSource);
    }
    if (description.navigationAgent)
    {
        registry.emplace<Navigation::NavAgentComponent>(entity, *description.navigationAgent);
    }
    if (description.navigationFollower)
    {
        registry.emplace<Navigation::NavMeshFollowerComponent>(entity, *description.navigationFollower);
    }
#endif
}

void SceneSerializer::CreateEntity(World& world, ResourceManager& resources, const EntityDescription& description)
{
    const entt::entity entity = world.registry.create();
    try { Instantiate(world.registry, entity, resources, description); }
    catch (...) { world.registry.destroy(entity); throw; }
}

void SceneSerializer::Load(World& world, ResourceManager& resources, const std::string& path)
{
    auto data = Read(path);
    world.registry.clear();
    for (const auto& entity : data.entities) CreateEntity(world, resources, entity);
}

MeshID SceneSerializer::RequestMesh(ResourceManager& resources, const MeshDescription& mesh)
{
    return CreateMesh(resources, mesh);
}

MaterialDesc SceneSerializer::ReadMaterialAsset(const std::filesystem::path& file)
{
    try
    {
        if (ProjectAssets::IsResource(file))
        {
            const auto asset = ProjectAssets::Inspect(file);
            if (asset.type != "Material")
            {
                throw std::runtime_error("Expected Material, found " + asset.type);
            }
            std::ifstream stream(file, std::ios::binary);
            return ReadMaterial(json::parse(stream).at("data"), asset.name);
        }
        std::ifstream stream(file, std::ios::binary);
        if (!stream)
        {
            throw std::runtime_error("Cannot open material");
        }
        const auto document = json::parse(stream);
        if (document.at("version") != 1)
        {
            throw std::runtime_error("Unsupported material file version");
        }
        return ReadMaterial(document.at("material"), AssetPaths::ToUtf8(file.stem()));
    }
    catch (const std::exception& error)
    {
        throw std::runtime_error(AssetPaths::ToUtf8(file) + ": " + error.what());
    }
}

namespace
{
    // Keeps a material file on the inheritance chain while its parents resolve.
    class MaterialLoadChainEntry
    {
    public:
        MaterialLoadChainEntry(std::vector<std::filesystem::path>& chain, const std::filesystem::path& file)
            : mChain(chain)
        {
            const auto equivalent = [&](const std::filesystem::path& entry)
            {
                return _wcsicmp(entry.lexically_normal().c_str(), file.lexically_normal().c_str()) == 0;
            };
            const auto repeated = std::find_if(mChain.begin(), mChain.end(), equivalent);
            if (repeated != mChain.end())
            {
                std::string cycle;
                for (auto entry = repeated; entry != mChain.end(); ++entry)
                {
                    cycle += AssetPaths::ToUtf8(entry->filename()) + " -> ";
                }
                cycle += AssetPaths::ToUtf8(file.filename());
                throw std::runtime_error("Material inheritance cycle: " + cycle);
            }
            mChain.push_back(file);
        }

        ~MaterialLoadChainEntry()
        {
            mChain.pop_back();
        }

        MaterialLoadChainEntry(const MaterialLoadChainEntry&) = delete;
        MaterialLoadChainEntry& operator=(const MaterialLoadChainEntry&) = delete;

    private:
        std::vector<std::filesystem::path>& mChain;
    };
}

MaterialID ResourceManager::LoadMaterialAsset(const std::string& path)
{
    const auto file = ResolveProjectAsset(path, "Material");
    // The chain is checked before the cache: a file that is being saved is never reused stale.
    MaterialLoadChainEntry chainEntry(mMaterialLoadChain, file);
    const auto key = file.native();
    const auto cached = mMaterialAssets.find(key);
    if (cached != mMaterialAssets.end())
    {
        return cached->second;
    }
    // Stamped before reading: an edit that lands during the read is seen by the next reload pass.
    RecordMaterialStamp(file);
    const MaterialDesc description = SceneSerializer::ReadMaterialAsset(file);
    MaterialID material = 0;
    try
    {
        material = CreateTexturedMaterial(description);
    }
    catch (const std::exception& error)
    {
        throw std::runtime_error(AssetPaths::ToUtf8(file) + ": " + error.what());
    }
    mMaterialAssets.emplace(key, material);
    return material;
}

void ResourceManager::RecordMaterialStamp(const std::filesystem::path& file)
{
    MaterialFileStamp stamp;
    std::error_code error;
    stamp.time = std::filesystem::last_write_time(file, error);
    if (!error)
    {
        stamp.size = std::filesystem::file_size(file, error);
    }
    mMaterialStamps[file.native()] = stamp;
}

std::string ResourceManager::GetMaterialAssetError(const std::string& path) const
{
    try
    {
        const auto stamp = mMaterialStamps.find(ResolveProjectAsset(path, "Material").native());
        return stamp == mMaterialStamps.end() ? std::string() : stamp->second.error;
    }
    catch (const std::exception& error)
    {
        return error.what();
    }
}

ResourceManager::MaterialReloadResult ResourceManager::ReloadChangedMaterialAssets()
{
    ZoneScopedN("Material hot reload scan");
    MaterialReloadResult result;
    // Rebuilding may load new parent files into mMaterialAssets: iterate over a snapshot.
    const std::vector<std::pair<std::wstring, MaterialID>> assets(mMaterialAssets.begin(), mMaterialAssets.end());
    for (const auto& [key, material] : assets)
    {
        const std::filesystem::path file(key);
        std::error_code error;
        const auto time = std::filesystem::last_write_time(file, error);
        if (error)
        {
            continue; // Missing or locked by an editor mid-save: keep the running version, try again later.
        }
        const auto size = std::filesystem::file_size(file, error);
        if (error)
        {
            continue;
        }
        MaterialFileStamp& stamp = mMaterialStamps[key];
        if (stamp.time == time && stamp.size == size)
        {
            continue;
        }
        stamp.time = time;
        stamp.size = size;
        const std::string name = AssetPaths::ToUtf8(file);
        try
        {
            const MaterialDesc description = SceneSerializer::ReadMaterialAsset(file);
            std::optional<BuiltMaterial> replacement;
            {
                MaterialLoadChainEntry chainEntry(mMaterialLoadChain, file);
                replacement = BuildTexturedMaterial(description);
            }
            // Rejects a new parent that would close a cycle before anything is replaced.
            StoreMaterial(material, std::move(*replacement), description);
            stamp.error.clear();
            result.reloaded.push_back(name);
        }
        catch (const std::exception& reloadError)
        {
            const std::string message = reloadError.what();
            stamp.error = message.rfind(name, 0) == 0 ? message : name + ": " + message;
            result.errors.push_back(stamp.error);
        }
    }
    return result;
}

void ResourceManager::SaveMaterialAsset(const std::string& path, const MaterialDesc& description)
try
{
    const auto file = path.starts_with("uid:") ? ResolveProjectAsset(path, "Material") : AssetPaths::Resolve(mSearch->root, path);
    const auto data = MaterialToJson(description, mSearch->root);
    const bool resource = ProjectAssets::IsResource(file);
    const auto uid = resource && std::filesystem::exists(file)
        ? PersistentAssetReference(path, "Material").substr(4) : (resource ? ProjectAssets::NewUID() : std::string());
    const auto document = resource
        ? json{{"version", 2}, {"type", "Material"}, {"uid", uid}, {"data", data}}
        : json{{"version", 1}, {"material", data}};
    const auto text = document.dump(2);
    // Resolving the parents before writing rejects missing parents and cycles through this file.
    std::optional<BuiltMaterial> replacement;
    {
        MaterialLoadChainEntry chainEntry(mMaterialLoadChain, file);
        replacement = BuildTexturedMaterial(description);
    }
    const auto cached = mMaterialAssets.find(file.native());
    if (cached != mMaterialAssets.end() && replacement->parent != 0 &&
        (replacement->parent == cached->second || IsMaterialAncestor(cached->second, replacement->parent)))
    {
        throw std::runtime_error("Material inheritance cycle: '" + description.parent + "' already inherits from this file");
    }

    auto temporary = file;
    temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
    try
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        stream << text << '\n';
        stream.close();
        if (!MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            throw std::system_error(GetLastError(), std::system_category(), "Cannot replace material file");
        }
    }
    catch (...)
    {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
    if (resource && !mSearch->root.empty())
    {
        RefreshAssetIndex();
    }
    if (cached != mMaterialAssets.end())
    {
        // Every entity using this file and every instance inheriting from it see the change.
        StoreMaterial(cached->second, std::move(*replacement), description);
        // The engine's own write is not an external edit: hot reload must not apply it again.
        RecordMaterialStamp(file);
    }
}
catch (const std::exception& error)
{
    throw std::runtime_error(path + ": " + error.what());
}

namespace
{
    json ReadResource(const std::filesystem::path& file)
    {
        std::ifstream stream(file, std::ios::binary);
        if (!stream)
        {
            throw std::runtime_error(AssetPaths::ToUtf8(file) + ": resource file is missing");
        }
        try
        {
            auto document = json::parse(stream);
            if (document.at("version") != 2)
            {
                throw std::runtime_error("unsupported resource version");
            }
            const auto type = document.at("type").get<std::string>();
            if (type != "StaticMesh" && type != "Material" && type != "Texture" &&
                type != AnimationStateMachine::ResourceType && type != ParticleEffect::ResourceType)
            {
                throw std::runtime_error("unsupported resource type " + type);
            }
            const auto uid = document.at("uid").get<std::string>();
            if (uid.size() != 32 || uid.find_first_not_of("0123456789abcdef") != std::string::npos ||
                !document.at("data").is_object())
            {
                throw std::runtime_error("invalid UID or resource data");
            }
            return document;
        }
        catch (const std::exception& error)
        {
            throw std::runtime_error(AssetPaths::ToUtf8(file) + ": " + error.what());
        }
    }

    void WriteResource(const std::filesystem::path& file, const json& document)
    {
        auto temporary = file;
        temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId());
        try
        {
            std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
            stream.exceptions(std::ios::badbit | std::ios::failbit);
            stream << document.dump(2) << '\n';
            stream.close();
            if (!MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            {
                throw std::system_error(GetLastError(), std::system_category(), "Cannot save resource");
            }
        }
        catch (...)
        {
            std::error_code error;
            std::filesystem::remove(temporary, error);
            throw;
        }
    }
}

bool ProjectAssets::IsResource(const std::filesystem::path& file)
{
    return _wcsicmp(file.extension().c_str(), L".lsres") == 0;
}

ProjectAsset ProjectAssets::Inspect(const std::filesystem::path& file)
{
    const auto document = ReadResource(file);
    return {file, document.at("uid"), document.at("type"),
        document.at("data").value("name", AssetPaths::ToUtf8(file.stem())),
        document.at("data").value("source", std::string())};
}

std::string ProjectAssets::NewUID()
{
    GUID value{};
    if (FAILED(CoCreateGuid(&value)))
    {
        throw std::runtime_error("Cannot generate resource UID");
    }
    constexpr char digits[] = "0123456789abcdef";
    std::string uid;
    for (const auto byte : std::span(reinterpret_cast<const unsigned char*>(&value), sizeof(value)))
    {
        uid += digits[byte >> 4];
        uid += digits[byte & 15];
    }
    return uid;
}

void ProjectAssets::Scan(const std::filesystem::path& root)
{
    mEntries.clear();
    mByUID.clear();
    mDuplicates.clear();
    if (root.empty())
    {
        return;
    }
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator iterator(root, std::filesystem::directory_options::skip_permission_denied, error), end;
        iterator != end && !error; iterator.increment(error))
    {
        const auto& entry = *iterator;
        if (entry.is_directory(error))
        {
            const auto name = entry.path().filename().wstring();
            if (name.starts_with(L".") || name == L"x64" || name == L"Temp" || name == L"Debug" || name == L"Release")
            {
                iterator.disable_recursion_pending();
            }
            continue;
        }
        if (!IsResource(entry.path()))
        {
            continue;
        }
        try
        {
            auto asset = Inspect(entry.path());
            if (!mByUID.emplace(asset.uid, mEntries.size()).second)
            {
                mDuplicates.insert(asset.uid);
                std::cerr << "Duplicate resource UID " << asset.uid << ": " << AssetPaths::ToUtf8(asset.file) << '\n';
            }
            mEntries.push_back(std::move(asset));
        }
        catch (const std::exception& assetError)
        {
            std::cerr << assetError.what() << '\n';
        }
    }
}

std::filesystem::path ProjectAssets::Resolve(const std::filesystem::path& root,
    const std::string& reference, std::string_view expectedType) const
{
    std::filesystem::path file;
    if (reference.starts_with("uid:"))
    {
        const auto uid = reference.substr(4);
        const auto found = mByUID.find(uid);
        if (mDuplicates.contains(uid) || found == mByUID.end())
        {
            throw std::runtime_error(reference + (mDuplicates.contains(uid) ? ": duplicate UID" : ": resource missing"));
        }
        const auto& entry = mEntries[found->second];
        if (!expectedType.empty() && entry.type != expectedType)
        {
            throw std::runtime_error(reference + ": expected " + std::string(expectedType) + ", found " + entry.type);
        }
        return entry.file;
    }
    else
    {
        file = AssetPaths::Resolve(root, reference);
    }
    if (IsResource(file))
    {
        const auto asset = Inspect(file);
        if (mDuplicates.contains(asset.uid))
        {
            throw std::runtime_error(AssetPaths::ToUtf8(file) + ": duplicate UID " + asset.uid);
        }
        if (!expectedType.empty() && asset.type != expectedType)
        {
            throw std::runtime_error(AssetPaths::ToUtf8(file) + ": expected " + std::string(expectedType) + ", found " + asset.type);
        }
    }
    else if (expectedType == "StaticMesh" || (expectedType == "Material" && _wcsicmp(file.extension().c_str(), L".lsmaterial") != 0))
    {
        throw std::runtime_error(AssetPaths::ToUtf8(file) + ": incompatible resource type");
    }
    return file;
}

std::string ResourceManager::RegisterAssetSource(const std::filesystem::path& source, std::string_view type)
{
    if ((type != "Texture" && type != "StaticMesh") || !std::filesystem::is_regular_file(source) ||
        !AssetPaths::IsInside(mSearch->root, source))
    {
        throw std::runtime_error("Choose a source file inside the project");
    }
    const std::string projectPath = AssetPaths::MakeProjectRelative(mSearch->root, AssetPaths::ToUtf8(source));
    for (const auto& entry : mProjectAssets.Entries())
    {
        if (entry.type == type && entry.source == projectPath)
        {
            return "uid:" + entry.uid;
        }
    }
    auto file = source;
    file += L".lsres";
    if (std::filesystem::exists(file))
    {
        const auto entry = ProjectAssets::Inspect(file);
        if (entry.type != type)
        {
            throw std::runtime_error("Resource descriptor already exists with a different type");
        }
        RefreshAssetIndex();
        return "uid:" + entry.uid;
    }
    const auto uid = ProjectAssets::NewUID();
    json data{
        {"name", AssetPaths::ToUtf8(source.stem())},
        {"source", projectPath}
    };
    if (type == "StaticMesh")
    {
        data["bakeNodes"] = true;
    }
    WriteResource(file, json{{"version", 2}, {"type", type}, {"uid", uid}, {"data", data}});
    RefreshAssetIndex();
    return "uid:" + uid;
}

void ResourceManager::RefreshAssetIndex()
{
    mProjectAssets.Scan(mSearch->root);
}


std::shared_ptr<const ParticleEffect> ResourceManager::LoadParticleEffect(const std::string& reference)
{
    std::string label = reference;
    try
    {
        const auto file = ResolveProjectAsset(reference, ParticleEffect::ResourceType);
        if (const auto found = mParticleEffects.find(file); found != mParticleEffects.end())
        {
            return found->second;
        }
        const auto document = ReadResource(file);
        const auto& data = document.at("data");
        auto effect = std::make_shared<ParticleEffect>();
        effect->name = data.value("name", file.stem().string());
        label = effect->name;
        const auto& emitters = data.at("emitters");
        if (!emitters.is_array() || emitters.empty() || emitters.size() > 16)
        {
            throw std::invalid_argument("expected 1 to 16 emitters");
        }
        std::vector<std::pair<std::wstring, bool>> textures;
        for (const auto& source : emitters)
        {
            const auto checked = [](const json& value, float minimum, float maximum, const char* field)
            {
                const auto number = value.get<float>();
                if (!std::isfinite(number) || number < minimum || number > maximum)
                {
                    throw std::invalid_argument(std::string(field) + " is out of range");
                }
                return number;
            };
            const auto vector = [&](const char* field, glm::vec3 fallback, float minimum)
            {
                if (!source.contains(field))
                {
                    return fallback;
                }
                const auto& value = source.at(field);
                if (!value.is_array() || value.size() != 3)
                {
                    throw std::invalid_argument(std::string(field) + " must have three numbers");
                }
                return glm::vec3(checked(value[0], minimum, 1000, field),
                    checked(value[1], minimum, 1000, field), checked(value[2], minimum, 1000, field));
            };
            const auto color = [&](const char* field, glm::vec4 fallback)
            {
                if (!source.contains(field))
                {
                    return fallback;
                }
                const auto& value = source.at(field);
                if (!value.is_array() || value.size() != 4)
                {
                    throw std::invalid_argument(std::string(field) + " must be RGBA");
                }
                return glm::vec4(checked(value[0], 0, 1, field), checked(value[1], 0, 1, field),
                    checked(value[2], 0, 1, field), checked(value[3], 0, 1, field));
            };
            const auto pair = [&](const char* field, glm::vec2 fallback, float minimum, float maximum)
            {
                if (!source.contains(field))
                {
                    return fallback;
                }
                const auto& value = source.at(field);
                if (!value.is_array() || value.size() != 2)
                {
                    throw std::invalid_argument(std::string(field) + " must have two numbers");
                }
                return glm::vec2(checked(value[0], minimum, maximum, field), checked(value[1], minimum, maximum, field));
            };
            const auto integer = [](const json& value, int minimum, int maximum, const char* field)
            {
                if (!value.is_number_integer() || value < minimum || value > maximum)
                {
                    throw std::invalid_argument(std::string(field) + " is out of range");
                }
                return value.get<uint32_t>();
            };
            auto& emitter = effect->emitters.emplace_back();
            const auto blend = source.value("blend", "alpha");
            const auto space = source.value("space", "world");
            if ((blend != "alpha" && blend != "additive") || (space != "local" && space != "world"))
            {
                throw std::invalid_argument("expected alpha/additive blend and local/world space");
            }
            emitter.local = space == "local";
            emitter.offset = vector("offset", {}, -1000);
            emitter.positionSpread = vector("positionSpread", {}, 0);
            emitter.velocity = vector("velocity", {}, -1000);
            emitter.velocitySpread = vector("velocitySpread", {}, 0);
            emitter.acceleration = vector("acceleration", {}, -1000);
            emitter.startColor = color("startColor", emitter.startColor);
            emitter.endColor = color("endColor", emitter.endColor);
            emitter.lifetime = pair("lifetime", emitter.lifetime, 0.01f, 60.0f);
            emitter.size = pair("size", emitter.size, 0.0f, 100.0f);
            emitter.rate = checked(source.value("rate", json(0)), 0, 4096, "rate");
            emitter.duration = checked(source.value("duration", json(0)), 0, 600, "duration");
            emitter.limit = integer(source.value("limit", json(128)), 1, 512, "limit");
            emitter.burst = integer(source.value("burst", json(0)), 0, 512, "burst");
            if (source.contains("atlas"))
            {
                const auto& grid = source.at("atlas");
                if (!grid.is_array() || grid.size() != 2)
                {
                    throw std::invalid_argument("atlas must contain columns and rows");
                }
                emitter.atlas = {integer(grid[0], 1, 32, "atlas columns"), integer(grid[1], 1, 32, "atlas rows")};
            }
            if (emitter.lifetime.x > emitter.lifetime.y || (emitter.rate == 0.0f && emitter.burst == 0))
            {
                throw std::invalid_argument("invalid lifetime range or empty emission");
            }
            const auto texture = source.at("texture").get<std::string>();
            const auto path = texture.starts_with("uid:") || ProjectAssets::IsResource(AssetPaths::FromUtf8(texture))
                ? ResolveTextureAsset(texture) : ResolveAssetPath(texture);
            if (!std::filesystem::is_regular_file(path))
            {
                throw std::invalid_argument("texture is missing: " + texture);
            }
            textures.emplace_back(path.wstring(), blend == "additive");
        }
        for (size_t index = 0; index < textures.size(); ++index)
        {
            const auto& [texture, additive] = textures[index];
            const std::wstring key = texture + (additive ? L"|additive" : L"|alpha");
            auto found = mParticleMaterials.find(key);
            if (found == mParticleMaterials.end())
            {
                MaterialDesc material;
                material.name = "VuoksaSystem";
                material.albedoTexture = texture;
                auto& base = material.surface.emplace();
                base.program.file = L"Shaders/Particle.hlsl";
                base.renderState = MaterialRenderState::AlphaBlend();
                if (additive)
                {
                    base.renderState.destinationColor = BlendFactor::One;
                }
                base.twoSided = true;
                found = mParticleMaterials.emplace(key, CreateTexturedMaterial(material)).first;
            }
            effect->emitters[index].material = found->second;
        }
        mParticleEffects.emplace(file, effect);
        return effect;
    }
    catch (const std::exception& error)
    {
        throw std::runtime_error("VuoksaSystem " + label + ": " + error.what());
    }
}

AnimationStateMachine ResourceManager::LoadAnimationGraphAsset(const std::string& reference) const
{
    const auto file = ResolveProjectAsset(reference, AnimationStateMachine::ResourceType);
    try
    {
        return ReadAnimationGraph(ReadResource(file).at("data"));
    }
    catch (const std::exception& error)
    {
        throw std::runtime_error(AssetPaths::ToUtf8(file) + ": " + error.what());
    }
}

std::string ResourceManager::SaveAnimationGraphAsset(const std::string& reference, const AnimationStateMachine& graph)
{
    const auto data = WriteAnimationGraph(graph);
    const auto file = reference.starts_with("uid:") ?
        ResolveProjectAsset(reference, AnimationStateMachine::ResourceType) : ResolveAssetPath(reference);
    if (!ProjectAssets::IsResource(file) || !AssetPaths::IsInside(AssetPaths::FindRoot(), file))
    {
        throw std::runtime_error("Choose a .lsres file inside the project");
    }
    const bool created = !std::filesystem::exists(file);
    std::string uid = created ? ProjectAssets::NewUID() : ProjectAssets::Inspect(file).uid;
    if (!created && ProjectAssets::Inspect(file).type != AnimationStateMachine::ResourceType)
    {
        throw std::runtime_error("The resource already belongs to a different asset type");
    }
    std::filesystem::create_directories(file.parent_path());
    WriteResource(file, json{{"version", 2}, {"type", AnimationStateMachine::ResourceType}, {"uid", uid}, {"data", data}});
    if (created)
    {
        RefreshAssetIndex();
    }
    return "uid:" + uid;
}

std::filesystem::path ResourceManager::ResolveProjectAsset(const std::string& reference, std::string_view type) const
{
    const auto file = mProjectAssets.Resolve(mSearch->root, reference, type);
    if (reference.starts_with("uid:") && !std::filesystem::is_regular_file(file))
    {
        mProjectAssets.Scan(mSearch->root);
        return mProjectAssets.Resolve(mSearch->root, reference, type);
    }
    return file;
}

std::string ResourceManager::PersistentAssetReference(const std::string& reference, std::string_view type) const
{
    const auto file = ResolveProjectAsset(reference, type);
    if (ProjectAssets::IsResource(file))
    {
        return "uid:" + ProjectAssets::Inspect(file).uid;
    }
    return ProjectPath(mSearch->root, AssetPaths::ToUtf8(file));
}

std::filesystem::path ResourceManager::ResolveTextureAsset(const std::string& reference) const
{
    const auto file = ResolveProjectAsset(reference, "Texture");
    return ResolveAssetPath(ReadResource(file).at("data").at("source").get<std::string>());
}

MeshID ResourceManager::LoadStaticMesh(const std::string& reference)
{
    const auto file = ResolveProjectAsset(reference, "StaticMesh");
    const auto document = ReadResource(file);
    const auto& data = document.at("data");
    const auto source = data.at("source").get<std::string>();
    const auto slots = data.value("slots", std::vector<std::string>{});
    std::vector<MaterialID> materials;
    materials.reserve(slots.size());
    for (const auto& slot : slots)
    {
        materials.push_back(slot.empty() ? 0 : LoadMaterialAsset(slot));
    }
    const auto nodes = data.value("nodes", std::vector<std::string>{});
    const std::string variant = document.at("uid").get<std::string>() + data.value("nodes", json::array()).dump();
    const auto importedSurfaceShader = StringToWide(data.value("importedSurfaceShader", ""));
    const MeshID mesh = LoadMesh(source, true, data.value("bakeNodes", true), variant, nodes, importedSurfaceShader);
    for (uint32_t index = 0; index < materials.size(); ++index)
    {
        SetSubmeshMaterial(mesh, index, materials[index]);
    }
    return mesh;
}

std::string ResourceManager::ReadMeshSource(const std::string& reference) const
{
    return ReadResource(ResolveProjectAsset(reference, "StaticMesh")).at("data").at("source").get<std::string>();
}

std::vector<std::string> ResourceManager::ReadMeshDefaults(const std::string& reference) const
{
    const auto file = ResolveProjectAsset(reference, "StaticMesh");
    return ReadResource(file).at("data").value("slots", std::vector<std::string>{});
}

void ResourceManager::SaveMeshDefaults(const std::string& reference, const std::vector<std::string>& slots)
{
    const auto file = ResolveProjectAsset(reference, "StaticMesh");
    auto document = ReadResource(file);
    auto& data = document.at("data");
    const MeshID mesh = LoadStaticMesh(reference);
    const auto& geometry = GetMesh(mesh);
    if (geometry.submeshes.size() != slots.size())
    {
        throw std::runtime_error("Slot count does not match the loaded mesh");
    }
    std::vector<MaterialID> materials;
    for (const auto& slot : slots)
    {
        materials.push_back(slot.empty() ? 0 : LoadMaterialAsset(slot));
    }
    data["slots"] = slots;
    WriteResource(file, document);
    for (uint32_t index = 0; index < materials.size(); ++index)
    {
        SetSubmeshMaterial(mesh, index, materials[index]);
    }
}
