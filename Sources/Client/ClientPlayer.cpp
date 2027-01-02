/*
 Copyright (c) 2013 yvt

 This file is part of OpenSpades.

 OpenSpades is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 OpenSpades is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with OpenSpades.	 If not, see <http://www.gnu.org/licenses/>.

 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

#include "CTFGameMode.h"
#include "Client.h"
#include "ClientPlayer.h"
#include "BSpadesClean.h"
#include "BSpadesLean.h"
#include "BSpadesInspect.h"
#include "BSpadesSkins.h"
#include <Core/Bitmap.h>
#include <Core/VoxelModel.h>
#include <functional>
#include <memory>
#include "TeamModels.h"
#include "BSpadesProfiles.h"
#include "GameMap.h"
#include "GunDebris.h"
#include "IAudioChunk.h"
#include "IAudioDevice.h"
#include "IImage.h"
#include "IModel.h"
#include "IRenderer.h"
#include "Player.h"
#include "Weapon.h"
#include "World.h"
#include "ThirdPersonWeaponTune.h"
#include "NetClient.h"
#include <Core/Bitmap.h>
#include <Core/Settings.h>
#include <ScriptBindings/IBlockSkin.h>
#include <ScriptBindings/IGrenadeSkin.h>
#include <ScriptBindings/ISpadeSkin.h>
#include <ScriptBindings/IThirdPersonToolSkin.h>
#include <ScriptBindings/IToolSkin.h>
#include <ScriptBindings/IViewToolSkin.h>
#include <ScriptBindings/IWeaponSkin.h>
#include <ScriptBindings/ScriptFunction.h>

#undef interface

SPADES_SETTING(cg_ragdoll);
DEFINE_SPADES_SETTING(cg_animations, "1");
SPADES_SETTING(cg_shake);
SPADES_SETTING(r_hdr);
DEFINE_SPADES_SETTING(cg_environmentalAudio, "1");
DEFINE_SPADES_SETTING(cg_classicPlayerModels, "0");
DEFINE_SPADES_SETTING(cg_classicViewWeapon, "0");
DEFINE_SPADES_SETTING(cg_viewWeaponX, "0");
DEFINE_SPADES_SETTING(cg_viewWeaponY, "0");
DEFINE_SPADES_SETTING(cg_viewWeaponZ, "0");
DEFINE_SPADES_SETTING(cg_viewWeaponSide, "1");
SPADES_SETTING(cg_bsBloodSplash);
DEFINE_SPADES_SETTING(cg_bsInspectDelay, "30"); // segundos parado; 0 desliga
DEFINE_SPADES_SETTING(cg_hideBody, "0");
DEFINE_SPADES_SETTING(cg_hideArms, "0");
DEFINE_SPADES_SETTING(cg_debugToolSkinAnchors, "0");
DEFINE_SPADES_SETTING(cg_trueAimDownSight, "1");
DEFINE_SPADES_SETTING(cg_muzzleFire, "0");

SPADES_SETTING(cg_ejectBrassLifetime);
SPADES_SETTING(cg_bsGoreLevel);
SPADES_SETTING(cg_orientationSmoothing);
SPADES_SETTING(cg_pngScope);

namespace spades {
	namespace client {
		namespace {
			InspectWeapon ToInspectWeapon(WeaponType type) {
				switch (type) {
					case SMG_WEAPON: return InspectWeapon::SMG;
					case SHOTGUN_WEAPON: return InspectWeapon::Shotgun;
					default: return InspectWeapon::Rifle;
				}
			}
		} // namespace


		namespace {
			/**
			 * How far the glare sits ahead of the headlamp model's front face, in the
			 * model's voxels, so the voxels don't swallow it.
			 */
			const float kHeadlampLensClearance = 0.5F;

			/** How far above the lower body's origin the torso is posed, in blocks. */
			float TorsoHeight(bool crouch) { return crouch ? 0.5F : 1.0F; }

			/** How far below the torso's top the head is posed, in blocks. */
			float HeadDrop(bool crouch) { return crouch ? 0.05F : 0.0F; }

			/** Places the headlamp model on the third-person head, in the head's frame. */
			Matrix4 HeadlampModelMatrix() {
				return Matrix4::Scale(0.1F) * Matrix4::Scale(-1, -1, 1)
					* Matrix4::Translate(0.0F, 0.0F, -1.0F)
					* Matrix4::Scale(0.55F);
			}
		} // namespace

		class SandboxedRenderer : public IRenderer {
			Handle<IRenderer> base;
			AABB3 clipBox;
			bool allowDepthHack;
			bool allowPlayerXRay = false;
			bool xrayOutline = false;
			Vector3 xrayColor = MakeVector3(1, 1, 1);

			void OnProhibitedAction() {}

			InspectPose inspectPose{};
			Matrix4 inspectEye = Matrix4::Identity();
			Vector3 inspectMagazine = MakeVector3(0, 0, 0);
			float inspectMirror = 1.0F;
			bool inspectMagazineSeen = false;
			bool inspecting = false;
			bool bloodySpade = false;
			int bloodLevel = 0; // 0 a 5
			std::unordered_map<IModel*, std::string> weaponModels;
			std::unordered_map<IModel*, Matrix4> modelTuning; // de Profiles/P<n>/adjust.txt

			// perfil cujas pastas atendem os Register*; -1 = caminhos sem alteração
			int assetProfile = -1;
			int assetTool = 0;
			Vector3 tintColor = MakeVector3(0, 0, 0);
			std::vector<BSpadesPart>* capture = nullptr;
			bool suppressModels = false;
			Handle<IModel> emptyModel;
			Handle<IImage> emptyImage;
			// desenhos 2D pedidos durante a cena 3D, repetidos depois em Draw2D
			bool deferring = false;
			std::vector<std::function<void()>> deferred;

			template <class F> void Draw2DCall(stmp::optional<IImage&> img, F draw) {
				if (!allowDepthHack) {
					OnProhibitedAction();
				} else if (!deferring) {
					draw(img);
				} else if (img) {
					Handle<IImage> kept(*img);
					deferred.push_back([kept, draw] { draw(stmp::optional<IImage&>(*kept)); });
				}
			}

			bool CheckVisibility(const AABB3& box) {
				if (!clipBox.Contains(box) ||
					!std::isfinite(box.min.x) ||
					!std::isfinite(box.min.y) ||
					!std::isfinite(box.min.z) ||
					!std::isfinite(box.max.x) ||
					!std::isfinite(box.max.y) ||
					!std::isfinite(box.max.z)) {
					OnProhibitedAction();
					return false;
				}
				return true;
			}

		protected:
			~SandboxedRenderer() {}

		public:
			SandboxedRenderer(Handle<IRenderer> base) : base(std::move(base)) {}

			void BeginScene2DDefer() {
				deferred.clear();
				deferring = true;
			}
			void EndScene2DDefer() { deferring = false; }
			void FlushDeferred2D() {
				for (const auto& draw : deferred)
					draw();
				deferred.clear();
			}

			void SetClipBox(const AABB3& b) { clipBox = b; }
			void SetAllowDepthHack(bool h) { allowDepthHack = h; }

			/**
			 * Makes every model submitted from here on draw again, in `color`, where it
			 * is hidden behind the world.
			 *
			 * Set on the sandbox rather than on individual models because the weapon in
			 * a player's hands is submitted by their AngelScript skin, which this class
			 * is the only thing standing between and the renderer. Flagging it here is
			 * what reveals the player and what they are holding as one shape.
			 *
			 * It is also the permission: a skin that flags a model itself gets nothing,
			 * since only this client decides who is revealed.
			 */
			void SetPlayerXRay(bool enable, const Vector3& color, bool outline = false) {
				allowPlayerXRay = enable;
				xrayOutline = outline;
				xrayColor = color;
			}

			void Init() { OnProhibitedAction(); }
			void Shutdown() { OnProhibitedAction(); }

			void SetAssets(int profile, int tool) {
				assetProfile = profile;
				assetTool = tool;
			}
			void SetTint(const Vector3& color) { tintColor = color; }
			void SetCapture(std::vector<BSpadesPart>* parts) { capture = parts; }
			void SetSuppressModels(bool s) { suppressModels = s; }

			/** Desenha uma peça já posicionada (sem repetir o ajuste de adjust.txt). */
			void RenderPart(const BSpadesPart& part, const ModelRenderParam& p) {
				weaponModels[part.model.GetPointerOrNull()] = part.path;
				const auto bounds =
				  (p.matrix * OBB3(part.model->GetBoundingBox())).GetBoundingAABB();
				if (CheckVisibility(bounds))
					base->RenderModel(Bloodied(*part.model), p);
			}

			Handle<IImage> RegisterImage(const char* filename) {
				const std::string path = BSpadesResolveAsset(assetProfile, assetTool, filename);
				if (!path.empty())
					return base->RegisterImage(path.c_str());
				if (!emptyImage) {
					auto bitmap = Handle<Bitmap>::New(1, 1);
					bitmap->SetPixel(0, 0, 0);
					emptyImage = base->CreateImage(*bitmap);
				}
				return emptyImage;
			}
			Handle<IModel> RegisterModel(const char* filename) {
				const std::string path = BSpadesResolveAsset(assetProfile, assetTool, filename);
				if (path.empty()) { // peça que a skin não tem: não desenha nada
					if (!emptyModel) {
						auto voxels = Handle<VoxelModel>::New(1, 1, 1);
						voxels->SetSolid(0, 0, 0, 0);
						emptyModel = base->CreateModel(*voxels);
					}
					return emptyModel;
				}
				Handle<IModel> model = base->RegisterModel(path.c_str());
				if (model && path.find("Models/Weapons/") != std::string::npos)
					weaponModels[model.GetPointerOrNull()] = path;
				Matrix4 tuning;
				if (model && BSpadesModelTuning(path, tuning))
					modelTuning[model.GetPointerOrNull()] = tuning;
				return model;
			}

			void SetBlood(const bsgore::Dirt& d) {
				// só armas e ferramentas passam por aqui; mãos e corpo não
				const bool show = cg_bsBloodSplash;
				bloodySpade = show && d.spade;
				bloodLevel = show ? d.BodyLevel() : 0;
			}

			/** Liga a inspeção para o próximo desenho da arma em primeira pessoa. */
			void SetInspect(const InspectPose* pose, const Matrix4& eye, float mirror) {
				inspecting = pose != nullptr;
				if (pose)
					inspectPose = *pose;
				inspectEye = eye;
				inspectMirror = mirror;
				inspectMagazineSeen = false;
			}
			/** Centro do carregador já movido (espaço do mundo), se a skin desenhou um. */
			bool GetInspectMagazine(Vector3& out) const {
				out = inspectMagazine;
				return inspectMagazineSeen;
			}

			/** Move carregador e pump enquanto a arma é inspecionada. */
			void ApplyInspect(IModel& model, Matrix4& matrix) {
				if (!inspecting)
					return;
				const auto it = weaponModels.find(&model);
				if (it == weaponModels.end())
					return;
				std::string name = it->second.substr(it->second.rfind('/') + 1);
				for (char& c : name)
					c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

				// espaço da câmera da mão direita <-> mundo
				const Matrix4 toWorld = inspectEye * Matrix4::Scale(inspectMirror, 1.0F, 1.0F);
				const Matrix4 toView = toWorld.Inversed();

				if (name.compare(0, 8, "magazine") == 0 &&
				    (inspectPose.slide > 0.0F || inspectPose.show > 0.0F)) {
					const AABB3 box = model.GetBoundingBox();
					const Vector3 local = (box.min + box.max) * 0.5F;
					const Vector3 center = (toView * (matrix * local).GetXYZ()).GetXYZ();
					const Matrix4 move = InspectMagazineMatrix(inspectPose, center);
					matrix = toWorld * move * toView * matrix;
					inspectMagazine = (matrix * local).GetXYZ();
					inspectMagazineSeen = true;
				} else if (name.compare(0, 4, "pump") == 0 && inspectPose.pump > 0.0F) {
					const Vector3 back = (InspectRotation(inspectPose) *
					  MakeVector3(0, -inspectPose.pump, 0)).GetXYZ();
					matrix = toWorld * Matrix4::Translate(back) * toView * matrix;
				}
			}

			/** The stained version of a weapon model, if it should have one now. */
			IModel& Bloodied(IModel& model) {
				const auto it = weaponModels.find(&model);
				if (it == weaponModels.end())
					return model;
				const std::string& path = it->second;
				const bool spade = path.find("/Spade/") != std::string::npos;
				const bool gun = path.find("/Rifle/") != std::string::npos
					|| path.find("/SMG/") != std::string::npos
					|| path.find("/Shotgun/") != std::string::npos;
				const int level = spade ? (bloodySpade ? 1 : 0) : gun ? bloodLevel : 0;
				if (level == 0)
					return model;
				Handle<IModel> stained = gore::GetBloodyModel(
				  *base, path, spade ? gore::BloodArea::Spade : gore::BloodArea::Gun, level);
				return stained ? *stained : model; // the cache keeps it alive
			}

			Handle<IImage> CreateImage(Bitmap& bmp) { return base->CreateImage(bmp); }
			Handle<IModel> CreateModel(VoxelModel& m) { return base->CreateModel(m); }

			void SetGameMap(stmp::optional<GameMap&>) { OnProhibitedAction(); }

			void SetFogDistance(float) { OnProhibitedAction(); }
			void SetFogColor(Vector3) { OnProhibitedAction(); }

			void StartScene(const SceneDefinition&) { OnProhibitedAction(); }

			void AddLight(const client::DynamicLightParam& light) {
				if (capture)
					return;
				AABB3 aabb{light.origin, light.origin};
				if (light.type == DynamicLightTypeLinear)
					aabb += light.point2;

				if (CheckVisibility(aabb.Inflate(light.radius)))
					base->AddLight(light);
			}

			void RenderModel(IModel& model, const ModelRenderParam& _p) {
				ModelRenderParam p = _p;

				if (suppressModels || (emptyModel && &model == emptyModel.GetPointerOrNull()))
					return;

				// scripts antigos não passam a cor do time para as partes pretas
				if (assetProfile >= 0 && BSpadesTintsBlack(assetProfile) &&
				    p.customColor.x == 0.0F && p.customColor.y == 0.0F && p.customColor.z == 0.0F)
					p.customColor = tintColor;

				const auto tuned = modelTuning.find(&model);
				if (tuned != modelTuning.end())
					p.matrix = p.matrix * tuned->second;

				if (p.depthHack && !allowDepthHack) {
					OnProhibitedAction();
					p.depthHack = false;
				}

				if (allowPlayerXRay) {
					p.xray = true;
					p.xrayColor = xrayColor;
					p.xrayOutline = xrayOutline;
				} else if (p.xray) {
					OnProhibitedAction();
					p.xray = false;
				}

				// Overbright surfaces bypass the fog
				p.customColor.x = Clamp(p.customColor.x, 0.0F, 1.0F);
				p.customColor.y = Clamp(p.customColor.y, 0.0F, 1.0F);
				p.customColor.z = Clamp(p.customColor.z, 0.0F, 1.0F);

				// NaN values bypass the fog
				if (p.customColor.IsNaN()) {
					OnProhibitedAction();
					return;
				}

				if (!capture)
					ApplyInspect(model, p.matrix);

				if (capture) {
					const auto it = weaponModels.find(&model);
					if (it != weaponModels.end() &&
					    it->second.find("/Charms/") == std::string::npos &&
					    it->second.find("/Hand") == std::string::npos)
						capture->push_back(
						  {Handle<IModel>(model), p.matrix, p.customColor, it->second});
					return;
				}

				auto bounds = (p.matrix * OBB3(model.GetBoundingBox())).GetBoundingAABB();
				if (CheckVisibility(bounds))
					base->RenderModel(Bloodied(model), p);
			}

			void DrawModelOverlay(IModel& model, const ModelOverlayParam& param) {
				// Drawing onto the screen is only allowed for the same skins that
				// may call `DrawImage`.
				if (allowDepthHack)
					base->DrawModelOverlay(model, param);
				else
					OnProhibitedAction();
			}

			void AddDebugLine(Vector3 a, Vector3 b, Vector4 color) { OnProhibitedAction(); }

			void AddSprite(IImage& image, Vector3 center, float radius, float rotation) {
				if (capture)
					return;
				Vector3 rad(radius * 1.5F, radius * 1.5F, radius * 1.5F);
				if (CheckVisibility(AABB3(center - rad, center + rad)))
					base->AddSprite(image, center, radius, rotation);
			}
			void AddLongSprite(IImage& image, Vector3 p1, Vector3 p2, float radius) {
				if (capture)
					return;
				Vector3 rad(radius * 1.5F, radius * 1.5F, radius * 1.5F);
				AABB3 bounds1(p1 - rad, p1 + rad);
				AABB3 bounds2(p2 - rad, p2 + rad);
				bounds1 += bounds2;
				if (CheckVisibility(bounds1))
					base->AddLongSprite(image, p1, p2, radius);
			}
			void AddGlare(IImage& image, const GlareParam& param) {
				if (capture)
					return;
				if (CheckVisibility(AABB3(param.origin, param.origin)))
					base->AddGlare(image, param);
			}
			void AddImagePlane(IImage& image, Vector3 origin, Vector3 axisU, Vector3 axisV) {
				if (capture)
					return;
				AABB3 bounds(origin, origin);
				bounds += origin + axisU;
				bounds += origin + axisV;
				bounds += origin + axisU + axisV;
				if (CheckVisibility(bounds))
					base->AddImagePlane(image, origin, axisU, axisV);
			}

			void EndScene() { OnProhibitedAction(); }
			Handle<Bitmap> EndSceneToBitmap() {
				OnProhibitedAction();
				return {};
			}

			void MultiplyScreenColor(Vector3) { OnProhibitedAction(); }

			/** Sets color for image drawing. Deprecated because
			 * some methods treats this as an alpha premultiplied, while
			 * others treats this as an alpha non-premultiplied.
			 * @deprecated */
			void SetColor(Vector4 col) {
				// vale já (sprites 3D) e é repetida junto com o desenho 2D adiado
				base->SetColor(col);
				if (deferring)
					deferred.push_back([this, col] { base->SetColor(col); });
			}

			/** Sets color for image drawing. Always alpha premultiplied. */
			void SetColorAlphaPremultiplied(Vector4 col) {
				// vale já (sprites 3D) e é repetida junto com o desenho 2D adiado
				base->SetColorAlphaPremultiplied(col);
				if (deferring)
					deferred.push_back([this, col] { base->SetColorAlphaPremultiplied(col); });
			}

			void DrawFilledTriangle(const Vector2& v0, const Vector2& v1, const Vector2& v2) {
				if (allowDepthHack)
					base->DrawFilledTriangle(v0, v1, v2);
				else
					OnProhibitedAction();
			}

			void DrawShadedTriangle(const Vector2& v0, const Vector2& v1, const Vector2& v2,
			                        const Vector4& c0, const Vector4& c1, const Vector4& c2) {
				if (allowDepthHack)
					base->DrawShadedTriangle(v0, v1, v2, c0, c1, c2);
				else
					OnProhibitedAction();
			}

			void DrawFilledRectFade(float x0, float y0, float x1, float y1, Vector4 colorTop, Vector4 colorBottom, bool horizontal) {
				if (allowDepthHack)
					base->DrawFilledRectFade(x0, y0, x1, y1, colorTop, colorBottom, horizontal);
				else
					OnProhibitedAction();
			}

			void DrawImage(stmp::optional<IImage&> img, const Vector2& a) {
				Draw2DCall(img, [this, a = a](stmp::optional<IImage&> i) {
					base->DrawImage(i, a);
				});
			}
			void DrawImage(stmp::optional<IImage&> img, const AABB2& a) {
				Draw2DCall(img, [this, a = a](stmp::optional<IImage&> i) {
					base->DrawImage(i, a);
				});
			}
			void DrawImage(stmp::optional<IImage&> img, const Vector2& a, const AABB2& r) {
				Draw2DCall(img, [this, a = a, r = r](stmp::optional<IImage&> i) {
					base->DrawImage(i, a, r);
				});
			}
			void DrawImage(stmp::optional<IImage&> img, const AABB2& a, const AABB2& r) {
				Draw2DCall(img, [this, a = a, r = r](stmp::optional<IImage&> i) {
					base->DrawImage(i, a, r);
				});
			}
			void DrawImage(stmp::optional<IImage&> img, const Vector2& a, const Vector2& b, const Vector2& c, const AABB2& r) {
				Draw2DCall(img, [this, a = a, b = b, c = c, r = r](stmp::optional<IImage&> i) {
					base->DrawImage(i, a, b, c, r);
				});
			}

			void DrawFlatGameMap(const AABB2& outRect, const AABB2& inRect) {
				OnProhibitedAction();
			}
			void DrawFlatGameMap(const Vector2& outTopLeft, const Vector2& outTopRight,
			                     const Vector2& outBottomLeft, const AABB2& inRect) {
				OnProhibitedAction();
			}

			void FrameDone() { OnProhibitedAction(); }
			void Flip() { OnProhibitedAction(); }

			Handle<Bitmap> ReadBitmap() {
				OnProhibitedAction();
				return {};
			}

			float ScreenWidth() { return base->ScreenWidth(); }
			float ScreenHeight() { return base->ScreenHeight(); }
			float ScreenPixelRatio() { return base->ScreenPixelRatio(); }

			bool IsRendererSW() const { return base->IsRendererSW(); }
		};

		/** Aplica a mesma busca de arquivos do perfil aos sons das skins. */
		class BSpadesAudioDevice : public IAudioDevice {
			Handle<IAudioDevice> base;
			int assetProfile = -1;
			int assetTool = 0;

		protected:
			~BSpadesAudioDevice() {}

		public:
			BSpadesAudioDevice(Handle<IAudioDevice> base) : base(std::move(base)) {}
			void SetAssets(int profile, int tool) {
				assetProfile = profile;
				assetTool = tool;
			}
			IAudioChunk* RegisterSound(const char* name) override {
				const std::string path = BSpadesResolveAsset(assetProfile, assetTool, name);
				if (!path.empty()) {
					try {
						return base->RegisterSound(path.c_str());
					} catch (const std::exception& ex) {
						SPLog("Som ignorado '%s': %s", path.c_str(), ex.what());
					}
				}
				return base->RegisterSound("Sounds/Misc/Silence.wav");
			}
			void SetGameMap(GameMap*) override {}
			void Play(IAudioChunk* c, const Vector3& o, const AudioParam& p) override {
				base->Play(c, o, p);
			}
			void PlayLocal(IAudioChunk* c, const Vector3& o, const AudioParam& p) override {
				base->PlayLocal(c, o, p);
			}
			void PlayLocal(IAudioChunk* c, const AudioParam& p) override { base->PlayLocal(c, p); }
			void SetPlayTag(int tag) override { base->SetPlayTag(tag); }
			void StopTagged(int tag) override { base->StopTagged(tag); }
			void Respatialize(const Vector3&, const Vector3&, const Vector3&) override {}
		};

		namespace {
			// Never 0, which leaves a sound untagged, and never shared, so a sound
			// still playing for a player who left is not stopped by whoever takes
			// their id next.
			int NextReloadSoundTag() {
				static int next = 0;
				if (++next <= 0)
					next = 1;
				return next;
			}
		} // namespace

		namespace {
			// Entrega o ID do time à skin, se ela declarar "int TeamId { set {...} }".
			// A cor é definida pelo servidor, por isso não serve para saber o time.
			void SetSkinTeamId(asIScriptObject* skin, int teamId) {
				asIScriptFunction* func =
				  skin->GetObjectType()->GetMethodByDecl("void set_TeamId(int)");
				if (!func)
					return;

				ScriptContextHandle ctx = ScriptManager::GetInstance()->GetContext();
				ScriptManager::CheckError(ctx->Prepare(func));
				ScriptManager::CheckError(ctx->SetObject(skin));
				ScriptManager::CheckError(ctx->SetArgDWord(0, static_cast<asDWORD>(teamId)));
				ctx.ExecuteChecked();
			}
			int WeaponIndex(WeaponType type) {
				switch (type) {
					case SMG_WEAPON: return BSpadesSMG;
					case SHOTGUN_WEAPON: return BSpadesShotgun;
					default: return BSpadesRifle;
				}
			}
		} // namespace

		ClientPlayer::ClientPlayer(Player& p, Client& c)
			: client(c), player(p), reloadSoundTag(NextReloadSoundTag()),
			  hasValidOriginMatrix(false) {
			SPADES_MARK_FUNCTION();

			sprintState = 0.0F;
			aimDownState = 0.0F;
			toolRaiseState = 0.0F;
			currentTool = p.GetTool();
			time = 0.0F;
			wasAimingDownSight = false;
			viewWeaponOffset = MakeVector3(0, 0, 0);
			lastFront = MakeVector3(0, 0, 0);
			classicViewWeaponOrigin = MakeVector3(0, 0, 0);
			idleTime = inspectTime = inspectBlend = 0.0F;
			cleaning = false;
			faceWipe = false;
			// fases diferentes, para os jogadores não piscarem todos juntos
			blinkClock = static_cast<float>((p.GetId() * 7) % 10);
			blinkLeft = shotHold = 0.0F;

			sandboxedRenderer = Handle<SandboxedRenderer>::New(client.GetRenderer());
			skinAudio = Handle<BSpadesAudioDevice>::New(
			  Handle<IAudioDevice>(client.GetAudioDevice()));
			CreateSkins();
		}

		namespace {
			const char* const kSkinInterface[] = {"IWeaponSkin", "IWeaponSkin", "IWeaponSkin",
			                                      "ISpadeSkin",  "IBlockSkin",  "IGrenadeSkin"};

			// A skin global do jogo (ou do pak de times) para a ferramenta.
			asIScriptObject* CreateDefaultSkin(int tool, bool view, IRenderer& renderer,
			                                   IAudioDevice& audio) {
				static std::unordered_map<std::string, std::unique_ptr<ScriptFunction>> factories;
				const std::string decl = std::string(kSkinInterface[tool]) + "@ Create" +
				                         (view ? "View" : "ThirdPerson") + BSpadesToolName(tool) +
				                         "Skin(Renderer@, AudioDevice@)";
				auto& factory = factories[decl];
				if (!factory)
					factory.reset(new ScriptFunction(decl));
				ScriptContextHandle ctx = factory->Prepare();
				ctx->SetArgObject(0, reinterpret_cast<void*>(&renderer));
				ctx->SetArgObject(1, reinterpret_cast<void*>(&audio));
				ctx.ExecuteChecked();
				auto* result = reinterpret_cast<asIScriptObject*>(ctx->GetReturnObject());
				result->AddRef();
				return result;
			}
		} // namespace

		const std::vector<BSpadesPart>& BSpadesWeaponParts(IRenderer& renderer,
		                                                   IAudioDevice& audio, int profile,
		                                                   int weapon, Vector3 teamColor) {
			struct Cache {
				IRenderer* renderer = nullptr;
				std::unordered_map<std::uint64_t, std::vector<BSpadesPart>> parts;
			};
			static Cache cache;
			if (cache.renderer != &renderer) {
				cache.parts.clear();
				cache.renderer = &renderer;
			}
			const std::uint64_t key =
			  (static_cast<std::uint64_t>(profile + 1) << 32) |
			  (static_cast<std::uint64_t>(weapon) << 24) |
			  (static_cast<std::uint64_t>(teamColor.x * 255.0F) << 16) |
			  (static_cast<std::uint64_t>(teamColor.y * 255.0F) << 8) |
			  static_cast<std::uint64_t>(teamColor.z * 255.0F);
			const auto found = cache.parts.find(key);
			if (found != cache.parts.end())
				return found->second;
			std::vector<BSpadesPart>& parts = cache.parts[key];

			auto sandbox = Handle<SandboxedRenderer>::New(Handle<IRenderer>(renderer));
			auto sounds = Handle<BSpadesAudioDevice>::New(Handle<IAudioDevice>(audio));
			sandbox->SetClipBox(AABB3(-1000.0F, -1000.0F, -1000.0F, 2000.0F, 2000.0F, 2000.0F));
			sandbox->SetAllowDepthHack(false); // nada de desenho 2D na captura
			sandbox->SetTint(teamColor);
			sandbox->SetAssets(profile, weapon);
			sounds->SetAssets(profile, weapon);

			asIScriptObject* skin =
			  BSpadesCreateSkin(profile, weapon, true, *sandbox, *sounds);
			if (!skin) {
				sandbox->SetAssets(-1, weapon);
				sounds->SetAssets(-1, weapon);
				skin = CreateDefaultSkin(weapon, true, *sandbox, *sounds);
			}
			try {
				SetSkinTeamId(skin, profile);
				ScriptIToolSkin tool(skin);
				tool.SetTeamColor(teamColor);
				tool.SetRaiseState(1.0F);
				tool.SetSprintState(0.0F);
				tool.SetMuted(true);
				ScriptIWeaponSkin gun(skin);
				gun.SetReadyState(1.0F);
				gun.SetAimDownSightState(0.0F);
				gun.SetReloading(false);
				gun.SetReloadProgress(2.0F);
				gun.SetClipSize(10);
				gun.SetAmmo(10);
				ScriptIViewToolSkin view(skin);
				view.SetEyeMatrix(Matrix4::Identity());
				view.SetSwing(MakeVector3(0, 0, 0));
				for (int i = 0; i < 60; i++)
					tool.Update(0.05F);
				sandbox->SetCapture(&parts);
				tool.AddToScene();
				sandbox->SetCapture(nullptr);
				BSpadesNormalizeParts(renderer, weapon, parts, profile);
			} catch (const std::exception& ex) {
				SPLog("Não foi possível montar a arma do perfil %d: %s", profile, ex.what());
				parts.clear();
			}
			skin->Release();
			return parts;
		}

		namespace {
			// Inclinado com Q/E, a arma percorre o caminho até o lado da inclinação
			// (e volta) junto com o tilt. A troca vale só dentro do escopo, então a
			// preferência salva nunca é alterada.
			class LeanHandedness {
				std::string previous;
				bool changed = false;

			public:
				LeanHandedness(Player& player, float tilt, float aim) {
					const float amount = std::min(std::fabs(tilt), 1.0F);
					if (amount < 0.001F || !player.IsLocalPlayer() || !player.IsAlive())
						return;
					const float normal = Clamp((float)cg_viewWeaponSide, -1.0F, 1.0F);
					float side = normal * (1.0F - amount) + (tilt < 0.0F ? -amount : amount);
					// mirando, a arma não desliza de lado: a mira fica no centro
					const float reach = std::fabs(side) + (1.0F - std::fabs(side)) * aim;
					side = side < 0.0F ? -reach : reach;
					if (std::fabs(side - normal) < 0.001F)
						return;
					previous = (std::string)cg_viewWeaponSide;
					cg_viewWeaponSide = side;
					changed = true;
				}
				~LeanHandedness() {
					if (changed)
						cg_viewWeaponSide = previous;
				}
			};
		} // namespace

		void ClientPlayer::CreateSkins() {
			const int weapon = WeaponIndex(player.GetWeaponType());
			skinWeaponProfile = BSpadesWeaponProfile(weapon, player.GetTeamId(), player.IsLocalPlayer());
			skinBaseProfile = BSpadesBaseProfile(player.GetTeamId());

			auto create = [&](int tool, bool view) {
				const int profile =
				  tool < kBSpadesWeapons ? skinWeaponProfile : skinBaseProfile;
				sandboxedRenderer->SetAssets(profile, tool);
				skinAudio->SetAssets(profile, tool);
				asIScriptObject* skin =
				  BSpadesCreateSkin(profile, tool, view, *sandboxedRenderer, *skinAudio);
				SkinAssets assets{profile, tool};
				if (!skin) {
					// as skins padrão de arma já escolhem os arquivos pelo TeamId
					if (tool < kBSpadesWeapons)
						assets.profile = -1;
					if (tool < kBSpadesWeapons && !BSpadesIsSlot(profile) && view)
						assets.profile = -1;
					sandboxedRenderer->SetAssets(assets.profile, tool);
					skinAudio->SetAssets(assets.profile, tool);
					skin = CreateDefaultSkin(tool, view, *sandboxedRenderer, *skinAudio);
				}
				skinAssets[skin] = assets;
				return skin;
			};

			spadeSkin = create(BSpadesSpade, false);
			spadeViewSkin = create(BSpadesSpade, true);
			blockSkin = create(BSpadesBlock, false);
			blockViewSkin = create(BSpadesBlock, true);
			grenadeSkin = create(BSpadesGrenade, false);
			grenadeViewSkin = create(BSpadesGrenade, true);
			weaponSkin = create(weapon, false);
			weaponViewSkin = create(weapon, true);
		}

		void ClientPlayer::ReleaseSkins() {
			spadeSkin->Release();
			blockSkin->Release();
			weaponSkin->Release();
			grenadeSkin->Release();

			spadeViewSkin->Release();
			blockViewSkin->Release();
			weaponViewSkin->Release();
			grenadeViewSkin->Release();
			skinAssets.clear();
		}

		void ClientPlayer::BindAssets(asIScriptObject* skin) {
			const auto it = skinAssets.find(skin);
			if (it == skinAssets.end())
				return;
			sandboxedRenderer->SetAssets(it->second.profile, it->second.tool);
			skinAudio->SetAssets(it->second.profile, it->second.tool);
		}

		ClientPlayer::~ClientPlayer() { ReleaseSkins(); }

		bool ClientPlayer::IsChangingTool() {
			return (currentTool != player.GetTool()) || (toolRaiseState < 0.999F);
		}

		void ClientPlayer::UpdateBlink(float dt) {
			constexpr float kInterval = 10.0F; // segundos entre piscadas
			constexpr float kDuration = 0.15F; // tempo de olhos fechados

			shotHold = std::max(shotHold - dt, 0.0F);
			blinkLeft = std::max(blinkLeft - dt, 0.0F);

			const WeaponInput weapon = player.GetWeaponInput();
			const bool busy = shotHold > 0.0F ||
			                  (player.IsToolWeapon() && (weapon.primary || weapon.secondary));

			blinkClock += dt;
			if (blinkClock >= kInterval) {
				blinkClock = fmodf(blinkClock, kInterval);
				blinkLeft = kDuration;
			}
			if (busy || !player.IsAlive())
				blinkLeft = 0.0F; // abre os olhos na hora; o corpo cuida dos mortos
		}

		void ClientPlayer::Update(float dt) {
			const LeanHandedness hand(player, client.GetLeanTilt(), aimDownState);
			time += dt;
			UpdateBlink(dt);

			{
				const FlashlightBeam& beam =
				  client.activeNet->GetFlashlightBeams().Resolve(player.GetId());
				flashlightFlicker.Update(dt,
				                         player.IsFlashlightOn() ? beam.GetFlickerDarkness() : 0.0F);
			}

			// jogadores fora da tela também precisam do perfil certo (sons de tiro)
			{
				const int profile = BSpadesWeaponProfile(WeaponIndex(player.GetWeaponType()),
				                                         player.GetTeamId(), player.IsLocalPlayer());
				if (profile != skinWeaponProfile ||
				    BSpadesBaseProfile(player.GetTeamId()) != skinBaseProfile) {
					ReleaseSkins();
					CreateSkins();
					hasValidOriginMatrix = false;
				}
				SetSkinTeamId(weaponSkin, profile);
				SetSkinTeamId(weaponViewSkin, profile);
			}

			bool isLocalPlayer = player.IsLocalPlayer();
			bool isThirdPerson = ShouldRenderInThirdPersonView();

			PlayerInput actualInput = player.GetInput();
			WeaponInput actualWeapInput = player.GetWeaponInput();

			int zoomAnimation = cg_animations;
			float speed = (zoomAnimation >= 2) ? 2.0F : 1.0F;

			bool aimingDownSight = player.IsToolWeapon() && actualWeapInput.secondary;
			if (aimingDownSight) {
				// play zoom in sound
				if (!wasAimingDownSight && !isThirdPerson) {
					IAudioDevice& audioDevice = client.GetAudioDevice();
					AudioParam param;
					param.volume = 0.1F;
					Handle<IAudioChunk> c =
						audioDevice.RegisterSound("Sounds/Weapons/AimDownSightLocal.opus");
					audioDevice.PlayLocal(c.GetPointerOrNull(),
						MakeVector3(0.4F, -0.3F, 0.5F), param);
				}

				if (zoomAnimation && isLocalPlayer && !isThirdPerson) {
					aimDownState += dt * 8.0F * speed;
					if (aimDownState > 1.0F)
						aimDownState = 1.0F;
				} else {
					aimDownState = 1.0F;
				}
			} else {
				if (zoomAnimation && isLocalPlayer && !isThirdPerson) {
					aimDownState -= dt * 3.0F * speed;
					if (aimDownState < 0.0F)
						aimDownState = 0.0F;
				} else {
					aimDownState = 0.0F;
				}
			}
			wasAimingDownSight = aimingDownSight;

			if (actualInput.sprint) {
				sprintState += dt * 4.0F;
				if (sprintState > 1.0F)
					sprintState = 1.0F;
			} else {
				sprintState -= dt * 3.0F;
				if (sprintState < 0.0F)
					sprintState = 0.0F;
			}

			if (currentTool == player.GetTool()) {
				if (isLocalPlayer) {
					toolRaiseState += dt * 4.0F;
					if (toolRaiseState > 1.0F)
						toolRaiseState = 1.0F;
				} else {
					toolRaiseState = 1.0F;
				}
			} else {
				if (isLocalPlayer) {
					toolRaiseState -= dt * 4.0F;
					if (toolRaiseState < 0.0F) {
						toolRaiseState = 0.0F;
						currentTool = player.GetTool();
						client.activeNet->SendTool();

						// play tool change sound
						IAudioDevice& audioDevice = client.GetAudioDevice();
						Handle<IAudioChunk> c;
						switch (currentTool) {
							case Player::ToolSpade:
								c = audioDevice.RegisterSound("Sounds/Weapons/Spade/RaiseLocal.opus");
								break;
							case Player::ToolBlock:
								c = audioDevice.RegisterSound("Sounds/Weapons/Block/RaiseLocal.opus");
								break;
							case Player::ToolWeapon:
								switch (player.GetWeaponType()) {
									case RIFLE_WEAPON:
										c = audioDevice.RegisterSound(
										  "Sounds/Weapons/Rifle/RaiseLocal.opus");
										break;
									case SMG_WEAPON:
										c = audioDevice.RegisterSound(
										  "Sounds/Weapons/SMG/RaiseLocal.opus");
										break;
									case SHOTGUN_WEAPON:
										c = audioDevice.RegisterSound(
										  "Sounds/Weapons/Shotgun/RaiseLocal.opus");
										break;
								}
								break;
							case Player::ToolGrenade:
								c = audioDevice.RegisterSound(
								  "Sounds/Weapons/Grenade/RaiseLocal.opus");
								break;
						}
						audioDevice.PlayLocal(c.GetPointerOrNull(),
							MakeVector3(0.4F, -0.3F, 0.5F), AudioParam());
					}
				} else {
					toolRaiseState = 0.0F;
					currentTool = player.GetTool();
				}
			}

			if (!isThirdPerson) {
				Vector3 front = player.GetFront();
				Vector3 right = player.GetRight();
				Vector3 up = player.GetUp();

				if (cg_classicViewWeapon) {
					// Offset the view weapon according to the camera movement
					Vector3 diff = front - lastFront;
					viewWeaponOffset.x += Vector3::Dot(diff, right);
					viewWeaponOffset.z += Vector3::Dot(diff, up);
					lastFront = front;

					if (dt > 0.0F)
						viewWeaponOffset *= powf(1.0E-6F, dt);
				} else {
					float scale = dt;

					// Offset the view weapon according to the player movement
					Vector3 v = player.GetVelocity();
					viewWeaponOffset.x += Vector3::Dot(v, right) * scale;
					viewWeaponOffset.y -= Vector3::Dot(v, front) * scale;
					viewWeaponOffset.z += Vector3::Dot(v, up) * scale;

					// Offset the view weapon according to the camera movement
					Vector3 diff = front - lastFront;
					viewWeaponOffset.x += Vector3::Dot(diff, right) * 0.05F;
					viewWeaponOffset.z += Vector3::Dot(diff, up) * 0.05F;
					lastFront = front;

					if (dt > 0.0F)
						viewWeaponOffset *= powf(0.02F, dt);

					// Limit the movement
					auto softLimitFunc = [&](float& v, float minLimit, float maxLimit) {
						float transition = (maxLimit - minLimit) * 0.5F;
						if (v < minLimit)
							v = Mix(v, minLimit, std::min(1.0F, (minLimit - v) / transition));
						if (v > maxLimit)
							v = Mix(v, maxLimit, std::min(1.0F, (v - maxLimit) / transition));
					};

					const float limitX = 0.006F;
					const float limitY = 0.006F;
					softLimitFunc(viewWeaponOffset.x, -limitX, limitY);
					softLimitFunc(viewWeaponOffset.y, -limitX, limitY);
					softLimitFunc(viewWeaponOffset.z, -limitX, limitY);

					// When the player is aiming down the sight, the weapon's movement
					// must be restricted so that other parts of the weapon don't
					// cover the ironsight.
					if (currentTool == Player::ToolWeapon && actualWeapInput.secondary) {
						if (dt > 0.0F)
							viewWeaponOffset *= powf(0.01F, dt);

						const float limitX = 0.003F;
						const float limitY = 0.003F;
						softLimitFunc(viewWeaponOffset.x, -limitX, limitX);
						softLimitFunc(viewWeaponOffset.z, 0, limitY);
					}
				}
			}

			UpdateInspect(dt, isLocalPlayer && !isThirdPerson);

			// FIXME: should do for non-active skins?
			asIScriptObject* curSkin = GetCurrentSkin(!isThirdPerson);
			{
				ScriptIToolSkin interface(curSkin);
				interface.Update(dt);
			}
		}

		void ClientPlayer::DrawCloth(const Matrix4& eye, const Vector3& hand, bool stained,
		                             float face) {
			Handle<IModel>& cloth = stained ? clothStained : clothClean;
			if (!cloth) {
				// um retalho de pano, com manchas depois de usado
				auto voxels = Handle<VoxelModel>::New(10, 10, 2);
				for (int x = 0; x < 10; x++)
				for (int y = 0; y < 10; y++) {
					if ((x == 0 || x == 9) && (y == 0 || y == 9))
						continue; // cantos arredondados
					const bool red = stained && (x * 7 + y * 5) % 11 < 4;
					for (int z = 0; z < 2; z++)
						voxels->SetSolid(x, y, z, red ? 0x10106E : 0xB4C8D2); // 0xBBGGRR
				}
				voxels->SetOrigin(MakeVector3(-5.0F, -5.0F, -1.0F));
				cloth = client.GetRenderer().CreateModel(*voxels);
			}

			ModelRenderParam param;
			param.depthHack = true;
			// inclinado para a câmera (deitado, só se via a borda); na passada no
			// rosto fica de frente e um pouco maior
			const Vector3 offset = MakeVector3(0.0F, 0.02F, -0.04F) * (1.0F - face);
			param.matrix = eye * Matrix4::Translate(hand + offset)
				* Matrix4::Rotate(MakeVector3(1, 0, 0), -1.05F - 0.52F * face)
				* Matrix4::Scale(0.017F + 0.004F * face);
			client.GetRenderer().RenderModel(*cloth, param);
		}

		void ClientPlayer::UpdateInspect(float dt, bool firstPerson) {
			const PlayerInput in = player.GetInput();
			const WeaponInput wi = player.GetWeaponInput();
			// mexer só a câmera não entra nesta lista, então continua contando como parado
			const bool busy =
			  !firstPerson || !player.IsAlive() || currentTool != Player::ToolWeapon ||
			  player.GetTool() != Player::ToolWeapon || in.moveForward || in.moveBackward ||
			  in.moveLeft || in.moveRight || in.jump || in.crouch || in.sprint ||
			  wi.primary || wi.secondary || player.GetWeapon().IsReloading() ||
			  player.GetVelocity().GetSquaredLength() > 0.0025F;

			const InspectWeapon weapon = ToInspectWeapon(player.GetWeapon().GetWeaponType());
			// sujo de sangue, limpa em vez de inspecionar
			const bsgore::Dirt stain = client.GetDirt(player.GetId());
			const bool dirty = player.IsLocalPlayer() && (int)cg_bsGoreLevel >= 2
				&& (stain.ScreenLevel() > 0 || stain.spade);
			const bool running = cleaning && inspectBlend > 0.0F;
			const float delay = dirty || running ? kCleanDelay : (float)cg_bsInspectDelay;

			// pela tecla: começa na hora, sem a espera
			const bool forced = cleanRequested && !busy && dirty && !running;
			cleanRequested = false;
			if (forced) {
				idleTime = kCleanDelay;
				inspectTime = 0.0F;
				inspectBlend = 1.0F;
				cleaning = true;
				faceWipe = stain.ScreenLevel() >= kFaceWipeLevel;
				return;
			}

			if (busy || delay <= 0.0F) {
				idleTime = 0.0F;
				inspectBlend = std::max(0.0F, inspectBlend - dt * 6.0F);
				return;
			}

			idleTime += dt;
			// espera a volta de uma inspeção interrompida terminar antes de recomeçar
			if (idleTime < delay)
				inspectBlend = std::max(0.0F, inspectBlend - dt * 6.0F);
			else if (inspectBlend <= 0.0F) {
				inspectTime = 0.0F;
				inspectBlend = 1.0F;
				cleaning = dirty;
				faceWipe = dirty && stain.ScreenLevel() >= kFaceWipeLevel;
			} else if (inspectBlend >= 1.0F) {
				inspectTime += dt;
				if (cleaning && dirty && inspectTime >= CleanDoneTime(faceWipe)) {
					client.dirt.erase(player.GetId());
					client.bloodSplash.Clear();
				}
				if (inspectTime >= (cleaning ? CleanDuration(faceWipe) : InspectDuration(weapon))) {
					inspectBlend = 0.0F;
					idleTime = 0.0F; // conta mais 30 s para repetir
				}
			} else {
				inspectBlend = std::max(0.0F, inspectBlend - dt * 6.0F);
			}
		}

		Matrix4 ClientPlayer::GetEyeMatrix() {
			Vector3 eye = player.GetEye();

			if ((int)cg_shake >= 2 && !player.GetWade()) {
				float sp = SmoothStep(sprintState);
				float vel2D = player.GetVelocity().GetSquaredLength2D();
				sp *= std::min(1.0F, (vel2D * 5.0F) / 0.1F);

				float p = cosf(player.GetWalkAnimationProgress() * kTwoPi - 0.8F);
				p = p * p;
				p *= p;
				p *= p;
				p *= p;
				eye.z -= p * 0.06F * sp;
			}

			Matrix4 mat =
			  Matrix4::FromAxis(-player.GetRight(), player.GetFront(), -player.GetUp(), eye);

			// BSpades: arma e braços tombam junto com a inclinação. O giro é em
			// torno da linha de visão, então a mira continua no centro da tela.
			// A câmera já gira kRoll; soma-se isso para o tombo aparecer na tela.
			if (player.IsLocalPlayer() && player.IsAlive()) {
				const float roll = client.GetLeanTilt() * (bslean::kRoll + bslean::kWeaponRoll);
				mat = mat * Matrix4::Rotate(MakeVector3(0, 1, 0), roll);
			}
			return mat;
		}

		void ClientPlayer::SetSkinParameterForTool(Player::ToolType type, asIScriptObject* skin) {
			Player& p = player;
			Weapon& w = p.GetWeapon();

			WeaponInput actualWeapInput = p.GetWeaponInput();

			const float primaryDelay = p.GetToolPrimaryDelay(type);
			const float secondaryDelay = p.GetToolSecondaryDelay(type);

			switch (type) {
				case Player::ToolSpade: {
					ScriptISpadeSkin interface(skin);

					const float nextSpadeTime = p.GetTimeToNextSpade();
					if (nextSpadeTime > 0.0F) {
						interface.SetActionType(SpadeActionTypeBash);
						interface.SetActionProgress(1.0F - (nextSpadeTime / primaryDelay));
					} else if (actualWeapInput.secondary) {
						interface.SetActionType(p.IsFirstDig()
							? SpadeActionTypeDigStart : SpadeActionTypeDig);
						interface.SetActionProgress(1.0F - (p.GetTimeToNextDig() / secondaryDelay));
					} else {
						interface.SetActionType(SpadeActionTypeIdle);
						interface.SetActionProgress(0.0F);
					}
				} break;
				case Player::ToolBlock: {
					ScriptIBlockSkin interface(skin);
					interface.SetReadyState(1.0F - (p.GetTimeToNextBlock() / primaryDelay));
					interface.SetBlockColor(ConvertColorRGB(p.GetBlockColor()));
				} break;
				case Player::ToolGrenade: {
					ScriptIGrenadeSkin interface(skin);
					interface.SetReadyState(1.0F - (p.GetTimeToNextGrenade() / primaryDelay));
					interface.SetCookTime(p.IsCookingGrenade() ? p.GetGrenadeCookTime() : 0.0F);
				} break;
				case Player::ToolWeapon: {
					ScriptIWeaponSkin interface(skin);
					interface.SetReadyState(1.0F - (w.GetTimeToNextFire() / primaryDelay));
					interface.SetAimDownSightState(cg_trueAimDownSight ? aimDownState : aimDownState * 0.5F);
					interface.SetAmmo(w.GetAmmo());
					interface.SetClipSize(w.GetClipSize());
					interface.SetReloading(w.IsReloading());
					// antes da primeira recarga o valor fica em 1, e alguns scripts de
					// perfil leem isso como o meio da animação
					interface.SetReloadProgress(!w.IsReloading() && w.GetReloadProgress() >= 1.0F
					                              ? std::max(w.GetReloadProgress(), 2.0F)
					                              : w.GetReloadProgress());
				} break;
				default: SPInvalidEnum("currentTool", type);
			}
		}

		asIScriptObject* ClientPlayer::GetCurrentSkin(bool viewSkin) {
			asIScriptObject* skin = nullptr;
			switch (currentTool) {
				case Player::ToolSpade: skin = viewSkin ? spadeViewSkin : spadeSkin; break;
				case Player::ToolBlock: skin = viewSkin ? blockViewSkin : blockSkin; break;
				case Player::ToolWeapon: skin = viewSkin ? weaponViewSkin : weaponSkin; break;
				case Player::ToolGrenade: skin = viewSkin ? grenadeViewSkin : grenadeSkin; break;
				default: SPInvalidEnum("currentTool", currentTool);
			}
			BindAssets(skin);
			return skin;
		}

		void ClientPlayer::SetCommonSkinParameter(asIScriptObject* skin) {
			asIScriptObject* curSkin = GetCurrentSkin(!ShouldRenderInThirdPersonView());

			float sprint = SmoothStep(sprintState);
			float putdown = 1.0F - toolRaiseState;
			putdown *= putdown;
			putdown = std::min(1.0F, putdown * 1.5F);
			float raiseState = (skin == curSkin) ? (1.0F - putdown) : 0.0F;

			{
				ScriptIToolSkin interface(skin);
				interface.SetTeamColor(ConvertColorRGB(player.GetColor()));
				sandboxedRenderer->SetTint(ConvertColorRGB(player.GetColor()));

				// nas armas, a skin recebe o perfil escolhido em vez do time
				int skinTeam = player.GetTeamId();
				if (skin == weaponSkin || skin == weaponViewSkin)
					skinTeam = BSpadesWeaponProfile(WeaponIndex(player.GetWeaponType()), skinTeam, player.IsLocalPlayer());
				SetSkinTeamId(skin, skinTeam);

				interface.SetRaiseState(player.IsLocalPlayer() ? raiseState : 1.0F);
				interface.SetSprintState(sprint);
				interface.SetMuted(client.IsMuted());
			}
		}

		Vector3 ClientPlayer::GetFlashlightDirection() {
			// The orientation the player's model is rendered with, and nothing more, so
			// that every client points the beam alike.
			return player.GetFront(cg_orientationSmoothing);
		}

		std::array<Vector3, 3> ClientPlayer::GetFlashlightAxes() {
			// Roll the cone around its own direction: the player's up vector snaps with
			// network updates and is undefined when looking straight up or down.
			static const Vector3 worldUp = MakeVector3(0, 0, -1);

			std::array<Vector3, 3> axes;
			axes[2] = GetFlashlightDirection();
			axes[0] = Vector3::Cross(axes[2], worldUp);
			if (axes[0].GetSquaredLength() < 1.0E-6F) // pointing straight up or down
				axes[0] = Vector3::Cross(axes[2], MakeVector3(0, 1, 0));
			axes[0] = axes[0].Normalize();
			axes[1] = Vector3::Cross(axes[0], axes[2]);
			return axes;
		}

		std::string ClientPlayer::GetModelPath(bool zombie, const std::string& weaponName) {
			std::string modelPath = "Models/Player/";
			if (zombie)
				modelPath += "Zombie/";
			else if (!cg_classicPlayerModels)
				modelPath += weaponName + "/";
			return modelPath;
		}

		std::string ClientPlayer::GetModelPath() {
			return GetModelPath(player.IsZombie(), player.GetWeapon().GetName());
		}

		bool ClientPlayer::IsLampBuried(const Vector3& lightOrigin) {
			World* world = client.GetWorld();
			if (!world)
				return false;

			GameMap* map = world->GetMap().GetPointerOrNull();
			if (!map)
				return false;

			IntVector3 block = lightOrigin.Floor();
			return map->IsSolidWrapped(block.x, block.y, block.z);
		}

		Vector3 ClientPlayer::GetHeadlampLens(const Matrix4& head) {
			// The model's front is +Y, which the head's frame turns to face forward
			AABB3 const bounds = GetHeadlampBounds();
			Vector3 const lens = MakeVector3((bounds.min.x + bounds.max.x) * 0.5F,
				bounds.max.y + kHeadlampLensClearance,
				(bounds.min.z + bounds.max.z) * 0.5F);
			return (head * HeadlampModelMatrix() * lens).GetXYZ();
		}

		AABB3 ClientPlayer::GetHeadlampBounds() {
			Handle<IModel> model = client.GetRenderer().RegisterModel("Models/Player/Headlamp.kv6");
			return model->GetBoundingBox();
		}

		bool ClientPlayer::IsFlashlightLit() {
			if (!player.IsFlashlightOn() || flashlightFlicker.IsDark())
				return false;
			return client.activeNet->GetFlashlightBeams().Resolve(player.GetId()).Emits();
		}

		void ClientPlayer::AddFlashlightToScene(const Vector3& lightOrigin, bool viewed) {
			Player& p = player;
			IRenderer& renderer = client.GetRenderer();

			if (!IsFlashlightLit())
				return;

			const FlashlightBeam& beam = client.activeNet->GetFlashlightBeams().Resolve(p.GetId());
			const float fadeIn = GetFlashlightFadeIn();

			FlashlightBudget::Beam offer;
			offer.glowColor = beam.GetColor() * fadeIn;
			offer.viewed = viewed;

			DynamicLightParam& light = offer.light;
			light.type = DynamicLightTypeSpotlight;
			light.origin = lightOrigin;
			light.radius = beam.GetReach();
			light.color = beam.GetColor() * (fadeIn * (r_hdr ? 3.0F : 1.5F));
			light.spotAngle = beam.GetConeAngle();
			light.spotAxis = GetFlashlightAxes();
			Handle<IImage> img = renderer.RegisterImage("Textures/Spotlight.jpg");
			light.image = img.GetPointerOrNull();

			// Lit as a spotlight or as a glow where it lands, once every lamp is known
			client.flashlightBudget.Offer(offer);
		}

		float ClientPlayer::GetFlashlightFadeIn() {
			Player& p = player;
			float sinceOn = p.GetWorld().GetTime() - p.GetFlashlightOnTime();
			return 1.0F - expf(-sinceOn * 5.0F);
		}

		void ClientPlayer::UpdateFlashlightGlare(const Vector3& lampPosition) {
			Player& p = player;

			// The glare drops out with the beam.
			if (!IsFlashlightLit())
				return;

			const FlashlightBeam& beam = client.activeNet->GetFlashlightBeams().Resolve(p.GetId());

			World* world = client.GetWorld();
			if (!world)
				return;

			GameMap* map = world->GetMap().GetPointerOrNull();
			if (!map)
				return;

			FlashlightGlare::Lamp lamp;
			lamp.position = lampPosition;
			lamp.direction = GetFlashlightDirection();
			lamp.coneAngle = beam.GetConeAngle();
			lamp.reach = beam.GetReach();
			lamp.color = beam.GetColor();
			lamp.brightness = GetFlashlightFadeIn();
			flashlightGlare.Update(lamp, client.GetLastSceneDef().viewOrigin, *map, time);
		}

		void ClientPlayer::AddFlashlightGlareToScene(float ambient, float share) {
			flashlightGlare.AddToScene(client.GetRenderer(), ambient, share);
		}

		void ClientPlayer::AddToSceneFirstPersonView() {
			Player& p = player;
			Weapon& w = p.GetWeapon();
			IRenderer& renderer = client.GetRenderer();
			Matrix4 eyeMatrix = GetEyeMatrix();
			Vector3 vel = p.GetVelocity();

			std::string modelPath = GetModelPath();

			const Vector3 origin = eyeMatrix.GetOrigin();

			// set clipping box to prevent drawing models that are too large
			AABB3 clip = AABB3(
				origin - Vector3(20.0F, 20.0F, 20.0F),
				origin + Vector3(20.0F, 20.0F, 20.0F)
			);
			sandboxedRenderer->SetClipBox(clip);
			sandboxedRenderer->SetAllowDepthHack(true); // allow depthhack

			// Nothing hides a player from their own eyes, and the flag persists on the
			// sandbox between frames, so it has to be cleared and not merely not set.
			sandboxedRenderer->SetPlayerXRay(false, MakeVector3(1, 1, 1));
			sandboxedRenderer->SetBlood((int)cg_bsGoreLevel >= 2 ? client.GetDirt(player.GetId())
			                                                   : bsgore::Dirt{});

			// This path also runs for a remote player the camera is following.
			AddFlashlightToScene(eyeMatrix.GetOrigin(), true);

			Vector3 leftHand, rightHand;
			leftHand = MakeVector3(0, 0, 0);
			rightHand = MakeVector3(0, 0, 0);

			Handle<IModel> model;
			ModelRenderParam param;
			param.depthHack = true;
			param.customColor = ConvertColorRGB(p.GetColor());

			// disable depth hack when `cg_debugToolSkinAnchors` is set
			// so that the drawn debug lines intersect with the weapon model
			if (cg_debugToolSkinAnchors && currentTool == Player::ToolWeapon) {
				param.depthHack = false;
				sandboxedRenderer->SetAllowDepthHack(false);
			}

			asIScriptObject* curSkin = GetCurrentSkin(true);
			SetSkinParameterForTool(currentTool, curSkin);
			SetCommonSkinParameter(curSkin);

			float weapSide = Clamp((float)cg_viewWeaponSide, -1.0F, 1.0F);
			bool leftHanded = weapSide < 0.0F;
			// A skin handling left-handedness itself (IViewToolSkin2) is told the
			// side and left alone; any other is mirrored whole when left-handed.
			ScriptIViewToolSkin2 handedSkin(curSkin);
			const bool skinHandlesSide = handedSkin.ImplementsInterface();
			if (skinHandlesSide)
				handedSkin.SetLeftHanded(leftHanded);
			const bool mirrored = leftHanded && !skinHandlesSide;

			// view weapon
			Vector3 viewWeaponSway = viewWeaponOffset;
			viewWeaponSway.x *= mirrored ? -1.0F : 1.0F;

			// Moving this to the scripting environment means
			// breaking compatibility with existing scripts.
			if (cg_classicViewWeapon) {
				Matrix4 mat = Matrix4::Scale(0.033F);
				Vector3 trans = MakeVector3(0, 0, 0);

				float bob = std::max(fabsf(vel.x), fabsf(vel.y)) / 1000;
				int timer = (int)(time * 1000);
				bob *= (timer % 1024 < 512)
					? (timer % 512) - 255.5F
					: 255.5F - (timer % 512);
				trans.y += bob;

				if (!p.IsOnGroundOrWade())
					trans.z -= vel.z * 0.2F;

				float raiseState = p.IsLocalPlayer() ? toolRaiseState : 1.0F;
				if (sprintState > 0.0F || raiseState < 1.0F) {
					float per = std::max(sprintState, 1.0F - raiseState) * 5;
					trans.x -= per;
					trans.z += per;
				}

				WeaponInput actualWeapInput = p.GetWeaponInput();

				const float primaryDelay = p.GetToolPrimaryDelay(currentTool);
				const float secondaryDelay = p.GetToolSecondaryDelay(currentTool);

				switch (currentTool) {
					case Player::ToolSpade: {
						model = sandboxedRenderer->RegisterModel("Models/Weapons/Spade/Spade.kv6");

						const float nextSpadeTime = p.GetTimeToNextSpade();
						const float nextDigTime = p.GetTimeToNextDig();

						if (nextSpadeTime > 0.0F) {
							float f = nextSpadeTime / primaryDelay;
							mat = Matrix4::Rotate(MakeVector3(1, 0, 0), f * 1.25F) * mat;
							mat = Matrix4::Translate(0.0F, f * 0.5F, f * 0.25F) * mat;
						} else if (actualWeapInput.secondary && nextDigTime > 0.0F) {
							float f = nextDigTime / secondaryDelay;
							float f2;
							if (f >= 0.6F) {
								f2 = 0.0F;
								f = 1.0F - f;
							} else if (f >= 0.3F) {
								f2 = 0.6F - f;
								f = 0.4F;
							} else if (f >= 0.1F) {
								f2 = 0.3F;
								f = 0.4F;
							} else {
								f2 = f * 3;
								f *= 4;
							}

							mat = Matrix4::Translate(MakeVector3(f2 * 0.5F, f * 0.25F, -f2 * 1.25F)) * mat;
							mat = Matrix4::Rotate(MakeVector3(1, 0, 0), f / 0.32F) * mat;
							mat = Matrix4::Rotate(MakeVector3(0, 1, 0), -f) * mat;
						}
					} break;
					case Player::ToolBlock: {
						model = sandboxedRenderer->RegisterModel("Models/Weapons/Block/Block.kv6");
						param.customColor = ConvertColorRGB(p.GetBlockColor());

						const float nextBlockTime = p.GetTimeToNextBlock();

						if (nextBlockTime > 0.0F) {
							float f = nextBlockTime * 5;
							trans.x -= f;
							trans.z += f;
						}
					} break;
					case Player::ToolGrenade: {
						model = sandboxedRenderer->RegisterModel("Models/Weapons/Grenade/Grenade.kv6");

						const float nextGrenadeTime = p.GetTimeToNextGrenade();
						const float cookGrenadeTime = p.GetGrenadeCookTime();

						if (p.IsCookingGrenade() && cookGrenadeTime > 0.0F) {
							trans.x -= cookGrenadeTime;
							trans.z -= cookGrenadeTime;
						}
						if (nextGrenadeTime > 0.0F) {
							float f = nextGrenadeTime * 5;
							trans.x -= f;
							trans.z += f;
						}
					} break;
					case Player::ToolWeapon: {
						// don't draw model when aiming
						if (aimDownState > 0.99F)
							return;

						switch (w.GetWeaponType()) {
							case RIFLE_WEAPON:
								model = sandboxedRenderer->RegisterModel("Models/Weapons/Rifle/Weapon.kv6");
								break;
							case SMG_WEAPON:
								model = sandboxedRenderer->RegisterModel("Models/Weapons/SMG/Weapon.kv6");
								break;
							case SHOTGUN_WEAPON:
								model = sandboxedRenderer->RegisterModel("Models/Weapons/Shotgun/Weapon.kv6");
								break;
						}

						const float nextFireTime = w.GetTimeToNextFire();
						const float reloadProgress = 1.0F - w.GetReloadProgress();

						if (reloadProgress > 0.0F && !w.IsReloadSlow()) {
							float f = reloadProgress * 10;
							trans.x -= f;
							trans.z += f;
						}

						if (nextFireTime > 0.0F) {
							float f = nextFireTime / 32;
							float f2 = f * 10;
							trans.x -= f2;
							trans.z += f2;
							mat = Matrix4::Rotate(MakeVector3(-1, 0, 0), DEG2RAD(f * 280)) * mat;
						}
					} break;
				}

				trans += Vector3(-0.33F, 0.66F, 0.4F);
				trans += 0.015F; // adjust to match voxlap
				trans.x *= fabsf(weapSide);

				// add weapon sway
				trans += viewWeaponSway;

				mat = Matrix4::Translate(trans) * mat;

				// mirror weapon geometry when left-handed
				if (leftHanded)
					mat = Matrix4::Scale(-1.0F, 1.0F, 1.0F) * mat;

				classicViewWeaponOrigin = mat.GetOrigin();
				param.matrix = eyeMatrix * mat;
				renderer.RenderModel(sandboxedRenderer->Bloodied(*model), param);

				return;
			}

			// bobbing
			{
				float sp = 1.0F - aimDownState;
				sp *= 0.3F;

				float vel2D = vel.GetSquaredLength2D();
				sp *= std::min(1.0F, (vel2D * 5.0F) / 0.1F);

				float walkAng = p.GetWalkAnimationProgress() * kTwoPi;
				float vl = cosf(walkAng);
				vl *= vl;

				viewWeaponSway.x += sinf(walkAng) * 0.013F * sp;
				viewWeaponSway.z += vl * 0.018F * sp;
			}

			// slow pulse
			{
				float sp = 1.0F - aimDownState;
				float vl = sinf(time * 1.0F);

				viewWeaponSway.x += vl * 0.001F * sp;
				viewWeaponSway.y += vl * 0.0007F * sp;
				viewWeaponSway.z += vl * 0.003F * sp;
			}

			// common process
			{
				ScriptIViewToolSkin interface(curSkin);
				interface.SetEyeMatrix(eyeMatrix);
				interface.SetSwing(viewWeaponSway);
			}

			sandboxedRenderer->SetInspect(nullptr, eyeMatrix, 1.0F);

			// BSpades: inspeção. Girar o EyeMatrix move a arma de qualquer skin.
			const bool inspecting = currentTool == Player::ToolWeapon && inspectBlend > 0.0F;
			const float side = leftHanded ? -1.0F : 1.0F;
			InspectPose inspectPose{};
			Matrix4 inspectMove = Matrix4::Identity();
			if (inspecting) {
				inspectPose = cleaning
					? GetCleanPose(inspectTime, inspectBlend, faceWipe)
					: GetInspectPose(ToInspectWeapon(w.GetWeaponType()), inspectTime,
					                 inspectBlend);
				const Matrix4 flip = Matrix4::Scale(side, 1.0F, 1.0F);
				inspectMove = flip * InspectWeaponMatrix(inspectPose) * flip;
				ScriptIViewToolSkin interface(curSkin);
				interface.SetEyeMatrix(eyeMatrix * inspectMove);
				sandboxedRenderer->SetInspect(&inspectPose, eyeMatrix, side);
			}
			{
				ScriptIToolSkin interface(curSkin);
				sandboxedRenderer->BeginScene2DDefer();
				interface.AddToScene();
				sandboxedRenderer->EndScene2DDefer();
			}
			{
				ScriptIViewToolSkin interface(curSkin);
				leftHand = interface.GetLeftHandPosition();
				rightHand = interface.GetRightHandPosition();
			}
			if (inspecting) {
				leftHand = (inspectMove * leftHand).GetXYZ();
				rightHand = (inspectMove * rightHand).GetXYZ();

				// a mão esquerda acompanha o carregador, segurando por baixo
				Vector3 magazine;
				if (sandboxedRenderer->GetInspectMagazine(magazine)) {
					Vector3 grip = (eyeMatrix.Inversed() * magazine).GetXYZ();
					grip.z += 0.07F;
					const float hold = std::min(1.0F, inspectPose.slide / 0.11F);
					leftHand += (grip - leftHand) * hold;
				}
				sandboxedRenderer->SetInspect(nullptr, eyeMatrix, side);

				if (cleaning) {
					leftHand =
					  CleanHandPosition(inspectTime, inspectBlend, leftHand, side, faceWipe);
					// 0 na arma, 1 diante da câmera
					const float face =
					  faceWipe ? std::min(1.0F, std::max(0.0F, (inspectTime - 4.7F) / 0.6F)) *
					               std::min(1.0F, std::max(0.0F, (CleanDuration(true) - inspectTime) / 0.6F))
					           : 0.0F;
					DrawCloth(eyeMatrix, leftHand, inspectTime >= 2.0F, face);
				}
			}

			Vector3 o = p.GetFront();

			float yaw = atan2f(o.y, o.x) + kHalfPi;

			// lower axis
			Matrix4 const lower = Matrix4::Translate(p.GetOrigin())
				* Matrix4::Rotate(MakeVector3(0, 0, 1), yaw);

			Matrix4 const scaler = Matrix4::Scale(0.1F)
				* Matrix4::Scale(-1, -1, 1);

			PlayerInput const inp = p.GetInput();

			float const legsPosX = 0.25F;
			float const legsPosY = inp.crouch ? 1.25F : 1.0F;
			float const legsPosZ = inp.crouch ? 0.05F : 0.1F;
			float const torsoPosZ = TorsoHeight(inp.crouch);

			Vector2 legsRot;
			legsRot.x = Vector3::Dot(vel, p.GetFront2D());
			legsRot.y = Vector3::Dot(vel, p.GetRight());
			legsRot *= sinf(p.GetWalkAnimationProgress() * kTwoPi) * 3.0F;

			Matrix4 const legLeft = lower
				* Matrix4::Translate(-legsPosX, legsPosY, -legsPosZ)
				* Matrix4::Rotate(MakeVector3(1, 0, 0), -legsRot.x)
				* Matrix4::Rotate(MakeVector3(0, 1, 0), -legsRot.y);

			Matrix4 const legRight = lower
				* Matrix4::Translate(legsPosX, legsPosY, -legsPosZ)
				* Matrix4::Rotate(MakeVector3(1, 0, 0), legsRot.x)
				* Matrix4::Rotate(MakeVector3(0, 1, 0), legsRot.y);

			Matrix4 const torso = lower
				* Matrix4::Translate(0.0F, 1.0F, -torsoPosZ);

			const int bloodLevel =
			  (int)cg_bsGoreLevel >= 2 ? client.GetDirt(p.GetId()).BodyLevel() : 0;
			// desenha a peça do próprio corpo, suja se for o caso
			const auto renderStained = [&](IModel& m, const char* file, gore::BloodArea area) {
				Handle<IModel> stained;
				if (bloodLevel > 0)
					stained = gore::GetBloodyModel(
					  renderer, TeamModelFile(modelPath, file, p.GetTeamId(), player.IsLocalPlayer()), area, bloodLevel);
				renderer.RenderModel(stained ? *stained : m, param);
			};

			// Legs and Torso
			if (!cg_hideBody) {
				model = inp.crouch
					? renderer.RegisterModel((TeamModelFile(modelPath, "LegCrouch.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str())
					: renderer.RegisterModel((TeamModelFile(modelPath, "Leg.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());
				param.matrix = legLeft * scaler;
				renderStained(*model, inp.crouch ? "LegCrouch.kv6" : "Leg.kv6", gore::BloodArea::Body);

				model = inp.crouch
					? renderer.RegisterModel((TeamModelFile(modelPath, "LegRightCrouch.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str())
					: renderer.RegisterModel((TeamModelFile(modelPath, "LegRight.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());
				param.matrix = legRight * scaler;
				renderStained(*model, inp.crouch ? "LegRightCrouch.kv6" : "LegRight.kv6", gore::BloodArea::Body);

				model = inp.crouch
					? renderer.RegisterModel((TeamModelFile(modelPath, "TorsoCrouch.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str())
					: renderer.RegisterModel((TeamModelFile(modelPath, "Torso.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());
				param.matrix = torso * scaler;
				renderStained(*model, inp.crouch ? "TorsoCrouch.kv6" : "Torso.kv6", gore::BloodArea::Body);
			}

			// Arms
			if (!cg_hideArms) {
				Vector3 hands[] = {leftHand, rightHand};
				Vector3 shoulders[] = {{0.4F, 0.0F, 0.25F}, {-0.4F, 0.0F, 0.25F}};
				Vector3 benddirs[] = {{0.5F, 0.2F, 0.0F}, {-0.5F, 0.2F, 0.0F}};

				if (mirrored) {
					std::swap(hands[0], hands[1]);
					hands[0].x = -hands[0].x;
					hands[1].x = -hands[1].x;
					shoulders[0].x = -shoulders[0].x;
					shoulders[1].x = -shoulders[1].x;
					benddirs[0].x = -benddirs[0].x;
					benddirs[1].x = -benddirs[1].x;
				}

				const float leftHandSqr = hands[0].GetSquaredLength();
				const float rightHandSqr = hands[1].GetSquaredLength();
				if (leftHandSqr > 0.01F || rightHandSqr > 0.01F) {
					Handle<IModel> armModel = renderer.RegisterModel((TeamModelFile(modelPath, "Arm.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());
					Handle<IModel> upperModel = renderer.RegisterModel((TeamModelFile(modelPath, "UpperArm.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());
					Handle<IModel> armRightModel = renderer.RegisterModel((TeamModelFile(modelPath, "ArmRight.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());
					Handle<IModel> upperRightModel = renderer.RegisterModel((TeamModelFile(modelPath, "UpperArmRight.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());

					// manual adjustment
					Vector3 trans = MakeVector3(0, 0, 0);
					float sp = 1.0F - aimDownState;
					trans.x += (float)cg_viewWeaponX * sp;
					trans.y += (float)cg_viewWeaponY * sp;
					trans.z += (float)cg_viewWeaponZ * sp;
					trans.x *= fabsf(weapSide);

					// add weapon sway
					trans += viewWeaponSway * sp;

					const float armlen = 0.5F;
					const float armlenSqr = armlen * armlen;
					const Matrix4 armsScale = Matrix4::Scale(0.05F);

					auto getArmMatrix = [&](const Vector3& v1, const Vector3& v2) {
						Vector3 axes[3];
						axes[2] = (v1 - v2).Normalize();
						axes[1] = Vector3::Cross(axes[2], MakeVector3(0, 0, 1)).Normalize();
						axes[0] = Vector3::Cross(axes[1], axes[2]).Normalize();
						Matrix4 mat = Matrix4::FromAxis(axes[0], axes[1], axes[2], v2);
						if (mirrored)
							mat = Matrix4::Scale(-1, 1, 1) * mat;
						return eyeMatrix * mat * armsScale;
					};

					auto renderArm = [&](int i) {
						const Vector3 shoulder = shoulders[i] + trans;
						const Vector3& hand = hands[i];
						const Vector3& benddir = benddirs[i];

						const Vector3 shoulderToHand = hand - shoulder;
						Vector3 bend = Vector3::Cross(benddir, shoulderToHand).Normalize();
						bend.z = fabsf(bend.z);

						const float distSqr = shoulderToHand.GetSquaredLength();
						const float bendlen = sqrtf(std::max(armlenSqr - distSqr * 0.25F, 0.0F));
						const Vector3 elbow = ((hand + shoulder) * 0.5F) + (bend * bendlen);

						const bool isLeftArm = mirrored ? (i != 0) : (i == 0);

						// draw arm
						param.matrix = getArmMatrix(hand, elbow);
						renderStained(isLeftArm ? *armModel : *armRightModel,
						              isLeftArm ? "Arm.kv6" : "ArmRight.kv6", gore::BloodArea::Hand);

						// draw upper arm
						param.matrix = getArmMatrix(elbow, shoulder);
						renderStained(isLeftArm ? *upperModel : *upperRightModel,
						              isLeftArm ? "UpperArm.kv6" : "UpperArmRight.kv6",
						              gore::BloodArea::Body);
					};

					if (leftHandSqr > 0.01F)
						renderArm(0);
					if (rightHandSqr > 0.01F)
						renderArm(1);
				}
			}

			// --- local view ends
		}

		void ClientPlayer::AddToSceneThirdPersonView() {
			Player& p = player;
			Weapon& w = p.GetWeapon();
			IRenderer& renderer = client.GetRenderer();
			World* world = client.GetWorld();

			std::string modelPath = GetModelPath();

			Vector3 o = p.GetFront(cg_orientationSmoothing); // interpolated
			Vector3 front2D = MakeVector3(o.x, o.y, 0).Normalize();
			Vector3 up = MakeVector3(0, 0, -1);
			Vector3 right = -Vector3::Cross(up, front2D).Normalize();

			Handle<IModel> model;
			ModelRenderParam param;
			param.customColor = ConvertColorRGB(p.GetColor());

			if (!p.IsAlive()) {
				if (!cg_ragdoll) {
					model = renderer.RegisterModel((TeamModelFile(modelPath, "Dead.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());
					param.matrix = Matrix4::FromAxis(-right, front2D, -up, p.GetEye());
					param.matrix = param.matrix * Matrix4::Translate(0.0F, 0.0F, -0.1F);
					param.matrix = param.matrix * Matrix4::Scale(0.1F);
					renderer.RenderModel(*model, param);
				}

				return;
			}

			const Vector3 origin = p.GetOrigin();

			// set clipping box to prevent drawing models that are too large
			AABB3 clip = AABB3(
				origin - Vector3(2.0F, 2.0F, 4.0F),
				origin + Vector3(2.0F, 2.0F, 2.0F)
			);
			sandboxedRenderer->SetClipBox(clip);
			sandboxedRenderer->SetAllowDepthHack(false); // disable depthhack

			// Reveal this player through walls when the client is showing them. The body
			// parts below go straight to the renderer and carry the flag on `param`,
			// while the tool the skin submits goes through the sandbox, so both have to
			// be told for the player and what they are holding to come out as one shape.
			Vector3 xrayColor;
			bool reveal = client.ShouldRevealPlayer(player, xrayColor);
			// A taunting enemy gets an outline; a server mark takes precedence.
			bool outline = !reveal && client.IsTauntHighlighted(player);
			if (outline) {
				reveal = true;
				xrayColor = MakeVector3(1.0F, 0.75F, 0.05F);
			}
			param.xray = reveal;
			param.xrayColor = xrayColor;
			param.xrayOutline = outline;
			sandboxedRenderer->SetPlayerXRay(reveal, xrayColor, outline);
			sandboxedRenderer->SetBlood((int)cg_bsGoreLevel >= 2 ? client.GetDirt(player.GetId())
			                                                   : bsgore::Dirt{});

			// ready for tool rendering
			asIScriptObject* curSkin = GetCurrentSkin(false);
			SetSkinParameterForTool(currentTool, curSkin);
			SetCommonSkinParameter(curSkin);

			float yaw = atan2f(o.y, o.x) + kHalfPi;
			float pitch = -atan2f(o.z, o.GetLength2D());

			// lower axis
			Matrix4 const lower = Matrix4::Translate(origin)
				* Matrix4::Rotate(MakeVector3(0, 0, 1), yaw);

			Matrix4 const scaler = Matrix4::Scale(0.1F)
				* Matrix4::Scale(-1, -1, 1);

			PlayerInput const inp = p.GetInput();

			float const legsPosX = 0.25F;
			float const legsPosY = inp.crouch ? 0.25F : 0.0F;
			float const legsPosZ = inp.crouch ? 0.05F : 0.1F;
			float const headPosZ = HeadDrop(inp.crouch);
			float const torsoPosZ = TorsoHeight(inp.crouch);
			float const armsPosZ = inp.crouch ? 0.0F : 0.1F;

			float armPitch = pitch;

			// slow pulse
			{
				float sp = 1.0F - aimDownState;
				float vl = sinf(time * 1.0F);

				pitch -= vl * 0.005F * sp;
				armPitch += vl * 0.0075F * sp;
			}

			if (inp.sprint)
				armPitch -= 0.9F * sprintState;

			WeaponInput actualWeapInput = p.GetWeaponInput();

			const float primaryDelay = p.GetToolPrimaryDelay(currentTool);
			const float secondaryDelay = p.GetToolSecondaryDelay(currentTool);

			if (currentTool == Player::ToolSpade) {
				const float nextSpadeTime = p.GetTimeToNextSpade();
				const float nextDigTime = p.GetTimeToNextDig();
				if (nextSpadeTime > 0.0F)
					armPitch -= (nextSpadeTime / primaryDelay);
				else if (actualWeapInput.secondary && nextDigTime > 0.0F)
					armPitch -= 1.0F - (nextDigTime / secondaryDelay);
			} else if (currentTool == Player::ToolBlock) {
				const float nextBlockTime = p.GetTimeToNextBlock();
				if (nextBlockTime > 0.0F)
					armPitch -= (nextBlockTime / primaryDelay);
			} else if (currentTool == Player::ToolWeapon) {
				const float nextFireTime = w.GetTimeToNextFire();
				if (nextFireTime > 0.0F)
					armPitch += nextFireTime;
			} else if (currentTool == Player::ToolGrenade) {
				const float fuse = p.GetGrenadeCookTime();
				if (p.IsCookingGrenade() && fuse > 0.0F)
					armPitch += fuse * DEG2RAD(30);
			}

			if (armPitch < 0.0F)
				armPitch = std::max(armPitch, -kHalfPi) * 0.9F;

			Vector3 v = p.GetVelocity();
			Vector2 legsRot;
			legsRot.x = Vector3::Dot(v, p.GetFront2D());
			legsRot.y = Vector3::Dot(v, p.GetRight());
			legsRot *= sinf(p.GetWalkAnimationProgress() * kTwoPi) * 3.0F;

			Matrix4 const legLeft = lower
				* Matrix4::Translate(-legsPosX, legsPosY, -legsPosZ)
				* Matrix4::Rotate(MakeVector3(1, 0, 0), -legsRot.x)
				* Matrix4::Rotate(MakeVector3(0, 1, 0), -legsRot.y);

			Matrix4 const legRight = lower
				* Matrix4::Translate(legsPosX, legsPosY, -legsPosZ)
				* Matrix4::Rotate(MakeVector3(1, 0, 0), legsRot.x)
				* Matrix4::Rotate(MakeVector3(0, 1, 0), legsRot.y);

			Matrix4 const torso = lower
				* Matrix4::Translate(0.0F, 0.0F, -torsoPosZ);

			Matrix4 const head = torso
				* Matrix4::Translate(0.0F, 0.0F, -headPosZ)
				* Matrix4::Rotate(MakeVector3(1, 0, 0), pitch);

			Matrix4 const arms = torso
				* Matrix4::Translate(0.0F, 0.0F, armsPosZ)
				* Matrix4::Rotate(MakeVector3(1, 0, 0), armPitch);

			const auto marksIt = client.wounds.find(player.GetId());
			std::vector<Wound>* marks =
				marksIt == client.wounds.end() ? nullptr : &marksIt->second;

			const int bloodLevel = client.GetDirt(p.GetId()).BodyLevel();
			if (marks) {
				for (Wound& wound : *marks)
					wound.Follow(p.GetOrigin());
			}

			// Legs
			{
				model = inp.crouch
					? renderer.RegisterModel((TeamModelFile(modelPath, "LegCrouch.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str())
					: renderer.RegisterModel((TeamModelFile(modelPath, "Leg.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());

				param.matrix = legLeft * scaler;
				gore::RenderWounded(renderer, *model, param,
					TeamModelFile(modelPath, (inp.crouch ? "LegCrouch.kv6" : "Leg.kv6"), p.GetTeamId(), player.IsLocalPlayer()), marks, 1 << Wound::LegLeft, bloodLevel);

				model = inp.crouch
					? renderer.RegisterModel((TeamModelFile(modelPath, "LegRightCrouch.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str())
					: renderer.RegisterModel((TeamModelFile(modelPath, "LegRight.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());

				param.matrix = legRight * scaler;
				gore::RenderWounded(renderer, *model, param,
					TeamModelFile(modelPath, (inp.crouch ? "LegRightCrouch.kv6" : "LegRight.kv6"), p.GetTeamId(), player.IsLocalPlayer()), marks, 1 << Wound::LegRight, bloodLevel);
			}

			// Torso
			{
				model = inp.crouch
					? renderer.RegisterModel((TeamModelFile(modelPath, "TorsoCrouch.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str())
					: renderer.RegisterModel((TeamModelFile(modelPath, "Torso.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());

				param.matrix = torso * scaler;
				gore::RenderWounded(renderer, *model, param,
					TeamModelFile(modelPath, (inp.crouch ? "TorsoCrouch.kv6" : "Torso.kv6"), p.GetTeamId(), player.IsLocalPlayer()), marks, 1 << Wound::Torso, bloodLevel);
			}

			// Arms
			{
				model = renderer.RegisterModel((TeamModelFile(modelPath, "Arms.kv6", p.GetTeamId(), player.IsLocalPlayer())).c_str());

				param.matrix = arms * scaler;
				gore::RenderWounded(renderer, *model, param,
					TeamModelFile(modelPath, "Arms.kv6", p.GetTeamId(), player.IsLocalPlayer()), marks,
					(1 << Wound::ArmRight) | (1 << Wound::ArmLeft), bloodLevel,
					gore::BloodArea::Hand);
			}

			// Head
			{
				const std::string headPath = TeamModelFile(modelPath, "Head.kv6", p.GetTeamId(), player.IsLocalPlayer());
				model = renderer.RegisterModel(headPath.c_str());

				param.matrix = head * scaler;
				gore::RenderWounded(renderer, *model, param, headPath, marks, 1 << Wound::Head,
					bloodLevel, gore::BloodArea::Body,
					blinkLeft > 0.0F ? BlinkHeadPath(headPath) : std::string());
			}

			// Headlamp, shown while the flashlight is lit
			if (p.IsFlashlightOn()) {
				model = renderer.RegisterModel("Models/Player/Headlamp.kv6");

				param.matrix = head * HeadlampModelMatrix();
				renderer.RenderModel(*model, param);
			}

			// Tool
			Matrix4 toolMatrix = arms;
			if (currentTool == Player::ToolWeapon) {
				const WeaponTune original = {1.0F, 0.0F, 0.0F, 0.0F};
				const WeaponTune& tune =
				  skinWeaponProfile >= 0 && skinWeaponProfile < 20
				    ? kWeaponTune[skinWeaponProfile][WeaponIndex(p.GetWeaponType())]
				    : original;
				// aumenta em torno do ponto onde a arma é segurada (frente é -y)
				const Vector3 grip = MakeVector3(0.4F, -0.9F, 0.0F);
				toolMatrix = arms *
				             Matrix4::Translate(grip + MakeVector3(tune.right, -tune.forward,
				                                                   -tune.up)) *
				             Matrix4::Scale(tune.scale) * Matrix4::Translate(-grip.x, -grip.y, -grip.z);
			}
			{
				ScriptIThirdPersonToolSkin interface(curSkin);
				interface.SetOriginMatrix(toolMatrix);
			}
			const std::vector<BSpadesPart>* parts = nullptr;
			if (currentTool == Player::ToolWeapon) {
				const int weapon = WeaponIndex(p.GetWeaponType());
				parts = &BSpadesWeaponParts(client.GetRenderer(), client.GetAudioDevice(),
				                            skinWeaponProfile, weapon,
				                            ConvertColorRGB(p.GetColor()));
				BindAssets(curSkin);
				if (parts->empty())
					parts = nullptr;
			}
			{
				// com as peças, o script de terceira pessoa só cuida do resto
				sandboxedRenderer->SetSuppressModels(parts != nullptr);
				ScriptIToolSkin interface(curSkin);
				interface.AddToScene();
				sandboxedRenderer->SetSuppressModels(false);
			}
			if (parts) {
				const Vector3 center = BSpadesVanillaCenter(
				  client.GetRenderer(), WeaponIndex(p.GetWeaponType()));
				const Matrix4 held = toolMatrix * Matrix4::Translate(0.4F, -0.9F, 0.0F) *
				                     Matrix4::Scale(-1.0F, -1.0F, 1.0F) *
				                     Matrix4::Translate(center);
				for (const BSpadesPart& part : *parts) {
					ModelRenderParam partParam = param;
					partParam.depthHack = false;
					partParam.matrix = held * part.matrix;
					partParam.customColor = part.color;
					sandboxedRenderer->RenderPart(part, partParam);
				}
			}

			hasValidOriginMatrix = true;

			// draw intel in ctf
			stmp::optional<IGameMode&> mode = world->GetMode();
			if (mode && mode->ModeType() == IGameMode::m_CTF) {
				auto& ctf = static_cast<CTFGameMode&>(mode.value());
				if (ctf.PlayerHasIntel(p)) {
					model = client.isChristmasOn
						? renderer.RegisterModel("Models/MapObjects/XmasGift.kv6")
						: renderer.RegisterModel("Models/MapObjects/Intel.kv6");
					param.customColor = ConvertColorRGB(world->GetTeamColor(1 - p.GetTeamId()));
					Matrix4 const briefcase = torso
						* (inp.crouch ? Matrix4::Translate(0, 0.8F, 0.4F)
							* Matrix4::Rotate(MakeVector3(1, 0, 0), -0.5F)
						: Matrix4::Translate(0, 0.35F, 0.7F));
					param.matrix = briefcase * scaler;
					renderer.RenderModel(*model, param);
				}
			}

			// Emit at the eye, as the first-person view does, so the beam doesn't
			// shift when the observer changes camera mode.
			Vector3 const lightOrigin = p.GetEye();
			if (!IsLampBuried(lightOrigin))
				AddFlashlightToScene(lightOrigin, false);

			// The lamp itself is seen on the front of the headlamp as drawn, though.
			UpdateFlashlightGlare(GetHeadlampLens(head));

			// third person player rendering, done
		}

		void ClientPlayer::AddToScene() {
			const LeanHandedness hand(player, client.GetLeanTilt(), aimDownState);
			SPADES_MARK_FUNCTION();

			Player& p = player;

			hasValidOriginMatrix = false;

			// Only the third-person path, which draws the lamp, gives it a glare.
			flashlightGlare.Clear();

			if (p.IsSpectator())
				return; // spectator

			// Do not draw a player with an invalid state
			if (p.GetFront().GetSquaredLength() < 0.01F)
				return;

			// distance cull
			const auto& viewOrigin = client.GetLastSceneDef().viewOrigin;
			float distSqr = (p.GetOrigin() - viewOrigin).GetSquaredLength2D();
			if (distSqr > FOG_DISTANCE_SQ)
				return;

			bool isThirdPerson = ShouldRenderInThirdPersonView();
			if (p.IsAlive() && client.FindEmote(p.GetId())) {
				const bool behind = p.IsLocalPlayer() && client.emoteThirdPerson;
				AddToSceneEmote(!isThirdPerson && !behind);
				return;
			}
			// logo depois de um emote a câmera segue atrás: desenha o corpo inteiro
			if (p.IsLocalPlayer() && p.IsAlive() && client.IsEmoteCameraHeld())
				isThirdPerson = true;
			if (!isThirdPerson)
				AddToSceneFirstPersonView();
			else
				AddToSceneThirdPersonView();

			if (cg_debugToolSkinAnchors
				&& p.IsLocalPlayer() && p.IsAlive()
				&& currentTool == Player::ToolWeapon) {
				IRenderer& renderer = client.GetRenderer();

				auto drawAxes = [&renderer](Vector3 p) {
					renderer.AddDebugLine(Vector3{p.x - 0.2F, p.y, p.z},
										  Vector3{p.x + 0.2F, p.y, p.z},
										  Vector4{1.0F, 0.0F, 0.0F, 1.0F});
					renderer.AddDebugLine(Vector3{p.x, p.y - 0.2F, p.z},
										  Vector3{p.x, p.y + 0.2F, p.z},
										  Vector4{0.0F, 0.6F, 0.0F, 1.0F});
					renderer.AddDebugLine(Vector3{p.x, p.y, p.z - 0.2F},
										  Vector3{p.x, p.y, p.z + 0.2F},
										  Vector4{0.0F, 0.0F, 1.0F, 1.0F});
				};

				drawAxes(isThirdPerson ? GetMuzzlePosition() : GetMuzzlePositionInFirstPersonView());
				drawAxes(isThirdPerson ? GetCaseEjectPosition() : GetCaseEjectPositionInFirstPersonView());
			}
		}

		void ClientPlayer::Draw2D() {
			const LeanHandedness hand(player, client.GetLeanTilt(), aimDownState);
			if (!ShouldRenderInThirdPersonView() && player.IsAlive() &&
			    !client.FindEmote(player.GetId()) &&
			    !(player.IsLocalPlayer() && client.IsEmoteCameraHeld())) {
				asIScriptObject* curSkin = GetCurrentSkin(true);

				// common process
				{
					ScriptIViewToolSkin interface(curSkin);
					interface.Draw2D();
					sandboxedRenderer->FlushDeferred2D();
				}
			}
		}

		bool ClientPlayer::ShouldRenderInThirdPersonView() {
			// The player from whom's perspective the game is
			return !client.IsPlayerInFirstPerson(player.GetId());
		}

		Vector3 ClientPlayer::GetMuzzlePosition() {
			ScriptIWeaponSkin3 interface(weaponSkin);
			if (interface.ImplementsInterface()) {
				const Vector3 muzzle = interface.GetMuzzlePosition();

				// The skin should return a legit position. Return the default position if it didn't.
				const Vector3 origin = player.GetOrigin();
				AABB3 clip = AABB3(
					origin - Vector3(2.0F, 2.0F, 4.0F),
					origin + Vector3(2.0F, 2.0F, 2.0F)
				);
				if (clip.Contains(muzzle))
					return muzzle;
			}

			return (GetEyeMatrix() * MakeVector3(-0.13F, 1.5F, 0.2F)).GetXYZ();
		}

		Vector3 ClientPlayer::GetMuzzlePositionInFirstPersonView() {
			if (cg_trueAimDownSight && cg_pngScope && aimDownState > 0.99F)
				return (GetEyeMatrix() * MakeVector3(0.0F, 0.5F, 0.0F)).GetXYZ();

			if (cg_classicViewWeapon) {
				const Vector3 origin = classicViewWeaponOrigin;

				Vector3 muzzle = MakeVector3(0.0F, 0.0F, 0.0F);
				switch (player.GetWeaponType()) {
					case RIFLE_WEAPON: muzzle = MakeVector3(0.0F, 0.55F, -0.075F); break;
					case SMG_WEAPON: muzzle = MakeVector3(0.0F, 0.25F, -0.075F); break;
					case SHOTGUN_WEAPON: muzzle = MakeVector3(0.0F, 0.4F, -0.075F); break;
				}

				return (GetEyeMatrix() * (origin + muzzle)).GetXYZ();
			}

			ScriptIWeaponSkin3 interface(weaponViewSkin);
			if (interface.ImplementsInterface())
				return (GetEyeMatrix() * interface.GetMuzzlePosition()).GetXYZ();

			return (GetEyeMatrix() * MakeVector3(-0.13F, 1.5F, 0.2F)).GetXYZ();
		}

		Vector3 ClientPlayer::GetCaseEjectPosition() {
			ScriptIWeaponSkin3 interface(weaponSkin);
			if (interface.ImplementsInterface()) {
				const Vector3 caseEject = interface.GetCaseEjectPosition();

				// The skin should return a legit position. Return the default position if it didn't.
				const Vector3 origin = player.GetOrigin();
				AABB3 clip = AABB3(
					origin - Vector3(2.0F, 2.0F, 4.0F),
					origin + Vector3(2.0F, 2.0F, 2.0F)
				);
				if (clip.Contains(caseEject))
					return caseEject;
			}

			return (GetEyeMatrix() * MakeVector3(-0.13F, 0.5F, 0.2F)).GetXYZ();
		}

		Vector3 ClientPlayer::GetCaseEjectPositionInFirstPersonView() {
			if (cg_classicViewWeapon) {
				const Vector3 origin = classicViewWeaponOrigin;

				Vector3 caseEject = MakeVector3(0.0F, 0.0F, 0.0F);
				switch (player.GetWeaponType()) {
					case RIFLE_WEAPON: caseEject = MakeVector3(0.0F, 0.125F, -0.1F); break;
					case SMG_WEAPON: caseEject = MakeVector3(0.0F, 0.2F, -0.1F); break;
					case SHOTGUN_WEAPON: caseEject = MakeVector3(0.0F, 0.0F, -0.1F); break;
				}

				return (GetEyeMatrix() * (origin + caseEject)).GetXYZ();
			}

			ScriptIWeaponSkin3 interface(weaponViewSkin);
			if (interface.ImplementsInterface())
				return (GetEyeMatrix() * interface.GetCaseEjectPosition()).GetXYZ();

			return (GetEyeMatrix() * MakeVector3(-0.13F, 0.5F, 0.2F)).GetXYZ();
		}

		struct ClientPlayer::AmbienceInfo {
			float room, size, distance;
		};

		ClientPlayer::AmbienceInfo ClientPlayer::ComputeAmbience() {
			const auto& viewOrigin = client.GetLastSceneDef().viewOrigin;
			const auto& rayFrom = player.GetEye();

			if (!cg_environmentalAudio) {
				AmbienceInfo result;
				result.room = 0.0F;
				result.distance = (viewOrigin - rayFrom).GetLength();
				result.size = 0.0F;
				return result;
			}

			float maxDistance = 40.0F;
			GameMap& map = *client.map;

			// uniformly distributed random unit vectors
			const Vector3 directions[24] = {
			  {-0.4806003057749437F, -0.42909622618705534F, 0.7647874049440525F},
			  {-0.32231294555647927F, 0.6282069816346844F, 0.7081457147735524F},
			  {0.048740582496498826F, -0.6670915238644523F, 0.7433796166200044F},
			  {0.4507022412112344F, 0.2196054264547812F, 0.8652403980621708F},
			  {-0.42721511627413183F, -0.587164590982542F, -0.6875499891085622F},
			  {-0.5570464880797501F, 0.3832470400156089F, -0.7367638131974799F},
			  {0.4379032819319448F, -0.5217172826725083F, -0.732155579528044F},
			  {0.5505793235065188F, 0.5884516130938041F, -0.5921039668625805F},
			  {0.681714179159347F, -0.6289005125058891F, -0.3738314102679548F},
			  {0.882424317058847F, 0.4680895178240496F, -0.047111866514457174F},
			  {0.8175844570742612F, -0.5123280060684333F, 0.26282250616819125F},
			  {0.7326555076593512F, 0.16938649523355995F, 0.6591844372623717F},
			  {-0.8833847855718798F, -0.46859333747646814F, -0.007183640636104698F},
			  {-0.6478926243769724F, 0.5325399055055595F, -0.5446433661783178F},
			  {-0.7011236289377749F, -0.4179353735633245F, 0.5777159167528706F},
			  {-0.8834742898471629F, 0.3226030059694268F, 0.3397064611080296F},
			  {-0.701272268659947F, 0.7126868112640804F, -0.017167243773185584F},
			  {-0.4048459451282839F, 0.8049148135357349F, 0.4338339586338529F},
			  {0.10511344475950758F, 0.7400485819463978F, -0.664288536774432F},
			  {0.4228172536676786F, 0.7759558485735245F, 0.46810051384874957F},
			  {-0.641642302739998F, -0.7293326298605313F, -0.23742171416118207F},
			  {-0.269582155924164F, -0.957885171758109F, 0.09890125850168793F},
			  {0.09274966874325204F, -0.9126579244190587F, -0.39806156803076687F},
			  {0.49359438685568013F, -0.721891173178783F, 0.48501310843226225F}
			};

			std::array<float, 24> distances;
			std::array<float, 24> feedbacknesses;

			std::fill(feedbacknesses.begin(), feedbacknesses.end(), 0.0F);

			for (std::size_t i = 0; i < distances.size(); ++i) {
				float& distance = distances[i];
				float& feedbackness = feedbacknesses[i];

				const Vector3& rayTo = directions[i];

				IntVector3 hitPos;
				if (map.CastRay(rayFrom, rayTo, maxDistance, hitPos)) {
					distance = (MakeVector3(hitPos) - rayFrom).GetLength();
					feedbackness = map.CastRay(rayFrom, -rayTo, maxDistance, hitPos) ? 1.0F : 0.0F;
				} else {
					distance = maxDistance * 2.0F;
				}
			}

			// monte-carlo integration
			unsigned int rayHitCount = 0;
			float roomSize = 0.0F;
			float feedbackness = 0.0F;

			for (float dist : distances) {
				if (dist < maxDistance) {
					rayHitCount++;
					roomSize += dist;
				}
			}

			for (float fb : feedbacknesses)
				feedbackness += fb;

			float reflections;
			if (rayHitCount > distances.size() / 4) {
				roomSize /= (float)rayHitCount;
				reflections = (float)rayHitCount / (float)distances.size();
			} else {
				reflections = 0.1F;
				roomSize = 100.0F;
			}

			feedbackness /= (float)distances.size();
			feedbackness = std::min(std::max(0.0F, feedbackness - 0.35F) / 0.5F, 1.0F);

			AmbienceInfo result;
			result.room = reflections * feedbackness;
			result.distance = (viewOrigin - rayFrom).GetLength();
			result.size = std::max(std::min(roomSize / 15.0F, 1.0F), 0.0F);
			result.room *= std::max(0.0F, std::min((result.size - 0.1F) * 4.0F, 1.0F));
			result.room *= 1.0F - result.size * 0.3F;

			return result;
		}

		void ClientPlayer::FiredWeapon() {
			const LeanHandedness hand(player, client.GetLeanTilt(), aimDownState);
			Player& p = player;

			// continua de olhos abertos entre um tiro e outro
			shotHold = 1.0F;
			blinkLeft = 0.0F;

			bool isThirdPerson = ShouldRenderInThirdPersonView();

			// make dlight
			int muzzleMode = cg_muzzleFire;
			if (muzzleMode == 1 || (muzzleMode == 2 && isThirdPerson)) {
				Vector3 muzzle = isThirdPerson
					? GetMuzzlePosition()
					: GetMuzzlePositionInFirstPersonView();

				bool showMuzzleSmoke = true;
				if (cg_trueAimDownSight && cg_pngScope && aimDownState > 0.99F)
					showMuzzleSmoke = false;
				client.MuzzleFire(muzzle, isThirdPerson || showMuzzleSmoke);
			}

			// FIXME: what if current tool isn't weapon?
			asIScriptObject* skin = isThirdPerson ? weaponSkin : weaponViewSkin;
			BindAssets(skin);

			{
				ScriptIWeaponSkin2 interface(skin);
				if (interface.ImplementsInterface()) {
					// sound ambience estimation
					auto ambience = ComputeAmbience();
					interface.SetSoundEnvironment(ambience.room, ambience.size, ambience.distance);
					interface.SetSoundOrigin(p.GetEye());
				} else if (isThirdPerson && !hasValidOriginMatrix) {
					// Legacy skin scripts rely on OriginMatrix which is only updated when
					// the player's location is within the fog range.
					return;
				}
			}

			{
				ScriptIWeaponSkin interface(skin);
				interface.WeaponFired();
			}
		}

		void ClientPlayer::EjectedBrass() {
			const LeanHandedness hand(player, client.GetLeanTilt(), aimDownState);
			IRenderer& renderer = client.GetRenderer();
			IAudioDevice& audioDevice = client.GetAudioDevice();
			Player& p = player;
			WeaponType weaponType = p.GetWeaponType();

			// distance cull
			const auto& viewOrigin = client.GetLastSceneDef().viewOrigin;
			float distSqr = (p.GetOrigin() - viewOrigin).GetSquaredLength2D();
			if (distSqr > FOG_DISTANCE_SQ)
				return;

			BindAssets(weaponViewSkin);

			Handle<IModel> model;
			Handle<IAudioChunk> snd = NULL;
			Handle<IAudioChunk> snd2 = NULL;
			switch (weaponType) {
				case RIFLE_WEAPON:
					model = sandboxedRenderer->RegisterModel("Models/Weapons/Rifle/Casing.kv6");
					snd = SampleRandomBool()
							? audioDevice.RegisterSound("Sounds/Weapons/Rifle/ShellDrop1.opus")
							: audioDevice.RegisterSound("Sounds/Weapons/Rifle/ShellDrop2.opus");
					snd2 = audioDevice.RegisterSound("Sounds/Weapons/Rifle/ShellWater.opus");
					break;
				case SHOTGUN_WEAPON:
					model = sandboxedRenderer->RegisterModel("Models/Weapons/Shotgun/Casing.kv6");
					break;
				case SMG_WEAPON:
					model = sandboxedRenderer->RegisterModel("Models/Weapons/SMG/Casing.kv6");
					snd = SampleRandomBool()
							? audioDevice.RegisterSound("Sounds/Weapons/SMG/ShellDrop1.opus")
							: audioDevice.RegisterSound("Sounds/Weapons/SMG/ShellDrop2.opus");
					snd2 = audioDevice.RegisterSound("Sounds/Weapons/SMG/ShellWater.opus");
					break;
			}

			if (model) {
				const bool thirdPerson = ShouldRenderInThirdPersonView();
				Vector3 origin = thirdPerson
					? GetCaseEjectPosition()
					: GetCaseEjectPositionInFirstPersonView();

				// A skin handling its handedness (IViewToolSkin2) is never mirrored
				// and may say where its brass flies.
				ScriptIViewToolSkin2 handedSkin(weaponViewSkin);
				const bool skinHandlesSide = !thirdPerson && handedSkin.ImplementsInterface();

				// Out to the right, or to the left for a left-handed player's own
				// mirrored gun; another player's gun is held as its skin shows it,
				// whatever this player's handedness.
				float weapSide = Clamp((float)cg_viewWeaponSide, -1.0F, 1.0F);
				bool mirrored = weapSide < 0.0F && !thirdPerson && !skinHandlesSide;
				float casingSide = mirrored ? -1.0F : 1.0F;
				Vector3 o = p.GetFront();
				Vector3 vel = o * 0.5F + p.GetRight() * casingSide + p.GetUp() * 0.2F;

				if (skinHandlesSide) {
					const Vector3 dir = handedSkin.GetCaseEjectDirection();
					if (dir.GetSquaredLength() > 1.0E-8F) {
						const Matrix4 eye = GetEyeMatrix();
						vel = (eye * dir).GetXYZ() - eye.GetOrigin();
					}
				}

				if (weaponType == SHOTGUN_WEAPON)
					vel *= 0.5F;

				const Vector3 flyDir = vel * 10.0F;
				const Vector3 casingRight = Vector3::Cross(o, MakeVector3(0, 0, 1)).Normalize();
				const Vector3 casingUp = Vector3::Cross(casingRight, o);
				const Matrix4 mat = Matrix4::FromAxis(casingRight, o, casingUp, origin);

				const float lifetime = std::max((float)cg_ejectBrassLifetime, 0.1F);
				const auto params = GunDebris::Params::Casing(snd, snd2, lifetime);
				auto ent = stmp::make_unique<GunDebris>(client, model, mat, flyDir, params);
				client.AddLocalEntity(std::move(ent));
			}
		}

		void ClientPlayer::ReloadingWeapon() {
			bool isThirdPerson = ShouldRenderInThirdPersonView();

			// FIXME: what if current tool isn't weapon?
			asIScriptObject* skin = isThirdPerson ? weaponSkin : weaponViewSkin;
			BindAssets(skin);

			{
				ScriptIWeaponSkin2 interface(skin);
				if (interface.ImplementsInterface()) {
					// sound ambience estimation
					auto ambience = ComputeAmbience();
					interface.SetSoundEnvironment(ambience.room, ambience.size, ambience.distance);
					interface.SetSoundOrigin(player.GetEye());
				} else if (isThirdPerson && !hasValidOriginMatrix) {
					// Legacy skin scripts rely on OriginMatrix which is only updated when
					// the player's location is within the fog range.
					return;
				}
			}

			// Whatever the skin plays for the reload is tagged as this player's, so an
			// aborted reload can stop it.
			{
				IAudioDevice& audioDevice = client.GetAudioDevice();
				struct TagScope {
					IAudioDevice& dev;
					~TagScope() { dev.SetPlayTag(0); }
				} scope{audioDevice};
				audioDevice.SetPlayTag(reloadSoundTag);

				ScriptIWeaponSkin interface(skin);
				interface.ReloadingWeapon();
			}
		}

		void ClientPlayer::ReloadAborted(float progress) {
			// FIXME: what if current tool isn't weapon?
			asIScriptObject* skin =
			  ShouldRenderInThirdPersonView() ? weaponSkin : weaponViewSkin;
			BindAssets(skin);

			// The skin is told first and may keep its reload sounds playing; a skin
			// that does not know about aborts has them faded out.
			bool stopSounds = true;
			ScriptIWeaponSkin4 interface(skin);
			if (interface.ImplementsInterface())
				stopSounds = interface.ReloadAborted(progress);

			if (stopSounds)
				client.GetAudioDevice().StopTagged(reloadSoundTag);
		}

		void ClientPlayer::ReloadedWeapon() {
			// FIXME: what if current tool isn't weapon?
			asIScriptObject* skin = ShouldRenderInThirdPersonView() ? weaponSkin : weaponViewSkin;
			BindAssets(skin);

			{
				ScriptIWeaponSkin interface(skin);
				interface.ReloadedWeapon();
			}
		}
	} // namespace client
} // namespace spades