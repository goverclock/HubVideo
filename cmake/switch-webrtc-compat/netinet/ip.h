#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdint.h>
#include <sys/socket.h>

#ifndef CMSG_ALIGN
#define CMSG_ALIGN(length) (CMSG_SPACE(length) - CMSG_LEN(0))
#endif

/* usrsctp references the IPv4 header layout even in its AF_CONN-only build. */
struct ip {
    uint8_t ip_hl : 4;
    uint8_t ip_v : 4;
    uint8_t ip_tos;
    uint16_t ip_len;
    uint16_t ip_id;
    uint16_t ip_off;
    uint8_t ip_ttl;
    uint8_t ip_p;
    uint16_t ip_sum;
    struct in_addr ip_src;
    struct in_addr ip_dst;
};
