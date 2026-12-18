/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

#if RT_PLATFORM_MAC
#include <sys/select.h>
#endif

#include <runtime/chrono/clock.h>
#include <runtime/kernel/xam/module.h>
#include <runtime/kernel/xam/private.h>
#include <runtime/kernel/xboxkrnl/error.h>
#include <runtime/kernel/xboxkrnl/threading.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/string.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xevent.h>
#include <runtime/system/xsocket.h>
#include <runtime/system/xthread.h>
#include <runtime/system/xtypes.h>

#if RT_PLATFORM_WIN32
// NOTE: must be included last as it expects windows.h to already be included.
#define _WINSOCK_DEPRECATED_NO_WARNINGS  // inet_addr
#include <winsock2.h>                    // NOLINT(build/include_order)
#elif RT_PLATFORM_LINUX || RT_PLATFORM_MAC
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <sys/select.h>
#include <sys/socket.h>
#endif

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;
using namespace runtime::system::xam;

// https://github.com/G91/TitanOffLine/blob/1e692d9bb9dfac386d08045ccdadf4ae3227bb5e/xkelib/xam/xamNet.h
enum {
  XNCALLER_INVALID = 0x0,
  XNCALLER_TITLE = 0x1,
  XNCALLER_SYSAPP = 0x2,
  XNCALLER_XBDM = 0x3,
  XNCALLER_TEST = 0x4,
  NUM_XNCALLER_TYPES = 0x4,
};

// https://github.com/pmrowla/hl2sdk-csgo/blob/master/common/xbox/xboxstubs.h
typedef struct {
  // FYI: IN_ADDR should be in network-byte order.
  in_addr ina;                    // IP address (zero if not static/DHCP)
  in_addr inaOnline;              // Online IP address (zero if not online)
  runtime::be<uint16_t> wPortOnline;  // Online port
  uint8_t abEnet[6];              // Ethernet MAC address
  uint8_t abOnline[20];           // Online identification
} XNADDR;

typedef struct {
  runtime::be<int32_t> status;
  runtime::be<uint32_t> cina;
  in_addr aina[8];
} XNDNS;

typedef struct {
  uint8_t flags;
  uint8_t reserved;
  runtime::be<uint16_t> probes_xmit;
  runtime::be<uint16_t> probes_recv;
  runtime::be<uint16_t> data_len;
  runtime::be<uint32_t> data_ptr;
  runtime::be<uint16_t> rtt_min_in_msecs;
  runtime::be<uint16_t> rtt_med_in_msecs;
  runtime::be<uint32_t> up_bits_per_sec;
  runtime::be<uint32_t> down_bits_per_sec;
} XNQOSINFO;

typedef struct {
  runtime::be<uint32_t> count;
  runtime::be<uint32_t> count_pending;
  XNQOSINFO info[1];
} XNQOS;

struct Xsockaddr_t {
  runtime::be<uint16_t> sa_family;
  char sa_data[14];
};

struct X_WSADATA {
  runtime::be<uint16_t> version;
  runtime::be<uint16_t> version_high;
  char description[256 + 1];
  char system_status[128 + 1];
  runtime::be<uint16_t> max_sockets;
  runtime::be<uint16_t> max_udpdg;
  runtime::be<uint32_t> vendor_info_ptr;
};

struct XWSABUF {
  runtime::be<uint32_t> len;
  runtime::be<uint32_t> buf_ptr;
};

struct XWSAOVERLAPPED {
  runtime::be<uint32_t> internal;
  runtime::be<uint32_t> internal_high;
  union {
    struct {
      runtime::be<uint32_t> low;
      runtime::be<uint32_t> high;
    } offset;  // must be named to avoid GCC error
    runtime::be<uint32_t> pointer;
  };
  runtime::be<uint32_t> event_handle;
};

void LoadSockaddr(const uint8_t* ptr, sockaddr* out_addr) {
  out_addr->sa_family = memory::load_and_swap<uint16_t>(ptr + 0);
  switch (out_addr->sa_family) {
    case AF_INET: {
      auto in_addr = reinterpret_cast<sockaddr_in*>(out_addr);
      in_addr->sin_port = memory::load_and_swap<uint16_t>(ptr + 2);
      // Maybe? Depends on type.
      in_addr->sin_addr.s_addr = *(uint32_t*)(ptr + 4);
      break;
    }
    default:
      assert_unhandled_case(out_addr->sa_family);
      break;
  }
}

void StoreSockaddr(const sockaddr& addr, uint8_t* ptr) {
  switch (addr.sa_family) {
    case AF_UNSPEC:
      std::memset(ptr, 0, sizeof(addr));
      break;
    case AF_INET: {
      auto& in_addr = reinterpret_cast<const sockaddr_in&>(addr);
      memory::store_and_swap<uint16_t>(ptr + 0, in_addr.sin_family);
      memory::store_and_swap<uint16_t>(ptr + 2, in_addr.sin_port);
      // Maybe? Depends on type.
      memory::store_and_swap<uint32_t>(ptr + 4, in_addr.sin_addr.s_addr);
      break;
    }
    default:
      assert_unhandled_case(addr.sa_family);
      break;
  }
}

// https://github.com/joolswills/mameox/blob/master/MAMEoX/Sources/xbox_Network.cpp#L136
struct XNetStartupParams {
  uint8_t cfgSizeOfStruct;
  uint8_t cfgFlags;
  uint8_t cfgSockMaxDgramSockets;
  uint8_t cfgSockMaxStreamSockets;
  uint8_t cfgSockDefaultRecvBufsizeInK;
  uint8_t cfgSockDefaultSendBufsizeInK;
  uint8_t cfgKeyRegMax;
  uint8_t cfgSecRegMax;
  uint8_t cfgQosDataLimitDiv4;
  uint8_t cfgQosProbeTimeoutInSeconds;
  uint8_t cfgQosProbeRetries;
  uint8_t cfgQosSrvMaxSimultaneousResponses;
  uint8_t cfgQosPairWaitTimeInSeconds;
};

XNetStartupParams xnet_startup_params = {0};

