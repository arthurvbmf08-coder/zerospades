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
#include <cmath>

#include "BSpadesGore.h"
#include "Corpse.h"
#include "TeamModels.h"
#include "GameMap.h"
#include "IModel.h"
#include "IRenderer.h"
#include "Player.h"
#include "Weapon.h"
#include "World.h"
#include <Core/Debug.h>
#include <Core/Settings.h>

using namespace std;

DEFINE_SPADES_SETTING(cg_corpseLineCollision, "0");
DEFINE_SPADES_SETTING(cg_corpseDisableGravity, "0");

SPADES_SETTING(cg_classicPlayerModels);

namespace spades {
	namespace client {
		namespace {
			// The simulation runs with a fixed time step, so it behaves the same at any
			// frame rate and the constraints stay stiff.
			constexpr float kStep = 1.0F / 240.0F; // s, one simulation step (240 Hz)
			constexpr float kMaxFrameTime = 0.05F; // s, longer frames are simulated in slow motion
			constexpr int kIterations = 4; // constraint solver passes per step, more is stiffer but slower
			constexpr float kMaxStepDistance = 0.4F; // u per step (about 96 u/s), keeps fast nodes from skipping through blocks

			// Numerical thresholds
			constexpr float kMinLength = 1.0E-4F; // shorter vectors are treated as zero before normalizing
			constexpr float kMinNeckCross = 1.0E-4F; // squared length below which the neck is parallel to the shoulders
			constexpr float kMinSpinAngle = 1.0E-3F; // rad, smaller head spins are not drawn

			// Gravity and air
			constexpr float kGravity = 32.0F; // u/s^2, applied along +z (z grows downwards)
			constexpr float kAirDrag = 0.5F; // 1/s, velocity loss rate out of the water

			// Collision with the map
			constexpr float kRestitution = 0.2F; // bounciness of the ground and the walls
			constexpr float kMinBounceSpeed = 1.5F; // u/s, slower impacts do not bounce at all
			constexpr float kContactSkin = 0.001F; // u, gap kept between a node and the block it touches
			constexpr float kContactFriction = 10.0F; // 1/s, applied while a node touches a block
			const float kContactFrictionFactor = expf(-kContactFriction * kStep); // velocity kept per step while touching a block
			constexpr float kRestSpeed = 0.2F; // u/s, touching nodes slower than this stop dead
			constexpr int kEdgeSamples = 3; // points checked along an edge, evenly spaced between its nodes
			constexpr float kEdgeExitMargin = 0.02F; // u, extra distance past the block face when pushing out

			// Joint limits and neck
			constexpr float kLimitStiffness = 0.5F; // 0..1, soft, so a pose that breaks a limit eases out of it
			constexpr float kNeckLength = 0.6F; // u, distance from the middle of the shoulders to the head node
			constexpr float kNeckMinDot = 0.7F; // cosine limit, the head can lean about 45 degrees from the torso
			constexpr float kNeckConeStiffness = 0.3F; // 0..1, share of the way back into the cone applied per pass

			// Head snap: a damped spring pulls `headSpin` back to zero.
			constexpr float kHeadSpinStiffness = 120.0F; // 1/s^2, how hard the spring pulls the spin back
			constexpr float kHeadSpinDamping = 6.0F; // 1/s, how fast the spin oscillation dies out
			constexpr float kHeadSpinGain = 0.9F; // rad/s of spin for every u/s of head impulse
			constexpr float kHeadSpinMax = 1.3F; // rad, the spin is clamped to this length
			constexpr float kShoulderShare = 0.2F; // part of a head impulse the shoulders take
			constexpr float kSpinRestSpeed = 0.02F; // rad/s, slower spins below the drawn angle are considered at rest

			struct NodeInfo {
				float radius;
				float invMass;
			};

			// In the order of `Corpse::NodeType`.
			const NodeInfo kNodeInfo[] = {
				{0.2F, 1.0F}, // Torso1
				{0.2F, 1.0F}, // Torso2
				{0.2F, 1.0F}, // Torso3
				{0.2F, 1.0F}, // Torso4
				{0.1F, 2.0F}, // Arm1
				{0.1F, 2.0F}, // Arm2
				{0.1F, 1.25F}, // Leg1
				{0.1F, 1.25F}, // Leg2
				{0.3F, 1.25F}, // Head
			};

			// Water. Z grows downwards. The submersion is a smooth 0..1 factor instead of a
			// hard switch at the surface, which would make nodes chatter when they cross it.
			constexpr float kWaterLevel = 63.0F;
			constexpr float kWaterBand = 0.6F; // depth over which a node becomes fully submerged
			constexpr float kFloatDepth = 0.15F; // how far below the surface the nodes settle

			// Waves: traveling sine waves that move the surface up and down.
			constexpr float kWaveAmplitude = 0.15F; // blocks
			constexpr float kWaveFrequency = 1.5F; // rad/block, higher means shorter waves

			struct WaterWave {
				float dirX, dirY; // travel direction, not normalized on purpose
				float speed; // rad/s
				float weight; // strength relative to the other waves
			};

			// The second wave goes in another direction, so the sum of both does not look periodic.
			constexpr WaterWave kWaves[] = {
				{0.8F, 0.6F, 4.0F, 1.0F},
				{-0.4F, 0.9F, 6.8F, 0.5F},
			};
			constexpr float kWaveWeightSum = 1.5F; // sum of the weights above

			/** Value (-1..1) of one traveling wave at the given map position and time. */
			float TravelingWave(const WaterWave& w, float x, float y, float time) {
				return sinf(time * w.speed + (x * w.dirX + y * w.dirY) * kWaveFrequency);
			}

			/** Height of the water surface at the given map position and time. */
			float GetWaterHeight(float x, float y, float time) {
				float sum = 0.0F;
				for (const auto& w : kWaves)
					sum += w.weight * TravelingWave(w, x, y, time);
				return kWaterLevel + kWaveAmplitude * (sum / kWaveWeightSum);
			}
		} // namespace

