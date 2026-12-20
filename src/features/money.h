#pragma once
// Wallet and bank.
#include "game/calls.h"

#include <string>

namespace features {

inline bool g_money = false;
inline std::string g_moneyWhy = "not located yet";

void LocateMoney();
void MoneyRecorderStop();  // features::Shutdown
void FillWallet(Handle ped);
void WalletStep(Handle ped);
void BuildBankMenu(int page);

}  // namespace features
