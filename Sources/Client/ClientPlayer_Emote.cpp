// Desenho do jogador fazendo um emote: corpo articulado (os modelos de braço e
// perna são partidos ao meio para dobrar cotovelo e joelho), arma e objetos.
#include "Client.h"
#include "ClientPlayer.h"

#include <initializer_list>

#include "BSpadesSkins.h"
#include "CTFGameMode.h"
#include "Gore.h"
#include "IModel.h"
#include "IRenderer.h"
#include "Player.h"
#include "TeamModels.h"
#include "Weapon.h"
#include "World.h"
#include <Core/FileManager.h>
#include <Core/Settings.h>
#include <Core/VoxelModel.h>

SPADES_SETTING(cg_bsGoreLevel);

namespace spades {
	namespace client {
		namespace {
			struct Box {
				int x0, x1, y0, y1, z0, z1;
				uint32_t r, g, b;
			};

			// objetos pequenos feitos em código, para não precisar de arquivos no pak
			Handle<IModel> MakeProp(IRenderer& renderer, int w, int h, int d, Vector3 origin,
			                        std::initializer_list<Box> boxes) {
				auto model = Handle<VoxelModel>::New(w, h, d);
				for (const Box& b : boxes)
					for (int x = b.x0; x <= b.x1; x++)
						for (int y = b.y0; y <= b.y1; y++)
							for (int z = b.z0; z <= b.z1; z++)
								model->SetSolid(x, y, z, b.r | (b.g << 8) | (b.b << 16));
				model->SetOrigin(origin);
				return renderer.CreateModel(*model);
			}

			Handle<VoxelModel> LoadVoxels(const std::string& path) {
				auto stream = FileManager::OpenForReading(path.c_str());
				return VoxelModel::LoadKV6(*stream);
			}

			/** Metade de cima (`lower` = falso) ou de baixo de um braço ou perna. */
			Handle<IModel> MakeHalf(IRenderer& renderer, VoxelModel& src, bool lower) {
				const int half = src.GetDepth() / 2;
				// um voxel de sobra de cada lado tapa a fresta na junta dobrada
				const int from = lower ? half - 1 : 0;
				const int to = lower ? src.GetDepth() : half + 1;
				auto out = Handle<VoxelModel>::New(src.GetWidth(), src.GetHeight(), to - from);
				for (int x = 0; x < src.GetWidth(); x++)
					for (int y = 0; y < src.GetHeight(); y++)
						for (int z = from; z < to; z++)
							if (src.IsSolid(x, y, z))
								out->SetSolid(x, y, z - from, src.GetColor(x, y, z));
				Vector3 origin = src.GetOrigin();
				if (lower)
					origin.z = -1.0F;
				out->SetOrigin(origin);
				return renderer.CreateModel(*out);
			}

			/** Cabeça piscando um olho só: meia cabeça de olhos fechados. */
			Handle<IModel> MakeWink(IRenderer& renderer, VoxelModel& open, VoxelModel& closed) {
				auto out = Handle<VoxelModel>::New(open.GetWidth(), open.GetHeight(),
				                                   open.GetDepth());
				const bool same = open.GetWidth() == closed.GetWidth() &&
				                  open.GetHeight() == closed.GetHeight() &&
				                  open.GetDepth() == closed.GetDepth();
				for (int x = 0; x < open.GetWidth(); x++)
					for (int y = 0; y < open.GetHeight(); y++)
						for (int z = 0; z < open.GetDepth(); z++) {
							VoxelModel& src = same && x < open.GetWidth() / 2 ? closed : open;
							if (src.IsSolid(x, y, z))
								out->SetSolid(x, y, z, src.GetColor(x, y, z));
						}
				out->SetOrigin(open.GetOrigin());
				return renderer.CreateModel(*out);
			}
		} // namespace