		Corpse::Corpse(IRenderer& renderer, GameMap& map, Player& p)
			: renderer{renderer}, map{map}, missingParts{0} {
			SPADES_MARK_FUNCTION();

			static unsigned int nextSerial = 0;
			serial = ++nextSerial;

			static_assert(sizeof(kNodeInfo) / sizeof(kNodeInfo[0]) == NodeCount,
				"kNodeInfo must have an entry for every node");

			playerId = p.GetId();
			color = ConvertColorRGB(p.GetColor());
			weaponName = p.GetWeapon().GetName();
			isLocalPlayer = p.IsLocalPlayer();
			isZombiePlayer = p.IsZombie();
			teamId = p.GetTeamId();

			timeAccum = 0.0F;
			headSpin = MakeVector3(0.0F, 0.0F, 0.0F);
			headSpinVel = MakeVector3(0.0F, 0.0F, 0.0F);

			Vector3 o = p.GetFront();

			float yaw = atan2f(o.y, o.x) + kHalfPi;
			float pitch = -atan2f(o.z, o.GetLength2D());

			float armPitch = pitch;
			if (armPitch < 0.0F)
				armPitch = std::max(armPitch, -kHalfPi) * 0.9F;

			// lower axis
			Matrix4 lower = Matrix4::Translate(p.GetOrigin())
				* Matrix4::Rotate(MakeVector3(0, 0, 1), yaw);

			Matrix4 torso;

			if (p.GetInput().crouch) {
				lower = lower * Matrix4::Translate(0, 0, -0.4F);
				torso = lower * Matrix4::Translate(0, 0, -0.3F);

				SetNode(Torso1, torso * MakeVector3(0.4F, -0.15F, 0.1F));
				SetNode(Torso2, torso * MakeVector3(-0.4F, -0.15F, 0.1F));
				SetNode(Torso3, torso * MakeVector3(-0.4F, 0.8F, 0.7F));
				SetNode(Torso4, torso * MakeVector3(0.4F, 0.8F, 0.7F));
			} else {
				torso = lower * Matrix4::Translate(0, 0, -1.1F);

				SetNode(Torso1, torso * MakeVector3(0.4F, 0, 0.1F));
				SetNode(Torso2, torso * MakeVector3(-0.4F, 0, 0.1F));
				SetNode(Torso3, torso * MakeVector3(-0.4F, 0, 1));
				SetNode(Torso4, torso * MakeVector3(0.4F, 0, 1));
			}

			Matrix4 const head = torso
				* Matrix4::Rotate(MakeVector3(1, 0, 0), pitch);
			Matrix4 const arms = torso
				* Matrix4::Rotate(MakeVector3(1, 0, 0), armPitch);

			SetNode(Leg1, lower * MakeVector3(-0.4F, 0, 1));
			SetNode(Leg2, lower * MakeVector3(0.4F, 0, 1));
			SetNode(Arm1, arms * MakeVector3(0.4F, -0.8F, 0.1F));
			SetNode(Arm2, arms * MakeVector3(0.1F, -0.8F, 0.1F));
			SetNode(Head, head * MakeVector3(0, 0, -0.9F));

			for (int i = 0; i < NodeCount; i++) {
				nodes[i].radius = kNodeInfo[i].radius;
				nodes[i].invMass = kNodeInfo[i].invMass;
			}

			// The bones keep the length they have in the pose of the living player. Only
			// the directions between nodes are drawn, so the lengths do not matter visually
			// and this way nothing pops when the corpse is created.
			AddBone(Torso1, Torso2);
			AddBone(Torso3, Torso4);
			AddBone(Torso1, Torso4);
			AddBone(Torso2, Torso3);
			AddBone(Torso1, Torso3);
			AddBone(Torso2, Torso4);

			AddBone(Arm1, Torso1);
			AddBone(Arm2, Torso2);
			AddBone(Leg1, Torso3);
			AddBone(Leg2, Torso4);

			// Joint limits: arms cannot fold into the chest and legs cannot fold into the belly.
			AddLimit(Arm1, Torso3, 1.0F);
			AddLimit(Arm2, Torso4, 1.0F);
			AddLimit(Leg1, Torso2, 1.95F);
			AddLimit(Leg2, Torso1, 1.95F);

			// Settle the initial pose (the neck in particular) before the first step, so the
			// corrections do not turn into velocity.
			for (int i = 0; i < 16; i++)
				SolveConstraints();

			// Give every node a little random push so the corpses do not look identical.
			for (int i = 0; i < NodeCount; i++) {
				Vector3 vel = RandomVector() * 2.0F;
				vel.z = 0.0F; // only push sideways
				nodes[i].prev = nodes[i].pos - vel * kStep;
			}
		}

		void Corpse::SetNode(NodeType n, spades::Vector3 v) {
			SPAssert(n >= 0);
			SPAssert(n < NodeCount);
			nodes[n].pos = v;
			nodes[n].prev = v;
		}
		void Corpse::SetNode(NodeType n, spades::Vector4 v) { SetNode(n, v.GetXYZ()); }

		Corpse::~Corpse() {}

		void Corpse::AddBone(NodeType a, NodeType b) {
			Constraint c;
			c.a = a;
			c.b = b;
			c.rest = (nodes[b].pos - nodes[a].pos).GetLength();
			c.stiffness = 1.0F;
			c.minOnly = false;
			constraints.push_back(c);
		}

		void Corpse::AddLimit(NodeType a, NodeType b, float minDistance) {
			Constraint c;
			c.a = a;
			c.b = b;
			// never ask for more than the pose already has
			c.rest = std::min(minDistance, (nodes[b].pos - nodes[a].pos).GetLength());
			c.stiffness = kLimitStiffness;
			c.minOnly = true;
			constraints.push_back(c);
		}

		void Corpse::AddVelocity(NodeType n, const Vector3& v) {
			SPAssert(n >= 0);
			SPAssert(n < NodeCount);
			// the velocity of a node is the displacement of one step
			nodes[n].prev -= v * kStep;
		}

		void Corpse::SolveDistance(const Constraint& c) {
			Node& a = nodes[c.a];
			Node& b = nodes[c.b];

			const Vector3 diff = b.pos - a.pos;
			const float lenSq = diff.GetSquaredLength();

			// limits only act when the nodes are too close
			if (c.minOnly && lenSq >= c.rest * c.rest)
				return;

			const float len = sqrtf(lenSq);
			if (len < kMinLength)
				return;

			const float error = len - c.rest;
			const Vector3 correction = diff * (error / (len * (a.invMass + b.invMass)) * c.stiffness);
			a.pos += correction * a.invMass;
			b.pos -= correction * b.invMass;
		}

