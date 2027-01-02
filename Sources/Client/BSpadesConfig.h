#pragma once

#include <algorithm>

namespace spades {
	namespace client {
		// Limites (em segundos) dos tempos da aba "BSpades configs".
		constexpr float kBSpadesMinLifetime = 30.0F;
		constexpr float kBSpadesMaxLifetime = 300.0F;

		// O console aceita qualquer número, então o jogo também limita.
		inline float BSpadesLifetime(float seconds) {
			return std::min(std::max(seconds, kBSpadesMinLifetime), kBSpadesMaxLifetime);
		}

		// Modo dos props (`cg_bsPropMode`).
		enum { kBSpadesPropTimer = 0, kBSpadesPropMaxPerformance, kBSpadesPropUnlimited };
		constexpr float kBSpadesFreezeAge = 300.0F; // no ilimitado, props congelam aqui

		int BSpadesPropMode();
		/** Tempo de vida a usar: o do slider no modo Timer, sem fim nos outros. */
		float BSpadesPropLifetime(float seconds);
		/** Verdadeiro se um prop com essa idade deve estar congelado. */
		inline bool BSpadesFrozen(float age) {
			return BSpadesPropMode() == kBSpadesPropUnlimited && age >= kBSpadesFreezeAge;
		}

		// Cada time tem os seus perfis P1..P10. P1 é o padrão que vem com o client
		// (Default A / Default B); P2..P10 são os espaços do jogador.
		constexpr int kBSpadesProfiles = 10;

		// ID de um perfil: 0..9 = P1..P10 do time A, 10..19 = P1..P10 do time B.
		// É este número que as skins (scripts) recebem.
		inline int BSpadesProfileId(int teamId, int number) {
			return teamId * kBSpadesProfiles + (number - 1);
		}

		// Número (1..10) do tema; fora da faixa vale o P1.
		inline int BSpadesThemeNumber(int theme) {
			return (theme >= 1 && theme <= kBSpadesProfiles) ? theme : 1;
		}
	} // namespace client
} // namespace spades