		void ClientPlayer::AddToSceneEmote(bool firstPerson) {
			Player& p = player;
			IRenderer& renderer = client.GetRenderer();
			const Client::ActiveEmote* emote = client.FindEmote(p.GetId());
			if (!emote)
				return;

			const float t = client.EmoteTime(*emote);
			const emotes::Skeleton s = client.EmoteSkeleton(p, *emote);
			const Vector3 root = client.EmoteRoot(p);
			const Vector3 front = emote->front;
			const Vector3 right = MakeVector3(-front.y, front.x, 0.0F);
			const auto Dir = [&](const emotes::V& v) {
				return right * v.x + front * v.y + MakeVector3(0.0F, 0.0F, -v.z);
			};
			const auto Pos = [&](const emotes::V& v) { return root + Dir(v); };

			const std::string modelPath = GetModelPath();
			const int team = p.GetTeamId();

			ModelRenderParam param;
			param.customColor = ConvertColorRGB(p.GetColor());
			Vector3 xrayColor;
			bool reveal = client.ShouldRevealPlayer(p, xrayColor);
			const bool outline = !reveal && client.IsTauntHighlighted(p);
			if (outline) {
				reveal = true;
				xrayColor = MakeVector3(1.0F, 0.75F, 0.05F);
			}
			param.xray = reveal;
			param.xrayColor = xrayColor;
			param.xrayOutline = outline;

			const Matrix4 scaler = Matrix4::Scale(0.1F) * Matrix4::Scale(-1, -1, 1);
			// matriz com x = direita, y = costas, z = para baixo, como os modelos esperam
			const auto Frame = [&](const emotes::Basis& b, const Vector3& pos) {
				return Matrix4::FromAxis(Dir(b.right), -Dir(b.front), -Dir(b.up), pos);
			};
			const Matrix4 torso = Frame(s.chest, Pos(s.neck));
			const Matrix4 head = Frame(s.head, Pos(s.neck));

			const auto marksIt = client.wounds.find(p.GetId());
			std::vector<Wound>* marks =
			  marksIt == client.wounds.end() ? nullptr : &marksIt->second;
			if (marks) {
				for (Wound& wound : *marks)
					wound.Follow(p.GetOrigin());
			}
			const int bloodLevel = client.GetDirt(p.GetId()).BodyLevel();

			const auto cached = [&](const std::string& key,
			                        const std::function<Handle<IModel>()>& make) {
				Handle<IModel>& model = client.emoteModels[key];
				if (!model)
					model = make();
				return model;
			};
			const auto draw = [&](IModel& model, const Matrix4& matrix) {
				param.matrix = matrix;
				renderer.RenderModel(model, param);
			};

			// tronco
			{
				const std::string path = TeamModelFile(modelPath, "Torso.kv6", team);
				auto model = renderer.RegisterModel(path.c_str());
				param.matrix = torso * scaler;
				gore::RenderWounded(renderer, *model, param, path, marks, 1 << Wound::Torso,
				                    bloodLevel);
			}

			// cabeça (a própria não é desenhada em primeira pessoa)
			if (!firstPerson) {
				const std::string path = TeamModelFile(modelPath, "Head.kv6", team);
				const std::string closed = BlinkHeadPath(path);
				const bool wink = emote->id == emotes::Flirt && t > 0.85F && t < 1.6F;
				if (wink && !closed.empty()) {
					auto model = cached(path + "|wink", [&] {
						return MakeWink(renderer, *LoadVoxels(path), *LoadVoxels(closed));
					});
					draw(*model, head * scaler);
				} else {
					auto model = renderer.RegisterModel(path.c_str());
					param.matrix = head * scaler;
					gore::RenderWounded(renderer, *model, param, path, marks, 1 << Wound::Head,
					                    bloodLevel, gore::BloodArea::Body,
					                    blinkLeft > 0.0F ? closed : std::string());
				}
			}

			// braços e pernas, em duas partes cada
			const auto segment = [&](const std::string& file, bool lower, const emotes::V& from,
			                         const emotes::V& to, bool arm) {
				const std::string path = TeamModelFile(modelPath, file, team);
				auto model = cached(path + (lower ? "|lo" : "|hi"), [&] {
					return MakeHalf(renderer, *LoadVoxels(path), lower);
				});
				const Vector3 z = (Pos(to) - Pos(from)).Normalize();
				Vector3 x = Dir(s.chest.right);
				x = x - z * Vector3::Dot(x, z);
				if (x.GetSquaredLength() < 0.001F)
					x = Dir(s.chest.front) - z * Vector3::Dot(Dir(s.chest.front), z);
				x = x.Normalize();
				const Vector3 y = Vector3::Cross(z, x).Normalize();
				Matrix4 m = Matrix4::FromAxis(x, y, z, Pos(from)) * scaler;
				if (arm)
					m = m * Matrix4::Scale(0.75F, 0.75F, 1.0F);
				draw(*model, m);
			};
			segment("ArmRight.kv6", false, s.shoulderR, s.elbowR, true);
			segment("ArmRight.kv6", true, s.elbowR, s.handR, true);
			segment("Arm.kv6", false, s.shoulderL, s.elbowL, true);
			segment("Arm.kv6", true, s.elbowL, s.handL, true);
			segment("LegRight.kv6", false, s.hipR, s.kneeR, false);
			segment("LegRight.kv6", true, s.kneeR, s.footR, false);
			segment("Leg.kv6", false, s.hipL, s.kneeL, false);
			segment("Leg.kv6", true, s.kneeL, s.footL, false);

			// matriz de um objeto que aponta para `aim`, com o topo para `up`
			const auto Held = [&](const Vector3& pos, Vector3 aim, Vector3 up) {
				aim = aim.Normalize();
				up = up - aim * Vector3::Dot(up, aim);
				if (up.GetSquaredLength() < 0.001F)
					up = Dir(s.chest.front) - aim * Vector3::Dot(Dir(s.chest.front), aim);
				up = up.Normalize();
				const Vector3 back = -aim, down = -up;
				return Matrix4::FromAxis(Vector3::Cross(back, down), back, down, pos);
			};

			// arma: na mão direita ou atravessada nas costas
			{
				const Vector3 chestRight = Dir(s.chest.right), chestFront = Dir(s.chest.front),
				              chestUp = Dir(s.chest.up);
				Matrix4 grip;
				if (s.gunOnBack) {
					const Vector3 aim = (chestUp * 0.8F + chestRight * 0.6F).Normalize();
					grip = Held(Pos(s.neck) - chestFront * 0.34F - chestUp * 0.62F -
					              chestRight * 0.2F,
					            aim, -chestFront);
				} else {
					const Vector3 aim = Dir(s.gunDir);
					// o topo da arma acompanha o cano no plano frente/cima: com o
					// cano para o alto (Relaxed), o carregador fica para a frente
					const Vector3 top = chestUp * Vector3::Dot(aim, chestFront) -
					                    chestFront * Vector3::Dot(aim, chestUp);
					grip = Held(Pos(s.handR) + aim * 0.1F, aim, top);
				}
				const Matrix4 held = grip * Matrix4::Scale(-1.0F, -1.0F, 1.0F);

				const int weapon = p.GetWeaponType() == RIFLE_WEAPON ? BSpadesRifle
				                   : p.GetWeaponType() == SMG_WEAPON  ? BSpadesSMG
				                                                      : BSpadesShotgun;
				const auto& parts = BSpadesWeaponParts(renderer, client.GetAudioDevice(),
				                                       skinWeaponProfile, weapon,
				                                       ConvertColorRGB(p.GetColor()));
				if (!parts.empty()) {
					const Vector3 center = BSpadesVanillaCenter(renderer, weapon);
					for (const BSpadesPart& part : parts) {
						ModelRenderParam partParam = param;
						partParam.customColor = part.color;
						partParam.matrix = held * Matrix4::Translate(center) * part.matrix;
						renderer.RenderModel(*part.model, partParam);
					}
				} else {
					const char* names[] = {"Rifle", "SMG", "Shotgun"};
					const int index = p.GetWeaponType() == RIFLE_WEAPON ? 0
					                  : p.GetWeaponType() == SMG_WEAPON  ? 1
					                                                     : 2;
					const std::string path =
					  std::string("Models/Weapons/") + names[index] + "/Weapon.kv6";
					draw(*renderer.RegisterModel(path.c_str()), held * Matrix4::Scale(0.05F));
				}
			}

			const Vector3 up = Dir(s.chest.up), ahead = Dir(s.chest.front);

			if (emote->id == emotes::HellYeah) {
				// garrafa na mão esquerda
				if (t > 0.2F && t < 6.1F) {
					auto bottle = cached("bottle", [&] {
						return MakeProp(renderer, 3, 3, 9, MakeVector3(-1.5F, -1.5F, -6.0F),
						                {{0, 2, 0, 2, 3, 8, 95, 48, 12},
						                 {1, 1, 1, 1, 0, 2, 95, 48, 12},
						                 {0, 2, 0, 0, 4, 6, 225, 205, 150},
						                 {1, 1, 1, 1, 0, 0, 200, 40, 30}});
					});
					// em pé; bebendo, o gargalo vira para a boca
					const float drink = emotes::Window(2.0F, 2.8F, 4.6F, 5.3F, t);
					const Vector3 z = -(up * (1.0F - 0.6F * drink) - ahead * (0.85F * drink))
					                     .Normalize();
					const Vector3 x = Dir(s.chest.right);
					draw(*bottle, Matrix4::FromAxis(x, Vector3::Cross(z, x).Normalize(), z,
					                                Pos(s.handL)) *
					                Matrix4::Scale(0.075F));
				}
				// abridor
				if (t > 0.5F && t < 2.0F) {
					auto opener = cached("opener", [&] {
						return MakeProp(renderer, 2, 5, 1, MakeVector3(-1.0F, -1.0F, -0.5F),
						                {{0, 1, 0, 2, 0, 0, 120, 75, 40},
						                 {0, 1, 3, 4, 0, 0, 185, 190, 195}});
					});
					draw(*opener, Held(Pos(s.handR), -Dir(s.chest.right), up) *
					                Matrix4::Scale(-0.07F, -0.07F, 0.07F));
				}
				// cigarro
				if (t > 6.8F && t < 12.6F) {
					auto cigarette = cached("cigarette", [&] {
						return MakeProp(renderer, 1, 7, 1, MakeVector3(-0.5F, -1.0F, -0.5F),
						                {{0, 0, 0, 1, 0, 0, 210, 140, 70},
						                 {0, 0, 2, 5, 0, 0, 240, 240, 235},
						                 {0, 0, 6, 6, 0, 0, 255, 110, 20}});
					});
					const Vector3 pos = Pos(s.handR) + up * 0.02F;
					draw(*cigarette, Held(pos, Dir(s.head.front), up) *
					                   Matrix4::Scale(-0.055F, -0.055F, 0.055F));
				}
			}

			// dois coraçõezinhos que sobem da cabeça
			if (emote->id == emotes::Flirt) {
				auto heart = cached("heart", [&] {
					return MakeProp(renderer, 5, 1, 4, MakeVector3(-2.5F, -0.5F, -2.0F),
					                {{1, 1, 0, 0, 0, 0, 255, 70, 120},
					                 {3, 3, 0, 0, 0, 0, 255, 70, 120},
					                 {0, 4, 0, 0, 1, 1, 235, 35, 95},
					                 {1, 3, 0, 0, 2, 2, 235, 35, 95},
					                 {2, 2, 0, 0, 3, 3, 215, 20, 80}});
				});
				const float starts[] = {1.0F, 1.45F};
				for (int i = 0; i < 2; i++) {
					const float age = t - starts[i];
					if (age < 0.0F || age > 1.4F)
						continue;
					const float side = i == 0 ? 1.0F : -1.0F;
					const float size = emotes::Window(0.0F, 0.25F, 1.0F, 1.4F, age);
					const Vector3 pos =
					  Pos(s.neck + s.head.up * 0.7F) +
					  right * (side * (0.22F + 0.12F * age) + 0.06F * sinf(age * 7.0F)) +
					  MakeVector3(0.0F, 0.0F, -0.55F * age);
					draw(*heart, Matrix4::FromAxis(right, -front, MakeVector3(0, 0, 1), pos) *
					               Matrix4::Scale(0.065F * size + 0.001F));
				}
			}

			// quem carrega o intel continua com ele nas costas
			stmp::optional<IGameMode&> mode = client.GetWorld()->GetMode();
			if (mode && mode->ModeType() == IGameMode::m_CTF &&
			    static_cast<CTFGameMode&>(mode.value()).PlayerHasIntel(p)) {
				auto intel = renderer.RegisterModel(client.isChristmasOn
				                                      ? "Models/MapObjects/XmasGift.kv6"
				                                      : "Models/MapObjects/Intel.kv6");
				param.customColor = ConvertColorRGB(client.GetWorld()->GetTeamColor(1 - team));
				draw(*intel, torso * Matrix4::Translate(0.0F, 0.35F, 0.7F) * scaler);
			}
		}
	} // namespace client
} // namespace spades