		void Corpse::SolveNeck() {
			Node& head = nodes[Head];
			Node& s1 = nodes[Torso1];
			Node& s2 = nodes[Torso2];

			const Vector3 mid = (s1.pos + s2.pos) * 0.5F;

			// the head hangs at a fixed distance from the middle of the shoulders
			{
				const Vector3 diff = head.pos - mid;
				const float len = diff.GetLength();
				if (len < kMinLength)
					return;

				const Vector3 n = diff * (1.0F / len);
				const float error = len - kNeckLength;
				const float denom = head.invMass + (s1.invMass + s2.invMass) * 0.25F;

				const Vector3 shift = n * (error / denom);
				head.pos -= shift * head.invMass;
				s1.pos += shift * (s1.invMass * 0.5F);
				s2.pos += shift * (s2.invMass * 0.5F);
			}

			// the neck cannot bend further than a cone around the up axis of the torso
			{
				const Vector3 mid2 = (s1.pos + s2.pos) * 0.5F;
				const Vector3 hips = (nodes[Torso3].pos + nodes[Torso4].pos) * 0.5F;

				Vector3 up = mid2 - hips;
				const float upLen = up.GetLength();
				if (upLen < kMinLength)
					return;
				up *= 1.0F / upLen;

				const Vector3 diff = head.pos - mid2;
				const float len = diff.GetLength();
				if (len < kMinLength)
					return;
				const Vector3 dir = diff * (1.0F / len);

				const float dot = Vector3::Dot(dir, up);
				if (dot >= kNeckMinDot)
					return;

				Vector3 perp = dir - up * dot;
				float perpLen = perp.GetLength();
				if (perpLen < kMinLength) {
					// the head is right below the neck, any direction will do
					perp = Vector3::Cross(up, s1.pos - s2.pos);
					perpLen = perp.GetLength();
					if (perpLen < kMinLength)
						return;
				}
				perp *= 1.0F / perpLen;

				const Vector3 target = up * kNeckMinDot + perp * sqrtf(1.0F - kNeckMinDot * kNeckMinDot);
				const Vector3 correction = (mid2 + target * len - head.pos) * kNeckConeStiffness;

				// Share the correction with the shoulders by mass, so the head is not pushed
				// alone into a wall (the collision would undo it and the error would turn into
				// velocity on the other nodes).
				const float headShare = head.invMass / (head.invMass + (s1.invMass + s2.invMass) * 0.25F);
				head.pos += correction * headShare;

				const Vector3 shoulderShift = correction * (1.0F - headShare);
				s1.pos -= shoulderShift;
				s2.pos -= shoulderShift;
			}
		}

		bool Corpse::FindGround(const Vector3& from, float& z) const {
			for (float d = 0.0F; d <= 3.0F; d += 0.1F) {
				if (map.ClipBox(from.x, from.y, from.z + d)) {
					z = floorf(from.z + d);
					return true;
				}
			}
			return false;
		}

		void Corpse::StartAnimation(bsanim::Kind kind, const Vector3& wound) {
			if (kind == bsanim::Kind::None || cg_corpseDisableGravity)
				return;

			const Vector3 hips = (nodes[Torso3].pos + nodes[Torso4].pos) * 0.5F;
			const Vector3 shoulders = (nodes[Torso1].pos + nodes[Torso2].pos) * 0.5F;

			float ground;
			if (!FindGround(hips, ground) || ground >= kWaterLevel)
				return; // no ar ou na água: ragdoll direto

			Vector3 side = nodes[Torso1].pos - nodes[Torso2].pos;
			side.z = 0.0F;
			if (side.GetSquaredLength() < kMinLength)
				return;
			animRight = side.Normalize();
			animFront = MakeVector3(animRight.y, -animRight.x, 0.0F);
			animRoot = MakeVector3(hips.x, hips.y, ground);

			animBody.torso = (shoulders - hips).GetLength();
			animBody.arm = (nodes[Arm1].pos - nodes[Torso1].pos).GetLength();
			animBody.leg = Clamp((nodes[Leg1].pos - nodes[Torso3].pos).GetLength(), 0.8F, 1.2F);
			animBody.lost = missingParts;
			animBody.woundX = Clamp(Vector3::Dot(wound - hips, animRight) / 0.4F, -1.0F, 1.0F);
			animBody.woundY = Clamp((hips.z - wound.z) / std::max(animBody.torso, 0.1F), 0.2F, 0.85F);
			animBody.seed = SampleRandomFloat();

			anim = kind;
			animTime = 0.0F;
			crawlLast = hips;
			crawlTrail = 0.0F;
			crawlBlood = 40.0F;

			// o impulso do tiro não vale enquanto os músculos seguram o corpo
			// (e agachado os pés nascem dentro do chão, o que daria um tranco)
			for (Node& n : nodes) {
				n.pos.z = std::min(n.pos.z, ground - n.radius - kContactSkin);
				n.prev = n.pos;
			}
			headSpinVel = headSpinVel * 0.5F;
		}

		void Corpse::StopAnimation() {
			if (anim == bsanim::Kind::None)
				return;
			anim = bsanim::Kind::None;
			// os limites de articulação voltam sem dar um tranco na pose atual
			for (Constraint& c : constraints) {
				if (c.minOnly)
					c.rest = std::min(c.rest, (nodes[c.b].pos - nodes[c.a].pos).GetLength());
			}
		}

		void Corpse::DriveAnimation() {
			animTime += kStep;
			if (animTime >= bsanim::Duration(anim)) {
				StopAnimation();
				return;
			}

			const bsanim::Pose p = bsanim::Evaluate(anim, animTime, animBody);

			// anda, sem atravessar paredes nem flutuar sobre buracos
			Vector3 next = animRoot + animFront * (p.speed * kStep);
			const Vector3 probe = next + animFront * (p.speed < 0.0F ? -0.4F : 0.4F);
			if (!map.ClipBox(probe.x, probe.y, probe.z - 0.6F)) {
				float ground;
				if (!FindGround(next + MakeVector3(0.0F, 0.0F, -0.6F), ground)
				    || ground - animRoot.z > 0.9F) {
					StopAnimation(); // beirada: cai como ragdoll
					return;
				}
				next.z = ground;
				animRoot = next;
			}

			const auto world = [this](const bsanim::V& v) {
				return animRoot + animRight * v.x + animFront * v.y
				       + MakeVector3(0.0F, 0.0F, -v.z);
			};
			const Vector3 half = animRight * 0.4F;

			Vector3 target[NodeCount];
			target[Torso1] = world(p.shoulders) + half;
			target[Torso2] = world(p.shoulders) - half;
			target[Torso3] = world(p.hips) - half;
			target[Torso4] = world(p.hips) + half;
			// só a direção dos membros é desenhada, medida a partir do nó da raiz
			target[Arm1] = target[Torso1] + (world(p.handR) - (world(p.shoulders) + half));
			target[Arm2] = target[Torso2] + (world(p.handL) - (world(p.shoulders) - half));
			target[Leg1] = target[Torso3] + (world(p.footR) - world(p.hips));
			target[Leg2] = target[Torso4] + (world(p.footL) - world(p.hips));
			target[Head] = world(p.head);

			// nenhum alvo abaixo do chão
			for (int i = 0; i < NodeCount; i++)
				target[i].z = std::min(target[i].z, animRoot.z - nodes[i].radius - 0.01F);

			const float pull = 22.0F * p.strength * kStep;
			const float damping = 0.12F * p.strength;
			for (int i = 0; i < NodeCount; i++) {
				Node& n = nodes[i];
				// o movimento dos músculos não vira velocidade
				const Vector3 move = (target[i] - n.pos) * pull;
				n.pos += move;
				// `prev` nunca pode entrar num bloco: `CollideNode` deixaria o nó passar
				const Vector3 prev = n.prev + move;
				if (!map.ClipBox(prev.x, prev.y, prev.z + n.radius))
					n.prev = prev;
				n.prev = n.prev + (n.pos - n.prev) * damping;
			}
		}

