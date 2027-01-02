#pragma once

#include <string>

#include <Core/Math.h>

#include "BSpadesConfig.h"

namespace spades {
	namespace client {
		// Armas na ordem das configs e das pastas.
		enum BSpadesWeapon { BSpadesRifle = 0, BSpadesSMG, BSpadesShotgun, kBSpadesWeapons };

		/** ID do perfil do tema para o time. */
		int BSpadesSelectedBase(int teamId);

		/** De onde vem um personagem: perfil e pasta de classe (BSpadesWeapon). */
		struct BSpadesBody {
			int profile;
			int folder;
		};

		/**
		 * Personagem de quem usa `weapon` no time `teamId`. O modo Custom vale só
		 * para o jogador local (`local`); os outros seguem o tema. Perfil -1 se o
		 * time ou a arma não tiverem perfil.
		 */
		BSpadesBody BSpadesCharacter(int weapon, int teamId, bool local);

		/**
		 * ID do perfil da arma `weapon`, com a mesma regra. Um espaço sem modelo
		 * para essa arma cai no P1 do time de origem. -1 se não for um time.
		 */
		int BSpadesWeaponProfile(int weapon, int teamId, bool local);

		/** Pasta de um espaço: "Profiles/Team<A|B>/P<n>/". */
		std::string BSpadesSlotDir(int profile);

		/** Verdadeiro para os IDs de P2..P10 (os que têm pasta própria). */
		bool BSpadesIsSlot(int profile);

		/** Modelo da arma vista de fora (também usado na arma dropada). */
		std::string BSpadesWeaponModel(int weapon, int profile);

		/**
		 * Arquivo do padrão (P1): "Models/.../TeamA/x" vira
		 * "Profiles/TeamA/P1/Models/.../x" se existir; senão o próprio `file`.
		 */
		std::string BSpadesDefaultFile(const std::string& file);

		/** "Profiles/Team<A|B>/P<n>/<file>" se existir; senão o próprio `file`. */
		std::string BSpadesProfileFile(int profile, const std::string& file);

		/**
		 * Ajuste opcional de um modelo de um espaço, lido de adjust.txt:
		 * "Models/Weapons/SMG/Weapon.kv6 scale x y z". Falso se não houver.
		 */
		bool BSpadesModelTuning(const std::string& path, Matrix4& out);

		/** Catálogo do modo Custom; `number` começa em 1, nullptr fora da lista. */
		int BSpadesGunCount(int weapon);
		const char* BSpadesGunName(int weapon, int number);
		int BSpadesCharacterCount();
		const char* BSpadesCharacterName(int number);

		/** Texto do menu para o tema `number`, que vale para os dois times. */
		std::string BSpadesThemeLabel(int number);
	} // namespace client
} // namespace spades
