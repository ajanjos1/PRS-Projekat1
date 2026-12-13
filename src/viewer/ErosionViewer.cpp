// Prikaz erodiranog terena kroz OpenGL forward renderer (biblioteka RendererLib).
//
// Tok: visine u metrima (prije i poslije simulacije) → TerrainGenerator::BuildHeightfieldFromElevation (bez ikakvog
// dodatnog zaglađivanja ili proceduralne erozije renderera) → TerrainMeshBuilder → RenderItem u sceni. Razlika
// Δh = poslije − prije ide u vrhove mreže, pa terrain.frag može obojiti eroziju (crveno) i taloženje (plavo).
//
// Renderer učitava shadere relativno na tekući folder ("assets/shaders/..."), zato se za vrijeme prikaza tekući
// folder privremeno prebaci u runtimeDirectory (CMake tamo kopira assets/shaders i config/settings.json).

#include "ErosionViewer.hpp"

#include "app/Application.h"
#include "assets/AssetImporter.h"
#include "core/Camera.h"
#include "core/IInputProvider.h"
#include "core/Material.h"
#include "core/MeshBuffer.h"
#include "core/ShaderProgram.h"
#include "core/Texture2D.h"
#include "scene/LightBuilder.h"
#include "scene/RenderItem.h"
#include "scene/Scene.h"
#include "terrain/TerrainData.h"
#include "terrain/TerrainGenerator.h"
#include "terrain/TerrainMeshBuilder.h"
#include "terrain/TerrainRaycast.h"
#include "ui/UITheme.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <system_error>
#include <vector>

// GLFW/windows.h definiše GetObject kao makro (GetObjectA/W); Scene::GetObject mora ostati ime funkcije.
#undef GetObject

namespace prs::viewer
{
    namespace
    {
        namespace fs = std::filesystem;

        // Mora odgovarati konstantama DEBUG_* u assets/shaders/terrain.frag renderera.
        constexpr int kDebugOff = 0;
        constexpr int kDebugHeight = 1;
        constexpr int kDebugSlope = 2;
        constexpr int kDebugNormals = 3;
        constexpr int kDebugErosion = 9;

        // Paleta renderera boji najniži dio visinskog raspona kao vodu (h01 < ~0.1). Stvarni teren nije more, pa se
        // najniža tačka terena podigne na ovaj dio raspona (niže boje palete se ne koriste).
        constexpr float kPaletteBase = 0.12f;
        constexpr float kWorldSize = 512.0f; // duža stranica terena u jedinicama svijeta renderera

        const float kZoneRoughness[7] = {0.20f, 0.35f, 0.80f, 0.90f, 0.92f, 0.85f, 0.55f};
        const float kZoneMetallic[7] = {0.05f, 0.02f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};

        std::string utf8(const fs::path& p)
        {
            const std::u8string s = p.u8string();
            return std::string(s.begin(), s.end());
        }
        fs::path fromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

        // Vraća tekući folder na staro mjesto i kad prikaz završi greškom.
        class ScopedWorkingDirectory
        {
        public:
            explicit ScopedWorkingDirectory(const fs::path& dir)
            {
                std::error_code ec;
                _previous = fs::current_path(ec);
                if (!ec)
                {
                    fs::current_path(dir, ec);
                    _ok = !ec;
                }
            }
            ~ScopedWorkingDirectory()
            {
                if (_ok)
                {
                    std::error_code ec;
                    fs::current_path(_previous, ec);
                }
            }
            bool ok() const { return _ok; }

        private:
            fs::path _previous;
            bool _ok = false;
        };

        struct ChangeStats
        {
            float lowestMeters = 0.0f;
            float highestMeters = 0.0f;
            float maxLowering = 0.0f;   // [m], pozitivno
            float maxRaise = 0.0f;      // [m]
            float typicalChange = 0.0f; // 98. percentil |Δh| među ćelijama promijenjenim > 1 mm
            long long changedCells = 0;
        };