		void Corpse::SolveConstraints() {
			for (int it = 0; it < kIterations; it++) {
				for (const Constraint& c : constraints) {
					// as poses da animação dobram o corpo além dos limites
					if (!c.minOnly || anim == bsanim::Kind::None)
						SolveDistance(c);
				}
				SolveNeck();
			}
		}

		void Corpse::CollideNode(Node& n) {
			// A node that starts the step inside a block is left alone, so that it can leave
			// it instead of being trapped.
			if (map.ClipBox(n.prev.x, n.prev.y, n.prev.z))
				return;

			Vector3 disp = n.pos - n.prev;
			Vector3 p = n.prev;
			bool touched = false;
			bool blocked[3] = {false, false, false};

			// move one axis at a time, so a node slides along walls and floors
			for (int axis = 0; axis < 3; axis++) {
				const float step = disp[axis];
				if (step == 0.0F)
					continue;

				const bool positive = step > 0.0F; // moving toward +axis
				const float reach = positive ? n.radius : -n.radius; // distance from the center to the leading side

				Vector3 probe = p;
				probe[axis] += step + reach;

				if (map.ClipBox(probe.x, probe.y, probe.z)) {
					// Move the node up to the face of the block it hit, instead of leaving it where
					// it started the step. Without this, a fast node stops up to one step short of
					// the surface.
					const float face = positive ? floorf(probe[axis]) : floorf(probe[axis]) + 1.0F;
					const float target = positive
						? face - n.radius - kContactSkin
						: face + n.radius + kContactSkin;

					// Only move forward along the direction of travel, and only if the snapped
					// position is really free (the face guess can be wrong near the water level).
					const bool forward = positive ? (target > p[axis]) : (target < p[axis]);
					if (forward) {
						Vector3 check = p;
						check[axis] = target + reach;
						if (!map.ClipBox(check.x, check.y, check.z))
							p[axis] = target;
					}

					// bounce, but let slow nodes stay where they are
					float bounce = -step * kRestitution;
					if (fabsf(step) < kMinBounceSpeed * kStep)
						bounce = 0.0F;
					disp[axis] = bounce;
					blocked[axis] = true;
					touched = true;
				} else {
					p[axis] += step;
				}
			}

			if (touched) {
				// friction slows the motion along the surface
				for (int axis = 0; axis < 3; axis++) {
					if (!blocked[axis])
						disp[axis] *= kContactFrictionFactor;
				}

				// a node that barely moves stops, so a resting corpse does not creep
				const float restDist = kRestSpeed * kStep;
				if (disp.GetSquaredLength() < restDist * restDist)
					disp = MakeVector3(0.0F, 0.0F, 0.0F);
			}

			n.pos = p;
			n.prev = p - disp;
		}

		void Corpse::CollideEdge(const Constraint& c) {
			Node& a = nodes[c.a];
			Node& b = nodes[c.b];

			// find the first sample along the edge that is inside a block
			Vector3 hit = MakeVector3(0.0F, 0.0F, 0.0F);
			bool found = false;
			for (int i = 1; i <= kEdgeSamples; i++) {
				const float t = static_cast<float>(i) / static_cast<float>(kEdgeSamples + 1);
				const Vector3 s = Mix(a.pos, b.pos, t);
				if (map.ClipBox(s.x, s.y, s.z)) {
					hit = s;
					found = true;
					break;
				}
			}
			if (!found)
				return;

			// find the shortest way out of the block
			const Vector3 frac = hit - MakeVector3(hit.Floor()); // position inside the block, 0..1

			const Vector3 dirs[6] = {
				MakeVector3(1, 0, 0), MakeVector3(-1, 0, 0),
				MakeVector3(0, 1, 0), MakeVector3(0, -1, 0),
				MakeVector3(0, 0, 1), MakeVector3(0, 0, -1),
			};
			const float dists[6] = {1.0F - frac.x, frac.x, 1.0F - frac.y, frac.y, 1.0F - frac.z, frac.z};

			float bestDist = 1.0F;
			int best = -1;
			for (int i = 0; i < 6; i++) {
				const float dist = dists[i] + kEdgeExitMargin;
				if (dist >= bestDist)
					continue;
				const Vector3 q = hit + dirs[i] * dist;
				if (map.ClipBox(q.x, q.y, q.z))
					continue;
				bestDist = dist;
				best = i;
			}
			if (best < 0)
				return;

			const Vector3 dir = dirs[best];
			const Vector3 push = dir * bestDist;

			Node* ends[2] = {&a, &b};
			for (Node* n : ends) {
				// never move a node into a block, it would be ignored by CollideNode afterwards
				const Vector3 dest = n->pos + push;
				if (map.ClipBox(dest.x, dest.y, dest.z))
					continue;

				Vector3 vel = n->pos - n->prev;
				n->pos = dest;

				// do not keep moving into the block
				const float vn = Vector3::Dot(vel, dir);
				if (vn < 0.0F)
					vel -= dir * vn;
				n->prev = n->pos - vel;
			}
		}

