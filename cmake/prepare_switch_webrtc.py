"""Adapt the pinned WebRTC dependency to devkitPro's Switch SDK."""

import argparse
from pathlib import Path
import subprocess


def change(root, filename, replacements):
    path = root / filename
    original = path.read_text(encoding="utf-8")
    text = original
    for before, after in replacements:
        if after in text:
            continue
        if text.count(before) != 1:
            raise SystemExit(f"Unexpected upstream source in {filename}")
        text = text.replace(before, after)
    if text != original:
        path.write_text(text, encoding="utf-8", newline="\n")


def prepare(root):
    pinned = "6b1e2e620f1e37f0eafeee702eaea0043cb305fd"
    head = subprocess.check_output(["git", "-C", str(root), "rev-parse", "HEAD"], text=True).strip()
    if head != pinned:
        raise SystemExit("Use libdatachannel v0.24.6 and its pinned submodules")

    change(root, "src/impl/certificate.cpp", [
        ('namespace rtc::impl {', '#if USE_MBEDTLS && defined(__SWITCH__)\n#include <mbedtls/sha1.h>\n'
         '#define mbedtls_sha1 mbedtls_sha1_ret\n'
         '#define mbedtls_sha256 mbedtls_sha256_ret\n#define mbedtls_sha512 mbedtls_sha512_ret\n'
         '#define mbedtls_pk_parse_key(context, key, length, password, passwordLength, rng, rngContext) \\\n'
         '    mbedtls_pk_parse_key(context, key, length, password, passwordLength)\n'
         '#define mbedtls_pk_parse_keyfile(context, file, password, rng, rngContext) \\\n'
         '    mbedtls_pk_parse_keyfile(context, file, password)\n#endif\n\nnamespace rtc::impl {'),
    ])
    change(root, "src/impl/dtlstransport.hpp", [
        ("\tstatic void ExportKeysCallback(", "#if RTC_ENABLE_MEDIA\n\tstatic void ExportKeysCallback("),
        ("\t                               mbedtls_tls_prf_types tls_prf_type);",
         "\t                               mbedtls_tls_prf_types tls_prf_type);\n#endif"),
    ])
    change(root, "src/impl/dtlstransport.cpp", [
        ("const mbedtls_ssl_srtp_profile srtpSupportedProtectionProfiles[]",
         "#if defined(MBEDTLS_SSL_DTLS_SRTP)\nconst mbedtls_ssl_srtp_profile srtpSupportedProtectionProfiles[]"),
        ("    MBEDTLS_TLS_SRTP_UNSET,\n};", "    MBEDTLS_TLS_SRTP_UNSET,\n};\n#endif"),
        ("\t\tmbedtls_ssl_conf_dtls_srtp_protection_profiles(&mConf, srtpSupportedProtectionProfiles);",
         "#if defined(MBEDTLS_SSL_DTLS_SRTP)\n\t\tmbedtls::check(mbedtls_ssl_conf_dtls_srtp_protection_profiles("
         "&mConf, srtpSupportedProtectionProfiles));\n#endif"),
        ("\t\tmbedtls_ssl_set_export_keys_cb(&mSsl, DtlsTransport::ExportKeysCallback, this);",
         "#if RTC_ENABLE_MEDIA\n\t\tmbedtls_ssl_set_export_keys_cb(&mSsl, DtlsTransport::ExportKeysCallback, this);\n#endif"),
        ("void DtlsTransport::ExportKeysCallback(", "#if RTC_ENABLE_MEDIA\nvoid DtlsTransport::ExportKeysCallback("),
        ("\tdtlsTransport->mTlsProfile = tls_prf_type;\n}",
         "\tdtlsTransport->mTlsProfile = tls_prf_type;\n}\n#endif"),
        ("\t\t\t\t\t\tmbedtls_ssl_set_mtu(&mSsl, static_cast<unsigned int>(bufferSize + 1));",
         "\t\t\t\t\t\tif (!mbedtls_ssl_get_peer_cert(&mSsl))\n"
         "\t\t\t\t\t\t\tthrow std::runtime_error(\"Missing DTLS peer certificate\");\n"
         "\t\t\t\t\t\tmbedtls_ssl_set_mtu(&mSsl, static_cast<unsigned int>(bufferSize + 1));"),
    ])
    change(root, "src/impl/icetransport.cpp", [
        ("\tjconfig.user_ptr = this;\n\n\tif (config.enableIceUdpMux) {", "\tjconfig.user_ptr = this;\n\n"
         "#ifdef __SWITCH__\n\tjconfig.concurrency_mode = JUICE_CONCURRENCY_MODE_THREAD;\n"
         "#else\n\tif (config.enableIceUdpMux) {"),
        ("\t\tjconfig.concurrency_mode = JUICE_CONCURRENCY_MODE_POLL;\n\t}",
         "\t\tjconfig.concurrency_mode = JUICE_CONCURRENCY_MODE_POLL;\n\t}\n#endif"),
    ])
    change(root, "src/impl/sctptransport.cpp", [
        ("#include <algorithm>", "#ifdef __SWITCH__\n#include <arpa/inet.h>\n#endif\n\n#include <algorithm>"),
    ])
    change(root, "src/impl/threadpool.hpp", [
        ("\tauto task = std::make_shared<std::packaged_task<R()>>", "#ifdef __SWITCH__\n"
         "\t// Run the job before resolving the future so libstdc++ does not nest its once mutex.\n"
         "\tauto task = std::make_shared<std::promise<R>>();\n"
         "\tauto result = task->get_future();\n"
         "\tmTasks.push({time, [task = std::move(task), bound = std::move(bound)]() mutable {\n"
         "\t\ttry {\n\t\t\tif constexpr (std::is_void_v<R>) {\n"
         "\t\t\t\tbound();\n\t\t\t\ttask->set_value();\n\t\t\t} else {\n"
         "\t\t\t\ttask->set_value(bound());\n\t\t\t}\n"
         "\t\t} catch (...) {\n\t\t\ttask->set_exception(std::current_exception());\n\t\t}\n\t}});\n"
         "#else\n\tauto task = std::make_shared<std::packaged_task<R()>>"),
        ("\tmTasks.push({time, [task = std::move(task)]() { return (*task)(); }});",
         "\tmTasks.push({time, [task = std::move(task)]() { return (*task)(); }});\n#endif"),
    ])
    change(root, "src/impl/utils.hpp", [
        ('#include "common.hpp"', '#include "common.hpp"\n\n#ifdef __SWITCH__\nextern "C" {\n'
         '#include <switch/kernel/random.h>\n}\n#endif'),
        ("// Return a wrapped thread-local seeded random number generator",
         "#ifdef __SWITCH__\n"
         "template <typename Generator, typename Result> struct switch_random_engine {\n"
         "    using result_type = Result;\n"
         "    static constexpr result_type min() { return static_cast<Result>(Generator::min()); }\n"
         "    static constexpr result_type max() { return static_cast<Result>(Generator::max()); }\n"
         "    result_type operator()() const {\n"
         "        static_assert(min() == 0 && (max() & (uint64_t(max()) + 1)) == 0);\n"
         "        result_type bits;\n        randomGet(&bits, sizeof(bits));\n"
         "        return static_cast<result_type>(bits & max());\n    }\n};\n#endif\n\n"
         "// Return a wrapped thread-local seeded random number generator"),
        ("\tstatic thread_local std::seed_seq seed = random_seed();\n\tstatic thread_local Generator engine{seed};\n"
         "\treturn random_engine_wrapper<Generator, Result>{engine};",
         "#ifdef __SWITCH__\n\treturn switch_random_engine<Generator, Result>{};\n#else\n"
         "\tstatic thread_local std::seed_seq seed = random_seed();\n\tstatic thread_local Generator engine{seed};\n"
         "\treturn random_engine_wrapper<Generator, Result>{engine};\n#endif"),
    ])
    change(root, "src/impl/tls.cpp", [
        ("ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)",
         "ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY\n#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET\n"
         "\t\t    || ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET\n#endif\n\t\t)")
    ])
    change(root, "deps/libjuice/src/socket.h", [
        ("#ifdef __ANDROID__\n#define NO_IFADDRS", "#if defined(__ANDROID__) || defined(__SWITCH__)\n#define NO_IFADDRS"),
        ("#define SEADDRINUSE EADDRINUSE", "#ifdef __SWITCH__\n#include <stdio.h>\n"
         "static inline int juice_switch_numeric_address(const struct sockaddr *address, socklen_t length,\n"
         "        char *host, socklen_t host_size, char *service, socklen_t service_size, int flags) {\n"
         "    (void)flags;\n    const void *ip;\n    uint16_t port;\n"
         "    if (address->sa_family == AF_INET && length >= sizeof(struct sockaddr_in)) {\n"
         "        const struct sockaddr_in *v4 = (const struct sockaddr_in *)address;\n"
         "        ip = &v4->sin_addr;\n        port = v4->sin_port;\n"
         "    } else if (address->sa_family == AF_INET6 && length >= sizeof(struct sockaddr_in6)) {\n"
         "        const struct sockaddr_in6 *v6 = (const struct sockaddr_in6 *)address;\n"
         "        ip = &v6->sin6_addr;\n        port = v6->sin6_port;\n"
         "    } else return EAI_FAMILY;\n"
         "    if (host && !inet_ntop(address->sa_family, ip, host, host_size)) return EAI_OVERFLOW;\n"
         "    if (service && snprintf(service, service_size, \"%u\", (unsigned)ntohs(port)) >= (int)service_size)\n"
         "        return EAI_OVERFLOW;\n    return 0;\n}\n"
         "#define getnameinfo juice_switch_numeric_address\n#endif\n\n#define SEADDRINUSE EADDRINUSE"),
    ])
    change(root, "deps/libjuice/src/udp.c", [
        ("\t// Obtain local Address\n\tstruct addrinfo *ai_list = NULL;",
         "#ifdef __SWITCH__\n"
         "\tstruct sockaddr_in address = {0};\n\taddress.sin_len = sizeof(address);\n\taddress.sin_family = AF_INET;\n"
         "\tif (!config->bind_address || !strcmp(config->bind_address, \"localhost\")) {\n"
         "\t\taddress.sin_addr.s_addr = htonl(config->bind_address ? INADDR_LOOPBACK : INADDR_ANY);\n"
         "\t} else if (inet_pton(AF_INET, config->bind_address, &address.sin_addr) != 1) return INVALID_SOCKET;\n"
         "\tstruct addrinfo numeric = {0};\n\tnumeric.ai_family = AF_INET;\n\tnumeric.ai_socktype = SOCK_DGRAM;\n"
         "\tnumeric.ai_protocol = IPPROTO_UDP;\n\tnumeric.ai_addrlen = sizeof(address);\n"
         "\tnumeric.ai_addr = (struct sockaddr *)&address;\n\treturn create_socket_for_addrinfo(config, &numeric);\n"
         "#endif\n\t// Obtain local Address\n\tstruct addrinfo *ai_list = NULL;"),
    ])
    change(root, "deps/libjuice/src/conn_poll.c", [
        (f"#ifdef _WIN32\n{line}", f"#if defined(_WIN32) || defined(__SWITCH__)\n{line}")
        for line in ("\tsocket_t interrupt_sock;", "\tudp_socket_config_t interrupt_config;",
                     "\tclosesocket(registry_impl->interrupt_sock);", "\tinterrupt_pfd->fd = registry_impl->interrupt_sock;",
                     "\t\tchar dummy;\n\t\taddr_record_t src;", "\tif (udp_sendto_self(registry_impl->interrupt_sock")
    ] + [
        ("error:\n#ifndef _WIN32\n", "error:\n#if defined(_WIN32) || defined(__SWITCH__)\n"
         "\tclosesocket(registry_impl->interrupt_sock);\n#else\n")
    ])
    change(root, "src/impl/socket.hpp", [
        ("#ifdef __ANDROID__\n#define NO_IFADDRS", "#if defined(__ANDROID__) || defined(__SWITCH__)\n#define NO_IFADDRS"),
    ])
    change(root, "src/candidate.cpp", [
        ('#include "impl/internals.hpp"', '#include "impl/internals.hpp"\n\n#ifdef __SWITCH__\n'
         '#include <arpa/inet.h>\n#include <charconv>\n#endif'),
        ("\t// Try to resolve the node and service", "#ifdef __SWITCH__\n"
         "\tin_addr v4{};\n\tin6_addr v6{};\n\tuint16_t port = 0;\n"
         "\tconst auto end = mService.data() + mService.size();\n"
         "\tconst auto service = std::from_chars(mService.data(), end, port);\n"
         "\tif (service.ec == std::errc{} && service.ptr == end && port) {\n"
         "\t\tif (inet_pton(AF_INET, mNode.c_str(), &v4) == 1) mFamily = Family::Ipv4;\n"
         "\t\telse if (inet_pton(AF_INET6, mNode.c_str(), &v6) == 1) mFamily = Family::Ipv6;\n"
         "\t\tif (mFamily != Family::Unresolved) {\n\t\t\tmAddress = mNode;\n\t\t\tmPort = port;\n\t\t\treturn true;\n\t\t}\n\t}\n"
         "\tif (mode == ResolveMode::Simple) return false;\n#endif\n\t// Try to resolve the node and service"),
    ])
    change(root, "deps/libjuice/src/ice.c", [
        ("int ice_resolve_candidate(ice_candidate_t *candidate, ice_resolve_mode_t mode) {",
         "int ice_resolve_candidate(ice_candidate_t *candidate, ice_resolve_mode_t mode) {\n#ifdef __SWITCH__\n"
         "\tstruct sockaddr_in v4 = {0};\n\tstruct sockaddr_in6 v6 = {0};\n\tchar *end;\n"
         "\tunsigned long port = strtoul(candidate->service, &end, 10);\n"
         "\tif (end != candidate->service && !*end && port && port <= 65535) {\n"
         "\t\tif (inet_pton(AF_INET, candidate->hostname, &v4.sin_addr) == 1) {\n"
         "\t\t\tv4.sin_len = sizeof(v4);\n\t\t\tv4.sin_family = AF_INET;\n\t\t\tv4.sin_port = htons((uint16_t)port);\n"
         "\t\t\tmemcpy(&candidate->resolved.addr, &v4, sizeof(v4));\n\t\t\tcandidate->resolved.len = sizeof(v4);\n"
         "\t\t} else if (inet_pton(AF_INET6, candidate->hostname, &v6.sin6_addr) == 1) {\n"
         "\t\t\tv6.sin6_family = AF_INET6;\n\t\t\tv6.sin6_port = htons((uint16_t)port);\n"
         "\t\t\tmemcpy(&candidate->resolved.addr, &v6, sizeof(v6));\n\t\t\tcandidate->resolved.len = sizeof(v6);\n"
         "\t\t} else candidate->resolved.len = 0;\n\t\tif (candidate->resolved.len) {\n"
         "\t\t\tcandidate->resolved.socktype = candidate->transport == ICE_CANDIDATE_TRANSPORT_UDP ? SOCK_DGRAM : SOCK_STREAM;\n"
         "\t\t\treturn 0;\n\t\t}\n\t}\n#endif"),
    ])
    change(root, "deps/libjuice/src/random.c", [
        ("#elif defined(_WIN32)", "#elif defined(__SWITCH__)\n"
         "#include <switch/kernel/random.h>\n\nstatic int random_bytes(void *buf, size_t size) {\n"
         "\trandomGet(buf, size);\n\treturn 0;\n}\n\n#elif defined(_WIN32)"),
    ])
    change(root, "deps/usrsctp/usrsctplib/user_environment.c", [
        ("#elif defined(SCTP_USE_OPENSSL_RAND)", "#elif defined(__SWITCH__)\n#include <switch/kernel/random.h>\n\n"
         "void init_random(void) {}\nvoid read_random(void *buf, size_t size) { randomGet(buf, size); }\n"
         "void finish_random(void) {}\n#elif defined(SCTP_USE_OPENSSL_RAND)"),
    ])
    change(root, "deps/usrsctp/usrsctplib/usrsctp.h", [
        ("    defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)\nstruct sockaddr_conn {",
         "    defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__) || defined(__SWITCH__)\n"
         "struct sockaddr_conn {"),
    ])
    change(root, "deps/usrsctp/usrsctplib/netinet/sctp_os_userspace.h", [
        ("#include <ifaddrs.h>", "#ifndef __SWITCH__\n#include <ifaddrs.h>\n#endif"),
        ("#include <netinet/in_systm.h>\n#include <netinet/ip.h>",
         "#ifndef __SWITCH__\n#include <netinet/in_systm.h>\n#endif\n#include <netinet/ip.h>"),
    ])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    prepare(parser.parse_args().source.resolve())
