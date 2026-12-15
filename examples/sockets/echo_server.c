/*
 * Copyright (C) 2026 Donghun Jeon.
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 *
 * TCP echo server as a WASI module, using WAMR's socket extension
 * (core/iwasm/libraries/lib-socket). Serves one connection and exits.
 *   iwasm --addr-pool=127.0.0.1/32 echo_server.wasm &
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
    struct sockaddr_in addr;
    char buf[128];
    int ls, s, on = 1;
    ssize_t n;

    ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) {
        perror("socket");
        return 1;
    }
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }
    if (listen(ls, 1) < 0) {
        perror("listen");
        return 1;
    }
    printf("server: listening on 127.0.0.1:%d\n", PORT);
    fflush(stdout);
    s = accept(ls, NULL, NULL);
    if (s < 0) {
        perror("accept");
        return 1;
    }
    n = recv(s, buf, sizeof(buf) - 1, 0);
    if (n < 0) {
        perror("recv");
        return 1;
    }
    buf[n] = '\0';
    printf("server: received \"%s\"\n", buf);
    if (send(s, buf, (size_t)n, 0) != n) {
        perror("send");
        return 1;
    }
    close(s);
    close(ls);
    printf("server: echoed %d bytes, done\n", (int)n);
    return 0;
}
