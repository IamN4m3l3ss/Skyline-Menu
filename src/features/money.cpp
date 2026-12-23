#include "features/money.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/calls.h"
#include "game/mem.h"
#include "game/title.h"
#include "menu/menu.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace features {

// Method and addresses from Kerosene src/wallet.cpp (MIT, ACDevkit; it credits KillianG/gta6-mod-sdk and VISE for the
// inventory walk and worldsmith for the payment route), for this build. Our own code; every function is byte-checked
// (shipped and live) before use, else the feature is unavailable. Cash lives on "currency_cash" inventory items in
// three containers (wallet, bank, stash). The wallet is filled through the game's own payment call (it makes the
// item if there is none; the game caps pocket cash at $20,000). The bank has no such call: its first cash item's
// int64 quantity is written after every item passed its checks, then read back through the game's bank getter.
constexpr uint32_t kCashItem = 0x7C407083;  // joaat("currency_cash")

// The game's bank balance (title+0xB7C940) is the cash in two containers added together (read 2026-12-19: a deposit
// can land in the second, which we didn't search).
constexpr uint32_t kBankBucket = 0x545AA73A, kBankBucket2 = 0x3CC9BCDC;
constexpr uint32_t kPayReason = 0xBC9403C8;
constexpr int64_t kWalletCap = 20000, kBankCap = 999999999;
using BalanceFn = int64_t (GAMECALL*)();
using ReadyFn = uint32_t (GAMECALL*)(uint32_t id, uint64_t storage);
using CurrencyDefFn = void* (GAMECALL*)(uint32_t hash);
using ForEachFn = void (GAMECALL*)(uint64_t owner, void* def, void* callback);
using ItemLookupFn = uint64_t (GAMECALL*)(uint64_t items, uint16_t count, uint32_t type, uint32_t variant);
using HudFn = void (GAMECALL*)(int64_t total, int64_t cash, int64_t stash, int64_t bank);
using EntityFn = uint64_t (GAMECALL*)(uint32_t handle);
using PedEntityFn = uint64_t (GAMECALL*)(const void* ref16);
using InvCashFn = int64_t (GAMECALL*)(uint64_t inventory);
using PayFn = void (GAMECALL*)(uint64_t query, uint32_t* tx, uint32_t item, int64_t amount, uint32_t reason, const uint8_t* flags);

static struct {
    BalanceFn bank, stash, cash, total;
    ReadyFn ready;
    CurrencyDefFn currencyDef;
    ForEachFn forEach;
    ItemLookupFn lookup;
    HudFn hud;
    EntityFn entity;
    PedEntityFn pedEntity;
    InvCashFn invCash;
    PayFn pay;
    uintptr_t copy16, noop, noTx, playerInfo;
} g_m{};

// Recorder (dev builds; 2026-12-19, widened 2026-12-20): while armed (dev tool money_rec), logs every call of the game's
// inventory transfer / transaction, its payment call and the money HUD update, with the chain of callers, so the bank can
// copy what a real ATM deposit does.
static int32_t g_recSlots[9] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};
static std::atomic<int> g_recLeft{0};
static const char* const kRecNames[9] = {"inventory transfer", "inventory transaction", "payment", "money hud", "inventory move",
                                          "move transaction", "transaction made", "commit",
                                          "commit move"};
