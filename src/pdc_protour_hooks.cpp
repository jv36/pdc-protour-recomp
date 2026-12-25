// pdc_protour - ReXGlue Recompiled Project
//
// EXPERIMENTAL online research (branch: online). Off unless the environment variable
// PDC_ONLINE_EXPERIMENT is set; without it every hook forwards to the stock SDK behaviour.
//
// Findings so far (see docs/ONLINE.md):
//  - The title's online mode is Xbox LIVE only (1v1 quick match, leaderboards, party/invite).
//    It has no System Link mode, so the XNK/LAN path cannot be used.
//  - Sign-in gate: the SDK profile reports X_USER_SIGNIN_STATE 1 (signed in locally) and the
//    game refuses to open the Xbox LIVE menu. With PDC_ONLINE_EXPERIMENT set, user 0 reports
//    SignedInToLive (2) and every privilege is granted.
//  - After that the game starts its LIVE flow through XAM app messages:
//      XGI   0xB0021 XUserReadStats (async)
//      XLiveBase 0x58035 XStorageBuildServerPath (sync)
//      XLiveBase 0x58004 XLiveBaseGetLogonId (sync)
//      XLiveBase 0x50009 XStorageDownloadToMemory (async, XMsgStartIORequest)
//    XLiveBase (app 0xFC) is wrapped here: every message is logged, the async calls complete
//    their XOVERLAPPED through the SDK's XMsgCompleteIORequest, and all messages currently
//    answer X_E_SUCCESS. That is not enough for the game - it still reports "Could not
//    establish a connection to Xbox LIVE" - so the actual XLIVEBASE handlers and an XStorage /
//    matchmaking backend remain to be implemented.

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <rex/kernel/export.h>
#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>
#include <rex/types.h>

#include "generated/default/pdc_protour_funcs.h"

namespace {

constexpr u32 kXLiveBaseAppId = 0xFC;

// XAM export ordinals used for forwarding to the stock SDK implementations.
constexpr u32 kOrdinalXamUserGetSigninState = 0x0210;
constexpr u32 kOrdinalXamUserCheckPrivilege = 0x0212;
constexpr u32 kOrdinalXamUserGetSigninInfo = 0x0227;
constexpr u32 kOrdinalXMsgInProcessCall = 0x01F4;
constexpr u32 kOrdinalXMsgCompleteIORequest = 0x01F5;
constexpr u32 kOrdinalXMsgStartIORequest = 0x01F7;
constexpr u32 kOrdinalXMsgStartIORequestEx = 0x01FC;

constexpr u32 kSignedInToLive = 2;
constexpr u32 kXErrorSuccess = 0;
constexpr u32 kXErrorInvalidParameter = 0x80070057;
constexpr u32 kXErrorNoSuchUser = 0x80070490;
constexpr u32 kXErrorIoPending = 0x800703E5u;
constexpr u64 kPlayerXuid = 0xB13EBABEBABEBABEull;

bool ExperimentEnabled() {
  static const bool enabled = [] { return std::getenv("PDC_ONLINE_EXPERIMENT") != nullptr; }();
  return enabled;
}

u32 ForwardToSdk(u32 ordinal, PPCContext& ctx, u8* base) {
  const auto* entry = rex::kernel::FindByOrdinal(rex::kernel::ExportModule::kXAM,
                                                 static_cast<u16>(ordinal));
  if (entry && entry->fn) {
    entry->fn(ctx, base);
    return ctx.r3.u32;
  }
  return kXErrorInvalidParameter;
}

void WriteBe32(u8* base, u32 guest_addr, u32 value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + guest_addr, &value, sizeof(value));
}

u32 ReadBe32(const u8* base, u32 guest_addr) {
  u32 value = 0;
  std::memcpy(&value, base + guest_addr, sizeof(value));
  return __builtin_bswap32(value);
}

void CompleteOverlapped(PPCContext& ctx, u8* base, u32 overlapped_ptr, u32 result) {
  // XMsgCompleteIORequest(overlapped, result, extended_error, length)
  const u64 saved_r3 = ctx.r3.u64;
  const u64 saved_r4 = ctx.r4.u64;
  const u64 saved_r5 = ctx.r5.u64;
  const u64 saved_r6 = ctx.r6.u64;
  ctx.r3.u64 = overlapped_ptr;
  ctx.r4.u64 = result;
  ctx.r5.u64 = 0;
  ctx.r6.u64 = 0;
  ForwardToSdk(kOrdinalXMsgCompleteIORequest, ctx, base);
  ctx.r3.u64 = saved_r3;
  ctx.r4.u64 = saved_r4;
  ctx.r5.u64 = saved_r5;
  ctx.r6.u64 = saved_r6;
}