u32 NetDll_XNetStartup_entry(u32 caller, ppc_ptr_t<XNetStartupParams> params) {
  if (params) {
    assert_true(params->cfgSizeOfStruct == sizeof(XNetStartupParams));
    std::memcpy(&xnet_startup_params, params, sizeof(XNetStartupParams));
  }

  auto xam = RT_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");

  /*
  if (!xam->xnet()) {
    auto xnet = new XNet(RT_KERNEL_STATE());
    xnet->Initialize();

    xam->set_xnet(xnet);
  }
  */

  return 0;
}

// XNetStartupEx : XNetStartup avec la version de XDK de l'appelant ; dash.xex la prend dès que XamGetSystemVersion dépasse 2.0.10930
// (vide : NetDll_XNetGetTitleXnAddr jamais prêt, écran noir).
u32 NetDll_XNetStartupEx_entry(u32 caller, ppc_ptr_t<XNetStartupParams> params, u32 version) {
  return NetDll_XNetStartup_entry(caller, params);
}

// NetDll_UpnpSearchCreate(caller, type, a2..a6, &handle) : le handle (r10) reçoit 0 ; hors ligne le XAM recompilé répond 0x80074301 (mesuré 17/12,
// « Network (virtual NIC) ») : même valeur ici (dash.xex ne passe plus par cette entrée, XAM sert NetDll_Upnp*).
u32 NetDll_UpnpSearchCreate_entry(u32 caller, u32 type, u32 a2, u32 a3, u32 a4, u32 a5, u32 a6, mapped_u32 handle) {
  if (handle) {
    *handle = 0;
  }
  return 0x80074301;
}

// UPnP : aucun appareil (décodé 17/12 : count entrant = capacité ; r3 == 0 → this+16 = *count)
u32 NetDll_UpnpSearchGetDevices_entry(u32 caller, u32 handle, mapped_void buffer, mapped_u32 count) {
  if (count) {
    *count = 0;
  }
  return 0;
}

u32 NetDll_XNetCleanup_entry(u32 caller, mapped_void params) {
  auto xam = RT_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  // auto xnet = xam->xnet();
  // xam->set_xnet(nullptr);

  // TODO: Shut down and delete.
  // delete xnet;

  return 0;
}

u32 NetDll_XNetGetOpt_entry(u32 one, u32 option_id, mapped_void buffer_ptr,
                            mapped_u32 buffer_size) {
  assert_true(one == 1);
  switch (option_id) {
    case 1:
      if (*buffer_size < sizeof(XNetStartupParams)) {
        *buffer_size = sizeof(XNetStartupParams);
        return 0x2738;  // WSAEMSGSIZE
      }
      std::memcpy(buffer_ptr, &xnet_startup_params, sizeof(XNetStartupParams));
      return 0;
    default: {
      // Option non implémentée : WSAEINVAL, que l'appelant gère (Dashboard 13604 : option 11004 au démarrage). Un
      // avertissement par option.
      static std::mutex warned_mutex;
      static std::vector<uint32_t> warned;
      std::lock_guard lock(warned_mutex);
      if (std::find(warned.begin(), warned.end(), uint32_t(option_id)) == warned.end()) {
        warned.push_back(option_id);
        RTKRNL_WARN("NetDll_XNetGetOpt: option {} non implémentée (WSAEINVAL)", uint32_t(option_id));
      }
      return 0x2726;  // WSAEINVAL
    }
  }
}

u32 NetDll_XNetRandom_entry(u32 caller, mapped_void buffer_ptr, u32 length) {
  // For now, constant values.
  // This makes replicating things easier.
  std::memset(buffer_ptr, 0xBB, length);

  return 0;
}

u32 NetDll_WSAStartup_entry(u32 caller, u16 version, ppc_ptr_t<X_WSADATA> data_ptr) {
// TODO(benvanik): abstraction layer needed.
#if RT_PLATFORM_WIN32
  WSADATA wsaData;
  ZeroMemory(&wsaData, sizeof(WSADATA));
  int ret = WSAStartup(version, &wsaData);

  auto data_out = RT_KERNEL_MEMORY()->TranslateVirtual(data_ptr.guest_address());

  if (data_ptr) {
    data_ptr->version = wsaData.wVersion;
    data_ptr->version_high = wsaData.wHighVersion;
    std::memcpy(&data_ptr->description, wsaData.szDescription, 0x100);
    std::memcpy(&data_ptr->system_status, wsaData.szSystemStatus, 0x80);
    data_ptr->max_sockets = wsaData.iMaxSockets;
    data_ptr->max_udpdg = wsaData.iMaxUdpDg;

    // Some games (5841099F) want this value round-tripped - they'll compare if
    // it changes and bugcheck if it does.
    uint32_t vendor_ptr = memory::load_and_swap<uint32_t>(data_out + 0x190);
    memory::store_and_swap<uint32_t>(data_out + 0x190, vendor_ptr);
  }
#else
  int ret = 0;
  if (data_ptr) {
    // Guess these values!
    data_ptr->version = version;
    data_ptr->description[0] = '\0';
    data_ptr->system_status[0] = '\0';
    data_ptr->max_sockets = 100;
    data_ptr->max_udpdg = 1024;
  }
#endif

  // DEBUG
  /*
  auto xam = RT_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  if (!xam->xnet()) {
    auto xnet = new XNet(RT_KERNEL_STATE());
    xnet->Initialize();

    xam->set_xnet(xnet);
  }
  */

  return ret;
}

u32 NetDll_WSACleanup_entry(u32 caller) {
  // This does nothing. Xenia needs WSA running.
  return 0;
}

u32 NetDll_WSAGetLastError_entry() {
  return XThread::GetLastError();
}

u32 NetDll_WSARecvFrom_entry(u32 caller, u32 socket, ppc_ptr_t<XWSABUF> buffers_ptr,
                             u32 buffer_count, mapped_u32 num_bytes_recv, mapped_u32 flags_ptr,
                             ppc_ptr_t<XSOCKADDR_IN> from_addr,
                             ppc_ptr_t<XWSAOVERLAPPED> overlapped_ptr,
                             mapped_void completion_routine_ptr) {
  if (overlapped_ptr) {
    // auto evt = RT_KERNEL_OBJECTS()->LookupObject<XEvent>(
    //    overlapped_ptr->event_handle);

    // if (evt) {
    //  //evt->Set(0, false);
    //}
  }

  // we're not going to be receiving packets any time soon
  // return error so we don't wait on that - Cancerous
  return -1;
}