static std::string Hex16(uint64_t p) {
    uint8_t b[16] = {};
    if (!p || !mem::Read(p, b, 16))
        return "-";
    char o[40];
    for (int i = 0; i < 16; ++i)
        std::snprintf(o + 2 * i, 3, "%02x", b[i]);
    return o;
}
static std::string HexN(uint64_t p, size_t n) {  // n <= 0x80, in groups of 8 bytes
    uint8_t b[0x80] = {};
    if (!p || n > sizeof b || !mem::Read(p, b, n))
        return "-";
    std::string o;
    char t[4];
    for (size_t i = 0; i < n; ++i) {
        if (i && i % 8 == 0)
            o += ' ';
        std::snprintf(t, sizeof t, "%02x", b[i]);
        o += t;
    }
    return o;
}
static std::string Chain(uint64_t rsp, int most = 6) {  // the first game-code addresses on the stack (a scan: may include stale slots)
    uint64_t st[256] = {};
    std::string out;
    if (!mem::Read(rsp, st, sizeof st))
        return out;
    const uint64_t lo = core::TitleBase() + 0x1000, hi = core::TitleBase() + 0x5B00000;
    int n = 0;
    for (uint64_t v : st)
        if (v >= lo && v < hi && n++ < most) {
            char b[24];
            std::snprintf(b, sizeof b, "%s0x%llX", out.empty() ? "" : " < ", (unsigned long long)(v - core::TitleBase()));
            out += b;
        }
    return out;
}
static void OnRec(void* user, host::Regs* r) {
    if (g_recLeft.load(std::memory_order_relaxed) <= 0 || g_recLeft.fetch_sub(1) <= 0)
        return;
    const int which = int(reinterpret_cast<uintptr_t>(user));
    const uint64_t a5 = r->Stack(4), a6 = r->Stack(5), a7 = r->Stack(6), a8 = r->Stack(7);
    if (which == 7 || which == 8) {  // 7: ecx context index, rdx &object; 8: rcx context*, rdx &object, r8 out
        uint64_t obj = 0, cls = 0, type = 0;
        mem::Rd(r->rdx, obj);
        if (obj && mem::Rd(obj, cls) && cls)
            mem::Rd(cls + 0x10, type);
        LOG_I("money rec %s: rcx %llx object %llx type %llx | %s | %s", kRecNames[which], (unsigned long long)r->rcx, (unsigned long long)obj,
              (unsigned long long)type, HexN(obj, 0x48).c_str(), which == 8 ? HexN(r->rcx, 0x40).c_str() : "");
        return;
    }
    if (which == 6) {  // rcx = the new transaction; [rsp] = which kind's constructor
        LOG_I("money rec %s: object %llx r8 %s r9 %s | %s", kRecNames[which], (unsigned long long)r->rcx, HexN(r->r8, 0x20).c_str(),
              HexN(r->r9, 0x20).c_str(), Chain(r->rsp, 14).c_str());
        return;
    }
    if (which == 4) {  // ecx inventory id, rdx = &object
        uint64_t obj = 0, cls = 0, type = 0;
        mem::Rd(r->rdx, obj);
        if (obj && mem::Rd(obj, cls) && cls)
            mem::Rd(cls + 0x10, type);
        LOG_I("money rec %s: inventory %u object %llx type %llx | %s | %s", kRecNames[which], uint32_t(r->rcx), (unsigned long long)obj,
              (unsigned long long)type, HexN(obj, 0x48).c_str(), Chain(r->rsp).c_str());
        return;
    }
    if (which == 5) {  // rcx inventory*, rdx out, r8 request, r9b flag
        uint32_t invId = 0;
        mem::Rd(r->rcx + 0x0C, invId);
        LOG_I("money rec %s: inventory %llx (+0C %u) out %llx flag %u | request %s | %s", kRecNames[which], (unsigned long long)r->rcx,
              invId, (unsigned long long)r->rdx, unsigned(r->r9 & 0xFF), HexN(r->r8, 0x48).c_str(), Chain(r->rsp).c_str());
        return;
    }
    if (which == 3) {
        LOG_I("money rec %s: total %lld cash %lld stash %lld bank %lld | %s", kRecNames[which], (long long)r->rcx, (long long)r->rdx,
              (long long)r->r8, (long long)r->r9, Chain(r->rsp).c_str());
        return;
    }
    LOG_I("money rec %s: rcx %llx rdx %llx r8 %llx r9 %llx a5 %llx a6 %llx a7 %llx a8 %llx | [rcx] %s [rdx] %s [r8] %s [r9] %s [a5] %s "
          "[a6] %s [a7] %s | %s",
          kRecNames[which], (unsigned long long)r->rcx, (unsigned long long)r->rdx, (unsigned long long)r->r8,
          (unsigned long long)r->r9, (unsigned long long)a5, (unsigned long long)a6, (unsigned long long)a7, (unsigned long long)a8,
          Hex16(r->rcx).c_str(), Hex16(r->rdx).c_str(), Hex16(r->r8).c_str(), Hex16(r->r9).c_str(), Hex16(a5).c_str(),
          Hex16(a6).c_str(), Hex16(a7).c_str(), Chain(r->rsp).c_str());
}
[[maybe_unused]] static void MoneyRecorderStart() {
    const addr::Address* as[9] = {&addr::inventory_transfer, &addr::inventory_transaction, &addr::money_pay,
                                  &addr::hud_money_changed, &addr::inventory_move,     &addr::inventory_move_tx,
                                  &addr::transaction_base,  &addr::inventory_commit,   &addr::inventory_commit_move};
    for (int i = 0; i < 9; ++i) {
        std::string err;
        g_recSlots[i] = core::Hook(*as[i], kRecNames[i], OnRec, reinterpret_cast<void*>(uintptr_t(i)), err);
        if (g_recSlots[i] < 0)
            LOG_W("money rec: not hooked: %s", err.c_str());
    }
    LOG_I("money rec: hooks %d %d %d %d %d %d", g_recSlots[0], g_recSlots[1], g_recSlots[2], g_recSlots[3], g_recSlots[4], g_recSlots[5]);
    LOG_I("money rec: transaction hook %d, commit %d %d", g_recSlots[6], g_recSlots[7], g_recSlots[8]);
}
void MoneyRecorderStop() {
    g_recLeft = 0;
    for (int32_t& s : g_recSlots)
        core::Unhook(s);
}
#if SKYLINE_DEV
std::string MoneyRecArm(int calls) {  // script thread
    char b[200];
    if (!g_money)
        return "money unavailable: " + g_moneyWhy;
    std::snprintf(b, sizeof b, "cash %lld bank %lld stash %lld total %lld", (long long)g_m.cash(), (long long)g_m.bank(),
                  (long long)g_m.stash(), (long long)g_m.total());
    g_recLeft = calls;
    LOG_I("money rec: %s (%d calls), %s", calls ? "armed" : "off", calls, b);
    return std::string(calls ? "armed, " : "off, ") + b;
}
#endif

