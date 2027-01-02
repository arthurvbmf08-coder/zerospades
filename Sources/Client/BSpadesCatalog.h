#pragma once

// Catálogo do modo Custom: um nome por skin, sem perfil nem time no menu.
// `profile` é o ID de onde vêm os arquivos (0..9 = time A, 10..19 = time B).
// As configs guardam a posição na lista (1..N): acrescente skins só no FIM.
namespace spades {
	namespace client {
		namespace bscatalog {
			struct Gun {
				const char* name;
				int profile;
			};
			struct Character {
				const char* name;
				int profile;
				int classes; // pastas que a skin tem: 1 Rifle, 2 SMG, 4 Shotgun
			};

			constexpr Gun kRifleGuns[] = {
			  {"AWP", 0},
			  {"CZ 750 S1M1", 10},
			  {"Vanilla Rifle", 1},
			  {"M14 EBR (Simple)", 3},
			  {"Lee Enfield", 4},
			  {"Mosin Nagant (Simple)", 5},
			  {"Kar98K (Simple)", 15},
			  {"Sci-Fi Rifle", 6},
			  {"USP", 7},
			  {"AR 30A1", 8},
			  {".55 Boys Anti-Tank Rifle", 18},
			};

			constexpr Gun kSMGGuns[] = {
			  {"AK-47", 0},
			  {"M4A1", 10},
			  {"Vanilla SMG", 1},
			  {"M4", 2},
			  {"AKU-12", 12},
			  {"M16 (Simple)", 3},
			  {"Tactical AK-47 (Simple)", 13},
			  {"MP-18", 4},
			  {"PPSh-41 (Simple)", 5},
			  {"MP-40 (Simple)", 15},
			  {"Sci-Fi SMG", 6},
			  {"MP5K", 7},
			  {"Bren", 8},
			  {"M60", 18},
			};

			constexpr Gun kShotgunGuns[] = {
			  {"Remington 870 MCS", 0},
			  {"SPAS-12", 10},
			  {"Vanilla Shotgun", 1},
			  {"Remington 870E (Simple)", 3},
			  {"Benelli M4 (Simple)", 13},
			  {"1897 Trench Gun", 4},
			  {"KS23 (Simple)", 5},
			  {"M30 Luftwaffe Drilling (Simple)", 15},
			  {"Sci-Fi Shotgun", 6},
			  {"Double Barrel", 7},
			  {"DOOM Super Shotgun", 8},
			};

			constexpr Character kCharacters[] = {
			  {"Spec-Ops I", 0, 2},
			  {"Spec-Ops II", 0, 1},
			  {"Spec-Ops III", 0, 4},
			  {"Terrorist I", 10, 2},
			  {"Terrorist II", 10, 1},
			  {"Terrorist III", 10, 4},
			  {"Vanilla Deuce", 1, 2},
			  {"Vanilla Marksman", 1, 1},
			  {"Vanilla Deuce 2.0", 11, 1},
			  {"Vanilla Miner", 1, 4},
			  {"SWAT I", 2, 2},
			  {"SWAT II", 2, 1},
			  {"SWAT III", 2, 4},
			  {"SWAT IV", 12, 2},
			  {"SWAT V", 12, 1},
			  {"SWAT VI", 12, 4},
			  {"Assault I", 3, 2},
			  {"Assault II", 3, 1},
			  {"Assault III", 3, 4},
			  {"Russian WW1 Soldier", 4, 7},
			  {"German WW1 Soldier", 14, 7},
			  {"Soviet Soldier", 5, 7},
			  {"Nazi Soldier", 15, 3},
			  {"Nazi General", 15, 4},
			  {"Astronaut", 6, 7},
			  {"Furry Wolf", 7, 2},
			  {"Furry Fox", 7, 1},
			  {"Furry Bear", 7, 4},
			  {"Anti-Furry Operator", 17, 7},
			  {"Buffed Shirtless Deuce 2.0", 8, 2},
			  {"Buffed Spec Ops", 8, 1},
			  {"Buffed General", 8, 4},
			};
		} // namespace bscatalog
	} // namespace client
} // namespace spades