// If the socket is a VDP socket, buffer 0 is the game data length, and buffer 1
// is the unencrypted game data.
u32 NetDll_WSASendTo_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XWSABUF> buffers,
                           u32 num_buffers, mapped_u32 num_bytes_sent, u32 flags,
                           ppc_ptr_t<XSOCKADDR_IN> to_ptr, u32 to_len,
                           ppc_ptr_t<XWSAOVERLAPPED> overlapped, mapped_void completion_routine) {
  assert(!overlapped);
  assert(!completion_routine);

  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  // Our sockets implementation doesn't support multiple buffers, so we need
  // to combine the buffers the game has given us!
  std::vector<uint8_t> combined_buffer_mem;
  uint32_t combined_buffer_size = 0;
  uint32_t combined_buffer_offset = 0;
  for (uint32_t i = 0; i < num_buffers; i++) {
    combined_buffer_size += buffers[i].len;
    combined_buffer_mem.resize(combined_buffer_size);
    uint8_t* combined_buffer = combined_buffer_mem.data();

    std::memcpy(combined_buffer + combined_buffer_offset,
                RT_KERNEL_MEMORY()->TranslateVirtual(buffers[i].buf_ptr), buffers[i].len);
    combined_buffer_offset += buffers[i].len;
  }

  N_XSOCKADDR_IN native_to(to_ptr);
  socket->SendTo(combined_buffer_mem.data(), combined_buffer_size, flags, &native_to, to_len);

  // TODO: Instantly complete overlapped

  return 0;
}

u32 NetDll_WSAWaitForMultipleEvents_entry(u32 num_events, mapped_u32 events, u32 wait_all,
                                          u32 timeout, u32 alertable) {
  if (num_events > 64) {
    XThread::SetLastError(87);  // ERROR_INVALID_PARAMETER
    return ~0u;
  }

  uint64_t timeout_wait = (uint64_t)timeout;

  X_STATUS result = 0;
  do {
    result = xboxkrnl::xeNtWaitForMultipleObjectsEx(num_events, events, wait_all, 1, alertable,
                                                    timeout != -1 ? &timeout_wait : nullptr);
  } while (result == X_STATUS_ALERTED);

  if (XFAILED(result)) {
    uint32_t error = xboxkrnl::xeRtlNtStatusToDosError(result);
    XThread::SetLastError(error);
    return ~0u;
  }
  return 0;
}

u32 NetDll_WSACreateEvent_entry() {
  auto ev = object_ref<XEvent>(new XEvent(RT_KERNEL_STATE()));
  ev->Initialize(true, false);
  return ev->handle();
}

u32 NetDll_WSACloseEvent_entry(u32 event_handle) {
  X_STATUS result = RT_KERNEL_OBJECTS()->ReleaseHandle(event_handle);
  if (XFAILED(result)) {
    uint32_t error = xboxkrnl::xeRtlNtStatusToDosError(result);
    XThread::SetLastError(error);
    return 0;
  }
  return 1;
}

u32 NetDll_WSAResetEvent_entry(u32 event_handle) {
  X_STATUS result = xboxkrnl::xeNtClearEvent(event_handle);
  if (XFAILED(result)) {
    uint32_t error = xboxkrnl::xeRtlNtStatusToDosError(result);
    XThread::SetLastError(error);
    return 0;
  }
  return 1;
}

u32 NetDll_WSASetEvent_entry(u32 event_handle) {
  X_STATUS result = xboxkrnl::xeNtSetEvent(event_handle, nullptr);
  if (XFAILED(result)) {
    uint32_t error = xboxkrnl::xeRtlNtStatusToDosError(result);
    XThread::SetLastError(error);
    return 0;
  }
  return 1;
}

struct XnAddrStatus {
  // Address acquisition is not yet complete
  static const uint32_t XNET_GET_XNADDR_PENDING = 0x00000000;
  // XNet is uninitialized or no debugger found
  static const uint32_t XNET_GET_XNADDR_NONE = 0x00000001;
  // Host has ethernet address (no IP address)
  static const uint32_t XNET_GET_XNADDR_ETHERNET = 0x00000002;
  // Host has statically assigned IP address
  static const uint32_t XNET_GET_XNADDR_STATIC = 0x00000004;
  // Host has DHCP assigned IP address
  static const uint32_t XNET_GET_XNADDR_DHCP = 0x00000008;
  // Host has PPPoE assigned IP address
  static const uint32_t XNET_GET_XNADDR_PPPOE = 0x00000010;
  // Host has one or more gateways configured
  static const uint32_t XNET_GET_XNADDR_GATEWAY = 0x00000020;
  // Host has one or more DNS servers configured
  static const uint32_t XNET_GET_XNADDR_DNS = 0x00000040;
  // Host is currently connected to online service
  static const uint32_t XNET_GET_XNADDR_ONLINE = 0x00000080;
  // Network configuration requires troubleshooting
  static const uint32_t XNET_GET_XNADDR_TROUBLESHOOT = 0x00008000;
};

u32 NetDll_XNetGetTitleXnAddr_entry(u32 caller, ppc_ptr_t<XNADDR> addr_ptr) {
  // Just return a loopback address atm.
  addr_ptr->ina.s_addr = htonl(INADDR_LOOPBACK);
  addr_ptr->inaOnline.s_addr = 0;
  addr_ptr->wPortOnline = 0;

  // TODO(gibbed): A proper mac address.
  // RakNet's 360 version appears to depend on abEnet to create "random" 64-bit
  // numbers. A zero value will cause RakPeer::Startup to fail. This causes
  // 58411436 to crash on startup.
  // The 360-specific code is scrubbed from the RakNet repo, but there's still
  // traces of what it's doing which match the game code.
  // https://github.com/facebookarchive/RakNet/blob/master/Source/RakPeer.cpp#L382
  // https://github.com/facebookarchive/RakNet/blob/master/Source/RakPeer.cpp#L4527
  // https://github.com/facebookarchive/RakNet/blob/master/Source/RakPeer.cpp#L4467
  // "Mac address is a poor solution because you can't have multiple connections
  // from the same system"
  std::memset(addr_ptr->abEnet, 0xCC, 6);

  std::memset(addr_ptr->abOnline, 0, 20);

  return XnAddrStatus::XNET_GET_XNADDR_STATIC;
}