void LocateMoney() {
    using namespace addr;
    if (!Need({&hud_money_changed, &money_bank, &money_stash, &money_cash, &money_total, &inventory_ready, &currency_definition,
               &inventory_for_each, &inventory_item_lookup, &callback_copy, &callback_destroy, &entity_from_handle, &ped_entity,
               &money_in_inventory, &money_pay, &no_transaction, &player_entity}, g_moneyWhy)) {
        LOG_W("features: money unavailable: %s", g_moneyWhy.c_str());
        return;
    }
    g_m.hud = hud_money_changed.as<HudFn>();
    g_m.bank = money_bank.as<BalanceFn>();
    g_m.stash = money_stash.as<BalanceFn>();
    g_m.cash = money_cash.as<BalanceFn>();
    g_m.total = money_total.as<BalanceFn>();
    g_m.ready = inventory_ready.as<ReadyFn>();
    g_m.currencyDef = currency_definition.as<CurrencyDefFn>();
    g_m.forEach = inventory_for_each.as<ForEachFn>();
    g_m.lookup = inventory_item_lookup.as<ItemLookupFn>();
    g_m.copy16 = callback_copy.at;
    g_m.noop = callback_destroy.at;
    g_m.entity = entity_from_handle.as<EntityFn>();
    g_m.pedEntity = ped_entity.as<PedEntityFn>();
    g_m.invCash = money_in_inventory.as<InvCashFn>();
    g_m.pay = money_pay.as<PayFn>();
    g_m.noTx = no_transaction.at;
    g_m.playerInfo = player_entity.at;
    g_money = true;
    g_moneyWhy.clear();
#if SKYLINE_DEV
    MoneyRecorderStart();
#endif
    LOG_I("features: money ready");
}

static void MoneyHud() {
    g_m.hud(g_m.total(), g_m.cash(), g_m.stash(), g_m.bank());
}

// Wallet: pay the player's own inventory through the game's transaction call; it books on its own time.
static struct WalletJob { bool on = false; int64_t before = 0; double since = g_playTime; int frames = 0; } g_wallet;

void FillWallet(Handle ped) {
    if (!g_money || g_wallet.on)
        return;
    alignas(16) Handle ref = ped;
    uint64_t ent = g_m.pedEntity(&ref);
    uint32_t handle = 0;
    if (!ent || !Rd(ent + 0x9C, handle) || !handle) {
        menu::Notify("No player character right now");
        return;
    }
    uint64_t inv = g_m.entity(handle), query = 0, storage = 0;
    uint32_t id = 0, none = 0;
    if (!inv || !Rd(inv + 0x0C, id) || !Rd(inv + 0x10, storage) || !Rd(inv + 0x198, query) || !query ||
        !Rd(g_m.noTx, none)) {
        menu::Notify("Your wallet isn't ready yet");
        return;
    }
    int64_t before = g_m.invCash(inv);
    if (before < 0 || before > 2000000000LL) {
        LOG_W("features: wallet reads %lld: not touched", (long long)before);
        return;
    }
    if (before >= kWalletCap) {
        menu::Notify("Your wallet is already full ($20,000 is the game's limit)");
        return;
    }
    if (!g_m.ready(id, storage)) {
        menu::Notify("Your wallet isn't ready yet");
        return;
    }
    uint32_t tx = none;
    const uint8_t flags = 0;
    g_m.pay(query, &tx, kCashItem, kWalletCap - before, kPayReason, &flags);
    LOG_I("features: wallet: paid %lld (had %lld), transaction %s", (long long)(kWalletCap - before), (long long)before,
          tx != none ? "made" : "refused");
    if (tx == none) {
        menu::Notify("The game didn't take the payment");
        return;
    }
    g_wallet = WalletJob{true, before};
}

