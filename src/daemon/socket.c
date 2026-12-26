#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <string.h>

#include "socket.h"

#define SOCKET_PATH "/tmp/clippy.sock"

int socket_create()
{
    int server;

    struct sockaddr_un addr;

    server = socket(
        AF_UNIX,
        SOCK_STREAM,
        0
    );

    unlink(SOCKET_PATH);

    addr.sun_family = AF_UNIX;

    strcpy(
        addr.sun_path,
        SOCKET_PATH
    );

		if(bind(
					server,
					(struct sockaddr *)&addr,
					sizeof(addr)
					) == -1){
			perror("bind");
			close(server);
			return -1;
		}

    listen(server, 5);

    return server;
}


void socket_send(
    int client,
    const char *data
)
{
   if(write(
        client,
        data,
        strlen(data)
    ) == -1){
		 perror("write");
		 return;
	 }
}