u32 NetDll_XNetGetDebugXnAddr_entry(u32 caller, ppc_ptr_t<XNADDR> addr_ptr) {
  addr_ptr.Zero();

  // XNET_GET_XNADDR_NONE causes caller to gracefully return.
  return XnAddrStatus::XNET_GET_XNADDR_NONE;
}

u32 NetDll_XNetXnAddrToMachineId_entry(u32 caller, ppc_ptr_t<XNADDR> addr_ptr, mapped_u32 id_ptr) {
  // Tell the caller we're not signed in to live (non-zero ret)
  return 1;
}

void NetDll_XNetInAddrToString_entry(u32 caller, u32 in_addr, mapped_string string_out,
                                     u32 string_size) {
  runtime::string::copy_truncating(string_out, "666.666.666.666", string_size);
}

// This converts a XNet address to an IN_ADDR. The IN_ADDR is used for
// subsequent socket calls (like a handle to a XNet address)
u32 NetDll_XNetXnAddrToInAddr_entry(u32 caller, ppc_ptr_t<XNADDR> xn_addr, mapped_void xid,
                                    mapped_void in_addr) {
  return 1;
}

// Does the reverse of the above.
// FIXME: Arguments may not be correct.
u32 NetDll_XNetInAddrToXnAddr_entry(u32 caller, mapped_void in_addr, ppc_ptr_t<XNADDR> xn_addr,
                                    mapped_void xid) {
  return 1;
}

// https://www.google.com/patents/WO2008112448A1?cl=en
// Reserves a port for use by system link
u32 NetDll_XNetSetSystemLinkPort_entry(u32 caller, u32 port) {
  return 1;
}

// https://github.com/ILOVEPIE/Cxbx-Reloaded/blob/master/src/CxbxKrnl/EmuXOnline.h#L39
struct XEthernetStatus {
  static const uint32_t XNET_ETHERNET_LINK_ACTIVE = 0x01;
  static const uint32_t XNET_ETHERNET_LINK_100MBPS = 0x02;
  static const uint32_t XNET_ETHERNET_LINK_10MBPS = 0x04;
  static const uint32_t XNET_ETHERNET_LINK_FULL_DUPLEX = 0x08;
  static const uint32_t XNET_ETHERNET_LINK_HALF_DUPLEX = 0x10;
};

u32 NetDll_XNetGetEthernetLinkStatus_entry(u32 caller) {
  return 0;
}

u32 NetDll_XNetDnsLookup_entry(u32 caller, mapped_string host, u32 event_handle, mapped_u32 pdns) {
  // TODO(gibbed): actually implement this
  if (pdns) {
    auto dns_guest = RT_KERNEL_MEMORY()->SystemHeapAlloc(sizeof(XNDNS));
    auto dns = RT_KERNEL_MEMORY()->TranslateVirtual<XNDNS*>(dns_guest);
    dns->status = 1;  // non-zero = error
    *pdns = dns_guest;
  }
  if (event_handle) {
    auto ev = RT_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
    assert_not_null(ev);
    ev->Set(0, false);
  }
  return 0;
}

u32 NetDll_XNetDnsRelease_entry(u32 caller, ppc_ptr_t<XNDNS> dns) {
  if (!dns) {
    return X_STATUS_INVALID_PARAMETER;
  }
  RT_KERNEL_MEMORY()->SystemHeapFree(dns.guest_address());
  return 0;
}

u32 NetDll_XNetQosServiceLookup_entry(u32 caller, u32 flags, u32 event_handle, mapped_u32 pqos) {
  // Set pqos as some games will try accessing it despite non-successful result
  if (pqos) {
    auto qos_guest = RT_KERNEL_MEMORY()->SystemHeapAlloc(sizeof(XNQOS));
    auto qos = RT_KERNEL_MEMORY()->TranslateVirtual<XNQOS*>(qos_guest);
    qos->count = qos->count_pending = 0;
    *pqos = qos_guest;
  }
  if (event_handle) {
    auto ev = RT_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
    assert_not_null(ev);
    ev->Set(0, false);
  }
  return 0;
}

u32 NetDll_XNetQosRelease_entry(u32 caller, ppc_ptr_t<XNQOS> qos) {
  if (!qos) {
    return X_STATUS_INVALID_PARAMETER;
  }
  RT_KERNEL_MEMORY()->SystemHeapFree(qos.guest_address());
  return 0;
}

u32 NetDll_XNetQosListen_entry(u32 caller, mapped_void id, mapped_void data, u32 data_size, u32 r7,
                               u32 flags) {
  return X_ERROR_FUNCTION_FAILED;
}

u32 NetDll_inet_addr_entry(mapped_string addr_ptr) {
  if (!addr_ptr) {
    return -1;
  }

  uint32_t addr = inet_addr(addr_ptr);
  // https://docs.microsoft.com/en-us/windows/win32/api/winsock2/nf-winsock2-inet_addr#return-value
  // Based on console research it seems like x360 uses old version of inet_addr
  // In case of empty string it return 0 instead of -1
  if (addr == -1 && !addr_ptr.value().length()) {
    return 0;
  }

  return runtime::byte_swap(addr);
}

u32 NetDll_socket_entry(u32 caller, u32 af, u32 type, u32 protocol) {
  auto socket = object_ref<XSocket>(new XSocket(RT_KERNEL_STATE()));
  X_STATUS result =
      socket->Initialize(XSocket::AddressFamily((uint32_t)af), XSocket::Type((uint32_t)type),
                         XSocket::Protocol((uint32_t)protocol));

  if (XFAILED(result)) {
    socket->ReleaseHandle();

    uint32_t error = xboxkrnl::xeRtlNtStatusToDosError(result);
    XThread::SetLastError(error);
    return -1;
  }

  return socket->handle();
}

u32 NetDll_closesocket_entry(u32 caller, u32 socket_handle) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  // TODO: Absolutely delete this object. It is no longer valid after calling
  // closesocket.
  socket->Close();
  socket->ReleaseHandle();
  return 0;
}

