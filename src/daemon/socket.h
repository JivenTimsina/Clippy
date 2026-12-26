#pragma once
int socket_create();

void socket_send(
    int client,
    const char *data
);