		void Corpse::Integrate(Node& n, float worldTime, bool disableGravity) {
				Vector3 vel = n.pos - n.prev;
				n.prev = n.pos;

				const float gravity = disableGravity ? 0.0F : kGravity;

				if (n.pos.z <= kWaterLevel - kWaveAmplitude) {
					// Above the highest possible wave: no water work at all. `1 - rate * dt` is
					// a close enough replacement for `exp(-rate * dt)` at this tiny time step.
					vel *= 1.0F - kAirDrag * kStep;
					vel.z += gravity * kStep * kStep;
				} else {
					// The surface height at the node, so every node rides its own part of the wave
					const float surface = GetWaterHeight(n.pos.x, n.pos.y, worldTime);

					// 0 = just touching the surface (or above), 1 = fully submerged
					const float submerged = Clamp((n.pos.z - surface) / kWaterBand, 0.0F, 1.0F);

					// drag blended between air and water
					const float dragXY = Mix(kAirDrag, 4.0F, submerged);
					const float dragZ = Mix(kAirDrag, 25.0F, submerged);
					vel.x *= 1.0F - dragXY * kStep;
					vel.y *= 1.0F - dragXY * kStep;
					vel.z *= 1.0F - dragZ * kStep;

					// The buoyancy is chosen so that gravity and buoyancy cancel out when the node
					// is `kFloatDepth` below the surface, which is where it settles.
					const float buoyancy = kGravity * (kWaterBand / kFloatDepth) * submerged;
					vel.z += (gravity - buoyancy) * kStep * kStep;
				}

				const float speedSq = vel.GetSquaredLength();
				if (speedSq > kMaxStepDistance * kMaxStepDistance)
					vel *= kMaxStepDistance / sqrtf(speedSq);

				n.pos += vel;
				SPAssert(!n.pos.IsNaN());
		}

		void Corpse::Dismember(int parts) {
			const Vector3 side = nodes[Torso1].pos - nodes[Torso2].pos;
			const Vector3 hips = (nodes[Torso3].pos + nodes[Torso4].pos) * 0.5F;
			const Vector3 shoulders = (nodes[Torso1].pos + nodes[Torso2].pos) * 0.5F;
			const Vector3 front = Vector3::Cross(side, hips - shoulders).Normalize();
			const Vector3 center = GetCenter();

			const struct {
				BodyPart part;
				NodeType root, tip;
			} limbs[] = {
				{PartHead, Torso1, Head},
				{PartArmRight, Torso1, Arm1},
				{PartArmLeft, Torso2, Arm2},
				{PartLegRight, Torso3, Leg1},
				{PartLegLeft, Torso4, Leg2},
			};

			for (const auto& l : limbs) {
				if (!(parts & l.part) || (missingParts & l.part))
					continue;

				Gib g;
				g.part = l.part;
				g.n[0] = nodes[l.root];
				g.n[1] = nodes[l.tip];
				if (l.part == PartHead) { // the neck is between the shoulders
					g.n[0].pos = shoulders;
					g.n[0].prev = (nodes[Torso1].prev + nodes[Torso2].prev) * 0.5F;
				}
				g.n[0].radius = g.n[1].radius = l.part == PartHead ? 0.25F : 0.15F;
				g.length = (g.n[1].pos - g.n[0].pos).GetLength();
				g.side = side;
				g.front = front;
				g.last = g.n[0].pos;
				g.trail = 0.0F;
				g.blood = 7.0F;

				// fling it away from the body
				Vector3 out = g.n[1].pos - center;
				out.z = 0.0F;
				if (out.GetSquaredLength() > kMinLength)
					out = out.Normalize();
				Vector3 kick = out * 3.0F + RandomVector() * 2.0F;
				kick.z = -3.0F - SampleRandomFloat() * 3.0F;
				g.n[0].prev -= kick * kStep;
				g.n[1].prev -= (kick * 1.4F) * kStep;
				gibs.push_back(g);
			}
			missingParts |= parts;
			for (int i = 0; i < 5; i++) {
				if (parts & (1 << i))
					limbDamage[i].MarkSevered();
			}
		}

		bool Corpse::HoldGib(BodyPart part, const Vector3& pos, const Vector3& vel, bool held) {
			for (Gib& g : gibs) {
				if (g.part != part)
					continue;
				// leva o membro inteiro junto quando o salto é grande
				const Vector3 move = pos - g.n[0].pos;
				if (!g.held || move.GetSquaredLength() > 1.0F) {
					g.n[1].pos += move;
					g.n[1].prev += move;
				}
				g.held = held;
				g.holdPos = pos;
				g.n[0].pos = pos;
				g.n[0].prev = pos - vel * kStep;
				if (!held)
					g.n[1].prev = g.n[1].pos - vel * kStep;
				return true;
			}
			return false;
		}

		void Corpse::Destroy(int parts) {
			missingParts |= parts;
			for (int i = 0; i < 5; i++) {
				if (parts & (1 << i))
					limbDamage[i].severed = limbDamage[i].gibbed = true;
			}
			gibs.erase(std::remove_if(gibs.begin(), gibs.end(),
			                          [parts](const Gib& g) { return (g.part & parts) != 0; }),
			           gibs.end());
		}

		bool Corpse::Trace(const Vector3& from, const Vector3& to, float& t, BodyPart& part) const {
			bool found = false;
			const auto test = [&](BodyPart p, const Vector3& a, const Vector3& b, float radius) {
				float hit;
				if (bsgore::RayCapsule(from, to, a, b, radius, hit) && (!found || hit < t)) {
					found = true;
					t = hit;
					part = p;
				}
			};

			const Vector3 shoulders = (nodes[Torso1].pos + nodes[Torso2].pos) * 0.5F;
			const Vector3 hips = (nodes[Torso3].pos + nodes[Torso4].pos) * 0.5F;
			test(PartTorso, shoulders, hips, 0.38F);

			const struct {
				BodyPart part;
				NodeType root, tip;
				float radius;
			} attached[] = {
				{PartHead, Torso1, Head, 0.3F},
				{PartArmRight, Torso1, Arm1, 0.2F},
				{PartArmLeft, Torso2, Arm2, 0.2F},
				{PartLegRight, Torso3, Leg1, 0.22F},
				{PartLegLeft, Torso4, Leg2, 0.22F},
			};
			for (const auto& l : attached) {
				if (missingParts & l.part)
					continue;
				const Vector3 base = l.part == PartHead ? shoulders : nodes[l.root].pos;
				test(l.part, base, nodes[l.tip].pos, l.radius);
			}
			for (const Gib& g : gibs)
				test(g.part, g.n[0].pos, g.n[1].pos, g.part == PartHead ? 0.3F : 0.22F);
			return found;
		}