i32 NetDll_shutdown_entry(u32 caller, u32 socket_handle, i32 how) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  auto ret = socket->Shutdown(how);
  if (ret == -1) {
#if RT_PLATFORM_WIN32
    uint32_t error_code = WSAGetLastError();
    XThread::SetLastError(error_code);
#else
    XThread::SetLastError(0x0);
#endif
  }
  return ret;
}

u32 NetDll_setsockopt_entry(u32 caller, u32 socket_handle, u32 level, u32 optname,
                            mapped_void optval_ptr, u32 optlen) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  X_STATUS status = socket->SetOption(level, optname, optval_ptr, optlen);
  return XSUCCEEDED(status) ? 0 : -1;
}

u32 NetDll_ioctlsocket_entry(u32 caller, u32 socket_handle, u32 cmd, mapped_void arg_ptr) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  X_STATUS status = socket->IOControl(cmd, arg_ptr);
  if (XFAILED(status)) {
    XThread::SetLastError(xboxkrnl::xeRtlNtStatusToDosError(status));
    return -1;
  }

  // TODO
  return 0;
}

u32 NetDll_bind_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XSOCKADDR_IN> name, u32 namelen) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  N_XSOCKADDR_IN native_name(name);
  X_STATUS status = socket->Bind(&native_name, namelen);
  if (XFAILED(status)) {
    XThread::SetLastError(xboxkrnl::xeRtlNtStatusToDosError(status));
    return -1;
  }

  return 0;
}

u32 NetDll_connect_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XSOCKADDR> name, u32 namelen) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  N_XSOCKADDR native_name(name);
  X_STATUS status = socket->Connect(&native_name, namelen);
  if (XFAILED(status)) {
    XThread::SetLastError(xboxkrnl::xeRtlNtStatusToDosError(status));
    return -1;
  }

  return 0;
}

u32 NetDll_listen_entry(u32 caller, u32 socket_handle, i32 backlog) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  X_STATUS status = socket->Listen(backlog);
  if (XFAILED(status)) {
    XThread::SetLastError(xboxkrnl::xeRtlNtStatusToDosError(status));
    return -1;
  }

  return 0;
}

u32 NetDll_accept_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XSOCKADDR> addr_ptr,
                        mapped_u32 addrlen_ptr) {
  if (!addr_ptr) {
    // WSAEFAULT
    XThread::SetLastError(0x271E);
    return -1;
  }

  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  N_XSOCKADDR native_addr(addr_ptr);
  int native_len = *addrlen_ptr;
  auto new_socket = socket->Accept(&native_addr, &native_len);
  if (new_socket) {
    addr_ptr->address_family = native_addr.address_family;
    std::memcpy(addr_ptr->sa_data, native_addr.sa_data, *addrlen_ptr - 2);
    *addrlen_ptr = native_len;

    return new_socket->handle();
  } else {
    return -1;
  }
}

struct x_fd_set {
  runtime::be<uint32_t> fd_count;
  runtime::be<uint32_t> fd_array[64];
};

struct host_set {
  uint32_t count;
  object_ref<XSocket> sockets[64];

  void Load(const x_fd_set* guest_set) {
    assert_true(guest_set->fd_count < 64);
    this->count = guest_set->fd_count;
    for (uint32_t i = 0; i < this->count; ++i) {
      auto socket_handle = static_cast<X_HANDLE>(guest_set->fd_array[i]);
      if (socket_handle == -1) {
        this->count = i;
        break;
      }
      // Convert from Xenia -> native
      auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
      if (!socket) {
        this->count = i;
        break;
      }
      this->sockets[i] = socket;
    }
  }

  void Store(x_fd_set* guest_set) {
    guest_set->fd_count = 0;
    for (uint32_t i = 0; i < this->count; ++i) {
      auto socket = this->sockets[i];
      guest_set->fd_array[guest_set->fd_count++] = socket->handle();
    }
  }

  void Store(fd_set* native_set) {
    FD_ZERO(native_set);
    for (uint32_t i = 0; i < this->count; ++i) {
      FD_SET(this->sockets[i]->native_handle(), native_set);
    }
  }

  void UpdateFrom(fd_set* native_set) {
    uint32_t new_count = 0;
    for (uint32_t i = 0; i < this->count; ++i) {
      auto socket = this->sockets[i];
      if (FD_ISSET(socket->native_handle(), native_set)) {
        this->sockets[new_count++] = socket;
      }
    }
    this->count = new_count;
  }
};

i32 NetDll_select_entry(i32 caller, i32 nfds, ppc_ptr_t<x_fd_set> readfds,
                        ppc_ptr_t<x_fd_set> writefds, ppc_ptr_t<x_fd_set> exceptfds,
                        mapped_void timeout_ptr) {
  host_set host_readfds = {0};
  fd_set native_readfds = {0};
  if (readfds) {
    host_readfds.Load(readfds);
    host_readfds.Store(&native_readfds);
  }
  host_set host_writefds = {0};
  fd_set native_writefds = {0};
  if (writefds) {
    host_writefds.Load(writefds);
    host_writefds.Store(&native_writefds);
  }
  host_set host_exceptfds = {0};
  fd_set native_exceptfds = {0};
  if (exceptfds) {
    host_exceptfds.Load(exceptfds);
    host_exceptfds.Store(&native_exceptfds);
  }
  timeval* timeout_in = nullptr;
  timeval timeout;
  if (timeout_ptr) {
    timeout = {static_cast<int32_t>(timeout_ptr.as_array<int32_t>()[0]),
               static_cast<int32_t>(timeout_ptr.as_array<int32_t>()[1])};
    chrono::Clock::ScaleGuestDurationTimeval(reinterpret_cast<int32_t*>(&timeout.tv_sec),
                                             reinterpret_cast<int32_t*>(&timeout.tv_usec));
    timeout_in = &timeout;
  }
  int ret = select(nfds, readfds ? &native_readfds : nullptr, writefds ? &native_writefds : nullptr,
                   exceptfds ? &native_exceptfds : nullptr, timeout_in);
  if (readfds) {
    host_readfds.UpdateFrom(&native_readfds);
    host_readfds.Store(readfds);
  }
  if (writefds) {
    host_writefds.UpdateFrom(&native_writefds);
    host_writefds.Store(writefds);
  }
  if (exceptfds) {
    host_exceptfds.UpdateFrom(&native_exceptfds);
    host_exceptfds.Store(exceptfds);
  }

  // TODO(gibbed): modify ret to be what's actually copied to the guest fd_sets?
  return ret;
}