        ChangeStats computeStats(const ErodedTerrainView& v, const std::vector<float>& delta)
        {
            ChangeStats s;
            const auto [lo0, hi0] = std::minmax_element(v.originalMeters.begin(), v.originalMeters.end());
            const auto [lo1, hi1] = std::minmax_element(v.erodedMeters.begin(), v.erodedMeters.end());
            s.lowestMeters = std::min(*lo0, *lo1);
            s.highestMeters = std::max(*hi0, *hi1);
            std::vector<float> magnitudes;
            magnitudes.reserve(delta.size());
            for (const float d : delta)
            {
                s.maxLowering = std::max(s.maxLowering, -d);
                s.maxRaise = std::max(s.maxRaise, d);
                if (std::abs(d) > 1e-3f)
                    magnitudes.push_back(std::abs(d));
            }
            s.changedCells = static_cast<long long>(magnitudes.size());
            if (!magnitudes.empty())
            {
                const std::size_t k = static_cast<std::size_t>(0.98 * static_cast<double>(magnitudes.size() - 1));
                std::nth_element(magnitudes.begin(), magnitudes.begin() + static_cast<std::ptrdiff_t>(k), magnitudes.end());
                s.typicalChange = magnitudes[k];
            }
            if (s.typicalChange <= 0.0f)
                s.typicalChange = std::max({s.maxLowering, s.maxRaise, 0.01f});
            return s;
        }

        class ErodedTerrainScene : public Scene
        {
        public:
            ErodedTerrainScene(const ErodedTerrainView& view, fs::path launchDirectory)
                : _view(view), _launchDirectory(std::move(launchDirectory))
            {
                std::snprintf(_texturePathInput, sizeof(_texturePathInput), "%s", view.texturePath.c_str());
            }

            bool Setup()
            {
                SetSceneName("Erodirani teren");

                _delta.resize(_view.erodedMeters.size());
                for (std::size_t i = 0; i < _delta.size(); ++i)
                    _delta[i] = _view.erodedMeters[i] - _view.originalMeters[i];
                _stats = computeStats(_view, _delta);
                _erosionRange = _stats.typicalChange;

                _shader = AssetImporter::LoadShader("assets/shaders/terrain.vert", "assets/shaders/terrain.frag");
                if (!_shader || !_shader->IsValid())
                {
                    spdlog::error("[ErosionViewer] Shader terena nije učitan (assets/shaders/terrain.*)");
                    return false;
                }
                _material = std::make_shared<Material>(_shader);
                _materialInstance = std::make_unique<MaterialInstance>(_material);

                SetClearColor({0.45f, 0.65f, 0.88f, 1.0f});
                SetSkyboxVisible(false);
                SetAmbientLight({0.45f, 0.52f, 0.62f}, 0.25f);
                GetLights().SetDirectionalLight(DirectionalLightBuilder()
                                                    .Direction({-0.5f, -1.0f, -0.4f})
                                                    .Color({1.0f, 0.97f, 0.88f})
                                                    .Intensity(4.0f)
                                                    .CastShadow(true)
                                                    .ShadowResolution(2048, 2048)
                                                    .Name("Sunce")
                                                    .Build());

                if (!RebuildMeshes())
                    return false;
                if (!_view.texturePath.empty())
                    LoadTexture(_view.texturePath);

                // Kamera: iznad južnog ruba, pogled prema sjeveru i dolje, cijeli teren u kadru.
                const float extent = std::max(_worldWidth, _worldDepth);
                Camera cam;
                cam.SetPosition({0.0f, _heightScale + 0.42f * extent, 0.5f * _worldDepth + 0.35f * extent});
                cam.SetOrientation(-90.0f, -35.0f);
                SetCamera(cam);
                m_cameraFreeFlySpeed = 0.08f * std::max(_worldWidth, _worldDepth);
                return true;
            }

            void OnUpdate(float deltaTime, IInputProvider& input) override
            {
                UpdateStandardCameraAndPlayer(deltaTime, input, _playerPos, _moveDirXZ);
                if (_needsRebuild)
                {
                    _needsRebuild = false;
                    RebuildMeshes();
                }
                if (_terrainAdded)
                    GetObject(_terrainIndex).mesh = _showOriginal ? _originalMesh.get() : _erodedMesh.get();
                ApplyUniforms();
            }