void WalletStep(Handle ped) {
    if (!g_wallet.on || ++g_wallet.frames % 6)
        return;
    alignas(16) Handle ref = ped;
    uint64_t ent = g_m.pedEntity(&ref);
    uint32_t handle = 0;
    uint64_t inv = ent && Rd(ent + 0x9C, handle) && handle ? g_m.entity(handle) : 0;
    int64_t now = inv ? g_m.invCash(inv) : -1;
    if (now > g_wallet.before) {
        g_wallet.on = false;
        MoneyHud();
        LOG_I("features: wallet %lld -> %lld after %d frames", (long long)g_wallet.before, (long long)now, g_wallet.frames);
        menu::Notify("Wallet: $" + std::to_string(now));
    } else if (g_playTime - g_wallet.since > 4) {
        g_wallet.on = false;
        LOG_W("features: wallet payment made but cash stayed %lld", (long long)now);
        menu::Notify("The game took the payment, but the cash didn't go up");
    }
}

// Bank: find the cash items in the player's bank container with the game's own walk.
struct CashScan {
    ItemLookupFn lookup;
    uint32_t count;
    uint64_t items[8];
    uint64_t elements[8];  // the container record each item was found in
};

// The game's in-place callback object: payload at the start, then invoke / copy / destroy at +0x50/+0x58/+0x60.
struct alignas(16) GameCallback {
    void* payload[10];
    void* invoke;
    void* copy;
    void* destroy;
};

static_assert(offsetof(GameCallback, invoke) == 0x50 && offsetof(GameCallback, destroy) == 0x60);

static uint32_t GAMECALL CollectCash(void* payload, uint64_t element, uint32_t variant) {  // called by the game: its calling convention
    CashScan* scan = *static_cast<CashScan**>(payload);
    uint64_t list = 0;
    uint16_t count = 0;
    if (!Rd(element + 0x08, list) || !Rd(element + 0x10, count))
        return 1;
    uint64_t item = scan->lookup(list, count, kCashItem, variant);
    if (item && scan->count < 8)
        scan->elements[scan->count] = element, scan->items[scan->count++] = item;
    return 1;  // keep going
}

#if SKYLINE_DEV
// The player's inventory (the object the wallet code pays into): header and its slots 0-12 (+0x70 + slot * 8; the game's
// _INVENTORY_FIND_GUID_AT_SLOT reads the slot's GUID at +0x20 / +0x28). Read only.
std::string MoneyInvDump() {  // script thread
    if (!g_money)
        return "money unavailable: " + g_moneyWhy;
    uint64_t info = 0, inv = 0;
    uint32_t handle = 0, id = 0;
    if (!Rd(g_m.playerInfo, info) || !info || !Rd(info + 0x9C, handle) || !handle || !(inv = g_m.entity(handle)))
        return "no player inventory";
    Rd(inv + 0x0C, id);
    std::string out = "inventory " + Hex16(inv) + " id " + std::to_string(id) + "\nhead " + HexN(inv, 0x70) + "\n";
    char b[64];
    for (int i = 0; i <= 12; ++i) {
        uint64_t slot = 0;
        if (!Rd(inv + 0x70 + i * 8, slot) || !slot)
            continue;
        std::snprintf(b, sizeof b, "slot %d @%llx: ", i, (unsigned long long)slot);
        out += b + HexN(slot, 0x80) + "\n";
    }
    // Cash per bucket, with the game's own walk (as the bank code): the container record and the item found in it.
    uint32_t storage32 = 0;
    uint64_t storage = 0;
    if (!Rd(inv + 0x10, storage) || !g_m.ready(id, storage))
        return out + "inventory not ready";
    (void)storage32;
    for (uint32_t bucket : {0x96F2DE61u, kBankBucket, kBankBucket2}) {
        void* def = g_m.currencyDef(bucket);
        std::snprintf(b, sizeof b, "bucket %08X def %p\n", bucket, def);
        out += b;
        if (!def)
            continue;
        CashScan scan{g_m.lookup, 0, {}, {}};
        GameCallback cb{};
        cb.payload[0] = &scan;
        cb.invoke = reinterpret_cast<void*>(&CollectCash);
        cb.copy = reinterpret_cast<void*>(g_m.copy16);
        cb.destroy = reinterpret_cast<void*>(g_m.noop);
        g_m.forEach(inv, def, &cb);
        for (uint32_t i = 0; i < scan.count; ++i) {
            std::snprintf(b, sizeof b, "  element %llx: ", (unsigned long long)scan.elements[i]);
            out += b + HexN(scan.elements[i], 0x48) + "\n";
            std::snprintf(b, sizeof b, "  item %llx: ", (unsigned long long)scan.items[i]);
            out += b + HexN(scan.items[i], 0x40) + "\n";
        }
    }
    std::snprintf(b, sizeof b, "inventory object %llx", (unsigned long long)inv);
    return b + ("\n" + out);
}

