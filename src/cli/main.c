#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#define SOCKET_PATH "/tmp/clippy.sock"

static int socket_connect(void)
{
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	struct sockaddr_un addr;

	if (fd < 0)
		return -1;

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, SOCKET_PATH, sizeof(addr.sun_path) - 1);

	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0)
	{
		close(fd);
		return -1;
	}

	return fd;
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"Usage: %s [get|getid|list [N]|listid [N]|gettext ID|pin ID|unpin ID|promote ID|delete ID]\n"
		"  list   outputs one item per line (content only)\n"
		"  listid outputs one item per line as: ID<TAB>content\n"
		"  getid  prints latest text item ID\n",
		prog);
}

static void json_get_str(const char *obj, const char *key, char *out, size_t out_size)
{
	char pat[64];
	const char *p;
	size_t j = 0;
	out[0] = '\0';
	snprintf(pat, sizeof(pat), "\"%s\":", key);
	p = strstr(obj, pat);
	if (!p) return;
	p += strlen(pat);
	while (*p == ' ') p++;
	if (*p != '"') return;
	p++;
	while (*p && *p != '"' && j + 1 < out_size)
	{
		if (*p == '\\' && p[1])
		{
			p++;
			if (*p == 'n') out[j++] = ' ';
			else if (*p == 't') out[j++] = ' ';
			else if (*p == 'r') { /* skip */ }
			else out[j++] = *p;
			p++;
			continue;
		}
		out[j++] = (*p == '\n' || *p == '\r') ? ' ' : *p;
		p++;
	}
	out[j] = '\0';
}

static void print_list_for_fuzzy(const char *json, int with_id)
{
	const char *p = json;
	while ((p = strstr(p, "\"id\":")) != NULL)
	{
		char content[4096];
		char kind[32];
		char id[32];
		char *obj_end = strchr(p, '}');
		char tmp[8192];
		size_t len;

		if (!obj_end) break;
		len = (size_t)(obj_end - p + 1);
		if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
		memcpy(tmp, p, len);
		tmp[len] = '\0';
		json_get_str(tmp, "id", id, sizeof(id)); /* will fail for numeric; handled below */
		json_get_str(tmp, "content", content, sizeof(content));
		json_get_str(tmp, "kind", kind, sizeof(kind));
		if (kind[0] && strcmp(kind, "image") == 0)
		{
			p = obj_end + 1;
			continue;
		}
		if (content[0] != '\0')
		{
			if (with_id)
			{
				int item_id = 0;
				const char *idp = strstr(tmp, "\"id\":");
				if (idp) item_id = atoi(idp + 5);
				printf("%d\t%s\n", item_id, content);
			}
			else
				printf("%s\n", content);
		}
		p = obj_end + 1;
	}
}

int main(int argc, char **argv)
{
	char buffer[65536];
	char cmd[256];
	int fd;
	ssize_t n;
	size_t total = 0;

	if (argc > 1 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0))
	{
		usage(argv[0]);
		return 0;
	}

	if (argc == 1)
		snprintf(cmd, sizeof(cmd), "get");
	else if (strcmp(argv[1], "getid") == 0)
		snprintf(cmd, sizeof(cmd), "getid");
	else if (strcmp(argv[1], "list") == 0)
		snprintf(cmd, sizeof(cmd), "list %s", (argc > 2 ? argv[2] : "10"));
	else if (strcmp(argv[1], "listid") == 0)
		snprintf(cmd, sizeof(cmd), "list %s", (argc > 2 ? argv[2] : "10"));
	else if ((strcmp(argv[1], "pin") == 0 || strcmp(argv[1], "unpin") == 0 ||
	          strcmp(argv[1], "delete") == 0 || strcmp(argv[1], "promote") == 0 ||
	          strcmp(argv[1], "gettext") == 0) && argc > 2)
		snprintf(cmd, sizeof(cmd), "%s %s", argv[1], argv[2]);
	else if (strcmp(argv[1], "get") == 0)
		snprintf(cmd, sizeof(cmd), "get");
	else
	{
		usage(argv[0]);
		return 1;
	}

	fd = socket_connect();
	if (fd < 0)
	{
		perror("connect");
		return 1;
	}

	if (write(fd, cmd, strlen(cmd)) < 0)
	{
		perror("write");
		close(fd);
		return 1;
	}
	shutdown(fd, SHUT_WR);

	while ((n = read(fd, buffer + total, sizeof(buffer) - 1 - total)) > 0)
	{
		total += (size_t)n;
		if (total >= sizeof(buffer) - 1)
			break;
	}
	buffer[total] = '\0';
	close(fd);

	if (argc > 1 && strcmp(argv[1], "list") == 0)
		print_list_for_fuzzy(buffer, 0);
	else if (argc > 1 && strcmp(argv[1], "listid") == 0)
		print_list_for_fuzzy(buffer, 1);
	else if (total > 0)
		fputs(buffer, stdout);

	return 0;
}