		bsgore::CorpseHit Corpse::Shoot(BodyPart part, bsgore::CorpseWeapon weapon,
		                                unsigned int shot, Wound w, bool holes, int level) {
			int limb = -1;
			for (int i = 0; i < 5; i++) {
				if (part == (1 << i))
					limb = i;
			}
			w.part = limb < 0 ? Wound::Torso
				: part == PartHead ? Wound::Head
				: part == PartArmRight ? Wound::ArmRight
				: part == PartArmLeft ? Wound::ArmLeft
				: part == PartLegRight ? Wound::LegRight : Wound::LegLeft;

			const bool firstPellet = lastShot[w.part] != shot;
			lastShot[w.part] = shot;

			w.placed = false;
			w.friendly = false;
			w.through = false;
			w.hole = Wound::Mark;
			if (holes) {
				if (weapon == bsgore::CorpseWeapon::Smg) {
					w.hole = Wound::SmgHole;
					w.through = SampleRandomFloat() < 0.25F;
				} else if (firstPellet) { // um buraco grande por disparo basta
					w.hole = weapon == bsgore::CorpseWeapon::Rifle ? Wound::RifleHole
					                                              : Wound::ShotgunHole;
				}
			}
			constexpr std::size_t kMaxCorpseWounds = 48;
			if (wounds.size() >= kMaxCorpseWounds)
				wounds.erase(wounds.begin());
			wounds.push_back(w);
			PlaceWounds(); // antes de o membro sair, para a marca ir junto
			StopAnimation(); // levou outro tiro: vira ragdoll

			// o tiro empurra o que acertou
			const Vector3 push =
				w.dir * (weapon == bsgore::CorpseWeapon::Rifle ? 4.0F
					: weapon == bsgore::CorpseWeapon::Shotgun ? 1.0F : 1.5F);
			bool loose = false;
			for (Gib& g : gibs) {
				if (g.part == part) {
					loose = true;
					g.n[0].prev -= push * kStep;
					g.n[1].prev -= push * kStep;
				}
			}
			if (!loose) {
				const NodeType tips[] = {Head, Arm1, Arm2, Leg1, Leg2};
				AddVelocity(limb < 0 ? Torso1 : tips[limb], push);
				if (limb < 0)
					AddVelocity(Torso2, push);
			}

			if (limb < 0 || !firstPellet)
				return bsgore::CorpseHit::Mark;

			const bsgore::CorpseHit result = limbDamage[limb].Shoot(
				weapon, bsgore::CorpseScale(level, part == PartHead,
				                            part == PartArmRight || part == PartArmLeft),
				level >= bsgore::Brutal);
			if (result == bsgore::CorpseHit::Sever)
				Dismember(part);
			return result;
		}

		void Corpse::SetWounds(std::vector<Wound> w, int lost) {
			// in the order of `Wound::Part`
			const int bits[] = {PartHead, PartTorso, PartArmRight, PartArmLeft,
				PartLegRight, PartLegLeft};
			for (Wound& wound : w) {
				if ((wound.hole == Wound::RifleHole || wound.hole == Wound::ShotgunHole)
					&& (lost & bits[wound.part]))
					wound.hole = Wound::Mark;
				// the arms of a living player are a single model: find the spot again
				if (wound.part == Wound::ArmRight || wound.part == Wound::ArmLeft)
					wound.placed = false;
			}
			wounds = std::move(w);
		}

		const Corpse::Gib* Corpse::FindGib(BodyPart part) const {
			for (const Gib& g : gibs) {
				if (g.part == part)
					return &g;
			}
			return nullptr;
		}

		void Corpse::PushByPlayer(const Vector3& eye, const Vector3& velocity, bool kickGibs) {
			constexpr float kReach = 0.55F;
			const Vector3 playerStep = velocity * (32.0F * kStep);

			const auto push = [&](Node& n) {
				if (n.pos.z < eye.z - 0.3F || n.pos.z > eye.z + 2.6F)
					return;
				Vector3 d = n.pos - eye;
				d.z = 0.0F;
				const float dist = d.GetLength();
				const float reach = kReach + n.radius * 0.5F;
				if (dist >= reach || dist < kMinLength)
					return;

				const Vector3 to = n.pos + d * ((reach - dist) * 0.25F / dist);
				if (this->map.ClipBox(to.x, to.y, to.z))
					return;
				const Vector3 move = to - n.pos;
				n.pos = to;
				n.prev += move;

				// a moving player drags the body along
				if (playerStep.GetSquaredLength2D() > 0.0F) {
					Vector3 vel = n.pos - n.prev;
					vel.x = Mix(vel.x, playerStep.x, 0.25F);
					vel.y = Mix(vel.y, playerStep.y, 0.25F);
					n.prev = n.pos - vel;
				}
			};

			for (Node& n : nodes)
				push(n);
			for (Gib& g : gibs) {
				if (!kickGibs || g.held) // na mão de alguém: não é chutado
					continue;
				push(g.n[0]);
				push(g.n[1]);
			}
		}

		void Corpse::Collide(Corpse& other) {
			if ((GetCenter() - other.GetCenter()).GetSquaredLength() > 9.0F)
				return;

			for (Node& a : nodes) {
				for (Node& b : other.nodes) {
					const Vector3 d = b.pos - a.pos;
					const float reach = a.radius + b.radius;
					const float distSq = d.GetSquaredLength();
					if (distSq >= reach * reach || distSq < kMinLength * kMinLength)
						continue;

					const float dist = sqrtf(distSq);
					const Vector3 move = d * ((reach - dist) * 0.15F / dist);
					const Vector3 toA = a.pos - move, toB = b.pos + move;
					if (!map.ClipBox(toA.x, toA.y, toA.z)) {
						a.pos = toA;
						a.prev -= move;
					}
					if (!map.ClipBox(toB.x, toB.y, toB.z)) {
						b.pos = toB;
						b.prev += move;
					}
				}
			}
		}