            bool RaycastSurface(const glm::vec3& origin, const glm::vec3& dir, glm::vec3& outHit) const override
            {
                return TerrainRaycast::Raycast(shownHeightfield(), origin, dir, outHit);
            }

            bool SampleSurfaceHeight(float x, float z, float& outY) const override
            {
                return TerrainRaycast::SampleHeight(shownHeightfield(), x, z, outY);
            }

            bool HasTerrainTab() const override { return true; }
            bool OpenTerrainTabByDefault() const override { return true; }

            void OnTerrainTabUI() override
            {
                if (SectionHeader("Teren"))
                {
                    ImGui::TextWrapped("%s", _view.name.c_str());
                    ImGui::Text("Mreza: %d x %d celija", _view.width, _view.height);
                    ImGui::Text("Celija: %.2f m (%.2f x %.2f km)", _view.cellSizeMeters,
                                _view.cellSizeMeters * _view.width / 1000.0, _view.cellSizeMeters * _view.height / 1000.0);
                    ImGui::Text("Visina: %.1f .. %.1f m", _stats.lowestMeters, _stats.highestMeters);
                    ImGui::Spacing();
                }

                if (SectionHeader("Rezultat erozije"))
                {
                    ImGui::Text("Najvece snizenje: %.3f m", _stats.maxLowering);
                    ImGui::Text("Najvece povisenje: %.3f m", _stats.maxRaise);
                    ImGui::Text("Celija promijenjeno > 1 mm: %lld", _stats.changedCells);
                    ImGui::Spacing();
                    int shown = _showOriginal ? 1 : 0;
                    ImGui::RadioButton("Erodirani teren", &shown, 0);
                    ImGui::SameLine();
                    ImGui::RadioButton("Original", &shown, 1);
                    _showOriginal = (shown == 1);
                    ImGui::Spacing();
                }

                if (SectionHeader("Kamera"))
                {
                    DrawStreetViewControls(_playerPos);
                    ImGui::SetNextItemWidth(-90);
                    if (ImGui::SliderFloat("Visina ociju", &_eyeHeightMeters, 0.5f, 50.0f, "%.1f m", ImGuiSliderFlags_Logarithmic))
                        UpdateWalkingScale();
                    ImGui::PushStyleColor(ImGuiCol_Text, Pal::TextDim);
                    ImGui::TextWrapped("Srednji klik (tockic) + povlacenje: okretanje oko tacke pod kursorom.");
                    ImGui::PopStyleColor();
                    ImGui::Spacing();
                }

                if (SectionHeader("Tekstura (opciono)", false))
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, Pal::TextDim);
                    ImGui::TextWrapped("Slika (PNG/JPG) preko terena, npr. satelitski snimak istog podrucja ili tekstura trave/stijene. "
                                       "Automatski se ucita <ime>.tekstura.png pored height mape.");
                    ImGui::PopStyleColor();
                    ImGui::SetNextItemWidth(-1);
                    ImGui::InputTextWithHint("##texpath", "C:\\put\\do\\slike.png", _texturePathInput, sizeof(_texturePathInput));
                    if (ImGui::Button("Ucitaj"))
                        LoadTexture(_texturePathInput);
                    if (_texture)
                    {
                        ImGui::SameLine();
                        if (ImGui::Button("Ukloni"))
                        {
                            _texture.reset();
                            _materialInstance->SetTexture(TextureSlot::Albedo, nullptr);
                            _textureStatus.clear();
                        }
                    }
                    if (!_textureStatus.empty())
                        ImGui::TextWrapped("%s", _textureStatus.c_str());
                    if (_texture)
                    {
                        static const char* kTexModes[] = {"Preko cijelog terena", "Ponavljaj (plocice)"};
                        ImGui::SetNextItemWidth(-90);
                        ImGui::Combo("Nacin", &_textureMode, kTexModes, IM_ARRAYSIZE(kTexModes));
                        ImGui::SetNextItemWidth(-90);
                        ImGui::SliderFloat("Jacina", &_textureMix, 0.0f, 1.0f, "%.2f");
                        if (_textureMode == 1)
                        {
                            ImGui::SetNextItemWidth(-90);
                            ImGui::SliderFloat("Plocica [m]", &_textureTileMeters, 1.0f, 2000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
                        }
                    }
                    ImGui::Spacing();
                }

