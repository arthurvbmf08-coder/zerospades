/*
 This file is part of OpenSpades.
 OpenSpades is free software: you can redistribute it and/or modify it under the terms of
 the GNU General Public License as published by the Free Software Foundation, either
 version 3 of the License, or (at your option) any later version.
 */
#include <algorithm>
#include <cmath>
#include <map>

#include <Core/FileManager.h>
#include <Core/IStream.h>
#include <Core/Settings.h>
#include <Core/VoxelModel.h>

#include "BSpadesGore.h"
#include "Gore.h"
#include "BSpadesBloodLevel.h"
#include "GoreCarve.h"
#include "IRenderer.h"

SPADES_SETTING(cg_bsGoreLevel);

namespace spades {
	namespace client {
		namespace gore {
			namespace {
				Handle<IModel> cube;
				std::map<std::string, Handle<IModel>> bloodyModels;
				std::map<std::string, Handle<IModel>> woundedModels;
				std::map<std::string, Handle<VoxelModel>> cleanModels;

				Handle<VoxelModel> LoadModel(const std::string& path) {
					auto stream = FileManager::OpenForReading(path.c_str());
					return VoxelModel::LoadKV6(*stream);
				}

				/**
				 * Olhos fechados; com `wink`, só a metade esquerda do personagem (x alto
				 * no modelo, que é desenhado espelhado) vem de `closedPath`.
				 */
				Handle<VoxelModel> LoadClosedEyes(const std::string& path,
				                                  const std::string& closedPath, bool wink) {
					Handle<VoxelModel> closed = LoadModel(closedPath);
					if (!wink)
						return closed;
					Handle<VoxelModel> open = LoadModel(path);
					if (open->GetWidth() != closed->GetWidth() ||
					    open->GetHeight() != closed->GetHeight() ||
					    open->GetDepth() != closed->GetDepth())
						return open;
					auto out = Handle<VoxelModel>::New(open->GetWidth(), open->GetHeight(),
					                                   open->GetDepth());
					for (int x = 0; x < open->GetWidth(); x++)
						for (int y = 0; y < open->GetHeight(); y++)
							for (int z = 0; z < open->GetDepth(); z++) {
								VoxelModel& src = x >= open->GetWidth() / 2 ? *closed : *open;
								if (src.IsSolid(x, y, z))
									out->SetSolid(x, y, z, src.GetColor(x, y, z));
							}
					out->SetOrigin(open->GetOrigin());
					return out;
				}

				/** Finds the voxel the mark belongs to; returns its index in the model. */
				int PlaceWound(Wound& w, VoxelModel& m, const Matrix4& matrix, const AABB3& bounds) {
					const Vector3 size = MakeVector3(static_cast<float>(m.GetWidth()),
						static_cast<float>(m.GetHeight()), static_cast<float>(m.GetDepth()));

					// the shot, in voxel coordinates
					Vector3 origin, dir;
					if (!w.placed) {
						const Matrix4 inv = matrix.Inversed();
						origin = (inv * (w.hitPos - w.dir * 2.0F)).GetXYZ() - bounds.min;
						dir = ((inv * w.hitPos).GetXYZ() - bounds.min - origin).Normalize();
					}

					int best = -1;
					float bestScore = 1.0E9F;
					Vector3 bestPos = MakeVector3(0.0F, 0.0F, 0.0F);
					for (int x = 0; x < m.GetWidth(); x++)
					for (int y = 0; y < m.GetHeight(); y++)
					for (int z = 0; z < m.GetDepth(); z++) {
						if (!m.IsSolid(x, y, z))
							continue;
						const Vector3 p = MakeVector3(x + 0.5F, y + 0.5F, z + 0.5F);
						float score;
						if (w.placed) {
							score = (p - w.frac * size).GetSquaredLength();
						} else {
							// the first voxel on the line of fire, or else the closest to it
							const float along = Vector3::Dot(p - origin, dir);
							const float off = (p - origin - dir * along).GetLength();
							score = off < 0.8F ? along : 1.0E5F + off;
						}
						if (score < bestScore) {
							bestScore = score;
							best = (x + y * m.GetWidth()) * m.GetDepth() + z;
							bestPos = p;
						}
					}

					if (best >= 0 && !w.placed) {
						for (int i = 0; i < 3; i++)
							w.frac[i] = bestPos[i] / size[i];
						w.localDir = dir;
						w.placed = true;
					}
					return best;
				}

