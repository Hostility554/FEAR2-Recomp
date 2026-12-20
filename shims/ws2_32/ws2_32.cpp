// Winsock (ordinals). The game only uses sockets for the online (Quazal) and
// update services, which no longer exist, so the network reports itself down.
// Byte-order helpers and address parsing are real.
#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
// Real winerror.h/winsock2.h macros of the same names as shim.h's own Win32
// constant enum and this file's local socket-error constants below --
// undefine them here so both parse as ordinary identifiers, not macro
// expansions. Only ws2_32.cpp pulls in these headers, so this is local to it.
#undef ERROR_SUCCESS
#undef ERROR_FILE_NOT_FOUND
#undef ERROR_PATH_NOT_FOUND
#undef ERROR_ACCESS_DENIED
#undef ERROR_INVALID_HANDLE
#undef ERROR_NOT_ENOUGH_MEMORY
#undef ERROR_NO_MORE_FILES
#undef ERROR_HANDLE_EOF
#undef ERROR_NOT_SUPPORTED
#undef ERROR_FILE_EXISTS
#undef ERROR_INVALID_PARAMETER
#undef ERROR_INSUFFICIENT_BUFFER
#undef ERROR_MOD_NOT_FOUND
#undef ERROR_PROC_NOT_FOUND
#undef ERROR_ALREADY_EXISTS
#undef ERROR_ENVVAR_NOT_FOUND
#undef ERROR_MORE_DATA
#undef ERROR_NO_MORE_ITEMS
#undef ERROR_IO_PENDING
#undef ERROR_CANCELLED
#undef ERROR_CALL_NOT_IMPLEMENTED
#undef SOCKET_ERROR
#undef WSAENETDOWN
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#endif

#include "../shim.h"

using namespace shim;

namespace {
constexpr uint32_t SOCKET_ERROR = 0xFFFFFFFF, WSAENETDOWN = 10050;
thread_local uint32_t t_wsa_error = 0;
uint32_t net_down() {
    t_wsa_error = WSAENETDOWN;
    return SOCKET_ERROR;
}
}  // namespace

STDCALL_ORD(ws2_32, 115, 2) {  // WSAStartup(version, *WSADATA)
    if (!a[1]) return 10014; // WSAEFAULT
    {
        std::memset(rt::host_ptr(a[1]), 0, 400);
        wr16(a[1], uint16_t(a[0])); // FEAR2 requests Winsock 1.1
        wr16(a[1] + 2, 0x0202);
        copy_out(a[1] + 4, 257, "WinSock 2.0");
    }
    return 0;
}
STDCALL_ORD(ws2_32, 116, 0) { return 0; }                 // WSACleanup
STDCALL_ORD(ws2_32, 111, 0) { return t_wsa_error; }       // WSAGetLastError
STDCALL_ORD(ws2_32, 112, 1) {                             // WSASetLastError
    t_wsa_error = a[0];
    return 0;
}
STDCALL_ORD(ws2_32, 23, 3) { return net_down(); }         // socket
STDCALL_ORD(ws2_32, 3, 1) { return 0; }                   // closesocket
STDCALL_ORD(ws2_32, 1, 3) { return net_down(); }          // accept
STDCALL_ORD(ws2_32, 2, 3) { return net_down(); }          // bind
STDCALL_ORD(ws2_32, 4, 3) { return net_down(); }          // connect
STDCALL_ORD(ws2_32, 5, 3) { return net_down(); }          // getpeername
STDCALL_ORD(ws2_32, 6, 3) { return net_down(); }          // getsockname
STDCALL_ORD(ws2_32, 7, 5) { return net_down(); }          // getsockopt
STDCALL_ORD(ws2_32, 12, 3) { return net_down(); }         // ioctlsocket
STDCALL_ORD(ws2_32, 13, 2) { return net_down(); }         // listen
STDCALL_ORD(ws2_32, 16, 4) { return net_down(); }         // recv
STDCALL_ORD(ws2_32, 17, 6) { return net_down(); }         // recvfrom
STDCALL_ORD(ws2_32, 18, 5) { return 0; }                  // select: nothing ready
STDCALL_ORD(ws2_32, 19, 4) { return net_down(); }         // send
STDCALL_ORD(ws2_32, 20, 6) { return net_down(); }         // sendto
STDCALL_ORD(ws2_32, 21, 5) { return net_down(); }         // setsockopt
STDCALL_ORD(ws2_32, 22, 2) { return net_down(); }         // shutdown
STDCALL_ORD(ws2_32, 151, 2) { return 0; }                 // __WSAFDIsSet
STDCALL_ORD(ws2_32, 8, 1) { return __builtin_bswap32(a[0]); }                    // htonl
STDCALL_ORD(ws2_32, 14, 1) { return __builtin_bswap32(a[0]); }                   // ntohl
STDCALL_ORD(ws2_32, 9, 1) { return __builtin_bswap16(uint16_t(a[0])); }          // htons
STDCALL_ORD(ws2_32, 15, 1) { return __builtin_bswap16(uint16_t(a[0])); }         // ntohs
STDCALL_ORD(ws2_32, 10, 1) {                                                      // inet_addr
    in_addr x{};
    return a[0] && inet_pton(AF_INET, a.str(0), &x) == 1 ? x.s_addr : 0xFFFFFFFF;
}
STDCALL_ORD(ws2_32, 11, 1) {  // inet_ntoa (returns a per-thread static buffer)
    static thread_local uint32_t buf = 0;
    if (!buf) buf = rt::heap_alloc(16);
    in_addr x{};
    x.s_addr = a[0];
    char s[INET_ADDRSTRLEN];
    if (!buf || !inet_ntop(AF_INET, &x, s, sizeof s)) return 0;
    copy_out(buf, 16, s);
    return buf;
}
STDCALL_ORD(ws2_32, 51, 3) {  // gethostbyaddr
    t_wsa_error = 11001;
    return 0;
}
STDCALL_ORD(ws2_32, 52, 1) {  // gethostbyname
    t_wsa_error = 11001;  // WSAHOST_NOT_FOUND
    return 0;
}
STDCALL_ORD(ws2_32, 57, 2) {  // gethostname
    copy_out(a[0], a[1], "fear2pc");
    return 0;
}