                if (SectionHeader("Prikaz"))
                {
                    static const char* kModes[] = {"Teren", "Teren + erozija", "Samo erozija / talozenje", "Visina",
                                                   "Nagib", "Normale"};
                    ImGui::SetNextItemWidth(-1);
                    ImGui::Combo("##mode", &_mode, kModes, IM_ARRAYSIZE(kModes));
                    if (_mode == 1 || _mode == 2)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.35f, 0.30f, 1.0f));
                        ImGui::TextUnformatted("crveno = erozija (snizeno)");
                        ImGui::PopStyleColor();
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.40f, 0.60f, 1.00f, 1.0f));
                        ImGui::TextUnformatted("plavo = talozenje (poviseno)");
                        ImGui::PopStyleColor();
                        const float maxRange = std::max({_stats.maxLowering, _stats.maxRaise, 0.01f});
                        ImGui::SliderFloat("Puna boja od [m]", &_erosionRange, 0.001f, maxRange, "%.3f",
                                           ImGuiSliderFlags_Logarithmic);
                        if (_mode == 1)
                            ImGui::SliderFloat("Jacina boje", &_overlayStrength, 0.05f, 1.0f, "%.2f");
                    }
                    ImGui::SliderFloat("Vertikalno uvecanje", &_verticalExaggeration, 1.0f, 10.0f, "%.1fx");
                    if (ImGui::IsItemDeactivatedAfterEdit())
                        _needsRebuild = true;
                    ImGui::DragFloat("Magla", &_fogDensity, 0.0001f, 0.0f, 0.02f, "%.4f");
                    ImGui::Spacing();
                    ImGui::PushStyleColor(ImGuiCol_Text, Pal::TextDim);
                    ImGui::TextWrapped("Kamera: WASD + mis (TAB oslobadja mis), srednji klik okrece oko tacke pod kursorom, X sakriva panel. Zatvorite prozor za povratak u program.");
                    ImGui::PopStyleColor();
                }
            }

        private:
            bool RebuildMeshes()
            {
                const double realWidth = _view.cellSizeMeters * _view.width;
                const double realDepth = _view.cellSizeMeters * _view.height;
                const double longest = std::max(realWidth, realDepth);
                const float unitsPerMeter = static_cast<float>(kWorldSize / longest);
                _worldWidth = static_cast<float>(realWidth) * unitsPerMeter;
                _worldDepth = static_cast<float>(realDepth) * unitsPerMeter;

                const float lo = _stats.lowestMeters;
                const float hi = std::max(_stats.highestMeters, lo + 0.01f);
                const float referenceMin = lo - kPaletteBase * (hi - lo) / (1.0f - kPaletteBase);
                _heightScale = (hi - referenceMin) * unitsPerMeter * _verticalExaggeration;

                TerrainClassificationSettings classification; // zone samo za hrapavost/metalnost u shaderu
                TerrainGenerator::ElevationGridDesc desc;
                desc.width = static_cast<uint32_t>(_view.width);
                desc.height = static_cast<uint32_t>(_view.height);
                desc.referenceMin = referenceMin;
                desc.referenceMax = hi;
                desc.worldWidth = _worldWidth;
                desc.worldHeight = _worldDepth;
                desc.heightScale = _heightScale;
                desc.elevationDelta = _delta.data();

                desc.elevation = _view.erodedMeters.data();
                TerrainHeightfield eroded = TerrainGenerator::BuildHeightfieldFromElevation(desc, classification);
                desc.elevation = _view.originalMeters.data();
                TerrainHeightfield original = TerrainGenerator::BuildHeightfieldFromElevation(desc, classification);
                if (!eroded.IsValid() || !original.IsValid())
                    return false;

                auto erodedMesh = TerrainMeshBuilder::UploadMeshData(TerrainMeshBuilder::BuildMeshData(eroded));
                auto originalMesh = TerrainMeshBuilder::UploadMeshData(TerrainMeshBuilder::BuildMeshData(original));
                if (!erodedMesh || !originalMesh)
                {
                    spdlog::error("[ErosionViewer] Mreža terena nije poslana na GPU");
                    return false;
                }
                _erodedMesh = std::move(erodedMesh);
                _originalMesh = std::move(originalMesh);
                _erodedField = std::move(eroded);
                _originalField = std::move(original);
                _unitsPerMeter = unitsPerMeter;
                UpdateWalkingScale();

                if (!_terrainAdded)
                {
                    RenderItem item;
                    item.mesh = _erodedMesh.get();
                    item.material = _materialInstance.get();
                    item.flags.castShadow = true;
                    item.flags.receiveShadow = true;
                    _terrainIndex = AddObject(item);
                    _terrainAdded = true;
                }
                GetObject(_terrainIndex).mesh = _showOriginal ? _originalMesh.get() : _erodedMesh.get();
                return true;
            }

            void LoadTexture(const std::string& pathText)
            {
                if (pathText.empty())
                    return;
                fs::path path = fromUtf8(pathText);
                if (path.is_relative())
                    path = _launchDirectory / path; // tekući folder je za vrijeme prikaza folder renderera
                std::error_code ec;
                if (!fs::is_regular_file(path, ec))
                {
                    _textureStatus = "Fajl ne postoji: " + utf8(path);
                    return;
                }
                // Red 0 slike = sjeverni rub terena (kao height mapa), pa se slika ne okreće pri učitavanju.
                auto texture = std::make_shared<Texture2D>(utf8(path), TextureColorSpace::sRGB, SamplerDesc{}, false);
                if (!texture->IsValid())
                {
                    _textureStatus = "Slika nije ucitana (podrzano: PNG, JPG; putanja bez nasih slova).";
                    return;
                }
                _texture = std::move(texture);
                _materialInstance->SetTexture(TextureSlot::Albedo, _texture);
                if (_textureMix <= 0.0f)
                    _textureMix = 1.0f;
                _textureStatus = "Ucitano: " + utf8(path.filename()) + " (" + std::to_string(_texture->GetWidth()) + " x " +
                                 std::to_string(_texture->GetHeight()) + ")";
            }

            const TerrainHeightfield& shownHeightfield() const { return _showOriginal ? _originalField : _erodedField; }

            // Street View: visina očiju i brzina hoda u jedinicama svijeta (vertikala je uvećana kao i teren).
            void UpdateWalkingScale()
            {
                SetFirstPersonEyeHeight(_eyeHeightMeters * _unitsPerMeter * _verticalExaggeration);
                // ~ brzina automobila (20 m/s), Shift ubrzava 3×; teren od nekoliko km se pređe za par minuta
                m_cameraFirstPersonSpeed = std::max(20.0f * _unitsPerMeter, 0.002f * std::max(_worldWidth, _worldDepth));
            }

            void ApplyUniforms() const
            {
                _shader->Bind();
                for (int i = 0; i < 7; ++i)
                {
                    _shader->SetUniform("u_ZoneRoughness[" + std::to_string(i) + "]", kZoneRoughness[i]);
                    _shader->SetUniform("u_ZoneMetallic[" + std::to_string(i) + "]", kZoneMetallic[i]);
                }
                static const int kDebugForMode[] = {kDebugOff, kDebugOff, kDebugErosion, kDebugHeight, kDebugSlope, kDebugNormals};
                _shader->SetUniform("u_DebugView", kDebugForMode[std::clamp(_mode, 0, 5)]);
                _shader->SetUniform("u_ErosionOverlay", _mode == 1 ? _overlayStrength : 0.0f);
                _shader->SetUniform("u_ErosionRange", std::max(_erosionRange, 1e-6f));
                _shader->SetUniform("u_HeightScale", _heightScale);
                _shader->SetUniform("u_FogDensity", _fogDensity);
                _shader->SetUniform("u_FogColor", glm::vec3(0.58f, 0.65f, 0.78f));
                _shader->SetUniform("u_TerrainTextureMix", _texture ? _textureMix : 0.0f);
                _shader->SetUniform("u_TerrainTextureMode", _textureMode);
                _shader->SetUniform("u_TerrainTextureTiling", std::max(_textureTileMeters * _unitsPerMeter, 1e-4f));
                ShaderProgram::Unbind();
            }

            const ErodedTerrainView& _view;
            std::vector<float> _delta;
            ChangeStats _stats;

            std::shared_ptr<ShaderProgram> _shader;
            std::shared_ptr<Material> _material;
            std::unique_ptr<MaterialInstance> _materialInstance;
            std::unique_ptr<MeshBuffer> _erodedMesh;
            std::unique_ptr<MeshBuffer> _originalMesh;
            TerrainHeightfield _erodedField;   // za odabir tačke mišem i hod po terenu (Street View)
            TerrainHeightfield _originalField;
            float _unitsPerMeter = 1.0f;
            float _eyeHeightMeters = 2.0f;

            fs::path _launchDirectory;            // tekući folder programa prije prikaza (za relativne putanje)
            char _texturePathInput[1024] = {};
            std::shared_ptr<Texture2D> _texture;  // opciona tekstura preko terena
            std::string _textureStatus;
            int _textureMode = 0;                 // 0 = preko cijelog terena, 1 = pločice
            float _textureMix = 1.0f;
            float _textureTileMeters = 50.0f;
            std::size_t _terrainIndex = 0;
            bool _terrainAdded = false;

            float _worldWidth = kWorldSize;
            float _worldDepth = kWorldSize;
            float _heightScale = 1.0f;
            float _verticalExaggeration = 1.5f;
            bool _needsRebuild = false;

            int _mode = 1; // Teren + erozija
            bool _showOriginal = false;
            float _erosionRange = 0.1f;
            float _overlayStrength = 0.85f;
            float _fogDensity = 0.0003f;

            glm::vec3 _playerPos{0.0f};
            glm::vec3 _moveDirXZ{0.0f};
        };
    }

    bool rendererAvailable() { return true; }

    std::string showErodedTerrain(const ErodedTerrainView& view)
    {
        const std::size_t cells = static_cast<std::size_t>(std::max(view.width, 0)) * static_cast<std::size_t>(std::max(view.height, 0));
        if (view.width < 2 || view.height < 2 || view.originalMeters.size() != cells || view.erodedMeters.size() != cells)
            return "neispravne dimenzije terena za prikaz";
        if (!(view.cellSizeMeters > 0.0))
            return "neispravna veličina ćelije";

        std::error_code ec;
        if (view.runtimeDirectory.empty() || !fs::is_regular_file(fs::path(view.runtimeDirectory) / "assets" / "shaders" / "terrain.frag", ec))
            return "nisu pronađeni shaderi renderera (assets/shaders u " + view.runtimeDirectory + ")";

        const fs::path launchDirectory = fs::current_path(ec);
        ScopedWorkingDirectory cwd(view.runtimeDirectory);
        if (!cwd.ok())
            return "ne mogu otvoriti folder renderera " + view.runtimeDirectory;

        // Konzola programa ostaje čitljiva: renderer ispisuje samo greške (npr. materijal terena javlja upozorenja za
        // PBR uniforme koje shader terena ne koristi).
        spdlog::set_level(spdlog::level::err);
        std::string error;
        {
            Application app;
            if (!app.Initialize())
                return "renderer se nije pokrenuo (OpenGL prozor nije otvoren)";
            {
                ErodedTerrainScene scene(view, launchDirectory);
                if (scene.Setup())
                    app.Run(scene);
                else
                    error = "scena terena nije pripremljena (vidi poruke renderera iznad)";
            } // GPU resursi scene se oslobađaju dok OpenGL kontekst još postoji
            AssetImporter::Clear(); // keš shadera vezan je za ovaj kontekst; sljedeći prikaz pravi novi
        }
        return error;
    }
}