u32 HandleXLiveBase(u32 message, u32 buffer_ptr, u32 buffer_length, u8* base) {
  char dump[3 * 24 + 1] = {};
  size_t pos = 0;
  if (buffer_ptr >= 0x1000) {
    for (u32 off = 0; off < 96 && pos + 4 < sizeof(dump); off += 4) {
      pos += static_cast<size_t>(
          std::snprintf(dump + pos, sizeof(dump) - pos, "%08X ", ReadBe32(base, buffer_ptr + off)));
    }
  }
  REXLOG_INFO("ONLINE: XLIVEBASE msg=0x{:08X} ptr=0x{:08X} len=0x{:X} data=[{}]", message,
              buffer_ptr, buffer_length, dump);

  switch (message) {
    case 0x00058004:  // XLiveBaseGetLogonId
      if (buffer_ptr >= 0x1000) {
        WriteBe32(base, buffer_ptr, 1);
      }
      return kXErrorSuccess;
    case 0x00058006:  // XLiveBaseGetNatType -> XONLINE_NAT_OPEN
      if (buffer_ptr >= 0x1000) {
        WriteBe32(base, buffer_ptr, 1);
      }
      return kXErrorSuccess;
    default:
      // Not enough for the title: XStorageDownloadToMemory (0x50009) and friends need real
      // implementations. Claiming success lets the message trace continue.
      return kXErrorSuccess;
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// Sign-in: report user 0 as signed in to Xbox LIVE (only with PDC_ONLINE_EXPERIMENT).
// ---------------------------------------------------------------------------

REX_HOOK_RAW(__imp__XamUserGetSigninState) {
  if (!ExperimentEnabled()) {
    ForwardToSdk(kOrdinalXamUserGetSigninState, ctx, base);
    return;
  }
  ctx.r3.u64 = ctx.r3.u32 == 0 ? kSignedInToLive : 0;
}

REX_HOOK_RAW(__imp__XamUserGetSigninInfo) {
  if (!ExperimentEnabled()) {
    ForwardToSdk(kOrdinalXamUserGetSigninInfo, ctx, base);
    return;
  }
  const u32 user_index = ctx.r3.u32;
  const u32 info_ptr = ctx.r5.u32;
  if (!info_ptr) {
    ctx.r3.u64 = kXErrorInvalidParameter;
    return;
  }
  u8* info = base + info_ptr;
  std::memset(info, 0, 40);
  if (user_index != 0) {
    ctx.r3.u64 = kXErrorNoSuchUser;
    return;
  }
  const u64 xuid = __builtin_bswap64(kPlayerXuid);
  std::memcpy(info + 0, &xuid, sizeof(xuid));
  WriteBe32(base, info_ptr + 12, kSignedInToLive);
  std::memcpy(info + 24, "Player", 6);
  ctx.r3.u64 = kXErrorSuccess;
}

REX_HOOK_RAW(__imp__XamUserCheckPrivilege) {
  if (!ExperimentEnabled()) {
    ForwardToSdk(kOrdinalXamUserCheckPrivilege, ctx, base);
    return;
  }
  const u32 user_index = ctx.r3.u32;
  const u32 out_ptr = ctx.r5.u32;
  if (user_index != 0 && user_index != 0xFF) {
    ctx.r3.u64 = kXErrorNoSuchUser;
    return;
  }
  if (!out_ptr) {
    ctx.r3.u64 = kXErrorInvalidParameter;
    return;
  }
  WriteBe32(base, out_ptr, 1);
  ctx.r3.u64 = kXErrorSuccess;
}

// ---------------------------------------------------------------------------
// XLIVEBASE (app 0xFC) message trace.
// ---------------------------------------------------------------------------

REX_HOOK_RAW(__imp__XMsgInProcessCall) {
  const u32 app = ctx.r3.u32;
  const u32 message = ctx.r4.u32;
  const u32 arg1 = ctx.r5.u32;
  const u32 arg2 = ctx.r6.u32;
  if (ExperimentEnabled() && app == kXLiveBaseAppId) {
    ctx.r3.u64 = HandleXLiveBase(message, arg1, arg2, base);
    return;
  }
  ForwardToSdk(kOrdinalXMsgInProcessCall, ctx, base);
}

REX_HOOK_RAW(__imp__XMsgStartIORequest) {
  const u32 app = ctx.r3.u32;
  const u32 message = ctx.r4.u32;
  const u32 overlapped_ptr = ctx.r5.u32;
  const u32 buffer_ptr = ctx.r6.u32;
  const u32 buffer_length = ctx.r7.u32;
  if (ExperimentEnabled() && app == kXLiveBaseAppId) {
    REXLOG_INFO("ONLINE: XMsgStartIORequest app=0x{:08X} msg=0x{:08X} overlapped=0x{:08X}", app,
                message, overlapped_ptr);
    const u32 result = HandleXLiveBase(message, buffer_ptr, buffer_length, base);
    if (overlapped_ptr) {
      CompleteOverlapped(ctx, base, overlapped_ptr, result);
      ctx.r3.u64 = kXErrorIoPending;
    } else {
      ctx.r3.u64 = result;
    }
    return;
  }
  ForwardToSdk(kOrdinalXMsgStartIORequest, ctx, base);
}

REX_HOOK_RAW(__imp__XMsgStartIORequestEx) {
  const u32 app = ctx.r3.u32;
  const u32 message = ctx.r4.u32;
  const u32 overlapped_ptr = ctx.r5.u32;
  const u32 buffer_ptr = ctx.r6.u32;
  const u32 buffer_length = ctx.r7.u32;
  if (ExperimentEnabled() && app == kXLiveBaseAppId) {
    REXLOG_INFO("ONLINE: XMsgStartIORequestEx app=0x{:08X} msg=0x{:08X} overlapped=0x{:08X}", app,
                message, overlapped_ptr);
    const u32 result = HandleXLiveBase(message, buffer_ptr, buffer_length, base);
    if (overlapped_ptr) {
      CompleteOverlapped(ctx, base, overlapped_ptr, result);
      ctx.r3.u64 = kXErrorIoPending;
    } else {
      ctx.r3.u64 = result;
    }
    return;
  }
  ForwardToSdk(kOrdinalXMsgStartIORequestEx, ctx, base);
}