				/** Draws a box of the given size centered at `pos`, in the space of `m`. */
				void Box(IRenderer& r, const Matrix4& m, const Vector3& pos, const Vector3& size,
				         const Vector3& color) {
					if (!cube)
						return;
					const AABB3 b = cube->GetBoundingBox();
					const Vector3 c = (b.min + b.max) * 0.5F;
					const Vector3 ext = b.max - b.min;

					ModelRenderParam param;
					param.customColor = color;
					param.drawOutline = false;
					param.matrix = m * Matrix4::Translate(pos)
						* Matrix4::Scale(size.x / ext.x, size.y / ext.y, size.z / ext.z)
						* Matrix4::Translate(-c);
					r.RenderModel(*cube, param);
				}

				unsigned int Hash(int x, int y, int z) {
					unsigned int h = x * 73856093U ^ y * 19349663U ^ z * 83492791U;
					h ^= h >> 13;
					h *= 0x5bd1e995U;
					return h ^ (h >> 15);
				}

				/** Pinta o sangue de `level` (1 a 5); os níveis de cima cobrem os de baixo. */
				void Stain(VoxelModel& m, BloodArea area, int level) {
					// porcentagem coberta em cada nível
					static const unsigned int kGun[] = {28, 36, 46, 78, 100};
					static const unsigned int kHandTip[] = {28, 36, 46, 82, 100};
					static const unsigned int kForearm[] = {0, 8, 18, 50, 92};
					static const unsigned int kBody[] = {8, 16, 28, 60, 92};
					const int i = level - 1;
					const Vector3 origin = m.GetOrigin();

					// distance from the grip (or elbow) to the farthest voxel
					float reach = 0.0F;
					for (int x = 0; x < m.GetWidth(); x++)
					for (int y = 0; y < m.GetHeight(); y++)
					for (int z = 0; z < m.GetDepth(); z++) {
						if (m.IsSolid(x, y, z))
							reach = std::max(reach, (MakeVector3(x, y, z) + origin).GetLength());
					}

					for (int x = 0; x < m.GetWidth(); x++)
					for (int y = 0; y < m.GetHeight(); y++)
					for (int z = 0; z < m.GetDepth(); z++) {
						if (!m.IsSolid(x, y, z))
							continue;
						const bool tip = (MakeVector3(x, y, z) + origin).GetLength() > reach * 0.55F;
						unsigned int chance = kBody[i];
						switch (area) {
							case BloodArea::Gun: chance = kGun[i]; break;
							// the blade gets soaked, the handle barely
							case BloodArea::Spade: chance = tip ? 75 : 6; break;
							case BloodArea::Hand: chance = tip ? kHandTip[i] : kForearm[i]; break;
							case BloodArea::Body: break;
						}
						if (Hash(x / 2, y / 2, z / 2) % 100 >= chance)
							continue;
						const uint32_t red = 75 + Hash(x, y, z) % 60;
						uint32_t& color = m.GetColor(x, y, z);
						color = (color & 0xff000000U) | red;
					}
				}
			} // namespace

			void Init(IRenderer& r) {
				auto model = Handle<VoxelModel>::New(1, 1, 1);
				model->SetSolid(0, 0, 0, 0); // black voxels take the custom color
				model->SetOrigin(MakeVector3(-0.5F, -0.5F, -0.5F));
				cube = r.CreateModel(*model);
				bloodyModels.clear();
				woundedModels.clear();
				cleanModels.clear();
			}

			void Shutdown() {
				cube = {};
				bloodyModels.clear();
				woundedModels.clear();
				cleanModels.clear();
			}