#endif

// ---- Bank (2026-12-20): a credit the game books itself, after Kerosene's wallet.cpp 0.12.0 (MIT; realKarasu #98, Storm #125).
// It is the game's own credit routine title+0x2EC47E0 step by step (read 2026-12-20, every call and argument compared):
// new transaction, slot search, one change per slot, commit. The game passes null as the slot search's currency definition
// (= the wallet); we pass the bank's (0x545AA73A), so the money is booked as a bank credit and the account's limit is the
// game's own (what doesn't fit is not paid). A written balance is refused by the game for every bank transaction (2026-12-19).
// An ATM deposit (recorded 2026-12-20: commit native 0x3478D513180FEE2F with a move object) needs cash in the wallet first.
constexpr uint32_t kSlotSize = 0x38;
struct alignas(16) SlotList {  // filled by the slot search: four slots here, the game's heap when there are more
    uint32_t capacity, count;
    uint8_t* data;
    uint8_t own[4 * kSlotSize];
};
static_assert(offsetof(SlotList, data) == 0x08 && offsetof(SlotList, own) == 0x10);
using NewTxFn = uint64_t(GAMECALL*)(uint64_t query, uint32_t reason, uint8_t flags, uint32_t zero);
using FindSlotsFn = uint8_t(GAMECALL*)(uint64_t query, uint32_t item, int64_t amount, SlotList* out, void* definition, void* snapshot);
using MakeChangeFn = void(GAMECALL*)(void* change, uint32_t item, int64_t amount, const uint8_t* slot, uint32_t slotId, uint8_t,
                                     uint32_t reason, const uint8_t* id, uint64_t, uint8_t);
using AddChangeFn = void(GAMECALL*)(uint64_t tx, void* change, uint8_t flags);
using FreeChangeFn = void(GAMECALL*)(void* change);
using CommitFn = void(GAMECALL*)(uint64_t query, uint32_t* transaction, uint64_t* tx);
using FreeFn = void(GAMECALL*)(void* p);
using DeleteTxFn = void(GAMECALL*)(uint64_t tx, uint32_t freeIt);

static uint64_t PlayerInventory() {
    uint64_t info = 0;
    uint32_t handle = 0;
    if (!Rd(g_m.playerInfo, info) || !info || !Rd(info + 0x9C, handle) || !handle)
        return 0;
    return g_m.entity(handle);
}

static struct BankCheck { bool on = false; int64_t before = 0, paid = 0; double since = g_playTime; } g_bankCheck;