u32 NetDll_recv_entry(u32 caller, u32 socket_handle, mapped_void buf_ptr, u32 buf_len, u32 flags) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  return socket->Recv(buf_ptr, buf_len, flags);
}

u32 NetDll_recvfrom_entry(u32 caller, u32 socket_handle, mapped_void buf_ptr, u32 buf_len,
                          u32 flags, ppc_ptr_t<XSOCKADDR_IN> from_ptr, mapped_u32 fromlen_ptr) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  N_XSOCKADDR_IN native_from;
  if (from_ptr) {
    native_from = *from_ptr;
  }
  uint32_t native_fromlen = fromlen_ptr ? fromlen_ptr.value() : 0;
  int ret =
      socket->RecvFrom(buf_ptr, buf_len, flags, &native_from, fromlen_ptr ? &native_fromlen : 0);

  if (from_ptr) {
    from_ptr->sin_family = native_from.sin_family;
    from_ptr->sin_port = native_from.sin_port;
    from_ptr->sin_addr = native_from.sin_addr;
    std::memset(from_ptr->x_sin_zero, 0, sizeof(from_ptr->x_sin_zero));
  }
  if (fromlen_ptr) {
    *fromlen_ptr = native_fromlen;
  }

  if (ret == -1) {
// TODO: Better way of getting the error code
#if RT_PLATFORM_WIN32
    uint32_t error_code = WSAGetLastError();
    XThread::SetLastError(error_code);
#else
    XThread::SetLastError(0x0);
#endif
  }

  return ret;
}

u32 NetDll_send_entry(u32 caller, u32 socket_handle, mapped_void buf_ptr, u32 buf_len, u32 flags) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  return socket->Send(buf_ptr, buf_len, flags);
}

u32 NetDll_sendto_entry(u32 caller, u32 socket_handle, mapped_void buf_ptr, u32 buf_len, u32 flags,
                        ppc_ptr_t<XSOCKADDR_IN> to_ptr, u32 to_len) {
  auto socket = RT_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  N_XSOCKADDR_IN native_to(to_ptr);
  return socket->SendTo(buf_ptr, buf_len, flags, &native_to, to_len);
}

u32 NetDll___WSAFDIsSet_entry(u32 socket_handle, ppc_ptr_t<x_fd_set> fd_set) {
  const uint8_t max_fd_count = std::min((uint32_t)fd_set->fd_count, uint32_t(64));
  for (uint8_t i = 0; i < max_fd_count; i++) {
    if (fd_set->fd_array[i] == socket_handle) {
      return 1;
    }
  }
  return 0;
}

void NetDll_WSASetLastError_entry(u32 error_code) {
  XThread::SetLastError(error_code);
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__NetDll_XNetStartup, runtime::kernel::xam::NetDll_XNetStartup_entry)
RT_EXPORT(__imp__NetDll_XNetStartupEx, runtime::kernel::xam::NetDll_XNetStartupEx_entry)
RT_EXPORT(__imp__NetDll_XNetCleanup, runtime::kernel::xam::NetDll_XNetCleanup_entry)
RT_EXPORT(__imp__NetDll_XNetGetOpt, runtime::kernel::xam::NetDll_XNetGetOpt_entry)
RT_EXPORT(__imp__NetDll_XNetRandom, runtime::kernel::xam::NetDll_XNetRandom_entry)
RT_EXPORT(__imp__NetDll_WSAStartup, runtime::kernel::xam::NetDll_WSAStartup_entry)
RT_EXPORT(__imp__NetDll_WSACleanup, runtime::kernel::xam::NetDll_WSACleanup_entry)
RT_EXPORT(__imp__NetDll_WSAGetLastError, runtime::kernel::xam::NetDll_WSAGetLastError_entry)
RT_EXPORT(__imp__NetDll_WSARecvFrom, runtime::kernel::xam::NetDll_WSARecvFrom_entry)
RT_EXPORT(__imp__NetDll_WSASendTo, runtime::kernel::xam::NetDll_WSASendTo_entry)
RT_EXPORT(__imp__NetDll_WSAWaitForMultipleEvents,
           runtime::kernel::xam::NetDll_WSAWaitForMultipleEvents_entry)
RT_EXPORT(__imp__NetDll_WSACreateEvent, runtime::kernel::xam::NetDll_WSACreateEvent_entry)
RT_EXPORT(__imp__NetDll_WSACloseEvent, runtime::kernel::xam::NetDll_WSACloseEvent_entry)
RT_EXPORT(__imp__NetDll_WSAResetEvent, runtime::kernel::xam::NetDll_WSAResetEvent_entry)
RT_EXPORT(__imp__NetDll_WSASetEvent, runtime::kernel::xam::NetDll_WSASetEvent_entry)
RT_EXPORT(__imp__NetDll_XNetGetTitleXnAddr, runtime::kernel::xam::NetDll_XNetGetTitleXnAddr_entry)
RT_EXPORT(__imp__NetDll_XNetGetDebugXnAddr, runtime::kernel::xam::NetDll_XNetGetDebugXnAddr_entry)
RT_EXPORT(__imp__NetDll_XNetXnAddrToMachineId,
           runtime::kernel::xam::NetDll_XNetXnAddrToMachineId_entry)
RT_EXPORT(__imp__NetDll_XNetInAddrToString, runtime::kernel::xam::NetDll_XNetInAddrToString_entry)
RT_EXPORT(__imp__NetDll_XNetXnAddrToInAddr, runtime::kernel::xam::NetDll_XNetXnAddrToInAddr_entry)
RT_EXPORT(__imp__NetDll_XNetInAddrToXnAddr, runtime::kernel::xam::NetDll_XNetInAddrToXnAddr_entry)
RT_EXPORT(__imp__NetDll_XNetSetSystemLinkPort,
           runtime::kernel::xam::NetDll_XNetSetSystemLinkPort_entry)
