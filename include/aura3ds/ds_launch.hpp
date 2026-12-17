#pragma once

#include "aura3ds/types.hpp"
#include <string>

namespace aura3ds {
constexpr uint64_t kDsBridgeId = 0x000480044841554cULL; // HAUL, installed as DSiWare
enum class DsRoute { Ask, Aura, Card };
DsRoute ReadDsRoute(const std::string& root);
bool CheckDsGame(const std::string& root, const TitleEntry& game, std::string& error);
bool PrepareDsSave(const std::string& root, const TitleEntry& game, bool owner,
                   const std::string& relative, std::string& error);
}  // namespace aura3ds
