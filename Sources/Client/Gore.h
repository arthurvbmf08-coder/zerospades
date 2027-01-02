/*
 This file is part of OpenSpades.
 OpenSpades is free software: you can redistribute it and/or modify it under the terms of
 the GNU General Public License as published by the Free Software Foundation, either
 version 3 of the License, or (at your option) any later version.
 */
#pragma once

#include <string>
#include <vector>

#include <Core/Math.h>

#include "IModel.h"

namespace spades {
	namespace client {
		class IRenderer;
		struct ModelRenderParam;

		/** A bullet mark or hole on the voxels of a body part model. */
		struct Wound {
			enum Part { Head, Torso, ArmRight, ArmLeft, LegRight, LegLeft };
			Part part;
			Vector3 hitPos; // world space, only used until the mark is placed
			Vector3 dir;    // direction of the shot, world space
			bool placed;
			Vector3 frac;   // position of the marked voxel in the model's bounds, 0..1
			Vector3 localDir; // direction of the shot in the model's voxels, set when placed

			// do menor para o maior; `ShotgunCross` e `RifleEntry` são os tiros em quem
			// está vivo, `RifleHole` e `ShotgunHole` os que matam
			enum Hole { Mark, SmgHole, ShotgunCross, RifleEntry, RifleHole, ShotgunHole };
			Hole hole;
			bool through;  // an SMG shot that goes out the other side
			bool living;   // hit while alive: stops at the bone and leaves it showing
			bool friendly; // from a teammate: only shows if that teammate kills
			int shooter;
			int gun;       // weapon type of the shooter
			float time;
			Vector3 origin; // where the victim stood when `hitPos` was taken

			/** Keeps a mark that is not placed yet on a victim that has moved to `now`. */
			void Follow(const Vector3& now) {
				if (!placed) {
					hitPos += now - origin;
					origin = now;
				}
			}
		};

		namespace gore {
			/** Onde o sangue vai: cada área suja de um jeito. */
			enum class BloodArea { Gun, Spade, Hand, Body };

			void Init(IRenderer&);
			void Shutdown();

			/**
			 * Draws the body part model loaded from `path`, with the marks of the parts in
			 * `partMask` (bits of `Wound::Part`) painted on it. `wounds` may be null.
			 * `blinkPath`, se não for vazio, é a versão de olhos fechados a desenhar;
			 * os ferimentos continuam calculados sobre `path`. Com `wink`, só o olho
			 * esquerdo do personagem fecha.
			 */
			void RenderWounded(IRenderer&, IModel&, const ModelRenderParam&, const std::string& path,
			                   std::vector<Wound>* wounds, int partMask, int bloodLevel = 0,
			                   BloodArea area = BloodArea::Body,
			                   const std::string& blinkPath = std::string(), bool wink = false);

			/** Só posiciona nos voxels as marcas novas das partes em `partMask`. */
			void PlaceWounds(IModel&, const Matrix4&, const std::string& path,
			                 std::vector<Wound>&, int partMask);

			/** Torn flesh and a broken bone sticking out towards `dir`. */
			void DrawStump(IRenderer&, const Vector3& pos, const Vector3& dir);

			/**
			 * A copy of the model at `path` stained with blood, `level` 1 to 5. May
			 * return null.
			 */
			Handle<IModel> GetBloodyModel(IRenderer&, const std::string& path, BloodArea,
			                              int level);
		} // namespace gore
	} // namespace client
} // namespace spades