RT_EXPORT(__imp__NetDll_XNetGetEthernetLinkStatus,
           runtime::kernel::xam::NetDll_XNetGetEthernetLinkStatus_entry)
RT_EXPORT(__imp__NetDll_XNetDnsLookup, runtime::kernel::xam::NetDll_XNetDnsLookup_entry)
RT_EXPORT(__imp__NetDll_XNetDnsRelease, runtime::kernel::xam::NetDll_XNetDnsRelease_entry)
RT_EXPORT(__imp__NetDll_XNetQosServiceLookup, runtime::kernel::xam::NetDll_XNetQosServiceLookup_entry)
RT_EXPORT(__imp__NetDll_XNetQosRelease, runtime::kernel::xam::NetDll_XNetQosRelease_entry)
RT_EXPORT(__imp__NetDll_XNetQosListen, runtime::kernel::xam::NetDll_XNetQosListen_entry)
RT_EXPORT(__imp__NetDll_inet_addr, runtime::kernel::xam::NetDll_inet_addr_entry)
RT_EXPORT(__imp__NetDll_socket, runtime::kernel::xam::NetDll_socket_entry)
RT_EXPORT(__imp__NetDll_closesocket, runtime::kernel::xam::NetDll_closesocket_entry)
RT_EXPORT(__imp__NetDll_shutdown, runtime::kernel::xam::NetDll_shutdown_entry)
RT_EXPORT(__imp__NetDll_setsockopt, runtime::kernel::xam::NetDll_setsockopt_entry)
RT_EXPORT(__imp__NetDll_ioctlsocket, runtime::kernel::xam::NetDll_ioctlsocket_entry)
RT_EXPORT(__imp__NetDll_bind, runtime::kernel::xam::NetDll_bind_entry)
RT_EXPORT(__imp__NetDll_connect, runtime::kernel::xam::NetDll_connect_entry)
RT_EXPORT(__imp__NetDll_listen, runtime::kernel::xam::NetDll_listen_entry)
RT_EXPORT(__imp__NetDll_accept, runtime::kernel::xam::NetDll_accept_entry)
RT_EXPORT(__imp__NetDll_select, runtime::kernel::xam::NetDll_select_entry)
RT_EXPORT(__imp__NetDll_recv, runtime::kernel::xam::NetDll_recv_entry)
RT_EXPORT(__imp__NetDll_recvfrom, runtime::kernel::xam::NetDll_recvfrom_entry)
RT_EXPORT(__imp__NetDll_send, runtime::kernel::xam::NetDll_send_entry)
RT_EXPORT(__imp__NetDll_sendto, runtime::kernel::xam::NetDll_sendto_entry)
RT_EXPORT(__imp__NetDll___WSAFDIsSet, runtime::kernel::xam::NetDll___WSAFDIsSet_entry)
RT_EXPORT(__imp__NetDll_WSASetLastError, runtime::kernel::xam::NetDll_WSASetLastError_entry)

