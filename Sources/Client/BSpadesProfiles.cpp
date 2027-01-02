#include <algorithm>
#include <sstream>

#include <Core/FileManager.h>
#include <Core/Settings.h>

#include "BSpadesCatalog.h"
#include "BSpadesProfiles.h"
#include "TeamModels.h"

// 0 = tema (um perfil para tudo), 1 = personalizado.
DEFINE_SPADES_SETTING(cg_bsCustom, "0");
DEFINE_SPADES_SETTING(cg_bsTheme, "1");

// Personalizado: skins de cada time (A = time 0, B = time 1), valendo para todos
// os jogadores dele. 0 = segue o tema; 1..N = posição no catálogo.
DEFINE_SPADES_SETTING(cg_bsGunARifle, "0");
DEFINE_SPADES_SETTING(cg_bsGunASMG, "0");
DEFINE_SPADES_SETTING(cg_bsGunAShotgun, "0");
DEFINE_SPADES_SETTING(cg_bsCharARifle, "0");
DEFINE_SPADES_SETTING(cg_bsCharASMG, "0");
DEFINE_SPADES_SETTING(cg_bsCharAShotgun, "0");
DEFINE_SPADES_SETTING(cg_bsGunBRifle, "0");
DEFINE_SPADES_SETTING(cg_bsGunBSMG, "0");
DEFINE_SPADES_SETTING(cg_bsGunBShotgun, "0");
DEFINE_SPADES_SETTING(cg_bsCharBRifle, "0");
DEFINE_SPADES_SETTING(cg_bsCharBSMG, "0");
DEFINE_SPADES_SETTING(cg_bsCharBShotgun, "0");

namespace spades {
	namespace client {
		namespace {
			const char* const kWeaponNames[] = {"Rifle", "SMG", "Shotgun"};

			bool SlotHasWeapon(int profile, int weapon) {
				const std::string dir =
				  BSpadesSlotDir(profile) + "Models/Weapons/" + kWeaponNames[weapon] + "/";
				for (const char* file : {"Weapon.kv6", "WeaponNoMagazine.kv6", "WeaponNoMag.kv6",
				                         "WeaponNoPump.kv6", "WeaponFP.kv6"}) {
					if (TeamFileExists(dir + file))
						return true;
				}
				// arma desenhada só com imagens (a shotgun do P9): script sem modelos
				const std::string script =
				  BSpadesSlotDir(profile) + "Scripts/Skin/" + kWeaponNames[weapon] + "/View.as";
				return TeamFileExists(script) &&
				       FileManager::ReadAllBytes(script.c_str()).find("Models/Weapons/") ==
				         std::string::npos;
			}

			// nomes dos temas P1..P10 no menu
			const char* const kThemeNames[kBSpadesProfiles] = {
			  "BSpades Classic", "Vanilla AoS", "Tactical", "Simple Tactical", "WW1",
			  "WW2", "Sci-Fi", "UwU", "bongripper's Theme", "User Slot"};

			const bscatalog::Gun* GunList(int weapon, int& count) {
				using namespace bscatalog;
				switch (weapon) {
					case BSpadesRifle:
						count = static_cast<int>(sizeof(kRifleGuns) / sizeof(Gun));
						return kRifleGuns;
					case BSpadesSMG:
						count = static_cast<int>(sizeof(kSMGGuns) / sizeof(Gun));
						return kSMGGuns;
					default:
						count = static_cast<int>(sizeof(kShotgunGuns) / sizeof(Gun));
						return kShotgunGuns;
				}
			}

			constexpr int kCharacterCount =
			  static_cast<int>(sizeof(bscatalog::kCharacters) / sizeof(bscatalog::Character));
		} // namespace

		std::string BSpadesSlotDir(int profile) {
			return std::string("Profiles/Team") + (profile < kBSpadesProfiles ? "A" : "B") +
			       "/P" + std::to_string(profile % kBSpadesProfiles + 1) + "/";
		}

		bool BSpadesIsSlot(int profile) {
			return profile >= 0 && profile < 2 * kBSpadesProfiles &&
			       profile % kBSpadesProfiles != 0;
		}

		int BSpadesSelectedBase(int teamId) {
			return BSpadesProfileId(teamId, BSpadesThemeNumber((int)cg_bsTheme));
		}

		BSpadesBody BSpadesCharacter(int weapon, int teamId) {
			if ((teamId != 0 && teamId != 1) || weapon < 0 || weapon >= kBSpadesWeapons)
				return {-1, weapon};

			if ((int)cg_bsCustom != 0) {
				const int picks[2][kBSpadesWeapons] = {
				  {(int)cg_bsCharARifle, (int)cg_bsCharASMG, (int)cg_bsCharAShotgun},
				  {(int)cg_bsCharBRifle, (int)cg_bsCharBSMG, (int)cg_bsCharBShotgun}};
				const int pick = picks[teamId][weapon];
				if (pick >= 1 && pick <= kCharacterCount) {
					const auto& skin = bscatalog::kCharacters[pick - 1];
					// personagem de uma classe só serve para qualquer arma
					int folder = weapon;
					if (!(skin.classes & (1 << folder))) {
						for (folder = 0; !(skin.classes & (1 << folder)); folder++) {
						}
					}
					return {skin.profile, folder};
				}
			}
			return {BSpadesSelectedBase(teamId), weapon};
		}

