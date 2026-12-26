#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <ctype.h>

#include "socket.h"
#include "database.h"

static int mkdir_p(const char *path, mode_t mode)
{
	char tmp[PATH_MAX];
	size_t len;

	if (!path || !*path)
		return -1;
	snprintf(tmp, sizeof(tmp), "%s", path);
	len = strlen(tmp);
	if (len == 0)
		return -1;
	if (tmp[len - 1] == '/')
		tmp[len - 1] = '\0';
	for (char *p = tmp + 1; *p; p++)
	{
		if (*p == '/')
		{
			*p = '\0';
			if (mkdir(tmp, mode) != 0 && errno != EEXIST)
				return -1;
			*p = '/';
		}
	}
	if (mkdir(tmp, mode) != 0 && errno != EEXIST)
		return -1;
	return 0;
}

static const char *default_db_path(void)
{
	static char path[PATH_MAX];
	const char *env = getenv("CLIPPY_DB_PATH");
	const char *state = getenv("XDG_STATE_HOME");
	const char *home = getenv("HOME");

	if (env && *env)
		return env;

	/* Prefer system location when writable/appropriate (root), otherwise user state dir. */
	if (geteuid() == 0)
		return "/var/lib/clippy/database.db";

	if (state && *state)
	{
		snprintf(path, sizeof(path), "%s/clippy/database.db", state);
		return path;
	}
	if (home && *home)
	{
		snprintf(path, sizeof(path), "%s/.local/state/clippy/database.db", home);
		return path;
	}

	return "/var/lib/clippy/database.db";
}

static const char *resolve_db_path(int argc, char **argv)
{
	/* optional: --db <path> */
	for (int i = 1; i + 1 < argc; i++)
	{
		if (strcmp(argv[i], "--db") == 0 && argv[i + 1][0] != '\0')
			return argv[i + 1];
	}
	return default_db_path();
}

static int ensure_db_dir(const char *db_path)
{
	char dir[PATH_MAX];
	const char *slash;

	snprintf(dir, sizeof(dir), "%s", db_path);
	slash = strrchr(dir, '/');
	if (!slash)
		return 0;
	((char *)slash)[0] = '\0';
	if (dir[0] == '\0')
		return 0;
	return mkdir_p(dir, 0755);
}

static const char *detect_image_mime(const unsigned char *data, size_t len)
{
	if (len >= 8 && memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0) return "image/png";
	if (len >= 3 && memcmp(data, "\xff\xd8\xff", 3) == 0) return "image/jpeg";
	if (len >= 6 && (memcmp(data, "GIF87a", 6) == 0 || memcmp(data, "GIF89a", 6) == 0)) return "image/gif";
	if (len >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0) return "image/webp";
	if (len >= 2 && memcmp(data, "BM", 2) == 0) return "image/bmp";
	return NULL;
}

#define CLIPBOARD_LIMIT 15

static int should_ignore_clipboard_state(void)
{
	const char *state = getenv("CLIPBOARD_STATE");
	return state && (strcmp(state, "nil") == 0 || strcmp(state, "clear") == 0 || strcmp(state, "sensitive") == 0);
}