		void Corpse::Step(float worldTime) {
			SPADES_MARK_FUNCTION_DEBUG();

			const bool disableGravity = !isLocalPlayer && cg_corpseDisableGravity;

			// Verlet integration
			for (int i = 0; i < NodeCount; i++)
				Integrate(nodes[i], worldTime, disableGravity);

			for (Gib& g : gibs) {
				Integrate(g.n[0], worldTime, disableGravity);
				Integrate(g.n[1], worldTime, disableGravity);
				if (g.held)
					g.n[0].pos = g.n[0].prev = g.holdPos; // o resto pende

				const Vector3 diff = g.n[1].pos - g.n[0].pos;
				const float len = diff.GetLength();
				if (len > kMinLength) {
					const Vector3 fix = diff * (0.5F * (len - g.length) / len);
					g.n[0].pos += fix;
					g.n[1].pos -= fix;
				}
				CollideNode(g.n[0]);
				CollideNode(g.n[1]);
			}

			if (anim != bsanim::Kind::None)
				DriveAnimation();

			SolveConstraints();

			for (int i = 0; i < NodeCount; i++)
				CollideNode(nodes[i]);

			if (cg_corpseLineCollision) {
				for (const Constraint& c : constraints) {
					if (!c.minOnly)
						CollideEdge(c);
				}
			}

			// head snap: a damped spring around the neck
			// Once the spin is too small to be drawn (see `kMinSpinAngle`) and nearly still,
			// it is set to exactly zero and the spring is skipped. A new hit adds to
			// `headSpinVel`, which makes this check fail again, so nothing needs waking up.
			const bool spinAtRest =
				headSpin.GetSquaredLength() < kMinSpinAngle * kMinSpinAngle &&
				headSpinVel.GetSquaredLength() < kSpinRestSpeed * kSpinRestSpeed;
			if (spinAtRest) {
				headSpin = MakeVector3(0.0F, 0.0F, 0.0F);
				headSpinVel = MakeVector3(0.0F, 0.0F, 0.0F);
			} else {
				headSpinVel += (headSpin * -kHeadSpinStiffness - headSpinVel * kHeadSpinDamping) * kStep;
				headSpin += headSpinVel * kStep;

				const float spinSq = headSpin.GetSquaredLength();
				if (spinSq > kHeadSpinMax * kHeadSpinMax) {
					const float spinLen = sqrtf(spinSq);
					headSpin *= kHeadSpinMax / spinLen;
					// Remove the part of the velocity that keeps pushing against the limit, so the
					// head does not stay stuck at the limit while the velocity builds up.
					const Vector3 outward = headSpin * (1.0F / kHeadSpinMax);
					const float outwardSpeed = Vector3::Dot(headSpinVel, outward);
					if (outwardSpeed > 0.0F)
						headSpinVel -= outward * outwardSpeed;
				}
			}
		}

		void Corpse::Update(float dt, float worldTime) {
			SPADES_MARK_FUNCTION();

			if (!(dt > 0.0F) || frozen)
				return;

			age += dt;

			// `timeAccum` has not been simulated yet, so the next step starts that much
			// before `worldTime`.
			float stepWorldTime = worldTime - timeAccum;

			timeAccum = std::min(timeAccum + dt, kMaxFrameTime);
			while (timeAccum >= kStep) {
				Step(stepWorldTime);
				stepWorldTime += kStep;
				timeAccum -= kStep;
			}
		}

		void Corpse::AddToScene(bool placeOnly) {
			Handle<IModel> model;
			ModelRenderParam param;
			param.customColor = color;

			std::string modelPath = "Models/Player/";
			if (isZombiePlayer)
				modelPath += "Zombie/";
			else if (!cg_classicPlayerModels)
				modelPath += weaponName + "/";

			const Matrix4 scaler = Matrix4::Scale(0.1F);
			Matrix4 torso;

			const Vector3 tX1 = nodes[Torso1].pos - nodes[Torso2].pos;
			const Vector3 tX2 = nodes[Torso4].pos - nodes[Torso3].pos;
			const Vector3 tY1 = nodes[Torso1].pos + nodes[Torso2].pos;
			const Vector3 tY2 = nodes[Torso4].pos + nodes[Torso3].pos;
			const Vector3 center = tY1 * 0.5F;

			const auto draw = [&](IModel& m, const std::string& path, int mask,
			                      const std::string& blinkPath = std::string()) {
				if (placeOnly)
					gore::PlaceWounds(m, param.matrix, path, wounds, mask);
				else
					gore::RenderWounded(renderer, m, param, path, &wounds, mask, bloodLevel,
					                    gore::BloodArea::Body, blinkPath);
			};
			const auto stump = [&](const Vector3& pos, const Vector3& dir) {
				if (!placeOnly)
					gore::DrawStump(renderer, pos, dir);
			};

			// Torso
			{
				model = renderer.RegisterModel((TeamModelFile(modelPath, "Torso.kv6", teamId, isLocalPlayer)).c_str());

				Vector3 tX, tY, tZ;
				tX = ((tX1 + tX2) * 0.5F).Normalize();
				tY = ((tY2 - tY1) * 0.5F).Normalize();
				tZ = Vector3::Cross(tX, tY).Normalize();
				tY = Vector3::Cross(tX, tZ).Normalize();
				torso = Matrix4::FromAxis(tX, -tZ, -tY, center);

				param.matrix = torso * scaler * Matrix4::Scale(-1, -1, 1); // rotate
				draw(*model, TeamModelFile(modelPath, "Torso.kv6", teamId, isLocalPlayer), 1 << Wound::Torso);
			}

			// Head
			const Gib* headGib = FindGib(PartHead);
			if ((missingParts & PartHead) && !headGib) {
				// the head was blown apart: only the neck is left
				const Vector3 hips = (nodes[Torso3].pos + nodes[Torso4].pos) * 0.5F;
				stump(center, (center - hips).Normalize());
			}
			if (!(missingParts & PartHead) || headGib) {
				const std::string headPath = TeamModelFile(modelPath, "Head.kv6", teamId, isLocalPlayer);
				model = renderer.RegisterModel(headPath.c_str());

				const Vector3 headBase = headGib ? headGib->n[0].pos : center;

				// the head looks along the neck, from the shoulders to the head node
				Vector3 aX, aY, aZ;
				aZ = headGib ? (headGib->n[1].pos - headBase).Normalize()
				             : (nodes[Head].pos - center).Normalize();

				// the head faces the front of the torso
				const Vector3 front = headGib ? headGib->front : torso.GetAxis(1);
				aY = -(front - aZ * Vector3::Dot(front, aZ));
				if (aY.GetSquaredLength() < kMinNeckCross)
					aY = Vector3::Cross(-tX1, aZ);
				aY = aY.Normalize();
				aX = Vector3::Cross(aY, aZ).Normalize();

				Matrix4 headMatrix = Matrix4::FromAxis(-aX, aY, -aZ, headBase) * scaler;

				// extra rotation around the neck, so the head snaps when it is hit
				const float spinAngle = headSpin.GetLength();
				if (spinAngle > kMinSpinAngle && !headGib) {
					headMatrix = Matrix4::Translate(headBase)
						* Matrix4::Rotate(headSpin, spinAngle)
						* Matrix4::Translate(-headBase)
						* headMatrix;
				}

				param.matrix = headMatrix;
				// todo morto fica de olhos fechados, inclusive a cabeça arrancada
				draw(*model, headPath, 1 << Wound::Head, BlinkHeadPath(headPath));
				if (headGib) {
					stump(headBase, -aZ);
					stump(center,
					      (center - (nodes[Torso3].pos + nodes[Torso4].pos) * 0.5F).Normalize());
				}
			}

			const auto drawLimb = [&](BodyPart part, Wound::Part wound, const char* file,
				NodeType root, NodeType tip, const Vector3& socket, const Matrix4& scale, bool isArm) {
				const Gib* gib = FindGib(part);
				const bool missing = (missingParts & part) != 0;
				if (missing) {
					const Vector3 out = (nodes[tip].pos - nodes[root].pos).Normalize();
					stump(socket, out);
					if (!gib)
						return;
				}

				const Vector3 base = gib ? gib->n[0].pos : socket;
				const Vector3 aZ = gib ? (gib->n[1].pos - gib->n[0].pos).Normalize()
					: (nodes[tip].pos - nodes[root].pos).Normalize();
				const Vector3 aY = Vector3::Cross(gib ? gib->side : tX1, aZ).Normalize();
				const Vector3 aX = Vector3::Cross(aY, aZ).Normalize();

				Handle<IModel> limb = renderer.RegisterModel((TeamModelFile(modelPath, file, teamId, isLocalPlayer)).c_str());
				param.matrix = (isArm ? Matrix4::FromAxis(aY, -aX, aZ, base)
					: Matrix4::FromAxis(aX, aY, aZ, base)) * scale;
				draw(*limb, TeamModelFile(modelPath, file, teamId, isLocalPlayer), 1 << wound);
				if (gib)
					stump(base, -aZ);
			};

			// Arms
			{
				const Vector3 arm1Base = (torso * MakeVector3(0.4F, 0.0F, 0.1F)).GetXYZ();
				const Vector3 arm2Base = (torso * MakeVector3(-0.4F, 0.0F, 0.1F)).GetXYZ();

				const Matrix4 armsScale = scaler
					* Matrix4::Scale(0.75F, 0.75F, 1.0F)
					* Matrix4::Scale(-1, -1, 1);

				drawLimb(PartArmRight, Wound::ArmRight, "ArmRight.kv6", Torso1, Arm1, arm1Base, armsScale, true);
				drawLimb(PartArmLeft, Wound::ArmLeft, "Arm.kv6", Torso2, Arm2, arm2Base, armsScale, true);
			}

			// Legs
			{
				const Vector3 leg1Base = (torso * MakeVector3(0.25F, 0.0F, 0.9F)).GetXYZ();
				const Vector3 leg2Base = (torso * MakeVector3(-0.25F, 0.0F, 0.9F)).GetXYZ();

				drawLimb(PartLegRight, Wound::LegRight, "LegRight.kv6", Torso3, Leg1, leg1Base, scaler, false);
				drawLimb(PartLegLeft, Wound::LegLeft, "Leg.kv6", Torso4, Leg2, leg2Base, scaler, false);
			}
		}