RT_EXPORT_STUB(__imp__NetDll_UpnpActionCalculateWorkBufferSize);
RT_EXPORT_STUB(__imp__NetDll_UpnpActionCreate);
RT_EXPORT_STUB(__imp__NetDll_UpnpActionGetResults);
RT_EXPORT_NOEFFECT(__imp__NetDll_UpnpCleanup, 0);
RT_EXPORT_STUB(__imp__NetDll_UpnpCloseHandle);
RT_EXPORT_STUB(__imp__NetDll_UpnpDescribeCreate);
RT_EXPORT_STUB(__imp__NetDll_UpnpDescribeGetResults);
RT_EXPORT_NOEFFECT(__imp__NetDll_UpnpDoWork, 0);
RT_EXPORT_STUB(__imp__NetDll_UpnpEventCreate);
RT_EXPORT_STUB(__imp__NetDll_UpnpEventGetCurrentState);
RT_EXPORT_STUB(__imp__NetDll_UpnpEventUnsubscribe);
RT_EXPORT(__imp__NetDll_UpnpSearchCreate, runtime::kernel::xam::NetDll_UpnpSearchCreate_entry)
RT_EXPORT(__imp__NetDll_UpnpSearchGetDevices, runtime::kernel::xam::NetDll_UpnpSearchGetDevices_entry)
RT_EXPORT_NOEFFECT(__imp__NetDll_UpnpStartup, 0);
RT_EXPORT_STUB(__imp__NetDll_WSACancelOverlappedIO);
RT_EXPORT_STUB(__imp__NetDll_WSAEventSelect);
RT_EXPORT_STUB(__imp__NetDll_WSAGetOverlappedResult);
RT_EXPORT_STUB(__imp__NetDll_WSARecv);
RT_EXPORT_STUB(__imp__NetDll_WSASend);
RT_EXPORT_STUB(__imp__NetDll_WSAStartupEx);
RT_EXPORT_STUB(__imp__NetDll_XHttpCloseHandle);
RT_EXPORT_STUB(__imp__NetDll_XHttpConnect);
RT_EXPORT_STUB(__imp__NetDll_XHttpCrackUrl);
RT_EXPORT_STUB(__imp__NetDll_XHttpCrackUrlW);
RT_EXPORT_STUB(__imp__NetDll_XHttpCreateUrl);
RT_EXPORT_STUB(__imp__NetDll_XHttpCreateUrlW);
RT_EXPORT_STUB(__imp__NetDll_XHttpDoWork);
RT_EXPORT_STUB(__imp__NetDll_XHttpGetPerfCounters);
RT_EXPORT_STUB(__imp__NetDll_XHttpOpen);
RT_EXPORT_STUB(__imp__NetDll_XHttpOpenRequest);
RT_EXPORT_STUB(__imp__NetDll_XHttpOpenRequestUsingMemory);
RT_EXPORT_STUB(__imp__NetDll_XHttpQueryAuthSchemes);
RT_EXPORT_STUB(__imp__NetDll_XHttpQueryHeaders);
RT_EXPORT_STUB(__imp__NetDll_XHttpQueryOption);
RT_EXPORT_STUB(__imp__NetDll_XHttpReadData);
RT_EXPORT_STUB(__imp__NetDll_XHttpReceiveResponse);
RT_EXPORT_STUB(__imp__NetDll_XHttpResetPerfCounters);
RT_EXPORT_STUB(__imp__NetDll_XHttpSendRequest);
RT_EXPORT_STUB(__imp__NetDll_XHttpSetCredentials);
RT_EXPORT_STUB(__imp__NetDll_XHttpSetOption);
RT_EXPORT_STUB(__imp__NetDll_XHttpSetStatusCallback);
RT_EXPORT_STUB(__imp__NetDll_XHttpShutdown);
RT_EXPORT_STUB(__imp__NetDll_XHttpStartup);
RT_EXPORT_STUB(__imp__NetDll_XHttpWriteData);
RT_EXPORT_STUB(__imp__NetDll_XNetConnect);
RT_EXPORT_STUB(__imp__NetDll_XNetCreateKey);
RT_EXPORT_STUB(__imp__NetDll_XNetDnsReverseLookup);
RT_EXPORT_STUB(__imp__NetDll_XNetDnsReverseRelease);
RT_EXPORT_STUB(__imp__NetDll_XNetGetBroadcastVersionStatus);
RT_EXPORT_STUB(__imp__NetDll_XNetGetConnectStatus);
RT_EXPORT_STUB(__imp__NetDll_XNetGetSystemLinkPort);
RT_EXPORT_STUB(__imp__NetDll_XNetGetXnAddrPlatform);
RT_EXPORT_STUB(__imp__NetDll_XNetInAddrToServer);
RT_EXPORT_STUB(__imp__NetDll_XNetQosGetListenStats);
RT_EXPORT_STUB(__imp__NetDll_XNetQosLookup);
RT_EXPORT_STUB(__imp__NetDll_XNetRegisterKey);
RT_EXPORT_STUB(__imp__NetDll_XNetReplaceKey);
RT_EXPORT_STUB(__imp__NetDll_XNetServerToInAddr);
RT_EXPORT_STUB(__imp__NetDll_XNetSetOpt);
RT_EXPORT_STUB(__imp__NetDll_XNetTsAddrToInAddr);
RT_EXPORT_STUB(__imp__NetDll_XNetUnregisterInAddr);
RT_EXPORT_STUB(__imp__NetDll_XNetUnregisterKey);
RT_EXPORT_STUB(__imp__NetDll_XmlDownloadContinue);
RT_EXPORT_STUB(__imp__NetDll_XmlDownloadGetParseTime);
RT_EXPORT_STUB(__imp__NetDll_XmlDownloadGetReceivedDataSize);
RT_EXPORT_STUB(__imp__NetDll_XmlDownloadStart);
RT_EXPORT_STUB(__imp__NetDll_XmlDownloadStop);
RT_EXPORT_STUB(__imp__NetDll_XnpCapture);
RT_EXPORT_STUB(__imp__NetDll_XnpConfig);
RT_EXPORT_STUB(__imp__NetDll_XnpConfigUPnP);
RT_EXPORT_STUB(__imp__NetDll_XnpConfigUPnPPortAndExternalAddr);
RT_EXPORT_STUB(__imp__NetDll_XnpEthernetInterceptRecv);
RT_EXPORT_STUB(__imp__NetDll_XnpEthernetInterceptSetCallbacks);
RT_EXPORT_STUB(__imp__NetDll_XnpEthernetInterceptSetExtendedReceiveCallback);
RT_EXPORT_STUB(__imp__NetDll_XnpEthernetInterceptXmit);
RT_EXPORT_STUB(__imp__NetDll_XnpEthernetInterceptXmitAsIp);
RT_EXPORT_STUB(__imp__NetDll_XnpGetActiveSocketList);
RT_EXPORT_STUB(__imp__NetDll_XnpGetConfigStatus);
RT_EXPORT_STUB(__imp__NetDll_XnpGetKeyList);
RT_EXPORT_STUB(__imp__NetDll_XnpGetQosLookupList);
RT_EXPORT_STUB(__imp__NetDll_XnpGetSecAssocList);
RT_EXPORT_STUB(__imp__NetDll_XnpGetVlanXboxName);
RT_EXPORT_STUB(__imp__NetDll_XnpLoadConfigParams);
RT_EXPORT_STUB(__imp__NetDll_XnpLoadMachineAccount);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonClearChallenge);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonClearQEvent);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonGetChallenge);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonGetQFlags);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonGetQVals);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonGetStatus);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonSetChallengeResponse);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonSetPState);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonSetQEvent);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonSetQFlags);
RT_EXPORT_STUB(__imp__NetDll_XnpLogonSetQVals);
RT_EXPORT_STUB(__imp__NetDll_XnpNoteSystemTime);
RT_EXPORT_STUB(__imp__NetDll_XnpPersistTitleState);
RT_EXPORT_STUB(__imp__NetDll_XnpQosHistoryGetAggregateMeasurement);
RT_EXPORT_STUB(__imp__NetDll_XnpQosHistoryGetEntries);
RT_EXPORT_STUB(__imp__NetDll_XnpQosHistoryLoad);
RT_EXPORT_STUB(__imp__NetDll_XnpQosHistorySaveMeasurements);
RT_EXPORT_STUB(__imp__NetDll_XnpRegisterKeyForCallerType);
RT_EXPORT_STUB(__imp__NetDll_XnpReplaceKeyForCallerType);
RT_EXPORT_STUB(__imp__NetDll_XnpSaveConfigParams);
RT_EXPORT_STUB(__imp__NetDll_XnpSaveMachineAccount);
RT_EXPORT_STUB(__imp__NetDll_XnpSetVlanXboxName);
RT_EXPORT_STUB(__imp__NetDll_XnpToolIpProxyInject);
RT_EXPORT_STUB(__imp__NetDll_XnpToolSetCallbacks);
RT_EXPORT_STUB(__imp__NetDll_XnpUnregisterKeyForCallerType);
RT_EXPORT_STUB(__imp__NetDll_XnpUpdateConfigParams);
RT_EXPORT_STUB(__imp__NetDll_getpeername);
RT_EXPORT_STUB(__imp__NetDll_getsockname);
RT_EXPORT_STUB(__imp__NetDll_getsockopt);