static int read_cmd_output(const char *const argv[], unsigned char **out, size_t *out_len)
{
	int pipefd[2];
	pid_t pid;
	unsigned char *data = NULL;
	size_t cap = 0, len = 0;
	unsigned char tmp[4096];
	ssize_t n;
	int status = 0;

	*out = NULL;
	*out_len = 0;
	if (pipe(pipefd) != 0) return -1;
	pid = fork();
	if (pid < 0) { close(pipefd[0]); close(pipefd[1]); return -1; }
	if (pid == 0)
	{
		close(pipefd[0]);
		dup2(pipefd[1], STDOUT_FILENO);
		close(pipefd[1]);
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	close(pipefd[1]);
	while ((n = read(pipefd[0], tmp, sizeof(tmp))) > 0)
	{
		if (len + (size_t)n + 1 > cap)
		{
			size_t ncap = cap ? cap * 2 : 8192;
			unsigned char *nd;
			while (ncap < len + (size_t)n + 1) ncap *= 2;
			nd = (unsigned char *)realloc(data, ncap);
			if (!nd) { free(data); close(pipefd[0]); waitpid(pid, &status, 0); return -1; }
			data = nd;
			cap = ncap;
		}
		memcpy(data + len, tmp, (size_t)n);
		len += (size_t)n;
	}
	close(pipefd[0]);
	waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
	{
		free(data);
		return -1;
	}
	*out = data;
	*out_len = len;
	return 0;
}

static int clipboard_has_image_type(const char *type)
{
	return type && strncmp(type, "image/", 6) == 0;
}

static int fetch_clipboard_image(unsigned char **out, size_t *out_len, char *mime, size_t mime_size)
{
	const char *preferred[] = { "image/png", "image/jpeg", "image/webp", "image/bmp", "image/gif", NULL };
	const char *types_argv[] = { "wl-paste", "--list-types", NULL };
	unsigned char *types_out = NULL;
	size_t types_len = 0;

	if (mime && mime_size > 0) mime[0] = '\0';
	if (read_cmd_output(types_argv, &types_out, &types_len) == 0 && types_out && types_len > 0)
	{
		char *buf = (char *)malloc(types_len + 1);
		if (buf)
		{
			memcpy(buf, types_out, types_len);
			buf[types_len] = '\0';
			for (int i = 0; preferred[i]; i++)
			{
				char *save = NULL;
				char *tmp = strdup(buf);
				char *line;
				if (!tmp) break;
				for (line = strtok_r(tmp, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
				{
					while (*line == ' ' || *line == '\t' || *line == '\r') line++;
					if (strcmp(line, preferred[i]) != 0) continue;
					{
						const char *argv[] = { "wl-paste", "--type", preferred[i], "--no-newline", NULL };
						if (read_cmd_output(argv, out, out_len) == 0 && *out && *out_len > 0)
						{
							if (mime && mime_size > 0) snprintf(mime, mime_size, "%s", preferred[i]);
							free(tmp);
							free(buf);
							free(types_out);
							return 0;
						}
					}
				}
				free(tmp);
			}
			free(buf);
		}
	}
	free(types_out);

	{
		const char *clip_type = getenv("CLIPBOARD_TYPE");
		if (clipboard_has_image_type(clip_type))
		{
			const char *argv[] = { "wl-paste", "--type", clip_type, "--no-newline", NULL };
			if (read_cmd_output(argv, out, out_len) == 0 && *out && *out_len > 0)
			{
				if (mime && mime_size > 0) snprintf(mime, mime_size, "%s", clip_type);
				return 0;
			}
		}
	}
	return -1;
}

static void store_stdin(sqlite3 *db)
{
	unsigned char *data = NULL;
	size_t cap = 0;
	size_t len = 0;
	unsigned char tmp[4096];
	size_t n;
	const char *mime;
	const char *clip_type = getenv("CLIPBOARD_TYPE");
	int force_text = (clip_type && (strncmp(clip_type, "text/", 5) == 0 ||
		strcmp(clip_type, "UTF8_STRING") == 0 ||
		strcmp(clip_type, "STRING") == 0 ||
		strcmp(clip_type, "TEXT") == 0));

	if (should_ignore_clipboard_state())
		return;

	while ((n = fread(tmp, 1, sizeof(tmp), stdin)) > 0)
	{
		if (len + n + 1 > cap)
		{
			size_t ncap = cap ? cap * 2 : 8192;
			unsigned char *nd;
			while (ncap < len + n + 1) ncap *= 2;
			nd = (unsigned char *)realloc(data, ncap);
			if (!nd) { free(data); return; }
			data = nd;
			cap = ncap;
		}
		memcpy(data + len, tmp, n);
		len += n;
	}

	if (!data || len == 0) { free(data); return; }

	mime = detect_image_mime(data, len);
	if (!force_text && (!mime && clip_type && strncmp(clip_type, "image/", 6) == 0))
		mime = clip_type;
	if (!force_text && mime)
	{
		insert_clipboard_image(db, data, (int)len, mime);
		prune_clipboard(db, CLIPBOARD_LIMIT);
		free(data);
		return;
	}

	/* If this watch invocation delivered text, also try to capture an image offer
	 * from the same clipboard owner (common case: screenshots offer both). */
	if (!force_text)
	{
		unsigned char *img = NULL;
		size_t img_len = 0;
		char img_mime[128] = {0};
		if (fetch_clipboard_image(&img, &img_len, img_mime, sizeof(img_mime)) == 0)
		{
			insert_clipboard_image(db, img, (int)img_len, img_mime[0] ? img_mime : "image/png");
			prune_clipboard(db, CLIPBOARD_LIMIT);
			free(img);
			free(data);
			return;
		}
	}

	data[len] = '\0';
	while (len > 0 && (data[len - 1] == '\n' || data[len - 1] == '\r'))
		data[--len] = '\0';

	if (len > 0)
		insert_clipboard(db, (char *)data);
	prune_clipboard(db, CLIPBOARD_LIMIT);
	free(data);
}

static void store_image_stdin(sqlite3 *db, const char *mime)
{
	unsigned char *data = NULL;
	size_t cap = 0;
	size_t len = 0;
	unsigned char tmp[4096];
	size_t n;

	while ((n = fread(tmp, 1, sizeof(tmp), stdin)) > 0)
	{
		if (len + n + 1 > cap)
		{
			size_t ncap = cap ? cap * 2 : 8192;
			unsigned char *nd;
			while (ncap < len + n + 1) ncap *= 2;
			nd = (unsigned char *)realloc(data, ncap);
			if (!nd) { free(data); return; }
			data = nd;
			cap = ncap;
		}
		memcpy(data + len, tmp, n);
		len += n;
	}

	if (data && len > 0)
	{
		insert_clipboard_image(db, data, (int)len, mime ? mime : "image/png");
		prune_clipboard(db, CLIPBOARD_LIMIT);
	}
	free(data);
}

static void send_all(int fd, const void *buf, size_t len)
{
	const unsigned char *p = (const unsigned char *)buf;
	while (len > 0)
	{
		ssize_t n = write(fd, p, len);
		if (n <= 0)
			return;
		p += (size_t)n;
		len -= (size_t)n;
	}
}

static void handle_client(int client, sqlite3 *db)
{
	char buffer[8192];
	char command[8192];
	char response[65536];
	ssize_t length = read(client, buffer, sizeof(buffer) - 1);

	if (length <= 0)
		return;

	buffer[length] = '\0';
	memcpy(command, buffer, (size_t)length + 1);

	while (length > 0 && (command[length - 1] == '\n' || command[length - 1] == '\r'))
		command[--length] = '\0';

	if (strcmp(command, "get") == 0 || strcmp(command, "GET") == 0)
	{
		char item[8192] = {0};

		if (get_clipboard(db, item, sizeof(item)) == 0 && item[0] != '\0')
			socket_send(client, item);
		return;
	}

	if (strcmp(command, "getid") == 0)
	{
		char item[64] = {0};

		if (get_clipboard_id(db, item, sizeof(item)) == 0 && item[0] != '\0')
			socket_send(client, item);
		return;
	}

	if (strncmp(command, "list", 4) == 0)
	{
		int limit = 10;
		if (command[4] == ' ' || command[4] == ':')
			limit = atoi(command + 5);
		if (limit <= 0) limit = 10;
		if (get_clipboard_list(db, response, (int)sizeof(response), limit) == 0)
			socket_send(client, response);
		return;
	}

	if (strncmp(command, "gettext ", 8) == 0)
	{
		char item[8192] = {0};
		int id = atoi(command + 8);
		if (get_clipboard_text(db, id, item, sizeof(item)) == 0)
			socket_send(client, item);
		return;
	}

	if (strncmp(command, "getimg ", 7) == 0)
	{
		int id = atoi(command + 7);
		unsigned char *data = NULL;
		int size = 0;
		char mime[128] = "application/octet-stream";
		char header[256];
		int n;

		if (get_clipboard_image(db, id, &data, &size, mime, (int)sizeof(mime)) == 0 && data && size > 0)
		{
			n = snprintf(header, sizeof(header), "OK %s %d\n", mime, size);
			send_all(client, header, (size_t)n);
			send_all(client, data, (size_t)size);
		}
		else
		{
			socket_send(client, "ERR\n");
		}
		free(data);
		return;
	}

	if (strncmp(command, "pin ", 4) == 0)
	{
		set_clipboard_pinned(db, atoi(command + 4), 1);
		socket_send(client, "ok\n");
		return;
	}
	if (strncmp(command, "unpin ", 6) == 0)
	{
		set_clipboard_pinned(db, atoi(command + 6), 0);
		socket_send(client, "ok\n");
		return;
	}
	if (strncmp(command, "promote ", 8) == 0)
	{
		promote_clipboard(db, atoi(command + 8));
		socket_send(client, "ok\n");
		return;
	}
	if (strncmp(command, "delete ", 7) == 0)
	{
		delete_clipboard(db, atoi(command + 7));
		socket_send(client, "ok\n");
		return;
	}

	if (strncmp(command, "img ", 4) == 0)
	{
		char mime[128] = "image/png";
		int size = 0;
		char *nl = strchr(buffer, '\n');
		char *payload = NULL;
		int payload_len = 0;
		unsigned char *data = NULL;
		int got = 0;

		if (nl)
		{
			*nl = '\0';
			sscanf(buffer + 4, "%127s %d", mime, &size);
			payload = nl + 1;
			payload_len = (int)(length - (payload - buffer));
		}
		if (size > 0 && size < 10 * 1024 * 1024)
		{
			data = (unsigned char *)malloc((size_t)size);
			if (data)
			{
				if (payload_len > 0)
				{
					int copy = payload_len > size ? size : payload_len;
					memcpy(data, payload, (size_t)copy);
					got = copy;
				}
				while (got < size)
				{
					ssize_t n = read(client, data + got, (size_t)(size - got));
					if (n <= 0) break;
					got += (int)n;
				}
				if (got == size)
				{
					insert_clipboard_image(db, data, size, mime);
					prune_clipboard(db, CLIPBOARD_LIMIT);
				}
				free(data);
			}
		}
		socket_send(client, "ok\n");
		return;
	}

	if (buffer[0] != '\0')
	{
		insert_clipboard(db, buffer);
		prune_clipboard(db, CLIPBOARD_LIMIT);
		socket_send(client, "ok\n");
	}
}

int main(int argc, char **argv)
{
	const char *db_path = resolve_db_path(argc, argv);
	sqlite3 *db;
	int server;

	if (ensure_db_dir(db_path) != 0)
	{
		fprintf(stderr, "clippyd: failed to create database directory for %s: %s\n", db_path, strerror(errno));
		return 1;
	}

	db = database_open(db_path);
	if (!db)
		return 1;

	if (!db)
		return 1;

	if (create_table(db) != 0)
	{
		database_close(db);
		return 1;
	}

	if (argc > 1 && (strcmp(argv[1], "--store-stdin") == 0 || strcmp(argv[1], "--store") == 0))
	{
		store_stdin(db);
		database_close(db);
		return 0;
	}

	if (argc > 1 && strcmp(argv[1], "--store-image") == 0)
	{
		store_image_stdin(db, argc > 2 ? argv[2] : "image/png");
		database_close(db);
		return 0;
	}

	if (argc > 1 && strcmp(argv[1], "--daemon") == 0)
	{
		/* run socket server below */
	}
	else if (!isatty(STDIN_FILENO))
	{
		store_stdin(db);
		database_close(db);
		return 0;
	}

	server = socket_create();
	if (server < 0)
	{
		database_close(db);
		return 1;
	}

	printf("clippyd running\n");
	fflush(stdout);

	for (;;)
	{
		int client = accept(server, NULL, NULL);
		if (client < 0)
			continue;

		handle_client(client, db);
		close(client);
	}

	close(server);
	database_close(db);
	return 0;
}