		int BSpadesWeaponProfile(int weapon, int teamId) {
			if ((teamId != 0 && teamId != 1) || weapon < 0 || weapon >= kBSpadesWeapons)
				return -1;

			int profile = BSpadesSelectedBase(teamId);
			if ((int)cg_bsCustom != 0) {
				const int picks[2][kBSpadesWeapons] = {
				  {(int)cg_bsGunARifle, (int)cg_bsGunASMG, (int)cg_bsGunAShotgun},
				  {(int)cg_bsGunBRifle, (int)cg_bsGunBSMG, (int)cg_bsGunBShotgun}};
				int count = 0;
				const bscatalog::Gun* list = GunList(weapon, count);
				if (picks[teamId][weapon] >= 1 && picks[teamId][weapon] <= count)
					profile = list[picks[teamId][weapon] - 1].profile;
			}
			return (BSpadesIsSlot(profile) && !SlotHasWeapon(profile, weapon))
			         ? BSpadesProfileId(profile / kBSpadesProfiles, 1)
			         : profile;
		}

		std::string BSpadesWeaponModel(int weapon, int profile) {
			const std::string dir = std::string("Models/Weapons/") + kWeaponNames[weapon] + "/";

			if (BSpadesIsSlot(profile)) {
				for (const char* file :
				     {"Weapon.kv6", "WeaponNoMagazine.kv6", "WeaponNoPump.kv6"}) {
					const std::string path = BSpadesSlotDir(profile) + dir + file;
					if (TeamFileExists(path))
						return path;
				}
				// sem modelo próprio: em terceira pessoa continua a arma P1 do time
				return BSpadesWeaponModel(
				  weapon, BSpadesProfileId(profile < kBSpadesProfiles ? 0 : 1, 1));
			} else if (profile >= 0) { // P1: o padrão do time
				const std::string path = dir + (profile < kBSpadesProfiles ? "TeamA/" : "TeamB/") + "Weapon.kv6";
				const std::string file = BSpadesDefaultFile(path);
				if (TeamFileExists(file))
					return file;
			}

			return dir + "Weapon.kv6";
		}

		std::string BSpadesDefaultFile(const std::string& file) {
			for (int team = 0; team < 2; team++) {
				const std::string folder = team == 0 ? "/TeamA/" : "/TeamB/";
				const std::string::size_type at = file.find(folder);
				if (at == std::string::npos)
					continue;
				std::string path = file;
				path.erase(at + 1, folder.size() - 1);
				path = BSpadesSlotDir(BSpadesProfileId(team, 1)) + path;
				if (TeamFileExists(path))
					return path;
			}
			return file;
		}

		std::string BSpadesProfileFile(int profile, const std::string& file) {
			if (BSpadesIsSlot(profile)) {
				const std::string path = BSpadesSlotDir(profile) + file;
				if (TeamFileExists(path))
					return path;
			}
			return file;
		}

		bool BSpadesModelTuning(const std::string& path, Matrix4& out) {
			// "Profiles/Team<A|B>/P<n>/<modelo>"
			if (path.compare(0, 14, "Profiles/TeamA") != 0 &&
			    path.compare(0, 14, "Profiles/TeamB") != 0)
				return false;
			const std::string::size_type slash = path.find('/', 15);
			if (slash == std::string::npos)
				return false;
			const std::string file = path.substr(0, slash + 1) + "adjust.txt";
			if (!TeamFileExists(file))
				return false;

			std::istringstream lines(FileManager::ReadAllBytes(file.c_str()));
			std::string line;
			while (std::getline(lines, line)) {
				std::istringstream words(line);
				std::string model;
				float scale, x, y, z;
				if (words >> model >> scale >> x >> y >> z && model == path.substr(slash + 1)) {
					out = Matrix4::Translate(x, y, z) * Matrix4::Scale(scale);
					return true;
				}
			}
			return false;
		}

		int BSpadesGunCount(int weapon) {
			int count = 0;
			GunList(weapon, count);
			return count;
		}

		const char* BSpadesGunName(int weapon, int number) {
			int count = 0;
			const bscatalog::Gun* list = GunList(weapon, count);
			return (number >= 1 && number <= count) ? list[number - 1].name : nullptr;
		}

		int BSpadesCharacterCount() { return kCharacterCount; }

		const char* BSpadesCharacterName(int number) {
			return (number >= 1 && number <= kCharacterCount)
			         ? bscatalog::kCharacters[number - 1].name
			         : nullptr;
		}

		std::string BSpadesThemeLabel(int number) {
			number = BSpadesThemeNumber(number);
			return "P" + std::to_string(number) + ": " + kThemeNames[number - 1];
		}
	} // namespace client
} // namespace spades