static std::string BankAdd(int64_t amount) {  // script thread
    using namespace addr;
    if (!g_money)
        return "Money is unavailable: " + g_moneyWhy;
    std::string why;
    if (!Need({&bank_new_transaction, &bank_find_slots, &bank_make_change, &bank_add_change, &bank_free_change, &bank_commit,
               &game_free, &no_item_id},
              why))
        return "Bank unavailable: " + why;
    if (g_bankCheck.on)
        return "Still waiting for the last payment";
    const int64_t before = g_m.bank();
    amount = std::min(amount, kBankCap - before);
    if (amount <= 0)
        return "The bank is full";
    const uint64_t inv = PlayerInventory();
    uint64_t storage = 0, query = 0;
    uint32_t id = 0, none = 0;
    if (!inv || !Rd(inv + 0x0C, id) || !Rd(inv + 0x10, storage) || !Rd(inv + 0x198, query) || !query || !Rd(g_m.noTx, none))
        return "No player character right now";
    if (!g_m.ready(id, storage))
        return "Your bank isn't ready yet";
    void* def = g_m.currencyDef(kBankBucket);
    if (!def)
        return "The game doesn't know the bank";
    uint64_t tx = bank_new_transaction.as<NewTxFn>()(query, kPayReason, 0, 0);
    if (!tx)
        return "The game didn't start a transaction";
    SlotList slots{4, 0, nullptr, {}};
    slots.data = slots.own;
    const bool found = bank_find_slots.as<FindSlotsFn>()(query, kCashItem, amount, &slots, def, nullptr) != 0;
    int64_t fits = 0;
    for (uint32_t k = 0; found && slots.data && k < slots.count && k < 64; ++k) {
        const uint8_t* slot = slots.data + k * kSlotSize;
        uint32_t slotId = 0;
        uint64_t s0 = 0, s8 = 0;
        int64_t part = 0;
        std::memcpy(&slotId, slot + 0x30, 4), std::memcpy(&s0, slot, 8), std::memcpy(&s8, slot + 8, 8), std::memcpy(&part, slot + 0x20, 8);
        if (!slotId || !s0 || !s8 || part <= 0)  // the game's own loop skips these too
            continue;
        alignas(16) uint8_t change[0x200] = {};
        alignas(16) uint8_t newId[16];
        std::memcpy(newId, reinterpret_cast<const void*>(no_item_id.at), 16);
        bank_make_change.as<MakeChangeFn>()(change, kCashItem, part, slot, slotId, 0, kPayReason, newId, 0, 1);
        bank_add_change.as<AddChangeFn>()(tx, change, 0);
        bank_free_change.as<FreeChangeFn>()(change);
        fits += part;
    }
    uint32_t changes = 0, transaction = none;
    Rd(tx + 0x16C, changes);
    if (changes)
        bank_commit.as<CommitFn>()(query, &transaction, &tx);
    else
        (*reinterpret_cast<DeleteTxFn**>(tx))[3](tx, 1);  // as the game does when nothing fits
    if (slots.data && slots.data != slots.own)
        game_free.as<FreeFn>()(slots.data);
    LOG_I("features: bank: credit %lld: slots %s %u, fits %lld, changes %u, transaction %s (bank %lld)", (long long)amount,
          found ? "found" : "none", slots.count, (long long)fits, changes, transaction != none ? "made" : "none", (long long)before);
    if (transaction == none)
        return found && slots.count && !fits ? "Your bank account is full (the game's limit)" : "The game didn't take the payment";
    g_bankCheck = BankCheck{true, before, fits};
    return fits < amount ? "Adding $" + std::to_string(fits) + " (the account's limit)" : "Adding $" + std::to_string(fits) + "...";
}

void BankStep() {  // the bank getter must rise by what was paid, within 3 s
    BankCheck& c = g_bankCheck;
    if (!c.on)
        return;
    const int64_t now = g_m.bank();
    if (now >= c.before + c.paid) {
        c.on = false;
        LOG_I("features: bank: booked after %.1f s: %lld -> %lld", g_playTime - c.since, (long long)c.before, (long long)now);
        menu::Notify("Bank: $" + std::to_string(now));
    } else if (g_playTime - c.since > 3) {
        c.on = false;
        LOG_W("features: bank: payment of %lld not booked after 3 s (%lld -> %lld)", (long long)c.paid, (long long)c.before,
              (long long)now);
        menu::Notify("The game took the payment, but the bank didn't go up");
    }
}

#if SKYLINE_DEV
std::string BankAddDev(int64_t amount) { return BankAdd(amount); }  // dev tool bank_add (script thread)
#endif

void BuildBankMenu(int page) {
    std::string na = g_money ? "" : " Unavailable: " + g_moneyWhy + ".";
    auto add = [](int64_t v) { Post([v] { menu::Notify(BankAdd(v)); }); };
    menu::AddInput(page, "Add Amount", na, kBankCap, "$", [add](long long v) { add(v); });
    menu::AddDivider(page, "Add");
    const std::pair<const char*, int64_t> presets[] = {{"$10,000", 10000}, {"$100,000", 100000}, {"$1,000,000", 1000000},
                                                       {"$10,000,000", 10000000}};
    for (auto [label, v] : presets)
        menu::AddAction(page, label, na, [add, v] { add(v); });
}

}  // namespace features