			void RenderWounded(IRenderer& r, IModel& model, const ModelRenderParam& param,
			                   const std::string& path, std::vector<Wound>* wounds, int partMask,
			                   int bloodLevel, BloodArea area, const std::string& blinkPath, bool wink) {
				IModel* drawn = &model;
				Handle<IModel> closed;
				if ((int)cg_bsGoreLevel < 2)
					bloodLevel = 0;
				bool carved = false;

				if ((int)cg_bsGoreLevel >= 1 && wounds) {
					try {
						const bool holes = bsgore::HasHoles(cg_bsGoreLevel);
						std::vector<Carving> carvings;
						for (Wound& w : *wounds) {
							if (!(partMask & (1 << w.part)) || w.friendly)
								continue;
							Handle<VoxelModel>& clean = cleanModels[path];
							if (!clean)
								clean = LoadModel(path);
							const int index = PlaceWound(w, *clean, param.matrix, model.GetBoundingBox());
							if (index < 0)
								continue;

							Carving c;
							c.hole = holes ? w.hole : Wound::Mark;
							c.part = w.part;
							c.z = index % clean->GetDepth();
							const int xy = index / clean->GetDepth();
							c.x = xy % clean->GetWidth();
							c.y = xy / clean->GetWidth();
							c.through = holes && w.through;
							c.living = w.living;
							// the shot, snapped to the closest axis of the model
							const Vector3 d = w.localDir;
							c.axis = fabsf(d.x) > fabsf(d.y) ? (fabsf(d.x) > fabsf(d.z) ? 0 : 2)
							                                 : (fabsf(d.y) > fabsf(d.z) ? 1 : 2);
							c.sign = d[c.axis] < 0.0F ? -1 : 1;
							carvings.push_back(c);
						}

						if (!carvings.empty()) {
							// marks first, then small to big holes, so the big ones win
							std::stable_sort(carvings.begin(), carvings.end(),
								[](const Carving& a, const Carving& b) { return a.hole < b.hole; });

							std::string key = path + "|" + std::to_string(static_cast<int>(area)) + "|"
								+ std::to_string(bloodLevel) + "|" + blinkPath + (wink ? "|wink" : "");
							for (const Carving& c : carvings) {
								key += ":" + std::to_string(c.x) + "," + std::to_string(c.y) + ","
									+ std::to_string(c.z) + "," + std::to_string(c.hole);
								if (c.hole != Wound::Mark)
									key += "," + std::to_string(c.axis * c.sign) + (c.through ? "t" : "") + (c.living ? "L" : "");
							}

							if (woundedModels.size() > 512)
								woundedModels.clear();
							Handle<IModel>& painted = woundedModels[key];
							if (!painted) {
								Handle<VoxelModel> m = LoadModel(path);
								if (bloodLevel > 0)
									Stain(*m, area, bloodLevel);
								Carve(*m, carvings);
								if (!blinkPath.empty()) {
									Handle<VoxelModel> open = LoadModel(path);
									Handle<VoxelModel> blink = LoadClosedEyes(path, blinkPath, wink);
									if (bloodLevel > 0) {
										Stain(*open, area, bloodLevel);
										Stain(*blink, area, bloodLevel);
									}
									CloseEyes(*m, *open, *blink);
								}
								painted = r.CreateModel(*m);
							}
							drawn = painted.GetPointerOrNull();
							carved = true;
						}
					} catch (const std::exception&) {
						// draw the clean model
					}
				}

				if (!carved) {
					// sem ferimentos, o modelo piscando é desenhado inteiro
					const std::string& look = blinkPath.empty() ? path : blinkPath;
					if (wink && !blinkPath.empty()) {
						const std::string key = blinkPath + "|wink|" +
						                        std::to_string(static_cast<int>(area)) + "|" +
						                        std::to_string(bloodLevel);
						Handle<IModel>& cached = woundedModels[key];
						if (!cached) {
							try {
								Handle<VoxelModel> m = LoadClosedEyes(path, blinkPath, true);
								if (bloodLevel > 0)
									Stain(*m, area, bloodLevel);
								cached = r.CreateModel(*m);
							} catch (const std::exception&) {
								// sem o modelo, fica de olhos abertos
							}
						}
						if (cached)
							drawn = cached.GetPointerOrNull();
					} else if (!blinkPath.empty()) {
						closed = r.RegisterModel(blinkPath.c_str());
						drawn = closed.GetPointerOrNull();
					}
					if (bloodLevel > 0 && !wink) {
						Handle<IModel> stained = GetBloodyModel(r, look, area, bloodLevel);
						if (stained)
							drawn = stained.GetPointerOrNull(); // the cache keeps it alive
					}
				}

				r.RenderModel(*drawn, param);
			}