		Vector3 Corpse::GetStumpPosition(BodyPart part) const {
			switch (part) {
				case PartHead: return (nodes[Torso1].pos + nodes[Torso2].pos) * 0.5F;
				case PartArmRight: return nodes[Torso1].pos;
				case PartArmLeft: return nodes[Torso2].pos;
				case PartLegRight: return nodes[Torso3].pos;
				case PartLegLeft: return nodes[Torso4].pos;
				case PartTorso:
					return (nodes[Torso1].pos + nodes[Torso2].pos
						+ nodes[Torso3].pos + nodes[Torso4].pos) * 0.25F;
			}
			return nodes[Torso1].pos;
		}

		Vector3 Corpse::GetPartPosition(BodyPart part) const {
			if (const Gib* g = FindGib(part))
				return (g->n[0].pos + g->n[1].pos) * 0.5F;
			NodeType tip;
			switch (part) {
				case PartHead: return nodes[Head].pos;
				case PartArmRight: tip = Arm1; break;
				case PartArmLeft: tip = Arm2; break;
				case PartLegRight: tip = Leg1; break;
				case PartLegLeft: tip = Leg2; break;
				default: return GetStumpPosition(part);
			}
			return (GetStumpPosition(part) + nodes[tip].pos) * 0.5F;
		}

		Vector3 Corpse::GetCenter() {
			Vector3 v = {0, 0, 0};
			for (int i = 0; i < NodeCount; i++)
				v += nodes[i].pos;
			v *= 1.0F / static_cast<float>(NodeCount);
			return v;
		}

		bool Corpse::IsVisibleFrom(spades::Vector3 eye) {
			if ((GetCenter() - eye).GetSquaredLength2D() > FOG_DISTANCE_SQ)
				return false; // distance culled?

			// true if there is a clear line of sight to any of the nodes
			const float maxDist = 256.0F;
			for (int i = 0; i < NodeCount; i++) {
				IntVector3 outBlk;
				const Vector3 dir = (nodes[i].pos - eye) * (1.0F / maxDist);
				if (!map.CastRay(eye, dir, maxDist, outBlk))
					return true; // nothing in the way
			}

			return false;
		}

		void Corpse::AddHeadImpulse(const Vector3& v, float spin) {
			AddVelocity(Head, v);

			// the neck drags the shoulders along
			AddVelocity(Torso1, v * kShoulderShare);
			AddVelocity(Torso2, v * kShoulderShare);

			const float speed = v.GetLength();
			if (spin <= 0.0F || speed < kMinLength)
				return;

			// tilt the head the way the hit pushes it (the up axis points to -z)
			const float gain = kHeadSpinGain * spin;
			headSpinVel += Vector3::Cross(MakeVector3(0.0F, 0.0F, -1.0F), v) * gain;
			headSpinVel.z += (SampleRandomFloat() - SampleRandomFloat()) * speed * gain;
		}

		void Corpse::AddImpulse(const Vector3& v) {
			for (int i = 0; i < NodeCount; i++)
				AddVelocity(static_cast<NodeType>(i), v);
		}
	} // namespace client
} // namespace spades