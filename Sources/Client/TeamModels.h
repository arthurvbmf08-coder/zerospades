#pragma once

#include <string>
#include <unordered_map>

#include <Core/FileManager.h>

#include "BSpadesProfiles.h"

namespace spades {
	namespace client {
		// consulta o disco uma vez só; isto é chamado várias vezes por quadro
		inline bool TeamFileExists(const std::string& path) {
			static std::unordered_map<std::string, bool> cache;
			const auto it = cache.find(path);
			if (it != cache.end())
				return it->second;
			return cache[path] = FileManager::FileExists(path.c_str());
		}

		// Procura `file` em `dir`; sem versão "Right", usa a do outro lado.
		inline bool FindTeamFile(const std::string& dir, const std::string& file,
		                         std::string& out) {
			if (TeamFileExists(dir + file)) {
				out = dir + file;
				return true;
			}

			const std::string::size_type right = file.find("Right");
			if (right != std::string::npos) {
				std::string other = file;
				other.erase(right, 5);
				if (TeamFileExists(dir + other)) {
					out = dir + other;
					return true;
				}
			}

			return false;
		}

		// Cabeça de olhos fechados: o HeadBlink.kv6 da mesma pasta do Head.kv6 em
		// uso, para nunca piscar com o rosto de outro perfil. Vazio se não houver.
		inline std::string BlinkHeadPath(const std::string& headPath) {
			const std::string name = "/Head.kv6";
			if (headPath.size() < name.size() ||
			    headPath.compare(headPath.size() - name.size(), name.size(), name) != 0)
				return std::string();
			const std::string path =
			  headPath.substr(0, headPath.size() - name.size()) + "/HeadBlink.kv6";
			return TeamFileExists(path) ? path : std::string();
		}

		// Modelo de personagem conforme o perfil escolhido para o time e a arma.
		// `modelPath` é "Models/Player/<arma>/". Um espaço sem o arquivo usa o P1
		// do próprio time; sem nenhum, o modelo base.
		inline std::string TeamModelFile(const std::string& modelPath, const std::string& file,
		                                 int teamId, bool local) {
			const std::string prefix = "Models/Player/";
			if ((teamId != 0 && teamId != 1) || modelPath.compare(0, prefix.size(), prefix) != 0)
				return modelPath + file;

			std::string rest = modelPath.substr(prefix.size());
			const int weapon = rest == "Rifle/" ? BSpadesRifle
				: rest == "SMG/" ? BSpadesSMG
				: rest == "Shotgun/" ? BSpadesShotgun : -1;
			const BSpadesBody body = BSpadesCharacter(weapon, teamId, local);
			const int profile = body.profile; // zumbi: -1

			// a skin pode vir do outro time ou da pasta de outra classe
			std::string dir = modelPath;
			if (profile >= 0) {
				static const char* const kFolders[] = {"Rifle/", "SMG/", "Shotgun/"};
				teamId = profile / kBSpadesProfiles;
				rest = kFolders[body.folder];
				dir = prefix + rest;
			}

			std::string found;
			if (BSpadesIsSlot(profile) &&
			    FindTeamFile(BSpadesSlotDir(profile) + dir, file, found))
				return found;

			// P1: a pasta do padrão primeiro, depois o que vem no pak
			if (FindTeamFile(BSpadesSlotDir(BSpadesProfileId(teamId, 1)) + dir, file, found))
				return found;

			if (FindTeamFile(prefix + (teamId == 0 ? "TeamA/" : "TeamB/") + rest, file, found))
				return found;

			return modelPath + file;
		}
	} // namespace client
} // namespace spades