			void PlaceWounds(IModel& model, const Matrix4& matrix, const std::string& path,
			                 std::vector<Wound>& wounds, int partMask) {
				try {
					for (Wound& w : wounds) {
						if (w.placed || w.friendly || !(partMask & (1 << w.part)))
							continue;
						Handle<VoxelModel>& clean = cleanModels[path];
						if (!clean)
							clean = LoadModel(path);
						PlaceWound(w, *clean, matrix, model.GetBoundingBox());
					}
				} catch (const std::exception&) {
					// sem o modelo, a marca é posicionada depois
				}
			}

			void DrawStump(IRenderer& r, const Vector3& pos, const Vector3& dir) {
				if ((int)cg_bsGoreLevel < 2)
					return;

				const Vector3 up = fabsf(dir.z) > 0.9F ? MakeVector3(1, 0, 0) : MakeVector3(0, 0, 1);
				const Vector3 a = Vector3::Cross(dir, up).Normalize();
				const Vector3 b = Vector3::Cross(dir, a);
				const Matrix4 m = Matrix4::FromAxis(a, b, dir, pos);

				const Vector3 flesh = MakeVector3(0.45F, 0.02F, 0.02F);
				const Vector3 meat = MakeVector3(0.65F, 0.12F, 0.12F);
				const Vector3 bone = MakeVector3(0.9F, 0.86F, 0.72F);

				// raw flesh covering the cut, with ragged pieces around it
				Box(r, m, MakeVector3(0, 0, 0.0F), MakeVector3(0.26F, 0.26F, 0.1F), flesh);
				Box(r, m, MakeVector3(0.1F, 0.05F, 0.08F), MakeVector3(0.09F, 0.09F, 0.13F), meat);
				Box(r, m, MakeVector3(-0.08F, 0.08F, 0.06F), MakeVector3(0.08F, 0.08F, 0.1F), flesh);
				Box(r, m, MakeVector3(-0.04F, -0.1F, 0.09F), MakeVector3(0.07F, 0.07F, 0.15F), meat);
				// the bone, with a splintered tip
				Box(r, m, MakeVector3(0, 0, 0.16F), MakeVector3(0.09F, 0.09F, 0.3F), bone);
				Box(r, m, MakeVector3(0.025F, 0.02F, 0.34F), MakeVector3(0.04F, 0.04F, 0.08F), bone);
			}

			Handle<IModel> GetBloodyModel(IRenderer& r, const std::string& path, BloodArea area,
			                              int level) {
				if (level <= 0)
					return {};
				level = std::min(level, bsgore::kMaxBloodLevel);
				const std::string key = path + "|" + std::to_string(static_cast<int>(area)) + "|"
					+ std::to_string(level);
				const auto cached = bloodyModels.find(key);
				if (cached != bloodyModels.end())
					return cached->second;

				Handle<IModel> result;
				try {
					Handle<VoxelModel> m = LoadModel(path);
					Stain(*m, area, level);
					result = r.CreateModel(*m);
				} catch (const std::exception&) {
					// keep the clean model
				}
				bloodyModels[key] = result;
				return result;
			}
		} // namespace gore
	} // namespace client
} // namespace spades