STDCALL_ORD(ws2_32, 101, 4) { return net_down(); } // WSAAsyncSelect

// Both DLL names use the same socket ordinals here. Forward to the
// implementation, leaving exactly one stdcall wrapper to pop the arguments.
// 00488766 passes only a string to #10. 004A4331 pushes four args for #101.
// 0060ABEC and 00491C5E reserve a 400-byte WSADATA and request version 1.1.
STDCALL_ORD(wsock32, 115, 2) { return imp_ws2_32_ord115_impl(c, a); }
STDCALL_ORD(wsock32, 116, 0) { return imp_ws2_32_ord116_impl(c, a); }
STDCALL_ORD(wsock32, 111, 0) { return imp_ws2_32_ord111_impl(c, a); }
STDCALL_ORD(wsock32, 112, 1) { return imp_ws2_32_ord112_impl(c, a); }
STDCALL_ORD(wsock32, 23, 3) { return imp_ws2_32_ord23_impl(c, a); }
STDCALL_ORD(wsock32, 3, 1) { return imp_ws2_32_ord3_impl(c, a); }
STDCALL_ORD(wsock32, 1, 3) { return imp_ws2_32_ord1_impl(c, a); }
STDCALL_ORD(wsock32, 2, 3) { return imp_ws2_32_ord2_impl(c, a); }
STDCALL_ORD(wsock32, 4, 3) { return imp_ws2_32_ord4_impl(c, a); }
STDCALL_ORD(wsock32, 5, 3) { return imp_ws2_32_ord5_impl(c, a); }
STDCALL_ORD(wsock32, 6, 3) { return imp_ws2_32_ord6_impl(c, a); }
STDCALL_ORD(wsock32, 7, 5) { return imp_ws2_32_ord7_impl(c, a); }
STDCALL_ORD(wsock32, 12, 3) { return imp_ws2_32_ord12_impl(c, a); }
STDCALL_ORD(wsock32, 13, 2) { return imp_ws2_32_ord13_impl(c, a); }
STDCALL_ORD(wsock32, 16, 4) { return imp_ws2_32_ord16_impl(c, a); }
STDCALL_ORD(wsock32, 17, 6) { return imp_ws2_32_ord17_impl(c, a); }
STDCALL_ORD(wsock32, 18, 5) { return imp_ws2_32_ord18_impl(c, a); }
STDCALL_ORD(wsock32, 19, 4) { return imp_ws2_32_ord19_impl(c, a); }
STDCALL_ORD(wsock32, 20, 6) { return imp_ws2_32_ord20_impl(c, a); }
STDCALL_ORD(wsock32, 21, 5) { return imp_ws2_32_ord21_impl(c, a); }
STDCALL_ORD(wsock32, 22, 2) { return imp_ws2_32_ord22_impl(c, a); }
STDCALL_ORD(wsock32, 151, 2) { return imp_ws2_32_ord151_impl(c, a); }
STDCALL_ORD(wsock32, 8, 1) { return imp_ws2_32_ord8_impl(c, a); }
STDCALL_ORD(wsock32, 14, 1) { return imp_ws2_32_ord14_impl(c, a); }
STDCALL_ORD(wsock32, 9, 1) { return imp_ws2_32_ord9_impl(c, a); }
STDCALL_ORD(wsock32, 15, 1) { return imp_ws2_32_ord15_impl(c, a); }
STDCALL_ORD(wsock32, 10, 1) { return imp_ws2_32_ord10_impl(c, a); }
STDCALL_ORD(wsock32, 11, 1) { return imp_ws2_32_ord11_impl(c, a); }
STDCALL_ORD(wsock32, 51, 3) { return imp_ws2_32_ord51_impl(c, a); }
STDCALL_ORD(wsock32, 52, 1) { return imp_ws2_32_ord52_impl(c, a); }
STDCALL_ORD(wsock32, 57, 2) { return imp_ws2_32_ord57_impl(c, a); }
STDCALL_ORD(wsock32, 101, 4) { return imp_ws2_32_ord101_impl(c, a); }
