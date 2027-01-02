#pragma once

#include <cmath>

// Inclinação (Q/E). O protocolo 0.75 não tem essa pose, então o jogador se move
// de verdade meio corpo para o lado usando as próprias teclas de andar: o
// servidor e os outros clients veem o corpo onde a câmera está.
namespace spades {
	namespace client {
		namespace bslean {
			constexpr float kDistance = 0.75F; // blocos; o corpo tem 0,9 de largura
			constexpr float kRoll = 0.24F;     // radianos (~14 graus), só visual
			constexpr float kWeaponRoll = 0.20F; // quanto a arma e os braços tombam na tela
			constexpr float kSmooth = 10.0F;   // rapidez do movimento (menor = mais lento)
			constexpr float kFriction = 4.0F;  // atrito do chão em Player::MovePlayer

			struct State {
				bool leftHeld = false, rightHeld = false;
				bool active = false;  // há um ponto de partida para voltar
				bool settled = true;  // posição final já enviada ao servidor
				float originX = 0.0F, originY = 0.0F;
				float sideX = 0.0F, sideY = 0.0F; // "direita" ao começar
				int side = 0;         // lado inclinado agora: -1, 0 ou 1
				float tilt = 0.0F;    // -1 esquerda .. 1 direita (câmera e arma)
				float tiltSpeed = 0.0F;
			};

			/**
			 * Leva o tilt até o alvo com aceleração e freada suaves (mola sem
			 * balanço): ao trocar de lado no meio do caminho não há tranco.
			 */
			inline void Smooth(State& s, float target, float dt) {
				const float x = s.tilt - target;
				const float temp = (s.tiltSpeed + kSmooth * x) * dt;
				const float decay = std::exp(-kSmooth * dt);
				s.tiltSpeed = (s.tiltSpeed - kSmooth * temp) * decay;
				s.tilt = target + (x + temp) * decay;
			}

			/**
			 * Que tecla apertar num eixo: 1, -1 ou 0.
			 * @param remaining distância até o alvo (blocos, com sinal)
			 * @param speed velocidade no eixo (blocos/s)
			 * @param accel aceleração da tecla (blocos/s²)
			 */
			inline int Steer(float remaining, float speed, float accel) {
				const float distance = std::fabs(remaining);
				const int toward = remaining < 0.0F ? -1 : 1;
				const float u = speed * toward;
				if (distance < 0.05F)
					return std::fabs(u) > 0.6F ? (u > 0.0F ? -toward : toward) : 0;
				if (u > 0.0F) {
					// quanto ainda anda se frear agora
					const float brake =
					  u / kFriction - accel / (kFriction * kFriction) *
					                    std::log(1.0F + kFriction * u / accel);
					if (brake >= distance - 0.02F)
						return u > 0.3F ? -toward : 0;
				}
				return toward;
			}
		} // namespace bslean
	} // namespace client
} // namespace spades
