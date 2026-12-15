/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * TCP client for echo_server.c, also a WASI module.
 *   iwasm --addr-pool=127.0.0.1/32 echo_client.wasm
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#ifdef __wasi__
#include <wasi_socket_ext.h>
#endif

#define PORT 5599

int
main(void)
{
    static const char msg[] = "hello over a QNX socket";
    struct sockaddr_in addr;
    char buf[128];
    ssize_t n;
    int s;

    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        perror("socket");
        return 1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("connect");
        return 1;
    }
    if (send(s, msg, sizeof(msg) - 1, 0) < 0) {
        perror("send");
        return 1;
    }
    n = recv(s, buf, sizeof(buf) - 1, 0);
    if (n < 0) {
        perror("recv");
        return 1;
    }
    buf[n] = '\0';
    printf("client: got back \"%s\"\n", buf);
    close(s);
    return strcmp(buf, msg) == 0 ? 0 : 1;
}
